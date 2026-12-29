#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <fstream>
#include <initializer_list>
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

constexpr uint32_t kTileGidMask = 0x1FFFFFFFu;

bool IsValidMapSize(int width, int height) {
    return width >= MAP_MIN_W && width <= MAP_MAX_W && height >= MAP_MIN_H &&
           height <= MAP_MAX_H;
}

float MapPixelH(const TileMap& map) {
    return static_cast<float>(map.height * TILE_SIZE);
}

constexpr float kDefaultSpringPower = 620.0f;
constexpr int kDefaultSpikeDamage = 5;
constexpr int kSpikeHitCooldownTicks = 45;
constexpr float kDefaultPlatformSpeed = 60.0f;
constexpr float kDefaultAccelPower = 5200.0f;
constexpr float kDefaultAccelMaxSpeed = 520.0f;
constexpr float kDefaultRotatingBoardSpeed = 60.0f; // 度/秒
// 风扇式通道：顺风向全功率加速；逆风向时风力减弱到低于空中加速度，
// 玩家仍能进入/逆行穿过通道，只是速度变慢。
constexpr float kAccelReverseScale = 0.25f;
constexpr float kAccelLaneLength = 3.0f * static_cast<float>(TILE_SIZE);
constexpr float kAccelLaneThickness = 16.0f;
constexpr float kSpecialTerrainThickness = 10.0f;
constexpr float kDefaultWormholeW = 32.0f;
constexpr float kDefaultWormholeH = 16.0f;
constexpr float kAttachTolerance = 6.0f;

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
    if (lines.empty() || lines.size() > static_cast<size_t>(MAP_MAX_H)) {
        return false;
    }

    TileMap result{};
    const int height = static_cast<int>(lines.size());
    int width = 0;
    for (const std::string& line : lines) {
        if (line.size() > static_cast<size_t>(MAP_MAX_W)) {
            return false;
        }
        width = std::max(width, static_cast<int>(line.size()));
    }
    if (!IsValidMapSize(width, height)) {
        return false;
    }
    result.width = width;
    result.height = height;

    for (int lineIndex = 0; lineIndex < height; ++lineIndex) {
        const std::string& line = lines[static_cast<size_t>(lineIndex)];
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

bool PropertyNumberAny(const Json& object, std::initializer_list<std::string_view> keys,
                       float& outValue) {
    for (const std::string_view key : keys) {
        if (PropertyNumber(object, key, outValue)) {
            return true;
        }
    }
    return false;
}

// 四向朝向（模拟坐标，Y 向上）：up / down / left / right。
bool TryParseFourWayFacing(std::string_view text, Vec2& outDir) {
    const std::string key = CompactKey(text);
    if (key == "up" || key == "u") {
        outDir = {0.0f, 1.0f};
        return true;
    }
    if (key == "down" || key == "d") {
        outDir = {0.0f, -1.0f};
        return true;
    }
    if (key == "left" || key == "l") {
        outDir = {-1.0f, 0.0f};
        return true;
    }
    if (key == "right" || key == "r") {
        outDir = {1.0f, 0.0f};
        return true;
    }
    return false;
}

// 兼容旧地图的 horizontal / vertical（仅表示长边轴），未写时按矩形宽高判断。
bool IsVerticalObject(const Json& object) {
    const std::string orientation = CompactKey(PropertyString(object, "orientation", ""));
    if (orientation == "vertical" || orientation == "v") {
        return true;
    }
    if (orientation == "horizontal" || orientation == "h") {
        return false;
    }
    const float w = object.value("width", 0.0f);
    const float h = object.value("height", 0.0f);
    return h > w;
}

// 解析方向：优先 direction 字符串（up/down/left/right），否则 dx/dy（Tiled 的 dy 向下），
// 都未设置时使用 fallback（模拟坐标，Y 向上）。结果归一化为单位向量。
Vec2 ParseDirection(const Json& object, Vec2 fallback) {
    const std::string direction = CompactKey(PropertyString(object, "direction", ""));
    if (direction == "up") {
        return {0.0f, 1.0f};
    }
    if (direction == "down") {
        return {0.0f, -1.0f};
    }
    if (direction == "left") {
        return {-1.0f, 0.0f};
    }
    if (direction == "right") {
        return {1.0f, 0.0f};
    }
    float dx = fallback.x;
    float dyTiled = -fallback.y;
    const bool hasX = PropertyNumberAny(object, {"dx", "dirx", "directionx"}, dx);
    const bool hasY = PropertyNumberAny(object, {"dy", "diry", "directiony"}, dyTiled);
    if (hasX || hasY) {
        if (!std::isfinite(dx) || !std::isfinite(dyTiled)) {
            return Normalize(fallback);
        }
        const Vec2 parsed = Normalize({dx, -dyTiled});
        if (LengthSq(parsed) > 0.5f) {
            return parsed;
        }
    }
    const Vec2 normalizedFallback = Normalize(fallback);
    return LengthSq(normalizedFallback) > 0.5f ? normalizedFallback : Vec2{0.0f, 1.0f};
}

int ParseWormholePair(const Json& object) {
    float value = 0.0f;
    if (!PropertyNumberAny(object, {"pair", "pairid", "pairindex", "channel", "link", "group"},
                           value) ||
        !std::isfinite(value)) {
        return 0;
    }
    const int id = static_cast<int>(std::lround(value));
    return (id > 0 && id < 32767) ? id : 0;
}

bool IsSpecialTerrainEntity(uint8_t type) {
    return type == MAP_ENTITY_SPRING || type == MAP_ENTITY_SPIKE ||
           type == MAP_ENTITY_ACCEL_LANE || type == MAP_ENTITY_WORMHOLE ||
           type == MAP_ENTITY_ICE || type == MAP_ENTITY_HONEY;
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
    const int width = map.width;
    const int height = map.height;
    const size_t expected = static_cast<size_t>(width * height);
    if (data.size() != expected) {
        throw std::runtime_error("Tiled tile layer data size does not match map width x height");
    }
    for (int index = 0; index < width * height; ++index) {
        const Json& cell = data[static_cast<size_t>(index)];
        if (!cell.is_number_integer() && !cell.is_number_unsigned()) {
            throw std::runtime_error("Tiled tile layer gid must be an integer");
        }
        const uint32_t gid = cell.get<uint32_t>() & kTileGidMask;
        if (gid == 0u) {
            continue;
        }
        const int tiledRow = index / width; // Tiled rows are top-down
        const int col = index % width;
        const int row = height - 1 - tiledRow; // sim rows are bottom-up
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
void ObjectToSimRect(const Json& object, float mapPixelH, float defaultW, float defaultH,
                     Vec2& outMin, Vec2& outMax) {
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
    outMin.y = mapPixelH - (y + h);
    outMax.x = x + w;
    outMax.y = mapPixelH - y;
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

Vec2 EntityInitialCenter(const MapEntity& entity) {
    return {(entity.baseMin.x + entity.baseMax.x) * 0.5f,
            (entity.baseMin.y + entity.baseMax.y) * 0.5f};
}

// 旋转板仍是 POD：baseMin/baseMax 保存未旋转矩形，pivot/angle 决定当前姿态；
// min/max 只作为当前旋转后 AABB（广相、渲染边界与通用显示使用）。
void UpdateRotatingBoardGeometry(MapEntity& entity) {
    const Vec2 initialCenter = EntityInitialCenter(entity);
    float s = 0.0f, c = 0.0f;
    CachedSinCos(entity.angle, s, c);
    const Vec2 rel = initialCenter - entity.pivot;
    const Vec2 center{entity.pivot.x + (rel.x * c - rel.y * s),
                      entity.pivot.y + (rel.x * s + rel.y * c)};
    const Vec2 extent{
        std::fabs(c) * entity.halfExtents.x + std::fabs(s) * entity.halfExtents.y,
        std::fabs(s) * entity.halfExtents.x + std::fabs(c) * entity.halfExtents.y,
    };
    entity.min = center - extent;
    entity.max = center + extent;
}

void TranslateAliveActorPose(Actor& actor, Vec2 delta) {
    actor.pos += delta;
    actor.prevPos += delta;
    actor.pose.hip += delta;
    actor.pose.prevHip += delta;
    actor.pose.footL += delta;
    actor.pose.footR += delta;
    actor.pose.prevFootL += delta;
    actor.pose.prevFootR += delta;
    actor.pose.stepFrom += delta;
    actor.pose.stepTarget += delta;
    actor.weaponPose.grip += delta;
    actor.weaponPose.prevGrip += delta;
}

// 旋转板携带贴在其表面的角色/布娃娃节点。轴心固定，因此只需把接触点绕轴心
// 旋转本 tick 的角度差；活人整体平移（保持直立），布娃娃节点逐个刚体旋转。
void CarryActorsWithRotatingBoard(World& world, const MapEntity& board, float deltaAngle) {
    if (std::fabs(deltaAngle) < 1e-6f) {
        return;
    }
    const Vec2 initialCenter = EntityInitialCenter(board);
    float prevSin = 0.0f, prevCos = 0.0f;
    CachedSinCos(board.prevAngle, prevSin, prevCos);
    const float c = prevCos;
    const float s = prevSin;
    const Vec2 prevRel = initialCenter - board.pivot;
    const Vec2 prevCenter{board.pivot.x + (prevRel.x * c - prevRel.y * s),
                          board.pivot.y + (prevRel.x * s + prevRel.y * c)};
    const Vec2 axisX{c, s};
    const Vec2 axisY{-s, c};
    float dc = 1.0f;
    float ds = 0.0f;
    bool deltaTrigReady = false;
    auto RotateDelta = [&](Vec2 v) -> Vec2 {
        if (!deltaTrigReady) {
            CachedSinCos(deltaAngle, ds, dc);
            deltaTrigReady = true;
        }
        return {v.x * dc - v.y * ds, v.x * ds + v.y * dc};
    };
    auto nearSurface = [&](Vec2 point, float margin) {
        const Vec2 rel = point - prevCenter;
        const float localX = Dot(rel, axisX);
        const float localY = Dot(rel, axisY);
        if (std::fabs(localX) > board.halfExtents.x + margin ||
            std::fabs(localY) > board.halfExtents.y + margin) {
            return false;
        }
        const float distX = board.halfExtents.x - std::fabs(localX);
        const float distY = board.halfExtents.y - std::fabs(localY);
        return std::min(distX, distY) <= margin;
    };

    for (int ai = 0; ai < MAX_ACTORS; ++ai) {
        Actor& actor = world.actors[ai];
        if (actor.active == 0) {
            continue;
        }
        if (actor.dead == 0) {
            if (actor.onGround == 0) {
                continue;
            }
            const Vec2 feet{actor.pos.x, actor.pos.y - ACTOR_HALF_H};
            if (!nearSurface(feet, 10.0f)) {
                continue;
            }
            const Vec2 newFeet = board.pivot + RotateDelta(feet - board.pivot);
            TranslateAliveActorPose(actor, newFeet - feet);
        } else if (actor.ragdoll.active != 0) {
            for (int ni = 0; ni < RAGDOLL_NODE_COUNT; ++ni) {
                RagdollNode& node = actor.ragdoll.nodes[ni];
                if (!nearSurface(node.pos, node.radius + 6.0f)) {
                    continue;
                }
                const Vec2 newPos = board.pivot + RotateDelta(node.pos - board.pivot);
                const Vec2 delta = newPos - node.pos;
                node.pos = newPos;
                node.prevPos += delta;
                node.vel = RotateDelta(node.vel);
            }
            actor.pos = actor.ragdoll.nodes[RAGDOLL_HIP].pos;
            actor.prevPos = actor.ragdoll.nodes[RAGDOLL_HIP].prevPos;
        }
    }
}

// 附着在旋转板上的特殊地形：保持初始矩形的真实朝向，绕板轴心刚体旋转。
// min/max 仅作为旋转后的紧致 AABB（宽相/粗略查询用），实际触发与渲染使用
// attachAngle + 初始矩形半尺寸表示的 OBB。触发方向同步旋转。
void UpdateEntityAttachedToRotatingBoard(MapEntity& entity, const MapEntity& board) {
    entity.prevMin = entity.min;
    entity.prevMax = entity.max;
    entity.prevAttachAngle = entity.attachAngle;
    const float delta = board.angle - board.initialAngle;
    const Vec2 baseCenter{(entity.baseMin.x + entity.baseMax.x) * 0.5f,
                          (entity.baseMin.y + entity.baseMax.y) * 0.5f};
    const Vec2 baseHalf{(entity.baseMax.x - entity.baseMin.x) * 0.5f,
                        (entity.baseMax.y - entity.baseMin.y) * 0.5f};
    float ds = 0.0f, dc = 0.0f;
    CachedSinCos(delta, ds, dc);
    const Vec2 rel = baseCenter - board.pivot;
    const Vec2 center{board.pivot.x + (rel.x * dc - rel.y * ds),
                      board.pivot.y + (rel.x * ds + rel.y * dc)};
    const float c = std::fabs(dc);
    const float s = std::fabs(ds);
    const Vec2 extent{c * baseHalf.x + s * baseHalf.y, s * baseHalf.x + c * baseHalf.y};
    entity.min = center - extent;
    entity.max = center + extent;
    entity.attachAngle = delta;
    const Vec2 dir = entity.attachBaseDir;
    const Vec2 rotatedDir{dir.x * dc - dir.y * ds, dir.x * ds + dir.y * dc};
    if (entity.type == MAP_ENTITY_SPRING) {
        entity.springDir = rotatedDir;
    } else if (entity.type == MAP_ENTITY_SPIKE) {
        entity.spikeDir = rotatedDir;
    } else if (entity.type == MAP_ENTITY_ACCEL_LANE) {
        entity.accelDir = rotatedDir;
    }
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
    const float mapPixelH = MapPixelH(map);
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
                map.spawns[spawnIndex].y = (mapPixelH - feetY) + ACTOR_HALF_H;
                map.spawnValid[spawnIndex] = 1;
            }
            continue;
        }

        if (nameKey == "spring" || nameKey == "springboard" || nameKey == "bouncepad" ||
            nameKey == "jumppad") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_SPRING);
            Vec2 facing{};
            const bool hasFacing = TryParseFourWayFacing(PropertyString(object, "orientation", ""), facing);
            const bool vertical = hasFacing ? (facing.x != 0.0f) : IsVerticalObject(object);
            const float defaultW = vertical ? kSpecialTerrainThickness : static_cast<float>(TILE_SIZE);
            const float defaultH = vertical ? static_cast<float>(TILE_SIZE) : kSpecialTerrainThickness;
            ObjectToSimRect(object, mapPixelH, defaultW, defaultH, entity.min, entity.max);
            const Vec2 fallbackDir = hasFacing ? facing : (vertical ? Vec2{-1.0f, 0.0f} : Vec2{0.0f, 1.0f});
            entity.springDir = ParseDirection(object, fallbackDir);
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
            Vec2 facing{};
            const bool hasFacing = TryParseFourWayFacing(PropertyString(object, "orientation", ""), facing);
            const bool vertical = hasFacing ? (facing.x != 0.0f) : IsVerticalObject(object);
            const float defaultW = vertical ? kSpecialTerrainThickness : static_cast<float>(TILE_SIZE);
            const float defaultH = vertical ? static_cast<float>(TILE_SIZE) : kSpecialTerrainThickness;
            ObjectToSimRect(object, mapPixelH, defaultW, defaultH, entity.min, entity.max);
            const Vec2 fallbackDir = hasFacing ? facing : (vertical ? Vec2{-1.0f, 0.0f} : Vec2{0.0f, 1.0f});
            entity.spikeDir = ParseDirection(object, fallbackDir);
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

        if (nameKey == "ice" || nameKey == "ices" || nameKey == "icepatch" ||
            nameKey == "icefloor" || nameKey == "icesurface" || nameKey == "slippery" ||
            nameKey == "slick" || nameKey == "slide" || nameKey == "slidesurface") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_ICE);
            Vec2 facing{};
            const bool hasFacing = TryParseFourWayFacing(PropertyString(object, "orientation", ""), facing);
            const bool vertical = hasFacing ? (facing.x != 0.0f) : IsVerticalObject(object);
            const float defaultW = vertical ? kSpecialTerrainThickness : static_cast<float>(TILE_SIZE);
            const float defaultH = vertical ? static_cast<float>(TILE_SIZE) : kSpecialTerrainThickness;
            ObjectToSimRect(object, mapPixelH, defaultW, defaultH, entity.min, entity.max);
            const Vec2 fallbackDir = hasFacing ? facing : (vertical ? Vec2{-1.0f, 0.0f} : Vec2{0.0f, 1.0f});
            entity.attachBaseDir = ParseDirection(object, fallbackDir);
            entity.baseMin = entity.min;
            entity.baseMax = entity.max;
            entity.prevMin = entity.min;
            entity.prevMax = entity.max;
            continue;
        }

        if (nameKey == "honey" || nameKey == "honeys" || nameKey == "sticky" ||
            nameKey == "stickyhoney" || nameKey == "honeyterrain" || nameKey == "glue" ||
            nameKey == "gluesurface" || nameKey == "stickysurface") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_HONEY);
            Vec2 facing{};
            const bool hasFacing = TryParseFourWayFacing(PropertyString(object, "orientation", ""), facing);
            const bool vertical = hasFacing ? (facing.x != 0.0f) : IsVerticalObject(object);
            const float defaultW = vertical ? kSpecialTerrainThickness : static_cast<float>(TILE_SIZE);
            const float defaultH = vertical ? static_cast<float>(TILE_SIZE) : kSpecialTerrainThickness;
            ObjectToSimRect(object, mapPixelH, defaultW, defaultH, entity.min, entity.max);
            const Vec2 fallbackDir = hasFacing ? facing : (vertical ? Vec2{-1.0f, 0.0f} : Vec2{0.0f, 1.0f});
            entity.attachBaseDir = ParseDirection(object, fallbackDir);
            entity.baseMin = entity.min;
            entity.baseMax = entity.max;
            entity.prevMin = entity.min;
            entity.prevMax = entity.max;
            continue;
        }

        if (nameKey == "accel" || nameKey == "accellane" || nameKey == "acceleration" ||
            nameKey == "accelerationlane" || nameKey == "speedboost" ||
            nameKey == "speedboostlane" || nameKey == "boost" || nameKey == "boostlane" ||
            nameKey == "speedlane") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_ACCEL_LANE);
            Vec2 facing{};
            const bool hasFacing = TryParseFourWayFacing(PropertyString(object, "orientation", ""), facing);
            const bool vertical = hasFacing ? (facing.y != 0.0f) : IsVerticalObject(object);
            const float defaultW = vertical ? kAccelLaneThickness : kAccelLaneLength;
            const float defaultH = vertical ? kAccelLaneLength : kAccelLaneThickness;
            ObjectToSimRect(object, mapPixelH, defaultW, defaultH, entity.min, entity.max);
            const Vec2 fallbackDir = hasFacing ? facing : (vertical ? Vec2{0.0f, 1.0f} : Vec2{1.0f, 0.0f});
            entity.accelDir = ParseDirection(object, fallbackDir);
            float power = 0.0f;
            if (!PropertyNumberAny(object, {"accel", "acceleration", "power", "strength"},
                                   power) ||
                !(power > 0.0f) || !std::isfinite(power)) {
                power = kDefaultAccelPower;
            }
            entity.accelPower = Clamp(power, 100.0f, 10000.0f);
            float maxSpeed = 0.0f;
            if (!PropertyNumberAny(object, {"maxspeed", "maxvelocity", "speedlimit"}, maxSpeed) ||
                !std::isfinite(maxSpeed)) {
                maxSpeed = kDefaultAccelMaxSpeed;
            }
            entity.accelMaxSpeed = Clamp(maxSpeed, 0.0f, 3000.0f);
            entity.baseMin = entity.min;
            entity.baseMax = entity.max;
            entity.prevMin = entity.min;
            entity.prevMax = entity.max;
            continue;
        }

        if (nameKey == "wormhole" || nameKey == "wormholes" || nameKey == "portal" ||
            nameKey == "portals" || nameKey == "teleporter" || nameKey == "teleporters") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_WORMHOLE);
            Vec2 facing{};
            const bool hasFacing = TryParseFourWayFacing(PropertyString(object, "orientation", ""), facing);
            const bool vertical = hasFacing ? (facing.x != 0.0f) : IsVerticalObject(object);
            const float defaultW = vertical ? kDefaultWormholeH : kDefaultWormholeW;
            const float defaultH = vertical ? kDefaultWormholeW : kDefaultWormholeH;
            ObjectToSimRect(object, mapPixelH, defaultW, defaultH, entity.min, entity.max);
            entity.wormholePair = static_cast<int16_t>(ParseWormholePair(object));
            entity.baseMin = entity.min;
            entity.baseMax = entity.max;
            entity.prevMin = entity.min;
            entity.prevMax = entity.max;
            continue;
        }

        if (nameKey == "movingplatform" || nameKey == "movingplatforms" ||
            nameKey == "platformmoving" || nameKey == "moveplatform") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_MOVING_PLATFORM);
            Vec2 facing{};
            const bool hasFacing = TryParseFourWayFacing(PropertyString(object, "orientation", ""), facing);
            const bool vertical = hasFacing ? (facing.x != 0.0f) : IsVerticalObject(object);
            const float defaultW = vertical ? 14.0f : 3.0f * static_cast<float>(TILE_SIZE);
            const float defaultH = vertical ? 3.0f * static_cast<float>(TILE_SIZE) : 14.0f;
            ObjectToSimRect(object, mapPixelH, defaultW, defaultH, entity.min, entity.max);
            entity.platformDir = hasFacing ? facing : (vertical ? Vec2{-1.0f, 0.0f} : Vec2{0.0f, 1.0f});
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

        if (nameKey == "rotatingboard" || nameKey == "rotatingplatform" ||
            nameKey == "rotationplatform" || nameKey == "rotator" ||
            nameKey == "spinner" || nameKey == "spinplatform") {
            MapEntity& entity = AllocateEntity(map, MAP_ENTITY_ROTATING_BOARD);
            Vec2 facing{};
            const bool hasFacing = TryParseFourWayFacing(PropertyString(object, "orientation", ""), facing);
            const bool vertical = hasFacing ? (facing.x != 0.0f) : IsVerticalObject(object);
            const float defaultW = vertical ? 14.0f : 3.0f * static_cast<float>(TILE_SIZE);
            const float defaultH = vertical ? 3.0f * static_cast<float>(TILE_SIZE) : 14.0f;
            ObjectToSimRect(object, mapPixelH, defaultW, defaultH, entity.min, entity.max);
            entity.baseMin = entity.min;
            entity.baseMax = entity.max;
            const float w = entity.baseMax.x - entity.baseMin.x;
            const float h = entity.baseMax.y - entity.baseMin.y;
            const float objectX = entity.baseMin.x;
            const float objectY = mapPixelH - entity.baseMax.y;
            float pivotX = objectX + w * 0.5f;
            float pivotY = objectY + h * 0.5f;
            (void)PropertyNumberAny(object, {"pivotx", "originx", "pivotpointx"}, pivotX);
            (void)PropertyNumberAny(object, {"pivoty", "originy", "pivotpointy"}, pivotY);
            if (!std::isfinite(pivotX)) {
                pivotX = objectX + w * 0.5f;
            }
            if (!std::isfinite(pivotY)) {
                pivotY = objectY + h * 0.5f;
            }
            // pivotX/pivotY 是绝对地图坐标（Tiled 原点左上，Y 向下）；
            // 模拟坐标 Y 向上，因此只翻转 Y。
            entity.pivot = {pivotX, mapPixelH - pivotY};
            entity.halfExtents = {w * 0.5f, h * 0.5f};
            float angleDeg = 0.0f;
            (void)PropertyNumberAny(object, {"angle", "startangle"}, angleDeg);
            if (!std::isfinite(angleDeg)) {
                angleDeg = 0.0f;
            }
            entity.angle = angleDeg * kPi / 180.0f;
            entity.prevAngle = entity.angle;
            float speed = PropertyNumberOr(object, "speed", kDefaultRotatingBoardSpeed);
            if (FindProperty(object, "angularspeed") != nullptr) {
                speed = PropertyNumberOr(object, "angularspeed", speed);
            }
            if (!std::isfinite(speed)) {
                speed = kDefaultRotatingBoardSpeed;
            }
            const std::string direction = CompactKey(PropertyString(object, "direction", ""));
            if (direction == "cw" || direction == "clockwise") {
                speed = -std::fabs(speed);
            } else if (direction == "ccw" || direction == "counterclockwise" ||
                       direction == "anticlockwise") {
                speed = std::fabs(speed);
            }
            speed = Clamp(speed, -720.0f, 720.0f);
            entity.angularSpeed = speed * kPi / 180.0f;
            entity.initialAngle = entity.angle;
            UpdateRotatingBoardGeometry(entity);
            entity.prevMin = entity.min;
            entity.prevMax = entity.max;
            continue;
        }
    }
}

