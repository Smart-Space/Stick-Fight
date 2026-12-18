#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "sim/ragdoll.h"
#include "sim/sim.h"
#include "sim/types.h"

namespace sf {

namespace {

using Json = nlohmann::json;

constexpr float kMapPixelW = static_cast<float>(MAP_W * TILE_SIZE);
constexpr float kMapPixelH = static_cast<float>(MAP_H * TILE_SIZE);
constexpr uint32_t kTileGidMask = 0x1FFFFFFFu;

constexpr float kDefaultSpringPower = 620.0f;
constexpr int kDefaultSpikeDamage = 15;
constexpr int kSpikeHitCooldownTicks = 45;
constexpr float kDefaultPlatformSpeed = 60.0f;

const char* const kFallbackMap[] = {
    "........................................",
    "........................................",
    "........................................",
    "..........====..........................",
    "........................................",
    "........................................",
    "...........................====.........",
    "........................................",
    "........................................",
    "...====.................................",
    "........................................",
    "........................................",
    "........................................",
    "...............=====....................",
    "........................................",
    "........................................",
    "...........====...........====..........",
    "........................................",
    "........................................",
    ".....1......2......3......4.............",
    "########################################",
    "########################################",
};

// 压缩为小写字母数字（"one_way" / "One-Way" / "one way" 均等值）。
std::string CompactKey(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text) {
        if (std::isalnum(ch) != 0) {
            out.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    return out;
}

bool ParseAsciiRows(TileMap& map, const std::vector<std::string>& lines) {
    if (lines.empty() || lines.size() > static_cast<size_t>(MAP_H)) {
        return false;
    }

    TileMap result{};
    const int height = static_cast<int>(lines.size());

    for (int lineIndex = 0; lineIndex < height; ++lineIndex) {
        const std::string& line = lines[static_cast<size_t>(lineIndex)];
        if (line.size() > static_cast<size_t>(MAP_W)) {
            return false;
        }
        // ASCII rows are top-down; sim rows are bottom-up (Y up).
        const int row = height - 1 - lineIndex;
        for (int col = 0; col < static_cast<int>(line.size()); ++col) {
            const char ch = line[static_cast<size_t>(col)];
            if (ch == '#') {
                result.solid[row][col] = 1;
            } else if (ch == '=') {
                result.oneWay[row][col] = 1;
            } else if (ch >= '1' && ch <= '4') {
                const int actorIndex = ch - '1';
                result.spawns[actorIndex].x = (static_cast<float>(col) + 0.5f) * static_cast<float>(TILE_SIZE);
                result.spawns[actorIndex].y = static_cast<float>(row * TILE_SIZE) + ACTOR_HALF_H;
                result.spawnValid[actorIndex] = 1;
            }
        }
    }

    map = result;
    return true;
}

// --- Tiled .tmj helpers -------------------------------------------------------

const Json* FindProperty(const Json& object, std::string_view compactKey) {
    if (!object.contains("properties") || !object["properties"].is_array()) {
        return nullptr;
    }
    for (const Json& prop : object["properties"]) {
        if (!prop.is_object()) {
            continue;
        }
        const std::string name = prop.value("name", std::string());
        if (CompactKey(name) == compactKey) {
            return &prop;
        }
    }
    return nullptr;
}

bool PropertyNumber(const Json& object, std::string_view compactKey, float& outValue) {
    const Json* prop = FindProperty(object, compactKey);
    if (prop == nullptr) {
        return false;
    }
    if (!prop->contains("value")) {
        return false;
    }
    const Json& v = prop->at("value");
    if (v.is_number()) {
        outValue = v.get<float>();
        return true;
    }
    if (v.is_boolean()) {
        outValue = v.get<bool>() ? 1.0f : 0.0f;
        return true;
    }
    if (v.is_string()) {
        try {
            size_t used = 0;
            const std::string text = v.get<std::string>();
            const float parsed = std::stof(text, &used);
            if (used > 0) {
                outValue = parsed;
                return true;
            }
        } catch (const std::exception&) {
            return false;
        }
    }
    return false;
}

float PropertyNumberOr(const Json& object, std::string_view compactKey, float fallback) {
    float value = fallback;
    (void)PropertyNumber(object, compactKey, value);
    return value;
}

std::string PropertyString(const Json& object, std::string_view compactKey, const char* fallback) {
    const Json* prop = FindProperty(object, compactKey);
    if (prop == nullptr || !prop->contains("value") || !prop->at("value").is_string()) {
        return fallback;
    }
    return prop->at("value").get<std::string>();
}

bool IsOneWayLayerKey(const std::string& key) {
    return key == "oneway" || key == "oneways" || key == "onewayplatform" ||
           key == "onewayplatforms" || key == "platform" || key == "platforms";
}

bool IsSolidLayerKey(const std::string& key) {
    return key == "solid" || key == "solids" || key == "collision" || key == "collisions" ||
           key == "ground" || key == "walls" || key == "blocks" || key == "block";
}

// 返回 0 = 忽略，1 = solid，2 = oneWay。
uint8_t ClassifyTileLayer(const Json& layer) {
    const std::string key = CompactKey(layer.value("name", std::string()));
    if (IsOneWayLayerKey(key)) {
        return 2;
    }
    if (IsSolidLayerKey(key)) {
        return 1;
    }
    const std::string prop = CompactKey(PropertyString(layer, "collision", ""));
    if (IsOneWayLayerKey(prop)) {
        return 2;
    }
    if (IsSolidLayerKey(prop)) {
        return 1;
    }
    const std::string role = CompactKey(PropertyString(layer, "role", ""));
    if (IsOneWayLayerKey(role)) {
        return 2;
    }
    if (IsSolidLayerKey(role)) {
        return 1;
    }
    if (key.find("oneway") != std::string::npos || key.find("platform") != std::string::npos) {
        return 2;
    }
    if (key.find("solid") != std::string::npos || key.find("collision") != std::string::npos) {
        return 1;
    }
    return 0;
}

void ParseTileLayer(const Json& layer, uint8_t kind, TileMap& map) {
    if (!layer.contains("data") || !layer["data"].is_array()) {
        throw std::runtime_error("Tiled tile layer data must be a JSON array (CSV/XML tile layer format)");
    }
    const Json& data = layer["data"];
    const size_t expected = static_cast<size_t>(MAP_W * MAP_H);
    if (data.size() != expected) {
        throw std::runtime_error("Tiled tile layer data size does not match 40x22 map");
    }
    for (int index = 0; index < MAP_W * MAP_H; ++index) {
        const Json& cell = data[static_cast<size_t>(index)];
        if (!cell.is_number_integer() && !cell.is_number_unsigned()) {
            throw std::runtime_error("Tiled tile layer gid must be an integer");
        }
        const uint32_t gid = cell.get<uint32_t>() & kTileGidMask;
        if (gid == 0u) {
            continue;
        }
        const int tiledRow = index / MAP_W; // Tiled rows are top-down
        const int col = index % MAP_W;
        const int row = MAP_H - 1 - tiledRow; // sim rows are bottom-up
        if (kind == 1) {
            map.solid[row][col] = 1;
        } else {
            map.oneWay[row][col] = 1;
        }
    }
}

int ParseSpawnIndex(const Json& object) {
    const std::string key = CompactKey(object.value("name", std::string()));
    auto parseSuffix = [](const std::string& text, size_t prefixLen) -> int {
        if (text.size() <= prefixLen) {
            return -1;
        }
        int value = 0;
        for (size_t i = prefixLen; i < text.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(text[i]))) {
                return -1;
            }
            value = value * 10 + (text[i] - '0');
            if (value > 4) {
                return -1;
            }
        }
        return (value >= 1 && value <= 4) ? (value - 1) : -1;
    };
    if (key.rfind("spawn", 0) == 0) {
        const int index = parseSuffix(key, 5);
        if (index >= 0) {
            return index;
        }
    }
    if (key.rfind("player", 0) == 0) {
        const int index = parseSuffix(key, 6);
        if (index >= 0) {
            return index;
        }
    }
    float number = 0.0f;
    if (PropertyNumber(object, "index", number) || PropertyNumber(object, "actor", number) ||
        PropertyNumber(object, "player", number) || PropertyNumber(object, "spawn", number)) {
        const int index = static_cast<int>(std::lround(number));
        if (index >= 1 && index <= 4) {
            return index - 1;
        }
    }
    return -1;
}

// Tiled 对象矩形（y 向下，左上角）转换为模拟坐标 AABB（y 向上）。
void ObjectToSimRect(const Json& object, float defaultW, float defaultH, Vec2& outMin, Vec2& outMax) {
    float x = object.value("x", 0.0f);
    float y = object.value("y", 0.0f);
    float w = object.value("width", 0.0f);
    float h = object.value("height", 0.0f);
    if (!(w > 0.0f) && !(h > 0.0f)) {
        w = defaultW;
        h = defaultH;
        x -= w * 0.5f;
        y -= h * 0.5f;
    } else {
        if (!(w > 0.0f)) {
            w = defaultW;
        }
        if (!(h > 0.0f)) {
            h = defaultH;
        }
    }
    outMin.x = x;
    outMin.y = kMapPixelH - (y + h);
    outMax.x = x + w;
    outMax.y = kMapPixelH - y;
}

void ApplyEntityMoveOffset(MapEntity& entity) {
    const float len = Length(entity.move);
    if (len <= 1e-4f) {
        entity.min = entity.baseMin;
        entity.max = entity.baseMax;
        return;
    }
    const Vec2 offset = entity.move * (entity.moveDist / len);
    entity.min = entity.baseMin + offset;
    entity.max = entity.baseMax + offset;
}

MapEntity& AllocateEntity(TileMap& map, uint8_t type) {
    if (map.entityCount < 0 || map.entityCount >= MAX_MAP_ENTITIES) {
        throw std::runtime_error("too many Tiled map entities (max 32)");
    }
    MapEntity& entity = map.entities[map.entityCount++];
    entity = MapEntity{};
    entity.type = type;
    entity.active = 1;
    return entity;
}

void ParseObjectLayer(const Json& layer, TileMap& map) {
    if (!layer.contains("objects") || !layer["objects"].is_array()) {
        return;
    }
    for (const Json& object : layer["objects"]) {
        if (!object.is_object()) {
            continue;
        }
        std::string nameKey = CompactKey(object.value("name", std::string()));
        if (nameKey.empty()) {
            nameKey = CompactKey(object.value("type", std::string()));
        }

        if (nameKey.rfind("spawn", 0) == 0 || nameKey.rfind("player", 0) == 0) {
            const int spawnIndex = ParseSpawnIndex(object);
            if (spawnIndex >= 0 && spawnIndex < MAX_ACTORS) {
                const float x = object.value("x", 0.0f);
                const float y = object.value("y", 0.0f);
                const float w = object.value("width", 0.0f);
                const float h = object.value("height", 0.0f);
                // 出生点标记表示脚底位置；矩形对象取底边中点。
                const float feetX = x + (w > 0.0f ? w * 0.5f : 0.0f);
                const float feetY = y + (h > 0.0f ? h : 0.0f);
                map.spawns[spawnIndex].x = feetX;
                map.spawns[spawnIndex].y = (kMapPixelH - feetY) + ACTOR_HALF_H;
                map.spawnValid[spawnIndex] = 1;
            }
            continue;
        }

        if (nameKey == "spring" || nameKey == "springboard" || nameKey == "bouncepad" ||
            nameKey == "jumppad") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_SPRING);
            ObjectToSimRect(object, static_cast<float>(TILE_SIZE), 10.0f, entity.min, entity.max);
            float power = PropertyNumberOr(object, "power", kDefaultSpringPower);
            if (!(power > 0.0f) || !std::isfinite(power)) {
                power = kDefaultSpringPower;
            }
            entity.springPower = Clamp(power, 100.0f, 2000.0f);
            entity.baseMin = entity.min;
            entity.baseMax = entity.max;
            entity.prevMin = entity.min;
            entity.prevMax = entity.max;
            continue;
        }

