#include "core/model.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <tuple>
#include <unordered_set>

namespace sf::maped {

namespace {

constexpr double kPi = 3.14159265358979323846;

bool IsOneWayLayerKey(const std::string& key) {
    static const std::unordered_set<std::string> kKeys = {
        "oneway", "oneways", "onewayplatform", "onewayplatforms", "platform", "platforms",
    };
    return kKeys.count(key) != 0;
}

bool IsSolidLayerKey(const std::string& key) {
    static const std::unordered_set<std::string> kKeys = {
        "solid", "solids", "collision", "collisions", "ground", "walls", "blocks", "block",
    };
    return kKeys.count(key) != 0;
}

bool IsSpringKey(const std::string& key) {
    static const std::unordered_set<std::string> kKeys = {
        "spring", "springboard", "bouncepad", "jumppad",
    };
    return kKeys.count(key) != 0;
}

bool IsSpikeKey(const std::string& key) {
    static const std::unordered_set<std::string> kKeys = {
        "spike", "spikes", "hazard", "hazards",
    };
    return kKeys.count(key) != 0;
}

bool IsAccelKey(const std::string& key) {
    static const std::unordered_set<std::string> kKeys = {
        "accel", "accellane", "acceleration", "accelerationlane", "speedboost",
        "speedboostlane", "boost", "boostlane", "speedlane",
    };
    return kKeys.count(key) != 0;
}

bool IsWormholeKey(const std::string& key) {
    static const std::unordered_set<std::string> kKeys = {
        "wormhole", "wormholes", "portal", "portals", "teleporter", "teleporters",
    };
    return kKeys.count(key) != 0;
}

bool IsPlatformKey(const std::string& key) {
    static const std::unordered_set<std::string> kKeys = {
        "movingplatform", "movingplatforms", "platformmoving", "moveplatform",
    };
    return kKeys.count(key) != 0;
}

bool IsRotatingBoardKey(const std::string& key) {
    static const std::unordered_set<std::string> kKeys = {
        "rotatingboard", "rotatingplatform", "rotationplatform", "rotator", "spinner",
        "spinplatform",
    };
    return kKeys.count(key) != 0;
}

std::string JsonStringValue(const Json& obj, std::string_view key, std::string_view fallback = "") {
    if (!obj.is_object()) {
        return std::string(fallback);
    }
    auto it = obj.find(std::string(key));
    if (it == obj.end() || !it->is_string()) {
        return std::string(fallback);
    }
    return it->get<std::string>();
}

// Python 的 int(value) 行为（用于 next*id / 对象 id 等宽容场景）。
bool LooseInt(const Json& value, long long& out) {
    if (value.is_boolean()) {
        out = value.get<bool>() ? 1 : 0;
        return true;
    }
    if (value.is_number_integer()) {
        out = value.get<long long>();
        return true;
    }
    if (value.is_number_unsigned()) {
        const auto v = value.get<unsigned long long>();
        if (v > static_cast<unsigned long long>(std::numeric_limits<long long>::max())) {
            return false;
        }
        out = static_cast<long long>(v);
        return true;
    }
    if (value.is_number_float()) {
        const double d = value.get<double>();
        if (!std::isfinite(d)) {
            return false;
        }
        out = static_cast<long long>(d);
        return true;
    }
    if (value.is_string()) {
        try {
            std::size_t used = 0;
            const std::string text = value.get<std::string>();
            const long long v = std::stoll(text, &used);
            if (used == text.size()) {
                out = v;
                return true;
            }
        } catch (...) {
            return false;
        }
    }
    return false;
}

long long LooseIntOr(const Json& value, long long fallback) {
    long long result = fallback;
    return LooseInt(value, result) ? result : fallback;
}

bool IsJsonIntStrict(const Json& value) {
    return value.is_number_integer() || value.is_number_unsigned();
}

bool ParseDoubleText(std::string_view raw, double& out) {
    std::string text(raw);
    const char* begin = text.c_str();
    while (*begin == ' ' || *begin == '\t' || *begin == '\r' || *begin == '\n' || *begin == '\f' ||
           *begin == '\v') {
        ++begin;
    }
    if (*begin == '\0') {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(begin, &end);
    if (end == begin) {
        return false;
    }
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n' || *end == '\f' ||
           *end == '\v') {
        ++end;
    }
    if (*end != '\0') {
        return false;
    }
    out = value;
    return true;
}

bool JsonToDoubleLoose(const Json& value, double& out) {
    if (value.is_boolean()) {
        out = value.get<bool>() ? 1.0 : 0.0;
        return true;
    }
    if (value.is_number()) {
        out = value.get<double>();
        return true;
    }
    if (value.is_string()) {
        return ParseDoubleText(value.get<std::string>(), out);
    }
    return false;
}

int ValidateSizeNumber(double number, bool is_width, bool reject_integer_message) {
    const int maximum = is_width ? kMapMaxW : kMapMaxH;
    const char* axis = is_width ? "宽" : "高";
    if (!std::isfinite(number) || std::abs(number - std::round(number)) > 1e-9) {
        if (reject_integer_message) {
            throw MapError(std::string("地图") + axis + "必须是整数");
        }
        throw MapError(std::string("地图") + axis + "必须是整数");
    }
    const long long count = static_cast<long long>(std::llround(number));
    if (count < 1 || count > maximum) {
        throw MapError(std::string("地图") + axis + "必须在 1.." + std::to_string(maximum) + " 格之间");
    }
    return static_cast<int>(count);
}

int ValidateSizeJsonValue(const Json& value, bool is_width) {
    const char* axis = is_width ? "宽" : "高";
    if (value.is_boolean()) {
        throw MapError(std::string("地图") + axis + "必须是整数");
    }
    double number = 0.0;
    if (!JsonToDoubleLoose(value, number)) {
        throw MapError(std::string("地图") + axis + "必须是整数");
    }
    return ValidateSizeNumber(number, is_width, true);
}

void StoreIntegralIfPossible(Json& target, double value) {
    if (std::isfinite(value) && std::abs(value - std::round(value)) < 1e-9 &&
        value >= static_cast<double>(std::numeric_limits<int>::min()) &&
        value <= static_cast<double>(std::numeric_limits<int>::max())) {
        target = static_cast<int>(std::llround(value));
    } else {
        target = value;
    }
}

void CollectLayersMutable(Json& layers, std::vector<Json*>& out) {
    if (!layers.is_array()) {
        return;
    }
    for (auto& layer : layers) {
        if (!layer.is_object()) {
            continue;
        }
        out.push_back(&layer);
        auto it = layer.find("layers");
        if (it != layer.end() && it->is_array()) {
            CollectLayersMutable(*it, out);
        }
    }
}

void CollectLayersConst(const Json& layers, std::vector<const Json*>& out) {
    if (!layers.is_array()) {
        return;
    }
    for (const auto& layer : layers) {
        if (!layer.is_object()) {
            continue;
        }
        out.push_back(&layer);
        auto it = layer.find("layers");
        if (it != layer.end() && it->is_array()) {
            CollectLayersConst(*it, out);
        }
    }
}

Json MakeTileLayerJson(const std::string& name, int width, int height, int layer_id) {
    Json layer = Json::object();
    Json data = Json::array();
    for (int i = 0; i < width * height; ++i) {
        data.push_back(0);
    }
    layer["data"] = std::move(data);
    layer["height"] = height;
    layer["id"] = layer_id;
    layer["name"] = name;
    layer["opacity"] = 1;
    layer["type"] = "tilelayer";
    layer["visible"] = true;
    layer["width"] = width;
    layer["x"] = 0;
    layer["y"] = 0;
    return layer;
}

Json MakeObjectLayerJson(const std::string& name, int layer_id) {
    Json layer = Json::object();
    layer["draworder"] = "topdown";
    layer["id"] = layer_id;
    layer["layers"] = Json::array();
    layer["name"] = name;
    layer["objects"] = Json::array();
    layer["opacity"] = 1;
    layer["type"] = "objectgroup";
    layer["visible"] = true;
    layer["x"] = 0;
    layer["y"] = 0;
    return layer;
}

} // namespace

std::string PathToUtf8(const std::filesystem::path& path) {
    const std::u8string u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string CompactKey(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
    const std::size_t n = text.size();
    std::size_t i = 0;
    while (i < n) {
        const unsigned char c = bytes[i];
        if (c < 0x80) {
            if (c >= 'A' && c <= 'Z') {
                out.push_back(static_cast<char>(c - 'A' + 'a'));
            } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
                out.push_back(static_cast<char>(c));
            }
            ++i;
            continue;
        }
        // 保留多字节 UTF-8 字符（汉字等），等价于 Python 的 isalnum 对中文的处理。
        std::size_t len = 1;
        if ((c & 0xE0) == 0xC0) {
            len = 2;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
        }
        if (i + len > n) {
            len = 1;
        }
        out.append(text.substr(i, len));
        i += len;
    }
    return out;
}

bool IsSpecialKind(ObjectKind kind) {
    return kind == ObjectKind::Spring || kind == ObjectKind::Spike ||
           kind == ObjectKind::AccelLane || kind == ObjectKind::Wormhole;
}

bool IsKinematicKind(ObjectKind kind) {
    return kind == ObjectKind::MovingPlatform || kind == ObjectKind::RotatingBoard;
}

std::optional<Facing> NormalizeFacing(std::string_view value) {
    const std::string key = CompactKey(value);
    if (key == "up" || key == "u" || key == "上") {
        return Facing::Up;
    }
    if (key == "down" || key == "d" || key == "下") {
        return Facing::Down;
    }
    if (key == "left" || key == "l" || key == "左") {
        return Facing::Left;
    }
    if (key == "right" || key == "r" || key == "右") {
        return Facing::Right;
    }
    return std::nullopt;
}

std::optional<Axis> NormalizeOrientation(std::string_view value) {
    const std::string key = CompactKey(value);
    if (key == "vertical" || key == "v" || key == "竖" || key == "竖向") {
        return Axis::Vertical;
    }
    if (key == "horizontal" || key == "h" || key == "横" || key == "横向") {
        return Axis::Horizontal;
    }
    return std::nullopt;
}

std::optional<std::string> NormalizeRotationDirection(std::string_view value) {
    const std::string key = CompactKey(value);
    if (key == "cw" || key == "clockwise" || key == "顺时针" || key == "顺") {
        return std::string("cw");
    }
    if (key == "ccw" || key == "counterclockwise" || key == "anticlockwise" ||
        key == "逆时针" || key == "逆") {
        return std::string("ccw");
    }
    return std::nullopt;
}

const char* FacingToEnglish(Facing facing) {
    switch (facing) {
    case Facing::Up:
        return "up";
    case Facing::Down:
        return "down";
    case Facing::Left:
        return "left";
    case Facing::Right:
        return "right";
    }
    return "up";
}

const char* FacingToChinese(Facing facing) {
    switch (facing) {
    case Facing::Up:
        return "上";
    case Facing::Down:
        return "下";
    case Facing::Left:
        return "左";
    case Facing::Right:
        return "右";
    }
    return "上";
}

Axis LegacyOrientationAxis(const Json& obj) {
    if (const auto explicit_axis = NormalizeOrientation(PropertyString(obj, "orientation", ""))) {
        return *explicit_axis;
    }
    const double w = JsonNumber(obj.is_object() && obj.contains("width") ? obj.at("width") : Json(), 0.0);
    const double h = JsonNumber(obj.is_object() && obj.contains("height") ? obj.at("height") : Json(), 0.0);
    return h > w ? Axis::Vertical : Axis::Horizontal;
}

bool FacingAxisVertical(ObjectKind kind, Facing facing) {
    if (kind == ObjectKind::AccelLane) {
        return facing == Facing::Up || facing == Facing::Down;
    }
    return facing == Facing::Left || facing == Facing::Right;
}

Facing DefaultFacingForAxis(ObjectKind kind, Axis axis) {
    const bool vertical = axis == Axis::Vertical;
    if (kind == ObjectKind::AccelLane) {
        return vertical ? Facing::Up : Facing::Right;
    }
    if (kind == ObjectKind::Spike || kind == ObjectKind::Wormhole) {
        return vertical ? Facing::Left : Facing::Up;
    }
    return vertical ? Facing::Left : Facing::Up;
}

Facing CoerceFacing(ObjectKind kind, std::string_view value, Facing fallback) {
    if (const auto explicit_facing = NormalizeFacing(value)) {
        return *explicit_facing;
    }
    if (const auto axis = NormalizeOrientation(value)) {
        return DefaultFacingForAxis(kind, *axis);
    }
    return fallback;
}

bool ObjectVerticalAxis(const Json& obj, ObjectKind kind) {
    if (const auto explicit_facing = NormalizeFacing(PropertyString(obj, "orientation", ""))) {
        return FacingAxisVertical(kind, *explicit_facing);
    }
    return LegacyOrientationAxis(obj) == Axis::Vertical;
}

Vec2 DefaultDirectionTiled(ObjectKind kind, std::string_view orientation) {
    Facing facing = Facing::Up;
    if (const auto explicit_facing = NormalizeFacing(orientation)) {
        facing = *explicit_facing;
    } else {
        facing = DefaultFacingForAxis(kind, NormalizeOrientation(orientation).value_or(Axis::Horizontal));
    }
    switch (facing) {
    case Facing::Up:
        return {0.0, -1.0};
    case Facing::Down:
        return {0.0, 1.0};
    case Facing::Left:
        return {-1.0, 0.0};
    case Facing::Right:
        return {1.0, 0.0};
    }
    return {0.0, -1.0};
}

Vec2 ObjectDirectionTiled(const Json& obj, ObjectKind kind) {
    if (const auto direction = NormalizeFacing(PropertyString(obj, "direction", ""))) {
        return DefaultDirectionTiled(kind, FacingToEnglish(*direction));
    }
    Vec2 fallback;
    if (const auto explicit_orientation = NormalizeFacing(PropertyString(obj, "orientation", ""))) {
        fallback = DefaultDirectionTiled(kind, FacingToEnglish(*explicit_orientation));
    } else {
        fallback = DefaultDirectionTiled(kind, LegacyOrientationAxis(obj) == Axis::Vertical ? "vertical"
                                                                                           : "horizontal");
    }
    const Json* prop_x = FindPropertyAny(obj, {"dx", "dirx", "directionx"});
    const Json* prop_y = FindPropertyAny(obj, {"dy", "diry", "directiony"});
    const double dx = prop_x != nullptr ? JsonNumber(prop_x->contains("value") ? prop_x->at("value") : Json(),
                                                     fallback.x)
                                        : fallback.x;
    const double dy = prop_y != nullptr ? JsonNumber(prop_y->contains("value") ? prop_y->at("value") : Json(),
                                                     fallback.y)
                                        : fallback.y;
    if (std::abs(dx) < 1e-6 && std::abs(dy) < 1e-6) {
        return fallback;
    }
    return {dx, dy};
}

Facing MovingPlatformFacing(const Json& obj) {
    if (const auto explicit_facing = NormalizeFacing(PropertyString(obj, "orientation", ""))) {
        return *explicit_facing;
    }
    return DefaultFacingForAxis(ObjectKind::MovingPlatform, LegacyOrientationAxis(obj));
}

Facing ObjectFacing(const Json& obj, ObjectKind kind) {
    if (kind == ObjectKind::MovingPlatform) {
        return MovingPlatformFacing(obj);
    }
    const Vec2 direction = ObjectDirectionTiled(obj, kind);
    if (std::abs(direction.x) < 1e-6 && std::abs(direction.y) < 1e-6) {
        if (const auto explicit_facing = NormalizeFacing(PropertyString(obj, "orientation", ""))) {
            return *explicit_facing;
        }
        return DefaultFacingForAxis(kind, LegacyOrientationAxis(obj));
    }
    if (std::abs(direction.x) >= std::abs(direction.y)) {
        return direction.x > 0.0 ? Facing::Right : Facing::Left;
    }
    return direction.y < 0.0 ? Facing::Up : Facing::Down;
}

double FiniteNumber(double value, double fallback) {
    return std::isfinite(value) ? value : fallback;
}

std::string FormatNumber(double value, double fallback) {
    const double number = FiniteNumber(value, fallback);
    if (std::abs(number - std::round(number)) < 1e-9) {
        return std::to_string(static_cast<long long>(std::llround(number)));
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f", number);
    std::string text(buf);
    while (!text.empty() && text.back() == '0') {
        text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
        text.pop_back();
    }
    return text;
}

const Json* FindProperty(const Json& obj, std::string_view name_key) {
    if (!obj.is_object()) {
        return nullptr;
    }
    auto props_it = obj.find("properties");
    if (props_it == obj.end() || !props_it->is_array()) {
        return nullptr;
    }
    const std::string key = CompactKey(name_key);
    for (const auto& prop : *props_it) {
        if (!prop.is_object()) {
            continue;
        }
        auto name_it = prop.find("name");
        if (name_it == prop.end() || !name_it->is_string()) {
            continue;
        }
        if (CompactKey(name_it->get<std::string>()) == key) {
            return &prop;
        }
    }
    return nullptr;
}

Json* FindProperty(Json& obj, std::string_view name_key) {
    if (!obj.is_object()) {
        return nullptr;
    }
    auto props_it = obj.find("properties");
    if (props_it == obj.end() || !props_it->is_array()) {
        return nullptr;
    }
    const std::string key = CompactKey(name_key);
    for (auto& prop : *props_it) {
        if (!prop.is_object()) {
            continue;
        }
        auto name_it = prop.find("name");
        if (name_it == prop.end() || !name_it->is_string()) {
            continue;
        }
        if (CompactKey(name_it->get<std::string>()) == key) {
            return &prop;
        }
    }
    return nullptr;
}

const Json* FindPropertyAny(const Json& obj, std::initializer_list<std::string_view> names) {
    for (std::string_view name : names) {
        if (const Json* prop = FindProperty(obj, name)) {
            return prop;
        }
    }
    return nullptr;
}

double JsonNumber(const Json& value, double fallback) {
    double number = 0.0;
    if (!JsonToDoubleLoose(value, number)) {
        return fallback;
    }
    return std::isfinite(number) ? number : fallback;
}

double PropertyNumber(const Json& obj, std::string_view name_key, double fallback) {
    const Json* prop = FindProperty(obj, name_key);
    if (prop == nullptr || !prop->contains("value")) {
        return fallback;
    }
    return JsonNumber(prop->at("value"), fallback);
}

double PropertyNumberAny(const Json& obj, std::initializer_list<std::string_view> names, double fallback) {
    const Json* prop = FindPropertyAny(obj, names);
    if (prop == nullptr || !prop->contains("value")) {
        return fallback;
    }
    return JsonNumber(prop->at("value"), fallback);
}

std::string PropertyString(const Json& obj, std::string_view name_key, std::string_view fallback) {
    const Json* prop = FindProperty(obj, name_key);
    if (prop == nullptr) {
        return std::string(fallback);
    }
    auto it = prop->find("value");
    if (it == prop->end()) {
        return std::string(fallback);
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    if (it->is_number()) {
        return FormatNumber(it->get<double>());
    }
    if (it->is_boolean()) {
        return it->get<bool>() ? "True" : "False";
    }
    if (it->is_null()) {
        return "None";
    }
    return std::string(fallback);
}

void SetProperty(Json& obj, std::string_view name, std::string_view prop_type, Json value) {
    if (!obj.is_object()) {
        return;
    }
    auto props_it = obj.find("properties");
    if (props_it == obj.end() || !props_it->is_array()) {
        obj["properties"] = Json::array();
        props_it = obj.find("properties");
    }
    const std::string key = CompactKey(name);
    for (auto& prop : *props_it) {
        if (!prop.is_object()) {
            continue;
        }
        auto name_it = prop.find("name");
        if (name_it == prop.end() || !name_it->is_string()) {
            continue;
        }
        if (CompactKey(name_it->get<std::string>()) == key) {
            prop["name"] = std::string(name);
            prop["type"] = std::string(prop_type);
            prop["value"] = std::move(value);
            return;
        }
    }
    Json prop = Json::object();
    prop["name"] = std::string(name);
    prop["type"] = std::string(prop_type);
    prop["value"] = std::move(value);
    props_it->push_back(std::move(prop));
}

void RemoveProperties(Json& obj, std::initializer_list<std::string_view> name_keys) {
    if (!obj.is_object()) {
        return;
    }
    auto props_it = obj.find("properties");
    if (props_it == obj.end() || !props_it->is_array()) {
        return;
    }
    std::unordered_set<std::string> keys;
    for (std::string_view key : name_keys) {
        keys.insert(CompactKey(key));
    }
    Json filtered = Json::array();
    for (auto& prop : *props_it) {
        bool remove = false;
        if (prop.is_object()) {
            auto name_it = prop.find("name");
            if (name_it != prop.end() && name_it->is_string() &&
                keys.count(CompactKey(name_it->get<std::string>())) != 0) {
                remove = true;
            }
        }
        if (!remove) {
            filtered.push_back(prop);
        }
    }
    *props_it = std::move(filtered);
}

LayerKind ClassifyLayer(const Json& layer) {
    if (!layer.is_object() || JsonStringValue(layer, "type") != "tilelayer") {
        return LayerKind::Other;
    }
    const std::string key = CompactKey(JsonStringValue(layer, "name"));
    if (IsOneWayLayerKey(key)) {
        return LayerKind::OneWay;
    }
    if (IsSolidLayerKey(key)) {
        return LayerKind::Solid;
    }
    for (const char* prop_key : {"collision", "role"}) {
        const std::string prop = CompactKey(PropertyString(layer, prop_key, ""));
        if (IsOneWayLayerKey(prop)) {
            return LayerKind::OneWay;
        }
        if (IsSolidLayerKey(prop)) {
            return LayerKind::Solid;
        }
    }
    if (key.find("oneway") != std::string::npos || key.find("platform") != std::string::npos) {
        return LayerKind::OneWay;
    }
    if (key.find("solid") != std::string::npos || key.find("collision") != std::string::npos) {
        return LayerKind::Solid;
    }
    return LayerKind::Other;
}

int ParseSpawnIndex(const Json& obj) {
    std::string key = CompactKey(JsonStringValue(obj, "name"));
    if (key.empty()) {
        key = CompactKey(JsonStringValue(obj, "type"));
    }
    auto suffix = [&key](const char* prefix) -> int {
        const std::string p(prefix);
        if (key.size() <= p.size() || key.compare(0, p.size(), p) != 0) {
            return -1;
        }
        const std::string tail = key.substr(p.size());
        if (tail.empty()) {
            return -1;
        }
        for (unsigned char c : tail) {
            if (c < '0' || c > '9') {
                return -1;
            }
        }
        try {
            const int value = std::stoi(tail);
            return (value >= 1 && value <= 4) ? value - 1 : -1;
        } catch (...) {
            return -1;
        }
    };
    int idx = suffix("spawn");
    if (idx >= 0) {
        return idx;
    }
    idx = suffix("player");
    if (idx >= 0) {
        return idx;
    }
    for (const char* prop_name : {"index", "actor", "player", "spawn"}) {
        const Json* prop = FindProperty(obj, prop_name);
        if (prop == nullptr) {
            continue;
        }
        const double number = JsonNumber(prop->contains("value") ? prop->at("value") : Json(), 0.0);
        const int value = static_cast<int>(std::llround(number));
        if (value >= 1 && value <= 4) {
            return value - 1;
        }
    }
    return -1;
}

ObjectKind ClassifyObject(const Json& obj) {
    std::string key = CompactKey(JsonStringValue(obj, "name"));
    if (key.empty()) {
        key = CompactKey(JsonStringValue(obj, "type"));
    }
    if ((key.rfind("spawn", 0) == 0 || key.rfind("player", 0) == 0) && ParseSpawnIndex(obj) >= 0) {
        return ObjectKind::Spawn;
    }
    if (IsSpringKey(key)) {
        return ObjectKind::Spring;
    }
    if (IsSpikeKey(key)) {
        return ObjectKind::Spike;
    }
    if (IsAccelKey(key)) {
        return ObjectKind::AccelLane;
    }
    if (IsWormholeKey(key)) {
        return ObjectKind::Wormhole;
    }
    if (IsPlatformKey(key)) {
        return ObjectKind::MovingPlatform;
    }
    if (IsRotatingBoardKey(key)) {
        return ObjectKind::RotatingBoard;
    }
    return ObjectKind::Unknown;
}

int WormholePairId(const Json& obj) {
    const Json* prop = FindPropertyAny(obj, {"pair", "pairid", "pairindex", "channel", "link", "group"});
    if (prop == nullptr || !prop->contains("value")) {
        return 0;
    }
    const double value = JsonNumber(prop->at("value"), 0.0);
    const int pair_id = static_cast<int>(std::llround(value));
    return pair_id > 0 ? pair_id : 0;
}

void SetWormholePairId(Json& obj, int pair_id) {
    RemoveProperties(obj, {"pair", "pairid", "pairindex", "channel", "link", "group"});
    SetProperty(obj, "pair", "int", pair_id);
}

Pivot RotatingBoardPivot(const Json& obj) {
    const double w = JsonNumber(obj.contains("width") ? obj.at("width") : Json(), kDefaultRotatingBoardW);
    const double h = JsonNumber(obj.contains("height") ? obj.at("height") : Json(), kDefaultRotatingBoardH);
    Pivot pivot;
    pivot.x = PropertyNumberAny(obj, {"pivotx", "originx", "pivotpointx"}, w * 0.5);
    pivot.y = PropertyNumberAny(obj, {"pivoty", "originy", "pivotpointy"}, h * 0.5);
    return pivot;
}

double RotatingBoardAngle(const Json& obj) {
    return PropertyNumberAny(obj, {"angle", "startangle"}, 0.0);
}

double RotatingBoardSpeed(const Json& obj) {
    return std::abs(PropertyNumberAny(obj, {"speed", "angularspeed"}, kDefaultRotatingBoardSpeed));
}

std::string RotatingBoardDirection(const Json& obj) {
    if (const auto explicit_dir = NormalizeRotationDirection(PropertyString(obj, "direction", ""))) {
        return *explicit_dir;
    }
    return PropertyNumberAny(obj, {"speed", "angularspeed"}, kDefaultRotatingBoardSpeed) < 0.0 ? "cw" : "ccw";
}

RotatingBoardGeometry ComputeRotatingBoardGeometry(const Json& obj) {
    const double x = JsonNumber(obj.contains("x") ? obj.at("x") : Json(), 0.0);
    const double y = JsonNumber(obj.contains("y") ? obj.at("y") : Json(), 0.0);
    const double w = std::max(1.0, JsonNumber(obj.contains("width") ? obj.at("width") : Json(),
                                              kDefaultRotatingBoardW));
    const double h = std::max(1.0, JsonNumber(obj.contains("height") ? obj.at("height") : Json(),
                                              kDefaultRotatingBoardH));
    const Pivot pivot_offset = RotatingBoardPivot(obj);
    const Vec2 pivot{x + pivot_offset.x, y + pivot_offset.y};
    const Vec2 center0{x + w * 0.5, y + h * 0.5};
    const double screen_angle = -RotatingBoardAngle(obj) * kPi / 180.0;
    const double c = std::cos(screen_angle);
    const double s = std::sin(screen_angle);
    auto rotate = [c, s](Vec2 point) -> Vec2 { return {point.x * c - point.y * s, point.x * s + point.y * c}; };
    const Vec2 center_delta = rotate({center0.x - pivot.x, center0.y - pivot.y});
    const Vec2 center{pivot.x + center_delta.x, pivot.y + center_delta.y};
    const Vec2 axis_x = rotate({1.0, 0.0});
    const Vec2 normal = rotate({0.0, -1.0});
    const double hw = w * 0.5;
    const double hh = h * 0.5;
    const std::pair<double, double> signs[4] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    RotatingBoardGeometry geometry;
    geometry.pivot = pivot;
    geometry.center = center;
    geometry.normal = normal;
    for (int i = 0; i < 4; ++i) {
        const double sx = signs[i].first;
        const double sy = signs[i].second;
        geometry.corners[i] = {center.x + axis_x.x * sx * hw + normal.x * sy * hh,
                               center.y + axis_x.y * sx * hw + normal.y * sy * hh};
    }
    return geometry;
}

bool PointInPolygon(double x, double y, const std::array<Vec2, 4>& points) {
    bool inside = false;
    const int count = static_cast<int>(points.size());
    for (int i = 0; i < count; ++i) {
        const Vec2 a = points[i];
        const Vec2 b = points[(i + 1) % count];
        if ((a.y > y) != (b.y > y)) {
            const double cross_x = a.x + (y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (x < cross_x) {
                inside = !inside;
            }
        }
    }
    return inside;
}

std::pair<int, int> ValidateMapSizeText(std::string_view width_text, std::string_view height_text) {
    auto check = [](std::string_view text, bool is_width) -> int {
        const char* axis = is_width ? "宽" : "高";
        double number = 0.0;
        if (!ParseDoubleText(text, number)) {
            throw MapError(std::string("地图") + axis + "必须是整数");
        }
        return ValidateSizeNumber(number, is_width, true);
    };
    return {check(width_text, true), check(height_text, false)};
}

int FindBoundPlatform(const MapDocument& doc, const Json& obj) {
    const ObjectKind kind = ClassifyObject(obj);
    if (!IsSpecialKind(kind)) {
        return -1;
    }
    const double x = JsonNumber(obj.contains("x") ? obj.at("x") : Json(), 0.0);
    const double y = JsonNumber(obj.contains("y") ? obj.at("y") : Json(), 0.0);
    const double x1 = x + JsonNumber(obj.contains("width") ? obj.at("width") : Json(), 0.0);
    const double y1 = y + JsonNumber(obj.contains("height") ? obj.at("height") : Json(), 0.0);
    int best = -1;
    double best_dist = kAttachTolerance + 1e-6;
    const int count = doc.ObjectCount();
    for (int i = 0; i < count; ++i) {
        const Json& platform = doc.ObjectAt(i);
        if (&platform == &obj || ClassifyObject(platform) != ObjectKind::MovingPlatform) {
            continue;
        }
        const double px = JsonNumber(platform.contains("x") ? platform.at("x") : Json(), 0.0);
        const double py = JsonNumber(platform.contains("y") ? platform.at("y") : Json(), 0.0);
        const double px1 = px + JsonNumber(platform.contains("width") ? platform.at("width") : Json(), 0.0);
        const double py1 = py + JsonNumber(platform.contains("height") ? platform.at("height") : Json(), 0.0);
        const bool overlap_x = x < px1 && x1 > px;
        const bool overlap_y = y < py1 && y1 > py;
        double dist = std::numeric_limits<double>::infinity();
        if (overlap_x) {
            dist = std::min(dist, std::min(std::abs(y1 - py), std::abs(y - py1)));
        }
        if (overlap_y) {
            dist = std::min(dist, std::min(std::abs(x1 - px), std::abs(x - px1)));
        }
        if (dist <= kAttachTolerance && dist < best_dist) {
            best_dist = dist;
            best = i;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------
// MapDocument
// ---------------------------------------------------------------------------

MapDocument::MapDocument(Json doc, std::optional<std::filesystem::path> path) : doc_(std::move(doc)) {
    if (!doc_.is_object()) {
        throw MapError("地图 JSON 根节点必须是对象");
    }
    if (path.has_value()) {
        path_ = *path;
        has_path_ = true;
    }
    ValidateHeader();
    auto layers_it = doc_.find("layers");
    if (layers_it == doc_.end() || !layers_it->is_array()) {
        throw MapError("地图缺少 layers 数组");
    }
    PrepareLayers();
    solid_gid_ = kDefaultSolidGid;
    if (solid_layer_index_ >= 0) {
        const Json& layer = doc_["layers"][solid_layer_index_];
        auto data_it = layer.find("data");
        if (data_it != layer.end() && data_it->is_array()) {
            for (const auto& value : *data_it) {
                if (IsJsonIntStrict(value)) {
                    const long long gid = LooseIntOr(value, 0);
                    if (gid != 0) {
                        solid_gid_ = static_cast<int>(gid);
                        break;
                    }
                }
            }
        }
    }
    one_way_gid_ = kDefaultOneWayGid;
    if (one_way_layer_index_ >= 0) {
        const Json& layer = doc_["layers"][one_way_layer_index_];
        auto data_it = layer.find("data");
        if (data_it != layer.end() && data_it->is_array()) {
            for (const auto& value : *data_it) {
                if (IsJsonIntStrict(value)) {
                    const long long gid = LooseIntOr(value, 0);
                    if (gid != 0) {
                        one_way_gid_ = static_cast<int>(gid);
                        break;
                    }
                }
            }
        }
    }
    next_layer_id_ = ComputeNextLayerId();
    next_object_id_ = ComputeNextObjectId();
    NormalizeWormholes();
}

MapDocument MapDocument::New(int width, int height) {
    const auto validated = ValidateMapSizeText(std::to_string(width), std::to_string(height));
    const int w = validated.first;
    const int h = validated.second;

    Json solid = Json::array();
    Json one_way = Json::array();
    for (int i = 0; i < w * h; ++i) {
        solid.push_back(0);
        one_way.push_back(0);
    }
    for (int row = std::max(0, h - 2); row < h; ++row) {
        for (int col = 0; col < w; ++col) {
            solid[row * w + col] = kDefaultSolidGid;
        }
    }

    Json objects = Json::array();
    const int spawn_row = std::max(0, h - 3);
    const int base_cols[4] = {5, 12, 19, 26};
    for (int index = 0; index < 4; ++index) {
        const int col = std::min(w - 1, static_cast<int>(base_cols[index] * w / kMapMaxW));
        Json obj = Json::object();
        obj["id"] = index + 1;
        obj["name"] = "spawn" + std::to_string(index + 1);
        obj["type"] = "";
        obj["point"] = true;
        obj["x"] = (col + 0.5) * kTileSize;
        obj["y"] = spawn_row * kTileSize;
        obj["width"] = 0;
        obj["height"] = 0;
        obj["rotation"] = 0;
        obj["visible"] = true;
        objects.push_back(std::move(obj));
    }

    Json layers = Json::array();
    layers.push_back(MakeTileLayerJson("solid", w, h, 1));
    layers.back()["data"] = solid;
    layers.push_back(MakeTileLayerJson("one_way", w, h, 2));
    layers.back()["data"] = one_way;
    Json object_layer = MakeObjectLayerJson("objects", 3);
    object_layer["objects"] = std::move(objects);
    layers.push_back(std::move(object_layer));

    Json doc = Json::object();
    doc["compressionlevel"] = -1;
    doc["height"] = h;
    doc["infinite"] = false;
    doc["layers"] = std::move(layers);
    doc["nextlayerid"] = 4;
    doc["nextobjectid"] = 5;
    doc["orientation"] = "orthogonal";
    doc["properties"] = Json::array();
    doc["renderorder"] = "right-down";
    doc["tiledversion"] = "1.11.0";
    doc["tileheight"] = kTileSize;
    Json tilesets = Json::array();
    Json tileset = Json::object();
    tileset["columns"] = 2;
    tileset["firstgid"] = 1;
    tileset["image"] = "arena_tileset.png";
    tileset["imageheight"] = kTileSize;
    tileset["imagewidth"] = 2 * kTileSize;
    tileset["margin"] = 0;
    tileset["name"] = "arena_tileset";
    tileset["spacing"] = 0;
    tileset["tilecount"] = 2;
    tileset["tileheight"] = kTileSize;
    tileset["tilewidth"] = kTileSize;
    tilesets.push_back(std::move(tileset));
    doc["tilesets"] = std::move(tilesets);
    doc["tilewidth"] = kTileSize;
    doc["type"] = "map";
    doc["version"] = "1.10";
    doc["width"] = w;
    return MapDocument(std::move(doc), std::nullopt);
}

MapDocument MapDocument::Load(const std::filesystem::path& path) {
    std::string text;
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            throw MapError("无法读取地图文件：无法打开文件 " + PathToUtf8(path));
        }
        std::ostringstream buffer;
        buffer << in.rdbuf();
        if (in.bad()) {
            throw MapError("无法读取地图文件：读取失败 " + PathToUtf8(path));
        }
        text = buffer.str();
    } catch (const MapError&) {
        throw;
    } catch (const std::exception& e) {
        throw MapError(std::string("无法读取地图文件：") + e.what());
    }
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    Json doc;
    try {
        doc = Json::parse(text);
    } catch (const std::exception& e) {
        throw MapError(std::string("JSON 解析失败：") + e.what());
    }
    MapDocument instance(std::move(doc), path);
    instance.ValidateExistingData();
    return instance;
}

void MapDocument::Save(const std::optional<std::filesystem::path>& target) {
    std::filesystem::path destination;
    if (target.has_value()) {
        destination = *target;
    } else if (has_path_) {
        destination = path_;
    } else {
        throw MapError("未指定保存路径");
    }
    ValidateExistingData();
    next_layer_id_ = std::max(next_layer_id_, ComputeNextLayerId());
    next_object_id_ = std::max(next_object_id_, ComputeNextObjectId());
    doc_["nextlayerid"] = next_layer_id_;
    doc_["nextobjectid"] = next_object_id_;
    const std::string dumped = doc_.dump(1);
    std::string text;
    text.reserve(dumped.size() + dumped.size() / 16 + 2);
    for (char c : dumped) {
        if (c == '\n') {
            text += "\r\n";
        } else if (c != '\r') {
            text.push_back(c);
        }
    }
    text += "\r\n";
    try {
        std::ofstream out(destination, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw MapError("无法保存地图文件：无法写入 " + PathToUtf8(destination));
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) {
            throw MapError("无法保存地图文件：写入失败 " + PathToUtf8(destination));
        }
    } catch (const MapError&) {
        throw;
    } catch (const std::exception& e) {
        throw MapError(std::string("无法保存地图文件：") + e.what());
    }
    path_ = destination;
    has_path_ = true;
}

void MapDocument::ValidateHeader() {
    for (const char* key : {"tilewidth", "tileheight"}) {
        auto it = doc_.find(key);
        if (it == doc_.end() || it->is_boolean()) {
            throw MapError(std::string("地图字段 ") + key + " 非法");
        }
        long long actual = 0;
        if (!LooseInt(*it, actual)) {
            throw MapError(std::string("地图字段 ") + key + " 非法");
        }
        if (actual != kTileSize) {
            throw MapError(std::string("格子尺寸必须为 32px（当前 ") + key + "=" + it->dump() + "）");
        }
    }
    auto w_it = doc_.find("width");
    auto h_it = doc_.find("height");
    const Json missing = Json();
    const int w = ValidateSizeJsonValue(w_it != doc_.end() ? *w_it : missing, true);
    const int h = ValidateSizeJsonValue(h_it != doc_.end() ? *h_it : missing, false);
    width_ = w;
    height_ = h;
    doc_["width"] = w;
    doc_["height"] = h;
}

int MapDocument::AllocateLayerIdForNew() {
    long long max_id = 1;
    if (doc_["layers"].is_array()) {
        for (const auto& layer : doc_["layers"]) {
            if (!layer.is_object()) {
                continue;
            }
            auto id_it = layer.find("id");
            if (id_it != layer.end() && IsJsonIntStrict(*id_it)) {
                max_id = std::max(max_id, LooseIntOr(*id_it, 0));
            }
        }
    }
    long long declared = 1;
    if (auto it = doc_.find("nextlayerid"); it != doc_.end()) {
        declared = LooseIntOr(*it, 1);
        if (declared < 1) {
            declared = 1;
        }
    }
    const long long next_id = std::max(declared, max_id + 1);
    doc_["nextlayerid"] = next_id + 1;
    return static_cast<int>(next_id);
}

Json MapDocument::MakeTileLayer(const std::string& name) {
    return MakeTileLayerJson(name, width_, height_, AllocateLayerIdForNew());
}

Json MapDocument::MakeObjectLayer(const std::string& name) {
    return MakeObjectLayerJson(name, AllocateLayerIdForNew());
}

int MapDocument::ComputeNextLayerId() const {
    long long max_id = 0;
    if (doc_["layers"].is_array()) {
        for (const auto& layer : doc_["layers"]) {
            if (!layer.is_object()) {
                continue;
            }
            auto id_it = layer.find("id");
            if (id_it != layer.end() && IsJsonIntStrict(*id_it)) {
                max_id = std::max(max_id, LooseIntOr(*id_it, 0));
            }
        }
    }
    long long declared = 1;
    if (auto it = doc_.find("nextlayerid"); it != doc_.end()) {
        declared = LooseIntOr(*it, 1);
    }
    return static_cast<int>(std::max({declared, max_id + 1, 1LL}));
}

int MapDocument::ComputeNextObjectId() const {
    long long max_id = 0;
    if (doc_["layers"].is_array()) {
        for (const auto& layer : doc_["layers"]) {
            if (!layer.is_object()) {
                continue;
            }
            auto objects_it = layer.find("objects");
            if (objects_it == layer.end() || !objects_it->is_array()) {
                continue;
            }
            for (const auto& obj : *objects_it) {
                if (obj.is_object()) {
                    if (auto id_it = obj.find("id"); id_it != obj.end()) {
                        max_id = std::max(max_id, LooseIntOr(*id_it, 0));
                    }
                }
            }
        }
    }
    long long declared = 1;
    if (auto it = doc_.find("nextobjectid"); it != doc_.end()) {
        declared = LooseIntOr(*it, 1);
    }
    return static_cast<int>(std::max({declared, max_id + 1, 1LL}));
}

void MapDocument::PrepareLayers() {
    solid_layer_index_ = -1;
    one_way_layer_index_ = -1;
    object_layer_index_ = -1;
    int first_object_layer_index = -1;
    const Json& layers = doc_["layers"];
    for (int i = 0; i < static_cast<int>(layers.size()); ++i) {
        const Json& layer = layers[static_cast<std::size_t>(i)];
        if (!layer.is_object()) {
            continue;
        }
        const LayerKind kind = ClassifyLayer(layer);
        if (kind == LayerKind::Solid && solid_layer_index_ < 0) {
            solid_layer_index_ = i;
        } else if (kind == LayerKind::OneWay && one_way_layer_index_ < 0) {
            one_way_layer_index_ = i;
        } else if (JsonStringValue(layer, "type") == "objectgroup") {
            if (first_object_layer_index < 0) {
                first_object_layer_index = i;
            }
            if (CompactKey(JsonStringValue(layer, "name")) == "objects" && object_layer_index_ < 0) {
                object_layer_index_ = i;
            }
        }
    }
    if (solid_layer_index_ < 0) {
        doc_["layers"].push_back(MakeTileLayer("solid"));
        solid_layer_index_ = static_cast<int>(doc_["layers"].size()) - 1;
    }
    if (one_way_layer_index_ < 0) {
        doc_["layers"].push_back(MakeTileLayer("one_way"));
        one_way_layer_index_ = static_cast<int>(doc_["layers"].size()) - 1;
    }
    if (object_layer_index_ < 0) {
        object_layer_index_ = first_object_layer_index;
    }
    if (object_layer_index_ < 0) {
        doc_["layers"].push_back(MakeObjectLayer("objects"));
        object_layer_index_ = static_cast<int>(doc_["layers"].size()) - 1;
    }
    Json& object_layer = doc_["layers"][object_layer_index_];
    auto objects_it = object_layer.find("objects");
    if (objects_it == object_layer.end() || !objects_it->is_array()) {
        object_layer["objects"] = Json::array();
    }
}

void MapDocument::ValidateExistingData() {
    for (const auto& [layer_name, index] : {std::pair{"solid", solid_layer_index_},
                                             std::pair{"one_way", one_way_layer_index_}}) {
        if (index < 0) {
            continue;
        }
        Json& layer = doc_["layers"][index];
        auto data_it = layer.find("data");
        const int expected = width_ * height_;
        if (data_it == layer.end() || !data_it->is_array() ||
            static_cast<int>(data_it->size()) != expected) {
            throw MapError(std::string("图层 '") + layer_name + "' 的 data 必须是 " +
                           std::to_string(expected) + " 长度的 JSON 数组"
                           "（Tiled 导出请选择 CSV/JSON 数组，不要用 base64 压缩）");
        }
        for (const auto& value : *data_it) {
            if (!IsJsonIntStrict(value)) {
                throw MapError(std::string("图层 '") + layer_name + "' 的 data 含非整数 gid");
            }
        }
    }
    std::vector<Json*> all_layers;
    CollectLayersMutable(doc_["layers"], all_layers);
    for (Json* layer : all_layers) {
        if (JsonStringValue(*layer, "type") == "tilelayer") {
            (*layer)["width"] = width_;
            (*layer)["height"] = height_;
        }
    }
    if (object_layer_index_ < 0 || object_layer_index_ >= static_cast<int>(doc_["layers"].size()) ||
        !doc_["layers"][object_layer_index_].is_object()) {
        throw MapError("地图对象层缺失或非法");
    }
}

int MapDocument::GetTile(bool one_way, int col, int trow) const {
    if (col < 0 || col >= width_ || trow < 0 || trow >= height_) {
        return 0;
    }
    const int index = one_way ? one_way_layer_index_ : solid_layer_index_;
    const Json& layer = doc_["layers"][index];
    const Json& data = layer.at("data");
    const std::size_t pos = static_cast<std::size_t>(trow * width_ + col);
    if (pos >= data.size()) {
        return 0;
    }
    return static_cast<int>(LooseIntOr(data[pos], 0));
}

bool MapDocument::SetTile(bool one_way, int col, int trow, TileKind kind) {
    if (col < 0 || col >= width_ || trow < 0 || trow >= height_) {
        return false;
    }
    int gid = 0;
    if (kind == TileKind::Solid) {
        gid = solid_gid_;
    } else if (kind == TileKind::OneWay) {
        gid = one_way_gid_;
    }
    const int layer_index = one_way ? one_way_layer_index_ : solid_layer_index_;
    Json& layer = doc_["layers"][layer_index];
    Json& data = layer["data"];
    const std::size_t pos = static_cast<std::size_t>(trow * width_ + col);
    const int current = static_cast<int>(LooseIntOr(data[pos], 0));
    if (current == gid) {
        return false;
    }
    data[pos] = gid;
    return true;
}

bool MapDocument::SetSize(int width, int height) {
    const auto validated = ValidateMapSizeText(std::to_string(width), std::to_string(height));
    const int new_w = validated.first;
    const int new_h = validated.second;
    const int old_w = width_;
    const int old_h = height_;
    if (new_w == old_w && new_h == old_h) {
        return false;
    }
    const int copy_w = std::min(old_w, new_w);
    const int copy_h = std::min(old_h, new_h);
    std::vector<Json*> all_layers;
    CollectLayersMutable(doc_["layers"], all_layers);
    for (Json* layer : all_layers) {
        if (JsonStringValue(*layer, "type") != "tilelayer") {
            continue;
        }
        auto data_it = layer->find("data");
        if (data_it != layer->end() && data_it->is_array()) {
            Json new_data = Json::array();
            for (int i = 0; i < new_w * new_h; ++i) {
                new_data.push_back(0);
            }
            for (int sim_row = 0; sim_row < copy_h; ++sim_row) {
                const int old_trow = old_h - 1 - sim_row;
                const int new_trow = new_h - 1 - sim_row;
                const int old_base = old_trow * old_w;
                const int new_base = new_trow * new_w;
                for (int col = 0; col < copy_w; ++col) {
                    const int src = old_base + col;
                    if (src < static_cast<int>(data_it->size())) {
                        new_data[new_base + col] = (*data_it)[src];
                    }
                }
            }
            *data_it = std::move(new_data);
        }
        (*layer)["width"] = new_w;
        (*layer)["height"] = new_h;
    }

    const int delta_y = (new_h - old_h) * kTileSize;
    if (delta_y != 0) {
        for (Json* layer : all_layers) {
            if (JsonStringValue(*layer, "type") != "objectgroup") {
                continue;
            }
            auto objects_it = layer->find("objects");
            if (objects_it == layer->end() || !objects_it->is_array()) {
                continue;
            }
            for (auto& obj : *objects_it) {
                if (!obj.is_object()) {
                    continue;
                }
                auto y_it = obj.find("y");
                if (y_it == obj.end()) {
                    continue;
                }
                const double shifted = JsonNumber(*y_it, 0.0) + static_cast<double>(delta_y);
                StoreIntegralIfPossible(*y_it, shifted);
            }
        }
    }
    width_ = new_w;
    height_ = new_h;
    doc_["width"] = new_w;
    doc_["height"] = new_h;
    return true;
}

int MapDocument::NextWormholePairId() const {
    int maximum = 0;
    const int count = ObjectCount();
    for (int i = 0; i < count; ++i) {
        const Json& obj = ObjectAt(i);
        if (ClassifyObject(obj) == ObjectKind::Wormhole) {
            maximum = std::max(maximum, WormholePairId(obj));
        }
    }
    return maximum + 1;
}

void MapDocument::NormalizeWormholes() {
    std::vector<int> wormholes;
    const int count = ObjectCount();
    for (int i = 0; i < count; ++i) {
        if (ClassifyObject(ObjectAt(i)) == ObjectKind::Wormhole) {
            wormholes.push_back(i);
        }
    }
    if (wormholes.empty()) {
        return;
    }
    std::map<int, std::vector<int>> groups;
    std::vector<int> unassigned;
    for (int index : wormholes) {
        const int pair_id = WormholePairId(ObjectAt(index));
        if (pair_id > 0) {
            groups[pair_id].push_back(index);
        } else {
            unassigned.push_back(index);
        }
    }
    for (const auto& [pair_id, members] : groups) {
        if (members.size() != 2) {
            throw MapError("虫洞对 #" + std::to_string(pair_id) + " 必须恰好包含两个虫洞（当前 " +
                           std::to_string(members.size()) + " 个）");
        }
    }
    if (unassigned.size() % 2 != 0) {
        throw MapError("虫洞必须成对出现（未配对的虫洞数量必须为偶数）");
    }
    int next_id = groups.empty() ? 1 : groups.rbegin()->first + 1;
    for (std::size_t start = 0; start < unassigned.size(); start += 2) {
        const int pair_id = next_id++;
        for (std::size_t k = 0; k < 2; ++k) {
            SetWormholePairId(ObjectAt(unassigned[start + k]), pair_id);
        }
        groups[pair_id] = {unassigned[start], unassigned[start + 1]};
    }
    for (const auto& [pair_id, members] : groups) {
        for (int index : members) {
            Json& member = ObjectAt(index);
            if (WormholePairId(member) != pair_id || FindProperty(member, "pair") == nullptr) {
                SetWormholePairId(member, pair_id);
            }
            const std::string orientation = PropertyString(member, "orientation", "");
            if (!NormalizeFacing(orientation).has_value() && !NormalizeOrientation(orientation).has_value()) {
                SetProperty(member, "orientation", "string",
                            std::string(FacingToEnglish(ObjectFacing(member, ObjectKind::Wormhole))));
            }
        }
    }
}

int MapDocument::WormholePartner(int index) const {
    if (index < 0 || index >= ObjectCount()) {
        return -1;
    }
    const Json& obj = ObjectAt(index);
    if (ClassifyObject(obj) != ObjectKind::Wormhole) {
        return -1;
    }
    const int pair_id = WormholePairId(obj);
    if (pair_id <= 0) {
        return -1;
    }
    const int count = ObjectCount();
    for (int i = 0; i < count; ++i) {
        if (i == index) {
            continue;
        }
        const Json& other = ObjectAt(i);
        if (ClassifyObject(other) == ObjectKind::Wormhole && WormholePairId(other) == pair_id) {
            return i;
        }
    }
    return -1;
}

const Json& MapDocument::Objects() const {
    return doc_["layers"][object_layer_index_]["objects"];
}

Json& MapDocument::Objects() {
    return doc_["layers"][object_layer_index_]["objects"];
}

int MapDocument::ObjectCount() const {
    return static_cast<int>(Objects().size());
}

const Json& MapDocument::ObjectAt(int index) const {
    return Objects()[static_cast<std::size_t>(index)];
}

Json& MapDocument::ObjectAt(int index) {
    return Objects()[static_cast<std::size_t>(index)];
}

int MapDocument::CountEntities() const {
    int count = 0;
    const int total = ObjectCount();
    for (int i = 0; i < total; ++i) {
        if (ClassifyObject(ObjectAt(i)) != ObjectKind::Spawn) {
            ++count;
        }
    }
    return count;
}

int MapDocument::AllocObjectId() {
    return next_object_id_++;
}

bool MapDocument::ValidateCell(int col, int trow, const char* message) const {
    if (col < 0 || col >= width_ || trow < 0 || trow >= height_) {
        throw MapError(message);
    }
    return true;
}

std::pair<double, double> MapDocument::ClampObjectPos(double x, double y, double w, double h) const {
    x = std::max(0.0, std::min(x, std::max(0.0, PixelWidth() - w)));
    y = std::max(0.0, std::min(y, std::max(0.0, PixelHeight() - h)));
    return {x, y};
}

int MapDocument::NewRectObject(const std::string& name, double x, double y, double width, double height) {
    Json obj = Json::object();
    obj["id"] = AllocObjectId();
    obj["name"] = name;
    obj["type"] = "";
    obj["point"] = false;
    obj["x"] = x;
    obj["y"] = y;
    obj["width"] = width;
    obj["height"] = height;
    obj["rotation"] = 0;
    obj["visible"] = true;
    Objects().push_back(std::move(obj));
    return ObjectCount() - 1;
}

int MapDocument::AddSpawn(int col, int trow, int index) {
    ValidateCell(col, trow, "出生点格子超出地图范围");
    Json obj = Json::object();
    obj["id"] = AllocObjectId();
    obj["name"] = "spawn" + std::to_string(index + 1);
    obj["type"] = "";
    obj["point"] = true;
    obj["x"] = (col + 0.5) * kTileSize;
    obj["y"] = std::min((trow + 1) * kTileSize, PixelHeight());
    obj["width"] = 0;
    obj["height"] = 0;
    obj["rotation"] = 0;
    obj["visible"] = true;
    Objects().push_back(std::move(obj));
    return ObjectCount() - 1;
}

int MapDocument::AddSpring(int col, int trow, Facing orientation) {
    ValidateCell(col, trow, "弹簧板格子超出地图范围");
    const Facing facing = CoerceFacing(ObjectKind::Spring, FacingToEnglish(orientation), Facing::Up);
    double w = 0.0;
    double h = 0.0;
    double x = 0.0;
    double y = 0.0;
    if (facing == Facing::Up || facing == Facing::Down) {
        w = kTileSize;
        h = kDefaultSpringH;
        x = col * kTileSize;
        y = facing == Facing::Up ? (trow + 1) * kTileSize - h : trow * kTileSize;
    } else {
        w = kDefaultSpecialThickness;
        h = kTileSize;
        x = facing == Facing::Left ? (col + 1) * kTileSize - w : col * kTileSize;
        y = trow * kTileSize;
    }
    std::tie(x, y) = ClampObjectPos(x, y, w, h);
    const int index = NewRectObject("spring", x, y, w, h);
    Json& obj = ObjectAt(index);
    SetProperty(obj, "power", "float", kDefaultSpringPower);
    SetProperty(obj, "orientation", "string", std::string(FacingToEnglish(facing)));
    const Vec2 dir = DefaultDirectionTiled(ObjectKind::Spring, FacingToEnglish(facing));
    SetProperty(obj, "dx", "float", dir.x);
    SetProperty(obj, "dy", "float", dir.y);
    return index;
}

int MapDocument::AddSpike(int col, int trow, Facing orientation) {
    ValidateCell(col, trow, "尖刺格子超出地图范围");
    const Facing facing = CoerceFacing(ObjectKind::Spike, FacingToEnglish(orientation), Facing::Up);
    double w = 0.0;
    double h = 0.0;
    double x = 0.0;
    double y = 0.0;
    if (facing == Facing::Up || facing == Facing::Down) {
        w = kTileSize;
        h = kDefaultSpikeH;
        x = col * kTileSize;
        y = facing == Facing::Up ? (trow + 1) * kTileSize - h : trow * kTileSize;
    } else {
        w = kDefaultSpecialThickness;
        h = kTileSize;
        x = facing == Facing::Left ? (col + 1) * kTileSize - w : col * kTileSize;
        y = trow * kTileSize;
    }
    std::tie(x, y) = ClampObjectPos(x, y, w, h);
    const int index = NewRectObject("spike", x, y, w, h);
    Json& obj = ObjectAt(index);
    SetProperty(obj, "damage", "int", kDefaultSpikeDamage);
    SetProperty(obj, "orientation", "string", std::string(FacingToEnglish(facing)));
    const Vec2 dir = DefaultDirectionTiled(ObjectKind::Spike, FacingToEnglish(facing));
    SetProperty(obj, "dx", "float", dir.x);
    SetProperty(obj, "dy", "float", dir.y);
    return index;
}

int MapDocument::AddAccelLane(int col, int trow, Facing orientation) {
    ValidateCell(col, trow, "加速通道格子超出地图范围");
    const Facing facing = CoerceFacing(ObjectKind::AccelLane, FacingToEnglish(orientation), Facing::Up);
    double w = 0.0;
    double h = 0.0;
    double x = 0.0;
    double y = 0.0;
    if (facing == Facing::Up || facing == Facing::Down) {
        w = kDefaultAccelLaneThickness;
        h = kDefaultAccelLaneLength;
        x = col * kTileSize + (kTileSize - w) * 0.5;
        y = trow * kTileSize;
    } else {
        w = kDefaultAccelLaneLength;
        h = kDefaultAccelLaneThickness;
        x = col * kTileSize;
        y = trow * kTileSize + (kTileSize - h) * 0.5;
    }
    std::tie(x, y) = ClampObjectPos(x, y, w, h);
    const int index = NewRectObject("accel", x, y, w, h);
    Json& obj = ObjectAt(index);
    SetProperty(obj, "accel", "float", kDefaultAccelPower);
    SetProperty(obj, "maxSpeed", "float", kDefaultAccelMaxSpeed);
    SetProperty(obj, "orientation", "string", std::string(FacingToEnglish(facing)));
    const Vec2 dir = DefaultDirectionTiled(ObjectKind::AccelLane, FacingToEnglish(facing));
    SetProperty(obj, "dx", "float", dir.x);
    SetProperty(obj, "dy", "float", dir.y);
    return index;
}

int MapDocument::AddWormhole(int col, int trow, Facing orientation, std::optional<int> pair_id) {
    ValidateCell(col, trow, "虫洞格子超出地图范围");
    const Facing facing = CoerceFacing(ObjectKind::Wormhole, FacingToEnglish(orientation), Facing::Up);
    double w = 0.0;
    double h = 0.0;
    double x = 0.0;
    double y = 0.0;
    if (FacingAxisVertical(ObjectKind::Wormhole, facing)) {
        w = kDefaultWormholeH;
        h = kDefaultWormholeW;
        x = col * kTileSize + (kTileSize - w) * 0.5;
        y = trow * kTileSize;
    } else {
        w = kDefaultWormholeW;
        h = kDefaultWormholeH;
        x = col * kTileSize;
        y = trow * kTileSize + (kTileSize - h) * 0.5;
    }
    std::tie(x, y) = ClampObjectPos(x, y, w, h);
    const int actual_pair_id = pair_id.has_value() ? *pair_id : NextWormholePairId();
    const int index = NewRectObject("wormhole", x, y, w, h);
    Json& obj = ObjectAt(index);
    SetProperty(obj, "orientation", "string", std::string(FacingToEnglish(facing)));
    SetWormholePairId(obj, actual_pair_id);
    return index;
}

std::pair<int, int> MapDocument::AddWormholePair(int col1, int trow1, int col2, int trow2,
                                                 std::string_view orientation) {
    ValidateCell(col1, trow1, "虫洞格子超出地图范围");
    ValidateCell(col2, trow2, "虫洞格子超出地图范围");
    if (col1 == col2 && trow1 == trow2) {
        throw MapError("虫洞对的两个位置不能相同");
    }
    Facing facing = Facing::Up;
    if (const auto explicit_facing = NormalizeFacing(orientation)) {
        facing = *explicit_facing;
    } else if (const auto axis = NormalizeOrientation(orientation)) {
        facing = DefaultFacingForAxis(ObjectKind::Wormhole, *axis);
    } else {
        throw MapError("虫洞朝向必须是 up/down/left/right（上/下/左/右）");
    }
    const int pair_id = NextWormholePairId();
    const int first = AddWormhole(col1, trow1, facing, pair_id);
    const int second = AddWormhole(col2, trow2, facing, pair_id);
    return {first, second};
}

int MapDocument::AddMovingPlatform(int col, int trow, Facing orientation) {
    ValidateCell(col, trow, "移动平台格子超出地图范围");
    const Facing facing = CoerceFacing(ObjectKind::MovingPlatform, FacingToEnglish(orientation), Facing::Up);
    double w = 0.0;
    double h = 0.0;
    double x = 0.0;
    double y = 0.0;
    if (facing == Facing::Up || facing == Facing::Down) {
        w = kDefaultPlatformW;
        h = kDefaultPlatformH;
        x = col * kTileSize;
        y = facing == Facing::Up ? (trow + 1) * kTileSize : trow * kTileSize - h;
    } else {
        w = kDefaultPlatformH;
        h = kDefaultPlatformW;
        x = facing == Facing::Left ? (col + 1) * kTileSize : col * kTileSize - w;
        y = trow * kTileSize;
    }
    std::tie(x, y) = ClampObjectPos(x, y, w, h);
    const int index = NewRectObject("moving_platform", x, y, w, h);
    Json& obj = ObjectAt(index);
    SetProperty(obj, "orientation", "string", std::string(FacingToEnglish(facing)));
    SetProperty(obj, "dx", "float", 0.0);
    SetProperty(obj, "dy", "float", 0.0);
    SetProperty(obj, "speed", "float", kDefaultPlatformSpeed);
    SetProperty(obj, "phase", "float", 0.0);
    return index;
}

int MapDocument::AddRotatingBoard(int col, int trow, Facing orientation) {
    ValidateCell(col, trow, "旋转板格子超出地图范围");
    const Facing facing = CoerceFacing(ObjectKind::RotatingBoard, FacingToEnglish(orientation), Facing::Up);
    const double w = kDefaultRotatingBoardW;
    const double h = kDefaultRotatingBoardH;
    double initial_angle = 0.0;
    switch (facing) {
    case Facing::Up:
        initial_angle = 0.0;
        break;
    case Facing::Down:
        initial_angle = 180.0;
        break;
    case Facing::Left:
        initial_angle = 90.0;
        break;
    case Facing::Right:
        initial_angle = -90.0;
        break;
    }
    double x = (col + 0.5) * kTileSize - w * 0.5;
    double y = (trow + 0.5) * kTileSize - h * 0.5;
    std::tie(x, y) = ClampObjectPos(x, y, w, h);
    const int index = NewRectObject("rotating_board", x, y, w, h);
    Json& obj = ObjectAt(index);
    SetProperty(obj, "pivotX", "float", w * 0.5);
    SetProperty(obj, "pivotY", "float", h * 0.5);
    SetProperty(obj, "angle", "float", initial_angle);
    SetProperty(obj, "speed", "float", kDefaultRotatingBoardSpeed);
    SetProperty(obj, "direction", "string", "ccw");
    return index;
}

bool MapDocument::DeleteObject(int index) {
    if (index < 0 || index >= ObjectCount()) {
        return false;
    }
    Json& objects = Objects();
    objects.erase(objects.begin() + index);
    return true;
}

void MapDocument::DeleteObjects(std::vector<int> indices) {
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
        DeleteObject(*it);
    }
}

std::pair<double, double> MapDocument::DuplicateOffset(const Json& source) const {
    const double x = JsonNumber(source.contains("x") ? source.at("x") : Json(), 0.0);
    const double y = JsonNumber(source.contains("y") ? source.at("y") : Json(), 0.0);
    const double w = JsonNumber(source.contains("width") ? source.at("width") : Json(), 0.0);
    const double h = JsonNumber(source.contains("height") ? source.at("height") : Json(), 0.0);
    static const std::pair<double, double> kCandidates[] = {
        {kTileSize, -kTileSize},  {-kTileSize, -kTileSize}, {kTileSize, kTileSize},
        {-kTileSize, kTileSize},  {2.0 * kTileSize, 0.0},    {-2.0 * kTileSize, 0.0},
        {0.0, -2.0 * kTileSize},  {0.0, 2.0 * kTileSize},    {kTileSize, 0.0},
        {-kTileSize, 0.0},        {0.0, -kTileSize},         {0.0, kTileSize},
    };
    bool has_fallback = false;
    std::pair<double, double> fallback{0.0, 0.0};
    for (const auto& [dx, dy] : kCandidates) {
        const double nx = std::max(0.0, std::min(x + dx, std::max(0.0, PixelWidth() - w)));
        const double ny = std::max(0.0, std::min(y + dy, std::max(0.0, PixelHeight() - h)));
        const std::pair<double, double> offset{nx - x, ny - y};
        Json probe = source;
        probe["x"] = nx;
        probe["y"] = ny;
        if (FindBoundPlatform(*this, probe) < 0) {
            return offset;
        }
        if (!has_fallback) {
            fallback = offset;
            has_fallback = true;
        }
    }
    return has_fallback ? fallback : kCandidates[0];
}

std::vector<int> MapDocument::DuplicateObject(int index) {
    if (index < 0 || index >= ObjectCount()) {
        throw MapError("只能复制特殊地形、移动平台或旋转板");
    }
    const ObjectKind kind = ClassifyObject(ObjectAt(index));
    if (!IsSpecialKind(kind) && !IsKinematicKind(kind)) {
        throw MapError("只能复制特殊地形、移动平台或旋转板");
    }
    std::vector<int> source_indices = {index};
    std::optional<int> new_pair_id;
    if (kind == ObjectKind::Wormhole) {
        const int partner = WormholePartner(index);
        if (partner < 0) {
            throw MapError("虫洞必须成对后才能复制");
        }
        source_indices = {index, partner};
        new_pair_id = NextWormholePairId();
    }
    std::vector<int> clones;
    for (int source_index : source_indices) {
        const Json source = ObjectAt(source_index); // 深拷贝，后续 push_back 不影响
        const auto [dx, dy] = DuplicateOffset(source);
        Json clone = source;
        clone["id"] = AllocObjectId();
        clone["x"] = JsonNumber(source.contains("x") ? source.at("x") : Json(), 0.0) + dx;
        clone["y"] = JsonNumber(source.contains("y") ? source.at("y") : Json(), 0.0) + dy;
        if (new_pair_id.has_value()) {
            SetWormholePairId(clone, *new_pair_id);
        }
        Objects().push_back(std::move(clone));
        clones.push_back(ObjectCount() - 1);
    }
    return clones;
}

} // namespace sf::maped