// 虫洞按对绑定：显式 pair 属性相同且恰好两个时成对；未设置 pair 的虫洞按出现顺序
// 每两个配成一对。无法配对的虫洞保持 wormholeLink = -1（游戏中不触发传送）。
void LinkWormholes(TileMap& map) {
    int maxPair = 0;
    for (int i = 0; i < map.entityCount; ++i) {
        MapEntity& entity = map.entities[i];
        if (entity.type != MAP_ENTITY_WORMHOLE) {
            continue;
        }
        entity.wormholeLink = -1;
        if (entity.wormholePair > 0) {
            maxPair = std::max(maxPair, static_cast<int>(entity.wormholePair));
        }
    }

    // 显式 pair id 的分组。
    for (int i = 0; i < map.entityCount; ++i) {
        MapEntity& entity = map.entities[i];
        if (entity.type != MAP_ENTITY_WORMHOLE || entity.wormholePair <= 0 ||
            entity.wormholeLink >= 0) {
            continue;
        }
        int other = -1;
        int count = 0;
        for (int j = 0; j < map.entityCount; ++j) {
            if (j == i) {
                continue;
            }
            const MapEntity& candidate = map.entities[j];
            if (candidate.type == MAP_ENTITY_WORMHOLE &&
                candidate.wormholePair == entity.wormholePair) {
                other = j;
                ++count;
            }
        }
        if (count == 1 && other >= 0) {
            entity.wormholeLink = static_cast<int16_t>(other);
            map.entities[other].wormholeLink = static_cast<int16_t>(i);
        }
    }

    // 没有显式 pair 的虫洞依次两两配对。
    int pending = -1;
    int nextPair = maxPair + 1;
    for (int i = 0; i < map.entityCount; ++i) {
        MapEntity& entity = map.entities[i];
        if (entity.type != MAP_ENTITY_WORMHOLE || entity.wormholePair > 0 ||
            entity.wormholeLink >= 0) {
            continue;
        }
        if (pending < 0) {
            pending = i;
            continue;
        }
        MapEntity& first = map.entities[pending];
        const int pairId = std::min(nextPair++, 32767);
        first.wormholePair = static_cast<int16_t>(pairId);
        entity.wormholePair = static_cast<int16_t>(pairId);
        first.wormholeLink = static_cast<int16_t>(i);
        entity.wormholeLink = static_cast<int16_t>(pending);
        pending = -1;
    }
}