        if (nameKey == "spike" || nameKey == "spikes" || nameKey == "hazard" ||
            nameKey == "hazards") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_SPIKE);
            ObjectToSimRect(object, static_cast<float>(TILE_SIZE), 10.0f, entity.min, entity.max);
            float damage = PropertyNumberOr(object, "damage", static_cast<float>(kDefaultSpikeDamage));
            if (!std::isfinite(damage)) {
                damage = static_cast<float>(kDefaultSpikeDamage);
            }
            entity.spikeDamage = ClampInt(static_cast<int>(std::lround(damage)), 0, 100);
            entity.baseMin = entity.min;
            entity.baseMax = entity.max;
            entity.prevMin = entity.min;
            entity.prevMax = entity.max;
            continue;
        }

        if (nameKey == "movingplatform" || nameKey == "movingplatforms" ||
            nameKey == "platformmoving" || nameKey == "moveplatform") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_MOVING_PLATFORM);
            ObjectToSimRect(object, 3.0f * static_cast<float>(TILE_SIZE), 14.0f, entity.min,
                            entity.max);
            entity.baseMin = entity.min;
            entity.baseMax = entity.max;
            float dx = PropertyNumberOr(object, "dx", 0.0f);
            if (FindProperty(object, "movex") != nullptr) {
                dx = PropertyNumberOr(object, "movex", dx);
            }
            float dyTiled = PropertyNumberOr(object, "dy", 0.0f);
            if (FindProperty(object, "movey") != nullptr) {
                dyTiled = PropertyNumberOr(object, "movey", dyTiled);
            }
            if (!std::isfinite(dx)) {
                dx = 0.0f;
            }
            if (!std::isfinite(dyTiled)) {
                dyTiled = 0.0f;
            }
            // Tiled 的 Y 轴向下，模拟坐标 Y 轴向上。
            entity.move = {dx, -dyTiled};
            float speed = PropertyNumberOr(object, "speed", kDefaultPlatformSpeed);
            if (FindProperty(object, "movespeed") != nullptr) {
                speed = PropertyNumberOr(object, "movespeed", speed);
            }
            if (!(speed > 0.0f) || !std::isfinite(speed)) {
                speed = kDefaultPlatformSpeed;
            }
            entity.moveSpeed = Clamp(speed, 0.0f, 1000.0f);
            float phase = PropertyNumberOr(object, "phase", 0.0f);
            if (!std::isfinite(phase)) {
                phase = 0.0f;
            }
            phase = Clamp(phase, 0.0f, 1.0f);
            const float len = Length(entity.move);
            entity.moveDist = phase * len;
            entity.moveDir = (phase >= 0.999f) ? static_cast<int8_t>(-1) : static_cast<int8_t>(1);
            ApplyEntityMoveOffset(entity);
            entity.prevMin = entity.min;
            entity.prevMax = entity.max;
            continue;
        }
    }
}