// 两个轴对齐矩形在某方向投影重叠时，对应边之间的最小距离（不重叠返回无穷大）。
float EdgeAttachDistance(float ax0, float ay0, float ax1, float ay1, float bx0, float by0,
                         float bx1, float by1) {
    const bool overlapX = ax0 < bx1 && ax1 > bx0;
    const bool overlapY = ay0 < by1 && ay1 > by0;
    float best = 1e9f;
    if (overlapX) {
        best = std::min(best, std::min(std::fabs(ay0 - by1), std::fabs(ay1 - by0)));
    }
    if (overlapY) {
        best = std::min(best, std::min(std::fabs(ax0 - bx1), std::fabs(ax1 - bx0)));
    }
    return best;
}

// 把特殊地形的初始 AABB 变换到旋转板局部坐标系（板初始角度下的中心与轴向），
// 与板局部矩形 [-halfExtents, +halfExtents] 做贴合距离判定。
float EdgeAttachDistanceToRotatingBoard(const MapEntity& entity, const MapEntity& board) {
    const Vec2 initialCenter = EntityInitialCenter(board);
    const Vec2 center = board.pivot + Rotate(initialCenter - board.pivot, board.angle);
    float s = 0.0f, c = 0.0f;
    CachedSinCos(board.angle, s, c);
    const Vec2 axisX{c, s};
    const Vec2 axisY{-s, c};
    const Vec2 corners[4] = {
        {entity.baseMin.x, entity.baseMin.y},
        {entity.baseMax.x, entity.baseMin.y},
        {entity.baseMax.x, entity.baseMax.y},
        {entity.baseMin.x, entity.baseMax.y},
    };
    float minX = 1e9f;
    float maxX = -1e9f;
    float minY = 1e9f;
    float maxY = -1e9f;
    for (const Vec2& corner : corners) {
        const Vec2 rel = corner - center;
        const float lx = Dot(rel, axisX);
        const float ly = Dot(rel, axisY);
        minX = std::min(minX, lx);
        maxX = std::max(maxX, lx);
        minY = std::min(minY, ly);
        maxY = std::max(maxY, ly);
    }
    const float hx = board.halfExtents.x;
    const float hy = board.halfExtents.y;
    return EdgeAttachDistance(minX, minY, maxX, maxY, -hx, -hy, hx, hy);
}

// 特殊地形（弹簧/尖刺/加速通道/虫洞）可以放在任意瓦片平台、移动平台或旋转板上；
// 若任意一边与某移动平台（未旋转矩形）或旋转板（初始姿态局部矩形）对应边贴合
// （6px 内且投影有重叠），则记录父平台：移动平台平移时整体跟随，旋转板旋转时
// 绕轴心旋转并同步旋转触发方向。支持放在平台/板的上方、下方、左侧和右侧。
void AttachEntitiesToPlatforms(TileMap& map) {
    for (int i = 0; i < map.entityCount; ++i) {
        MapEntity& entity = map.entities[i];
        if (!IsSpecialTerrainEntity(entity.type)) {
            continue;
        }
        if (entity.type == MAP_ENTITY_SPRING) {
            entity.attachBaseDir = entity.springDir;
        } else if (entity.type == MAP_ENTITY_SPIKE) {
            entity.attachBaseDir = entity.spikeDir;
        } else if (entity.type == MAP_ENTITY_ACCEL_LANE) {
            entity.attachBaseDir = entity.accelDir;
        }
        entity.parentPlatform = -1;
        int bestPlatform = -1;
        float bestDist = 1e9f;
        for (int j = 0; j < map.entityCount; ++j) {
            const MapEntity& platform = map.entities[j];
            float best = 1e9f;
            if (platform.type == MAP_ENTITY_MOVING_PLATFORM) {
                best = EdgeAttachDistance(entity.baseMin.x, entity.baseMin.y, entity.baseMax.x,
                                          entity.baseMax.y, platform.baseMin.x, platform.baseMin.y,
                                          platform.baseMax.x, platform.baseMax.y);
            } else if (platform.type == MAP_ENTITY_ROTATING_BOARD) {
                best = EdgeAttachDistanceToRotatingBoard(entity, platform);
            } else {
                continue;
            }
            if (best <= kAttachTolerance && best < bestDist) {
                bestDist = best;
                bestPlatform = j;
            }
        }
        if (bestPlatform >= 0) {
            entity.parentPlatform = static_cast<int16_t>(bestPlatform);
            const MapEntity& platform = map.entities[bestPlatform];
            if (platform.type == MAP_ENTITY_MOVING_PLATFORM) {
                const Vec2 offset = platform.min - platform.baseMin;
                entity.min = entity.baseMin + offset;
                entity.max = entity.baseMax + offset;
            } else {
                entity.min = entity.baseMin;
                entity.max = entity.baseMax;
            }
            entity.prevMin = entity.min;
            entity.prevMax = entity.max;
        }
    }
}