bool ActorOverlapsRect(const Actor& actor, Vec2 min, Vec2 max) {
    return actor.pos.x + ACTOR_HALF_W > min.x && actor.pos.x - ACTOR_HALF_W < max.x &&
           actor.pos.y + ACTOR_HALF_H > min.y && actor.pos.y - ACTOR_HALF_H < max.y;
}

} // namespace

bool LoadMapAscii(TileMap& map, const char* path) {
    if (path == nullptr || path[0] == '\0') {
        return false;
    }

    std::ifstream file(path);
    if (!file) {
        return false;
    }

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        lines.push_back(line);
        if (lines.size() > static_cast<size_t>(MAP_H)) {
            return false;
        }
    }

    return ParseAsciiRows(map, lines);
}

bool LoadMapTiled(TileMap& map, const char* path) {
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    try {
        std::ifstream file(path);
        if (!file) {
            return false;
        }
        const Json root = Json::parse(file);
        if (!root.is_object()) {
            return false;
        }
        if (root.value("width", 0) != MAP_W || root.value("height", 0) != MAP_H) {
            return false;
        }
        if (root.value("tilewidth", 0) != TILE_SIZE || root.value("tileheight", 0) != TILE_SIZE) {
            return false;
        }
        if (!root.contains("layers") || !root["layers"].is_array()) {
            return false;
        }

        TileMap result{};
        for (const Json& layer : root["layers"]) {
            if (!layer.is_object()) {
                continue;
            }
            const std::string layerType = layer.value("type", std::string());
            if (layerType == "tilelayer") {
                const uint8_t kind = ClassifyTileLayer(layer);
                if (kind != 0) {
                    ParseTileLayer(layer, kind, result);
                }
            } else if (layerType == "objectgroup") {
                ParseObjectLayer(layer, result);
            }
        }

        map = result;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool LoadMap(TileMap& map, const char* path) {
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    const std::string text(path);
    const size_t dot = text.find_last_of('.');
    if (dot != std::string::npos) {
        std::string ext = text.substr(dot);
        for (char& ch : ext) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (ext == ".tmj" || ext == ".json") {
            return LoadMapTiled(map, path);
        }
    }
    return LoadMapAscii(map, path);
}

void BuildFallbackMap(TileMap& map) {
    std::vector<std::string> lines;
    lines.reserve(sizeof(kFallbackMap) / sizeof(kFallbackMap[0]));
    for (const char* row : kFallbackMap) {
        lines.emplace_back(row);
    }
    (void)ParseAsciiRows(map, lines);
}

bool CircleAABBContact(Vec2 center, float radius, Vec2 min, Vec2 max, Vec2& outNormal,
                       float& outDepth) {
    const float qx = Clamp(center.x, min.x, max.x);
    const float qy = Clamp(center.y, min.y, max.y);
    const Vec2 delta = {center.x - qx, center.y - qy};
    const float distSq = LengthSq(delta);
    if (distSq >= radius * radius) {
        return false;
    }
    if (distSq > 1e-10f) {
        const float dist = std::sqrt(distSq);
        outNormal = delta / dist;
        outDepth = radius - dist;
        return true;
    }
    // 圆心在矩形内部：从最近的一面推出。
    const float dl = center.x - min.x;
    const float dr = max.x - center.x;
    const float db = center.y - min.y;
    const float dt = max.y - center.y;
    const float m = std::min(std::min(dl, dr), std::min(db, dt));
    if (m == dt) {
        outNormal = {0.0f, 1.0f};
        outDepth = radius + dt;
    } else if (m == db) {
        outNormal = {0.0f, -1.0f};
        outDepth = radius + db;
    } else if (m == dl) {
        outNormal = {-1.0f, 0.0f};
        outDepth = radius + dl;
    } else {
        outNormal = {1.0f, 0.0f};
        outDepth = radius + dr;
    }
    return true;
}

bool CircleMovingPlatformContact(const World& world, Vec2 center, float radius, Vec2& outNormal,
                                 float& outDepth, int& outEntityIndex) {
    bool found = false;
    float bestDepth = 0.0f;
    Vec2 bestNormal{};
    int bestIndex = -1;
    for (int i = 0; i < world.map.entityCount && i < MAX_MAP_ENTITIES; ++i) {
        const MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != MAP_ENTITY_MOVING_PLATFORM) {
            continue;
        }
        Vec2 normal{};
        float depth = 0.0f;
        if (!CircleAABBContact(center, radius, entity.min, entity.max, normal, depth)) {
            continue;
        }
        if (!found || depth > bestDepth) {
            found = true;
            bestDepth = depth;
            bestNormal = normal;
            bestIndex = i;
        }
    }
    if (!found) {
        return false;
    }
    outNormal = bestNormal;
    outDepth = bestDepth;
    outEntityIndex = bestIndex;
    return true;
}

void StepMapEntities(World& world) {
    for (int i = 0; i < world.map.entityCount && i < MAX_MAP_ENTITIES; ++i) {
        MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != MAP_ENTITY_MOVING_PLATFORM) {
            continue;
        }
        entity.prevMin = entity.min;
        entity.prevMax = entity.max;

        const float len = Length(entity.move);
        if (len > 1e-4f && entity.moveSpeed > 0.0f) {
            entity.moveDist += entity.moveSpeed * DT * static_cast<float>(entity.moveDir);
            if (entity.moveDist >= len) {
                entity.moveDist = len;
                entity.moveDir = -1;
            } else if (entity.moveDist <= 0.0f) {
                entity.moveDist = 0.0f;
                entity.moveDir = 1;
            }
            ApplyEntityMoveOffset(entity);
        }

        const Vec2 delta = entity.min - entity.prevMin;
        if (LengthSq(delta) <= 1e-10f) {
            continue;
        }
        // 站在移动平台上的角色继承平台本 tick 位移（避免移动平台“从脚下抽走”）。
        for (int ai = 0; ai < MAX_ACTORS; ++ai) {
            Actor& actor = world.actors[ai];
            if (actor.active == 0) {
                continue;
            }
            if (actor.dead == 0) {
                const float feetY = actor.pos.y - ACTOR_HALF_H;
                const bool onTop = actor.onGround != 0 &&
                                   std::fabs(feetY - entity.prevMax.y) <= 4.0f &&
                                   actor.pos.x + ACTOR_HALF_W * 0.5f >= entity.prevMin.x &&
                                   actor.pos.x - ACTOR_HALF_W * 0.5f <= entity.prevMax.x;
                if (onTop) {
                    actor.pos += delta;
                    actor.prevPos += delta;
                    actor.pose.footL += delta;
                    actor.pose.footR += delta;
                }
            } else if (actor.ragdoll.active != 0) {
                for (int ni = 0; ni < RAGDOLL_NODE_COUNT; ++ni) {
                    RagdollNode& node = actor.ragdoll.nodes[ni];
                    const float bottom = node.pos.y - node.radius;
                    if (std::fabs(bottom - entity.prevMax.y) <= 4.0f &&
                        node.pos.x >= entity.prevMin.x - node.radius &&
                        node.pos.x <= entity.prevMax.x + node.radius && node.vel.y <= 30.0f) {
                        node.pos += delta;
                        node.prevPos += delta;
                    }
                }
            }
        }
    }
}