void TranslateActorForTeleport(const World& world, Actor& actor, Vec2 delta) {
    // 保持相对位置不变，但把落点夹回地图有效范围：虫洞贴近边界时，
    // 直接加 center 差值可能把角色放到 x<0 或地图外，下一 tick 再被硬拉回。
    const float minX = ACTOR_HALF_W;
    const float maxX = std::max(minX, static_cast<float>(world.map.width * TILE_SIZE) - ACTOR_HALF_W);
    const float minY = ACTOR_HALF_H;
    const float maxY = std::max(minY, static_cast<float>(world.map.height * TILE_SIZE) - ACTOR_HALF_H);
    Vec2 desired = actor.pos + delta;
    desired.x = Clamp(desired.x, minX, maxX);
    desired.y = Clamp(desired.y, minY, maxY);
    delta = desired - actor.pos;
    actor.pos += delta;
    actor.prevPos += delta;
    actor.pose.hip += delta;
    actor.pose.prevHip += delta;
    actor.pose.footL += delta;
    actor.pose.footR += delta;
    actor.pose.prevFootL += delta;
    actor.pose.prevFootR += delta;
    actor.pose.stepFrom += delta;
    actor.pose.stepTarget += delta;
    actor.weaponPose.grip += delta;
    actor.weaponPose.prevGrip += delta;
    actor.onGround = 0;
}

bool ActorOverlapsEntity(const Actor& actor, const MapEntity& entity) {
    return MapEntityOverlapsBox(entity, actor.pos, Vec2{ACTOR_HALF_W, ACTOR_HALF_H});
}

// 检查人物真正进入虫洞范围（支持绑定旋转板后旋转的虫洞矩形）。
bool ActorEntersWormhole(const Actor& actor, const MapEntity& entity) {
    constexpr float kWormholePad = 4.0f;
    if (MapEntityContainsPoint(entity, actor.pos, kWormholePad)) {
        return true;
    }
    const Vec2 feet{actor.pos.x, actor.pos.y - ACTOR_HALF_H};
    return MapEntityContainsPoint(entity, feet, kWormholePad);
}

} // namespace

uint8_t QueryTerrainContact(const World& world, Vec2 center, Vec2 halfExtents) {
    uint8_t flags = 0;
    uint32_t mask = world.map.iceEntityMask;
    while (mask != 0u) {
        const int i = std::countr_zero(mask);
        mask &= mask - 1u;
        const MapEntity& entity = world.map.entities[i];
        if (entity.active != 0 && MapEntityOverlapsBox(entity, center, halfExtents)) {
            flags |= ACTOR_TERRAIN_ICE;
            break;
        }
    }
    mask = world.map.honeyEntityMask;
    while (mask != 0u) {
        const int i = std::countr_zero(mask);
        mask &= mask - 1u;
        const MapEntity& entity = world.map.entities[i];
        if (entity.active != 0 && MapEntityOverlapsBox(entity, center, halfExtents)) {
            flags |= ACTOR_TERRAIN_HONEY;
            break;
        }
    }
    return flags;
}