void StepMapTriggers(World& world) {
    for (int i = 0; i < world.map.entityCount && i < MAX_MAP_ENTITIES; ++i) {
        MapEntity& entity = world.map.entities[i];
        if (entity.active == 0) {
            continue;
        }
        if (entity.type == MAP_ENTITY_SPRING) {
            for (int ai = 0; ai < MAX_ACTORS; ++ai) {
                Actor& actor = world.actors[ai];
                const uint8_t bit = static_cast<uint8_t>(1u << ai);
                if (actor.active == 0 || actor.dead != 0) {
                    entity.overlapMask = static_cast<uint8_t>(entity.overlapMask & ~bit);
                    continue;
                }
                const bool overlap = ActorOverlapsRect(actor, entity.min, entity.max);
                if (!overlap) {
                    entity.overlapMask = static_cast<uint8_t>(entity.overlapMask & ~bit);
                    continue;
                }
                if ((entity.overlapMask & bit) != 0) {
                    continue; // onStay：同一次接触只弹射一次，离开后可再次触发
                }
                entity.overlapMask = static_cast<uint8_t>(entity.overlapMask | bit);
                actor.vel.y = std::max(actor.vel.y, entity.springPower);
                actor.onGround = 0;
                actor.coyoteTicks = 0;
                actor.jumpBufferTicks = 0;
                actor.jumpCharge = 0;
            }
        } else if (entity.type == MAP_ENTITY_SPIKE) {
            for (int ai = 0; ai < MAX_ACTORS; ++ai) {
                if (entity.spikeCooldown[ai] > 0) {
                    --entity.spikeCooldown[ai];
                }
                Actor& actor = world.actors[ai];
                if (actor.active == 0 || actor.dead != 0 || entity.spikeCooldown[ai] > 0) {
                    continue;
                }
                if (!ActorOverlapsRect(actor, entity.min, entity.max)) {
                    continue;
                }
                entity.spikeCooldown[ai] = static_cast<uint16_t>(kSpikeHitCooldownTicks);
                if (entity.spikeDamage > 0) {
                    actor.hp = std::max(0, actor.hp - entity.spikeDamage);
                    actor.lastHurtTick = world.tick;
                }
                const float centerX = (entity.min.x + entity.max.x) * 0.5f;
                const float dir = (actor.pos.x >= centerX) ? 1.0f : -1.0f;
                actor.vel.x += dir * 180.0f;
                actor.vel.y = std::max(actor.vel.y, 260.0f);
                actor.onGround = 0;
                if (actor.hp <= 0 && actor.dead == 0) {
                    InitRagdoll(world, ai, {dir, 0.0f});
                }
            }
        }
    }
}

} // namespace sf