void RebuildTileCaches(TileMap& map) {
    for (int tx = 0; tx < MAP_MAX_W; ++tx) {
        map.solidRowsByColumn[tx] = 0u;
        map.oneWayRowsByColumn[tx] = 0u;
    }
    for (int ty = 0; ty < MAP_MAX_H; ++ty) {
        map.solidColsByRow[ty] = 0ull;
        map.oneWayColsByRow[ty] = 0ull;
    }
    const int w = std::clamp(map.width, 0, MAP_MAX_W);
    const int h = std::clamp(map.height, 0, MAP_MAX_H);
    for (int ty = 0; ty < h; ++ty) {
        const uint32_t rowBit = 1u << static_cast<unsigned>(ty);
        for (int tx = 0; tx < w; ++tx) {
            if (map.solid[ty][tx] != 0) {
                map.solidRowsByColumn[tx] |= rowBit;
                map.solidColsByRow[ty] |= 1ull << static_cast<unsigned>(tx);
            }
            if (map.oneWay[ty][tx] != 0) {
                map.oneWayRowsByColumn[tx] |= rowBit;
                map.oneWayColsByRow[ty] |= 1ull << static_cast<unsigned>(tx);
            }
        }
    }
    map.movingPlatformMask = 0u;
    map.rotatingBoardMask = 0u;
    map.iceEntityMask = 0u;
    map.honeyEntityMask = 0u;
    map.accelLaneMask = 0u;
    const int entityCount = std::clamp(map.entityCount, 0, MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const uint32_t bit = 1u << static_cast<unsigned>(i);
        const uint8_t type = map.entities[i].type;
        if (type == MAP_ENTITY_MOVING_PLATFORM) {
            map.movingPlatformMask |= bit;
        } else if (type == MAP_ENTITY_ROTATING_BOARD) {
            map.rotatingBoardMask |= bit;
            map.rotatingBoardFrames[i] = MakeRotatingBoardCollisionFrame(map.entities[i], i);
        } else if (type == MAP_ENTITY_ICE) {
            map.iceEntityMask |= bit;
        } else if (type == MAP_ENTITY_HONEY) {
            map.honeyEntityMask |= bit;
        } else if (type == MAP_ENTITY_ACCEL_LANE) {
            map.accelLaneMask |= bit;
        }
    }
}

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
        if (lines.size() > static_cast<size_t>(MAP_MAX_H)) {
            return false;
        }
    }

    if (!ParseAsciiRows(map, lines)) {
        return false;
    }
    RebuildTileCaches(map);
    return true;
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
        const int width = root.value("width", 0);
        const int height = root.value("height", 0);
        if (!IsValidMapSize(width, height)) {
            return false;
        }
        if (root.value("tilewidth", 0) != TILE_SIZE || root.value("tileheight", 0) != TILE_SIZE) {
            return false;
        }
        if (!root.contains("layers") || !root["layers"].is_array()) {
            return false;
        }

        TileMap result{};
        result.width = width;
        result.height = height;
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
        LinkWormholes(result);
        AttachEntitiesToPlatforms(result);

        map = result;
        RebuildTileCaches(map);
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
    RebuildTileCaches(map);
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
    uint32_t mask = world.map.movingPlatformMask;
    while (mask != 0u) {
        const int i = std::countr_zero(mask);
        mask &= mask - 1u;
        const MapEntity& entity = world.map.entities[i];
        if (entity.active == 0) {
            continue;
        }
        if (center.x + radius < entity.min.x || center.x - radius > entity.max.x ||
            center.y + radius < entity.min.y || center.y - radius > entity.max.y) {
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

bool CircleRotatingBoardContact(const World& world, Vec2 center, float radius, Vec2 motion,
                                bool oneWay, Vec2& outNormal, float& outDepth,
                                int& outEntityIndex) {
    bool found = false;
    float bestDepth = 0.0f;
    Vec2 bestNormal{};
    int bestIndex = -1;
    uint32_t mask = world.map.rotatingBoardMask;
    while (mask != 0u) {
        const int i = std::countr_zero(mask);
        mask &= mask - 1u;
        const MapEntity& entity = world.map.entities[i];
        if (entity.active == 0) {
            continue;
        }
        // 单向板判定在板局部坐标中使用方形角区，宽相应按 radius*sqrt(2) 外扩。
        const float broadRadius = oneWay ? radius * 1.4142136f : radius;
        if (center.x + broadRadius < entity.min.x || center.x - broadRadius > entity.max.x ||
            center.y + broadRadius < entity.min.y || center.y - broadRadius > entity.max.y) {
            continue;
        }
        const RotatingBoardCollisionFrame& frame = world.map.rotatingBoardFrames[i];
        Vec2 normal{};
        float depth = 0.0f;
        if (!CircleRotatingBoardContactFrame(frame, center, radius, motion, oneWay, normal,
                                             depth)) {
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
    // 旋转板先推进角度并携带贴在其表面的角色（板身对角色是实体，不可穿过）。
    for (int i = 0; i < world.map.entityCount && i < MAX_MAP_ENTITIES; ++i) {
        MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != MAP_ENTITY_ROTATING_BOARD) {
            continue;
        }
        entity.prevMin = entity.min;
        entity.prevMax = entity.max;
        entity.prevAngle = entity.angle;
        entity.angle += entity.angularSpeed * DT;
        UpdateRotatingBoardGeometry(entity);
        world.map.rotatingBoardFrames[i] = MakeRotatingBoardCollisionFrame(entity, i);
        CarryActorsWithRotatingBoard(world, entity, entity.angle - entity.prevAngle);
    }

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

    // 附着在移动平台/旋转板上的特殊地形（弹簧/尖刺/加速通道/虫洞）跟随父平台：
    // 移动平台平移，旋转板绕轴心旋转并同步旋转触发方向。
    for (int i = 0; i < world.map.entityCount && i < MAX_MAP_ENTITIES; ++i) {
        MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.parentPlatform < 0 ||
            entity.parentPlatform >= world.map.entityCount) {
            continue;
        }
        const MapEntity& platform = world.map.entities[entity.parentPlatform];
        if (platform.type == MAP_ENTITY_ROTATING_BOARD) {
            UpdateEntityAttachedToRotatingBoard(entity, platform);
            continue;
        }
        if (platform.type != MAP_ENTITY_MOVING_PLATFORM) {
            continue;
        }
        entity.prevMin = entity.min;
        entity.prevMax = entity.max;
        const Vec2 offset = platform.min - platform.baseMin;
        entity.min = entity.baseMin + offset;
        entity.max = entity.baseMax + offset;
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
                const bool overlap = ActorOverlapsEntity(actor, entity);
                if (!overlap) {
                    entity.overlapMask = static_cast<uint8_t>(entity.overlapMask & ~bit);
                    continue;
                }
                if ((entity.overlapMask & bit) != 0) {
                    continue; // onStay：同一次接触只弹射一次，离开后可再次触发
                }
                entity.overlapMask = static_cast<uint8_t>(entity.overlapMask | bit);
                Vec2 dir = Normalize(entity.springDir);
                if (LengthSq(dir) <= 0.5f) {
                    dir = {0.0f, 1.0f};
                }
                const float along = Dot(actor.vel, dir);
                if (along < entity.springPower) {
                    actor.vel += dir * (entity.springPower - along);
                }
                actor.onGround = 0;
                actor.coyoteTicks = 0;
                actor.jumpBufferTicks = 0;
                actor.jumpCharge = 0;
                actor.jumpActive = 0; // 弹簧弹射属于外部滞空，不触发主动起跳翻滚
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
                if (!ActorOverlapsEntity(actor, entity)) {
                    continue;
                }
                entity.spikeCooldown[ai] = static_cast<uint16_t>(kSpikeHitCooldownTicks);
                if (entity.spikeDamage > 0) {
                    actor.hp = std::max(0, actor.hp - entity.spikeDamage);
                    actor.lastHurtTick = world.tick;
                    actor.lastAttacker = 0xFF;
                }
                Vec2 normal = Normalize(entity.spikeDir);
                if (LengthSq(normal) <= 0.5f) {
                    normal = {0.0f, 1.0f};
                }
                const Vec2 center = MapEntityVisualCenter(entity);
                const Vec2 tangent{-normal.y, normal.x};
                const float side = Dot(actor.pos - center, tangent) >= 0.0f ? 1.0f : -1.0f;
                // 沿尖刺朝向弹开（不减慢已有更快速度），再沿切线方向略微推开。
                constexpr float kSpikeKnockback = 260.0f;
                constexpr float kSpikeKnockbackSide = 180.0f;
                const float along = Dot(actor.vel, normal);
                if (along < kSpikeKnockback) {
                    actor.vel += normal * (kSpikeKnockback - along);
                }
                actor.vel += tangent * (side * kSpikeKnockbackSide);
                actor.onGround = 0;
                actor.jumpActive = 0; // 尖刺击飞属于外部滞空
                if (actor.hp <= 0 && actor.dead == 0) {
                    const Vec2 ragdollDir = tangent * side;
                    InitRagdoll(world, ai, LengthSq(ragdollDir) > 0.5f ? ragdollDir : normal);
                }
            }
        } else if (entity.type == MAP_ENTITY_ACCEL_LANE) {
            Vec2 dir = Normalize(entity.accelDir);
            if (LengthSq(dir) <= 0.5f) {
                dir = {1.0f, 0.0f};
            }
            for (int ai = 0; ai < MAX_ACTORS; ++ai) {
                Actor& actor = world.actors[ai];
                if (actor.active == 0 || actor.dead != 0) {
                    continue;
                }
                if (!ActorOverlapsEntity(actor, entity)) {
                    continue;
                }
                const float along = Dot(actor.vel, dir);
                if (entity.accelMaxSpeed > 0.0f && along >= entity.accelMaxSpeed) {
                    continue;
                }
                // 逆着风向进入时只施加减弱后的风力，玩家仍可穿过通道（速度变慢）。
                const float power =
                    (along < 0.0f) ? entity.accelPower * kAccelReverseScale : entity.accelPower;
                float add = power * DT;
                if (entity.accelMaxSpeed > 0.0f) {
                    add = std::min(add, std::max(0.0f, entity.accelMaxSpeed - along));
                }
                actor.vel += dir * add;
            }
        } else if (entity.type == MAP_ENTITY_WORMHOLE) {
            if (entity.wormholeLink < 0 || entity.wormholeLink >= world.map.entityCount) {
                continue;
            }
            MapEntity& target = world.map.entities[entity.wormholeLink];
            if (target.active == 0 || target.type != MAP_ENTITY_WORMHOLE) {
                continue;
            }
            for (int ai = 0; ai < MAX_ACTORS; ++ai) {
                Actor& actor = world.actors[ai];
                const uint8_t bit = static_cast<uint8_t>(1u << ai);
                if (actor.active == 0 || actor.dead != 0) {
                    entity.overlapMask = static_cast<uint8_t>(entity.overlapMask & ~bit);
                    continue;
                }
                if (!ActorEntersWormhole(actor, entity)) {
                    entity.overlapMask = static_cast<uint8_t>(entity.overlapMask & ~bit);
                    continue;
                }
                if ((entity.overlapMask & bit) != 0) {
                    continue; // 传送后尚未离开此虫洞
                }
                entity.overlapMask = static_cast<uint8_t>(entity.overlapMask | bit);
                target.overlapMask = static_cast<uint8_t>(target.overlapMask | bit);
                const Vec2 sourceCenter = MapEntityVisualCenter(entity);
                const Vec2 targetCenter = MapEntityVisualCenter(target);
                TranslateActorForTeleport(world, actor, targetCenter - sourceCenter);
            }
        }
    }
}

} // namespace sf
