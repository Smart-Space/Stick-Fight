#include "ui/editor.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "platform/win_util.h"
#include "ui/theme.h"

namespace sf::maped {

namespace {

ImVec4 Color4(ImU32 color) {
    return ImGui::ColorConvertU32ToFloat4(color);
}

std::string TrimSpaces(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    auto is_space = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
    };
    while (begin < end && is_space(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && is_space(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

bool ParseDoubleValue(const std::string& text, double& out) {
    const std::string trimmed = TrimSpaces(text);
    if (trimmed.empty()) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(trimmed.c_str(), &end);
    if (end == trimmed.c_str() || *end != '\0') {
        return false;
    }
    out = value;
    return true;
}

double Round4(double value) {
    return std::round(value * 10000.0) / 10000.0;
}

std::string ObjIdText(const Json& obj) {
    auto it = obj.find("id");
    if (it == obj.end()) {
        return "?";
    }
    if (it->is_number_integer() || it->is_number_unsigned()) {
        return std::to_string(it->get<long long>());
    }
    if (it->is_number_float()) {
        return FormatNumber(it->get<double>());
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    return "?";
}

double ObjNumber(const Json& obj, const char* key, double fallback) {
    auto it = obj.find(key);
    return it != obj.end() ? JsonNumber(*it, fallback) : fallback;
}

} // namespace

// ---------------------------------------------------------------------------
// 对象标签与绑定辅助
// ---------------------------------------------------------------------------

int EditorApp::BoundPlatformIndex(int object_index) const {
    if (object_index < 0 || object_index >= doc_.ObjectCount()) {
        return -1;
    }
    return FindBoundPlatform(doc_, doc_.ObjectAt(object_index));
}

std::vector<int> EditorApp::BoundSpecials(int platform_index) const {
    std::vector<int> bound;
    const int count = doc_.ObjectCount();
    for (int i = 0; i < count; ++i) {
        const Json& obj = doc_.ObjectAt(i);
        if (IsSpecialKind(ClassifyObject(obj)) && FindBoundPlatform(doc_, obj) == platform_index) {
            bound.push_back(i);
        }
    }
    return bound;
}

std::string EditorApp::ObjectLabel(int index) const {
    if (index < 0 || index >= doc_.ObjectCount()) {
        return {};
    }
    const Json& obj = doc_.ObjectAt(index);
    const ObjectKind kind = ClassifyObject(obj);
    const double x = ObjNumber(obj, "x", 0.0);
    const double y = ObjNumber(obj, "y", 0.0);
    std::string orient;
    if (IsSpecialKind(kind) || kind == ObjectKind::MovingPlatform) {
        orient = FacingToChinese(ObjectFacing(obj, kind));
    }
    auto binding_suffix = [&]() -> std::string {
        const int platform = BoundPlatformIndex(index);
        if (platform < 0) {
            return {};
        }
        return " [绑定 移动平台#" + ObjIdText(doc_.ObjectAt(platform)) + "]";
    };

    switch (kind) {
    case ObjectKind::Spawn: {
        const int spawn_index = ParseSpawnIndex(obj);
        return "spawn" + (spawn_index >= 0 ? std::to_string(spawn_index + 1) : std::string("?")) + "  (" +
               FormatNumber(x) + ", " + FormatNumber(y) + ")";
    }
    case ObjectKind::Spring:
        return "弹簧[" + orient + "] (" + FormatNumber(x) + ", " + FormatNumber(y) + ") P=" +
               FormatNumber(PropertyNumber(obj, "power", kDefaultSpringPower)) + binding_suffix();
    case ObjectKind::Spike:
        return "尖刺[" + orient + "] (" + FormatNumber(x) + ", " + FormatNumber(y) + ") D=" +
               FormatNumber(PropertyNumber(obj, "damage", kDefaultSpikeDamage)) + binding_suffix();
    case ObjectKind::AccelLane:
        return "加速通道[" + orient + "] (" + FormatNumber(x) + ", " + FormatNumber(y) + ") A=" +
               FormatNumber(PropertyNumberAny(obj, {"accel", "acceleration", "power", "strength"},
                                             kDefaultAccelPower)) +
               binding_suffix();
    case ObjectKind::Wormhole:
        return "虫洞对#" + std::to_string(WormholePairId(obj)) + "[" + orient + "] (" + FormatNumber(x) +
               ", " + FormatNumber(y) + ")" + binding_suffix();
    case ObjectKind::RotatingBoard: {
        const Pivot pivot = RotatingBoardPivot(obj);
        const char* arrow = RotatingBoardDirection(obj) == "ccw" ? "CCW" : "CW";
        return std::string("旋转板[") + arrow + "] (" + FormatNumber(x) + ", " + FormatNumber(y) + ") " +
               FormatNumber(RotatingBoardAngle(obj)) + "° " + FormatNumber(RotatingBoardSpeed(obj)) +
               "°/s 轴心+(" + FormatNumber(pivot.x) + ", " + FormatNumber(pivot.y) + ")";
    }
    case ObjectKind::MovingPlatform: {
        const double dx = PropertyNumber(obj, "dx", 0.0);
        const double dy = PropertyNumber(obj, "dy", 0.0);
        const std::size_t bound_count = BoundSpecials(index).size();
        std::string bound_text = bound_count != 0 ? " [绑定地形 " + std::to_string(bound_count) + "]" : "";
        return "移动平台#" + ObjIdText(obj) + "[" + orient + "] (" + FormatNumber(x) + ", " +
               FormatNumber(y) + ") d=(" + FormatNumber(dx) + ", " + FormatNumber(dy) + ")" + bound_text;
    }
    case ObjectKind::Unknown:
    default: {
        std::string name;
        auto it = obj.find("name");
        if (it != obj.end() && it->is_string()) {
            name = it->get<std::string>();
        }
        if (name.empty()) {
            name = "(未命名)";
        }
        return "未知: " + name;
    }
    }
}

// ---------------------------------------------------------------------------
// 属性字段
// ---------------------------------------------------------------------------

EditorApp::PropField* EditorApp::FindField(const std::string& key) {
    for (auto& field : prop_fields_) {
        if (field.key == key) {
            return &field;
        }
    }
    return nullptr;
}

void EditorApp::SetFieldValue(const std::string& key, const std::string& value) {
    PropField* field = FindField(key);
    if (field == nullptr) {
        return;
    }
    const std::size_t n = std::min(value.size(), sizeof(field->buffer) - 1);
    std::memcpy(field->buffer, value.data(), n);
    field->buffer[n] = '\0';
}

std::string EditorApp::GetFieldValue(const std::string& key) const {
    for (const auto& field : prop_fields_) {
        if (field.key == key) {
            return std::string(field.buffer);
        }
    }
    return {};
}

void EditorApp::RebuildProperties() {
    prop_fields_.clear();
    prop_kind_ = ObjectKind::Unknown;
    if (selected_ < 0 || selected_ >= doc_.ObjectCount()) {
        selected_ = -1;
        return;
    }
    const Json& obj = doc_.ObjectAt(selected_);
    const ObjectKind kind = ClassifyObject(obj);
    prop_kind_ = kind;
    if (kind == ObjectKind::Unknown) {
        return;
    }
    auto add = [this](const char* key, const char* label) {
        PropField field;
        field.key = key;
        field.label = label;
        prop_fields_.push_back(std::move(field));
    };
    if (kind == ObjectKind::Spawn) {
        add("spawn_index", "出生点编号 (1..4)");
        add("x", "X (px)");
        add("y", "Y (px)");
    } else if (kind == ObjectKind::Spring) {
        add("x", "X (px)");
        add("y", "Y (px)");
        add("width", "宽 (px)");
        add("height", "高 (px)");
        add("orientation", "朝向 orientation (up/down/left/right)");
        add("dx", "方向 dx (Tiled)");
        add("dy", "方向 dy (Tiled, 下为正)");
        add("power", "弹射速度 power");
    } else if (kind == ObjectKind::Spike) {
        add("x", "X (px)");
        add("y", "Y (px)");
        add("width", "宽 (px)");
        add("height", "高 (px)");
        add("orientation", "朝向 orientation (up/down/left/right)");
        add("dx", "尖端方向 dx (Tiled)");
        add("dy", "尖端方向 dy (Tiled, 下为正)");
        add("damage", "伤害 damage");
    } else if (kind == ObjectKind::AccelLane) {
        add("x", "X (px)");
        add("y", "Y (px)");
        add("width", "宽 (px)");
        add("height", "高 (px)");
        add("orientation", "朝向 orientation (up/down/left/right)");
        add("dx", "风向 dx (Tiled)");
        add("dy", "风向 dy (Tiled, 下为正)");
        add("accel", "加速度 accel (px/s²)");
        add("maxSpeed", "最高速度 maxSpeed (px/s)");
    } else if (kind == ObjectKind::Wormhole) {
        add("x", "X (px)");
        add("y", "Y (px)");
        add("width", "宽 (px)");
        add("height", "高 (px)");
        add("orientation", "摆放 orientation (up/down/left/right)");
    } else if (kind == ObjectKind::RotatingBoard) {
        add("x", "X (px)");
        add("y", "Y (px)");
        add("width", "宽 (px)");
        add("height", "高 (px)");
        add("pivotX", "轴心 X（相对左上角, px）");
        add("pivotY", "轴心 Y（相对左上角, px）");
        add("angle", "初始角度 angle (°, 逆时针为正)");
        add("speed", "角速度 speed (°/s, 绝对值)");
        add("direction", "旋转方向 direction (cw/ccw)");
    } else { // moving_platform
        add("x", "X (px)");
        add("y", "Y (px)");
        add("width", "宽 (px)");
        add("height", "高 (px)");
        add("orientation", "朝向 orientation (up/down/left/right)");
        add("dx", "水平偏移 dx (px)");
        add("dy", "垂直偏移 dy (px, 下为正)");
        add("speed", "速度 speed (px/s)");
        add("phase", "初始相位 phase (0..1)");
    }
    LoadPropertyValues();
}

void EditorApp::LoadPropertyValues() {
    if (selected_ < 0 || selected_ >= doc_.ObjectCount() || prop_fields_.empty()) {
        return;
    }
    const Json& obj = doc_.ObjectAt(selected_);
    const ObjectKind kind = prop_kind_;
    if (kind == ObjectKind::Spawn) {
        const int index = ParseSpawnIndex(obj);
        SetFieldValue("spawn_index", std::to_string(index >= 0 ? index + 1 : 1));
    }
    SetFieldValue("x", FormatNumber(ObjNumber(obj, "x", 0.0)));
    SetFieldValue("y", FormatNumber(ObjNumber(obj, "y", 0.0)));
    if (kind == ObjectKind::Spring || kind == ObjectKind::Spike || kind == ObjectKind::MovingPlatform ||
        kind == ObjectKind::RotatingBoard || kind == ObjectKind::AccelLane || kind == ObjectKind::Wormhole) {
        const bool vertical_axis = ObjectVerticalAxis(obj, kind);
        double default_w = 0.0;
        double default_h = 0.0;
        if (kind == ObjectKind::RotatingBoard) {
            default_w = vertical_axis ? kDefaultRotatingBoardH : kDefaultRotatingBoardW;
            default_h = vertical_axis ? kDefaultRotatingBoardW : kDefaultRotatingBoardH;
        } else if (kind == ObjectKind::MovingPlatform) {
            default_w = vertical_axis ? kDefaultPlatformH : kDefaultPlatformW;
            default_h = vertical_axis ? kDefaultPlatformW : kDefaultPlatformH;
        } else if (kind == ObjectKind::AccelLane) {
            default_w = vertical_axis ? kDefaultAccelLaneThickness : kDefaultAccelLaneLength;
            default_h = vertical_axis ? kDefaultAccelLaneLength : kDefaultAccelLaneThickness;
        } else if (kind == ObjectKind::Wormhole) {
            default_w = vertical_axis ? kDefaultWormholeH : kDefaultWormholeW;
            default_h = vertical_axis ? kDefaultWormholeW : kDefaultWormholeH;
        } else if (kind == ObjectKind::Spring) {
            default_w = vertical_axis ? kDefaultSpecialThickness : static_cast<double>(kTileSize);
            default_h = vertical_axis ? static_cast<double>(kTileSize) : kDefaultSpringH;
        } else { // spike
            default_w = vertical_axis ? kDefaultSpecialThickness : static_cast<double>(kTileSize);
            default_h = vertical_axis ? static_cast<double>(kTileSize) : kDefaultSpikeH;
        }
        SetFieldValue("width", FormatNumber(ObjNumber(obj, "width", default_w), default_w));
        SetFieldValue("height", FormatNumber(ObjNumber(obj, "height", default_h), default_h));
    }
    if (IsSpecialKind(kind) || kind == ObjectKind::MovingPlatform) {
        SetFieldValue("orientation", FacingToEnglish(ObjectFacing(obj, kind)));
    }
    if (kind == ObjectKind::Spring || kind == ObjectKind::Spike || kind == ObjectKind::AccelLane) {
        const Vec2 dir = ObjectDirectionTiled(obj, kind);
        SetFieldValue("dx", FormatNumber(dir.x));
        SetFieldValue("dy", FormatNumber(dir.y));
    }
    if (kind == ObjectKind::Spring) {
        SetFieldValue("power", FormatNumber(PropertyNumber(obj, "power", kDefaultSpringPower)));
    } else if (kind == ObjectKind::Spike) {
        SetFieldValue("damage", FormatNumber(PropertyNumber(obj, "damage", kDefaultSpikeDamage)));
    } else if (kind == ObjectKind::AccelLane) {
        SetFieldValue("accel", FormatNumber(PropertyNumberAny(obj, {"accel", "acceleration", "power", "strength"},
                                                             kDefaultAccelPower)));
        SetFieldValue("maxSpeed", FormatNumber(PropertyNumberAny(obj, {"maxSpeed", "maxvelocity", "speedlimit"},
                                                               kDefaultAccelMaxSpeed)));
    } else if (kind == ObjectKind::MovingPlatform) {
        SetFieldValue("dx", FormatNumber(PropertyNumber(obj, "dx", 0.0)));
        SetFieldValue("dy", FormatNumber(PropertyNumber(obj, "dy", 0.0)));
        SetFieldValue("speed", FormatNumber(PropertyNumber(obj, "speed", kDefaultPlatformSpeed)));
        SetFieldValue("phase", FormatNumber(PropertyNumber(obj, "phase", 0.0)));
    } else if (kind == ObjectKind::RotatingBoard) {
        const Pivot pivot = RotatingBoardPivot(obj);
        SetFieldValue("pivotX", FormatNumber(pivot.x));
        SetFieldValue("pivotY", FormatNumber(pivot.y));
        SetFieldValue("angle", FormatNumber(RotatingBoardAngle(obj)));
        SetFieldValue("speed", FormatNumber(RotatingBoardSpeed(obj)));
        SetFieldValue("direction", RotatingBoardDirection(obj));
    }
}

void EditorApp::PropError(const std::string& message) {
    LoadPropertyValues();
    SetStatus("属性无效：" + message);
}

void EditorApp::AfterPropertyChange(const std::string& message) {
    SetDirty(true);
    RebuildProperties();
    SetStatus(message);
}

void EditorApp::CommitField(const std::string& key) {
    if (selected_ < 0 || selected_ >= doc_.ObjectCount() || FindField(key) == nullptr) {
        return;
    }
    if (prop_kind_ == ObjectKind::Unknown) {
        return;
    }
    const ObjectKind kind = prop_kind_;
    const std::string raw = TrimSpaces(GetFieldValue(key));
    Json& obj = doc_.ObjectAt(selected_);

    if (key == "orientation") {
        std::optional<Facing> facing = NormalizeFacing(raw);
        if (!facing.has_value()) {
            if (const auto legacy_axis = NormalizeOrientation(raw)) {
                facing = DefaultFacingForAxis(kind, *legacy_axis);
            }
        }
        if (!facing.has_value()) {
            PropError("朝向必须是 up/down/left/right（或 上/下/左/右）");
            return;
        }
        const Facing new_facing = *facing;
        const Facing old_facing = ObjectFacing(obj, kind);
        const auto old_stored = NormalizeFacing(PropertyString(obj, "orientation", ""));
        if (new_facing == old_facing && old_stored.has_value() && *old_stored == new_facing) {
            LoadPropertyValues();
            return;
        }
        PushUndo();
        const bool old_vertical = ObjectVerticalAxis(obj, kind);
        const bool new_vertical = FacingAxisVertical(kind, new_facing);
        const double w = ObjNumber(obj, "width", 0.0);
        const double h = ObjNumber(obj, "height", 0.0);
        const double x = ObjNumber(obj, "x", 0.0);
        const double y = ObjNumber(obj, "y", 0.0);
        if (old_vertical != new_vertical && w > 0.0 && h > 0.0) {
            const double cx = x + w * 0.5;
            const double cy = y + h * 0.5;
            obj["width"] = h;
            obj["height"] = w;
            obj["x"] = cx - h * 0.5;
            obj["y"] = cy - w * 0.5;
        }
        SetProperty(obj, "orientation", "string", std::string(FacingToEnglish(new_facing)));
        if (kind == ObjectKind::Spring || kind == ObjectKind::Spike || kind == ObjectKind::AccelLane) {
            const Vec2 dir = DefaultDirectionTiled(kind, FacingToEnglish(new_facing));
            SetProperty(obj, "dx", "float", dir.x);
            SetProperty(obj, "dy", "float", dir.y);
        }
        AfterPropertyChange(std::string("已更新朝向为 ") + FacingToChinese(new_facing) + " (" +
                            FacingToEnglish(new_facing) + ")");
        return;
    }

    if (key == "direction") {
        const auto direction = NormalizeRotationDirection(raw);
        if (!direction.has_value()) {
            PropError("旋转方向必须是 cw / ccw（顺时针 / 逆时针）");
            return;
        }
        const double speed =
            PropertyNumberAny(obj, {"speed", "angularspeed"}, kDefaultRotatingBoardSpeed);
        if (RotatingBoardDirection(obj) == *direction && speed >= 0.0 &&
            FindProperty(obj, "direction") != nullptr) {
            LoadPropertyValues();
            return;
        }
        PushUndo();
        SetProperty(obj, "direction", "string", *direction);
        if (speed < 0.0) {
            SetProperty(obj, "speed", "float", std::abs(speed));
        }
        AfterPropertyChange(std::string("已更新旋转方向为 ") +
                            (*direction == "ccw" ? "逆时针" : "顺时针") + " (" + *direction + ")");
        return;
    }

    double value = 0.0;
    {
        const std::string trimmed = raw;
        if (trimmed.empty()) {
            PropError(key + " 必须是数字");
            return;
        }
        if (!ParseDoubleValue(trimmed, value)) {
            PropError(key + " 必须是数字");
            return;
        }
        if (!std::isfinite(value)) {
            PropError(key + " 必须是有限数值");
            return;
        }
    }

    if (kind == ObjectKind::Spawn) {
        if (key == "spawn_index") {
            const int index = static_cast<int>(std::llround(value));
            if (std::abs(value - index) > 1e-6 || index < 1 || index > 4) {
                PropError("出生点编号必须是 1..4 的整数");
                return;
            }
            const int current = ParseSpawnIndex(obj) + 1;
            if (index == current) {
                LoadPropertyValues();
                return;
            }
            const int total = doc_.ObjectCount();
            for (int i = 0; i < total; ++i) {
                if (i == selected_) {
                    continue;
                }
                const Json& other = doc_.ObjectAt(i);
                if (ClassifyObject(other) == ObjectKind::Spawn && ParseSpawnIndex(other) == index - 1) {
                    PropError("spawn" + std::to_string(index) + " 已存在，请先修改或删除另一个出生点");
                    return;
                }
            }
            PushUndo();
            obj["name"] = "spawn" + std::to_string(index);
            obj["point"] = true;
            obj["width"] = 0;
            obj["height"] = 0;
            RemoveProperties(obj, {"index", "actor", "player", "spawn"});
            AfterPropertyChange("已更新为 spawn" + std::to_string(index));
            return;
        }
        if (key != "x" && key != "y") {
            return;
        }
        const double old = ObjNumber(obj, key.c_str(), 0.0);
        if (std::abs(value - old) < 1e-6) {
            LoadPropertyValues();
            return;
        }
        PushUndo();
        obj[key] = value;
        AfterPropertyChange("已更新 " + key + " = " + FormatNumber(value));
        return;
    }

    if (key == "x" || key == "y") {
        const double old = ObjNumber(obj, key.c_str(), 0.0);
        if (std::abs(value - old) < 1e-6) {
            LoadPropertyValues();
            return;
        }
        PushUndo();
        obj[key] = value;
        AfterPropertyChange("已更新 " + key + " = " + FormatNumber(value));
        return;
    }

    if (key == "width" || key == "height") {
        if (value <= 0.0) {
            PropError("宽和高必须大于 0");
            return;
        }
        const double old = ObjNumber(obj, key.c_str(), 0.0);
        if (std::abs(value - old) < 1e-6) {
            LoadPropertyValues();
            return;
        }
        PushUndo();
        obj[key] = value;
        AfterPropertyChange("已更新 " + key + " = " + FormatNumber(value));
        return;
    }

    if ((kind == ObjectKind::Spring || kind == ObjectKind::Spike || kind == ObjectKind::AccelLane) &&
        (key == "dx" || key == "dy")) {
        Vec2 dir = ObjectDirectionTiled(obj, kind);
        if (key == "dx") {
            dir.x = value;
        } else {
            dir.y = value;
        }
        if (std::abs(dir.x) < 1e-6 && std::abs(dir.y) < 1e-6) {
            PropError("方向 dx/dy 不能同时为 0");
            return;
        }
        const double rounded_dx = Round4(dir.x);
        const double rounded_dy = Round4(dir.y);
        const Vec2 old_dir = ObjectDirectionTiled(obj, kind);
        if (std::abs(rounded_dx - old_dir.x) < 1e-6 && std::abs(rounded_dy - old_dir.y) < 1e-6) {
            LoadPropertyValues();
            return;
        }
        PushUndo();
        SetProperty(obj, "dx", "float", rounded_dx);
        SetProperty(obj, "dy", "float", rounded_dy);
        AfterPropertyChange("已更新方向 dx=" + FormatNumber(rounded_dx) + ", dy=" + FormatNumber(rounded_dy));
        return;
    }

    if (kind == ObjectKind::Spring) {
        if (key != "power") {
            return;
        }
        if (value <= 0.0) {
            PropError("弹射速度必须大于 0");
            return;
        }
        const double rounded = Round4(value);
        const double old = PropertyNumber(obj, "power", kDefaultSpringPower);
        if (std::abs(rounded - old) < 1e-6) {
            LoadPropertyValues();
            return;
        }
        PushUndo();
        SetProperty(obj, "power", "float", rounded);
        AfterPropertyChange("已更新 power = " + FormatNumber(rounded));
        return;
    }

    if (kind == ObjectKind::Spike) {
        if (key != "damage") {
            return;
        }
        const int damage = static_cast<int>(std::llround(value));
        if (std::abs(value - damage) > 1e-6) {
            PropError("伤害必须是整数");
            return;
        }
        if (damage < 0 || damage > 100) {
            PropError("伤害必须在 0..100 之间（与模拟层上限一致）");
            return;
        }
        const int old = static_cast<int>(std::llround(PropertyNumber(obj, "damage", kDefaultSpikeDamage)));
        if (damage == old) {
            LoadPropertyValues();
            return;
        }
        PushUndo();
        SetProperty(obj, "damage", "int", damage);
        AfterPropertyChange("已更新 damage = " + std::to_string(damage));
        return;
    }

    if (kind == ObjectKind::AccelLane) {
        if (key == "accel") {
            if (value <= 0.0) {
                PropError("加速度 accel 必须大于 0");
                return;
            }
            const double rounded = Round4(value);
            const double old = PropertyNumberAny(obj, {"accel", "acceleration", "power", "strength"},
                                                 kDefaultAccelPower);
            if (std::abs(rounded - old) < 1e-6) {
                LoadPropertyValues();
                return;
            }
            PushUndo();
            SetProperty(obj, "accel", "float", rounded);
            AfterPropertyChange("已更新 accel = " + FormatNumber(rounded));
            return;
        }
        if (key == "maxSpeed") {
            if (value < 0.0) {
                PropError("最高速度 maxSpeed 不能为负数");
                return;
            }
            const double rounded = Round4(value);
            const double old = PropertyNumberAny(obj, {"maxSpeed", "maxvelocity", "speedlimit"},
                                                 kDefaultAccelMaxSpeed);
            if (std::abs(rounded - old) < 1e-6) {
                LoadPropertyValues();
                return;
            }
            PushUndo();
            SetProperty(obj, "maxSpeed", "float", rounded);
            AfterPropertyChange("已更新 maxSpeed = " + FormatNumber(rounded));
            return;
        }
        return;
    }

    if (kind == ObjectKind::RotatingBoard) {
        if (key == "pivotX" || key == "pivotY" || key == "angle") {
            const double rounded = Round4(value);
            double old = 0.0;
            if (key == "angle") {
                old = RotatingBoardAngle(obj);
            } else {
                const Pivot pivot = RotatingBoardPivot(obj);
                old = key == "pivotX" ? pivot.x : pivot.y;
            }
            if (std::abs(rounded - old) < 1e-6) {
                LoadPropertyValues();
                return;
            }
            PushUndo();
            SetProperty(obj, key, "float", rounded);
            AfterPropertyChange("已更新 " + key + " = " + FormatNumber(rounded));
            return;
        }
        if (key == "speed") {
            const double magnitude = std::abs(value);
            if (magnitude > 720.0) {
                PropError("角速度绝对值不能超过 720°/s（与模拟层上限一致）");
                return;
            }
            const double rounded = Round4(magnitude);
            const double old = RotatingBoardSpeed(obj);
            const std::string old_direction = RotatingBoardDirection(obj);
            const std::string new_direction = value < 0.0 ? "cw" : old_direction;
            if (std::abs(rounded - old) < 1e-6 && new_direction == old_direction) {
                LoadPropertyValues();
                return;
            }
            PushUndo();
            SetProperty(obj, "speed", "float", rounded);
            if (new_direction != old_direction || FindProperty(obj, "direction") == nullptr) {
                SetProperty(obj, "direction", "string", new_direction);
            }
            AfterPropertyChange("已更新 speed = " + FormatNumber(rounded) + "°/s");
            return;
        }
        return;
    }

    if (kind == ObjectKind::Wormhole) {
        return;
    }

    if (kind == ObjectKind::MovingPlatform) {
        if (key == "dx" || key == "dy") {
            const double rounded = Round4(value);
            const double old = PropertyNumber(obj, key.c_str(), 0.0);
            if (std::abs(rounded - old) < 1e-6) {
                LoadPropertyValues();
                return;
            }
            PushUndo();
            SetProperty(obj, key, "float", rounded);
            AfterPropertyChange("已更新 " + key + " = " + FormatNumber(rounded));
            return;
        }
        if (key == "speed") {
            if (value < 0.0) {
                PropError("速度不能为负数");
                return;
            }
            const double rounded = Round4(value);
            const double old = PropertyNumber(obj, "speed", kDefaultPlatformSpeed);
            if (std::abs(rounded - old) < 1e-6) {
                LoadPropertyValues();
                return;
            }
            PushUndo();
            SetProperty(obj, "speed", "float", rounded);
            AfterPropertyChange("已更新 speed = " + FormatNumber(rounded));
            return;
        }
        if (key == "phase") {
            if (value < 0.0 || value > 1.0) {
                PropError("初始相位必须在 0..1 之间");
                return;
            }
            const double rounded = Round4(value);
            const double old = PropertyNumber(obj, "phase", 0.0);
            if (std::abs(rounded - old) < 1e-6) {
                LoadPropertyValues();
                return;
            }
            PushUndo();
            SetProperty(obj, "phase", "float", rounded);
            AfterPropertyChange("已更新 phase = " + FormatNumber(rounded));
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// 复制 / 删除
// ---------------------------------------------------------------------------

void EditorApp::DuplicateSelected() {
    if (selected_ < 0 || selected_ >= doc_.ObjectCount()) {
        SetStatus("请先选中要复制的对象");
        return;
    }
    const ObjectKind kind = ClassifyObject(doc_.ObjectAt(selected_));
    if (!IsSpecialKind(kind) && !IsKinematicKind(kind)) {
        SetStatus("只能复制特殊地形（弹簧/尖刺/加速通道/虫洞）、移动平台或旋转板");
        return;
    }
    const int extra = kind == ObjectKind::Wormhole ? 2 : 1;
    if (doc_.CountEntities() + extra > kMaxMapEntities) {
        ShowWarning("对象过多", "地图实体数量上限 " + std::to_string(kMaxMapEntities) + " 个。");
        return;
    }
    PushUndo();
    std::vector<int> clones;
    try {
        clones = doc_.DuplicateObject(selected_);
    } catch (const MapError& e) {
        undo_stack_.pop_back();
        RebuildProperties();
        ShowError("复制失败", e.what());
        SetStatus(std::string("复制失败：") + e.what());
        return;
    }
    SetDirty(true);
    selected_ = clones[0];
    RefreshAll();
    std::string label;
    if (kind == ObjectKind::Wormhole) {
        label = "虫洞对";
    } else if (kind == ObjectKind::MovingPlatform) {
        label = "移动平台";
    } else if (kind == ObjectKind::RotatingBoard) {
        label = "旋转板";
    } else {
        label = "特殊地形";
    }
    std::string suffix;
    if (kind == ObjectKind::MovingPlatform) {
        suffix = "（不复制绑定在其上的特殊地形）";
    } else if (kind == ObjectKind::RotatingBoard) {
        suffix.clear();
    } else {
        bool still_bound = false;
        for (int clone : clones) {
            if (BoundPlatformIndex(clone) >= 0) {
                still_bound = true;
                break;
            }
        }
        suffix = still_bound ? "（当前位置有限，副本可能仍贴合平台）" : "（不继承移动平台绑定）";
    }
    SetStatus("已复制" + label + "：" + ObjectLabel(clones[0]) + suffix);
}

void EditorApp::DeleteSelected() {
    if (selected_ < 0 || selected_ >= doc_.ObjectCount()) {
        return;
    }
    const ObjectKind kind = ClassifyObject(doc_.ObjectAt(selected_));
    const int partner = kind == ObjectKind::Wormhole ? doc_.WormholePartner(selected_) : -1;
    PushUndo();
    std::vector<int> indices;
    indices.push_back(selected_);
    if (partner >= 0) {
        indices.push_back(partner);
    }
    doc_.DeleteObjects(std::move(indices));
    selected_ = -1;
    SetDirty(true);
    RefreshAll();
    SetStatus(partner >= 0 ? "已删除虫洞对" : "已删除对象");
}

// ---------------------------------------------------------------------------
// 右侧面板
// ---------------------------------------------------------------------------

void EditorApp::DrawRightPanel() {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10.0f), S(8.0f)));
    ImGui::BeginChild("##right_panel", ImVec2(S(320.0f), 0.0f), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_None);

    ImGui::PushFont(UiBoldFont(), 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, Color4(theme::kText));
    ImGui::SeparatorText("对象列表");
    ImGui::PopStyleColor();
    ImGui::PopFont();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(6.0f), S(4.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##object_list", ImVec2(0.0f, S(238.0f)), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_None);
    const int object_count = doc_.ObjectCount();
    if (object_count == 0) {
        ImGui::TextColored(Color4(theme::kMuted), "（空）");
    }
    const float row_h = S(24.0f);
    for (int i = 0; i < object_count; ++i) {
        const std::string label = ObjectLabel(i);
        const bool is_selected = (i == selected_);
        ImGui::PushID(i);
        if (ImGui::Selectable(label.c_str(), is_selected, ImGuiSelectableFlags_None, ImVec2(0.0f, row_h))) {
            SelectObject(i, false);
        }
        if (ImGui::IsItemHovered() && ImGui::CalcTextSize(label.c_str()).x > ImGui::GetContentRegionAvail().x) {
            ImGui::SetTooltip("%s", label.c_str());
        }
        if (is_selected && scroll_to_selected_) {
            ImGui::SetScrollHereY(0.5f);
            scroll_to_selected_ = false;
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);

    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float button_w = std::max(S(60.0f), (ImGui::GetContentRegionAvail().x - spacing) * 0.5f);
    if (ImGui::Button("复制 (Ctrl+D)", ImVec2(button_w, 0.0f))) {
        DuplicateSelected();
    }
    ImGui::SameLine();
    if (ImGui::Button("删除 (Del)", ImVec2(button_w, 0.0f))) {
        DeleteSelected();
    }

    ImGui::PushFont(UiBoldFont(), 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, Color4(theme::kText));
    ImGui::SeparatorText("选中对象属性");
    ImGui::PopStyleColor();
    ImGui::PopFont();

    if (selected_ < 0 || selected_ >= doc_.ObjectCount()) {
        ImGui::TextColored(Color4(theme::kMuted), "尚未选中对象");
    } else if (prop_kind_ == ObjectKind::Unknown) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(Color4(theme::kMuted), "未知对象（保存时原样保留，可用删除按钮移除）");
        ImGui::PopTextWrapPos();
    } else {
        for (std::size_t i = 0; i < prop_fields_.size(); ++i) {
            const std::string key = prop_fields_[i].key;
            const std::string label = prop_fields_[i].label;
            ImGui::PushID(key.c_str());
            ImGui::TextColored(Color4(theme::kMuted), "%s", label.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            const bool enter =
                ImGui::InputText("##value", prop_fields_[i].buffer, sizeof(prop_fields_[i].buffer),
                                 ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::PopID();
            if (enter) {
                CommitField(key);
                break;
            }
            ImGui::Dummy(ImVec2(0.0f, S(1.0f)));
        }
        const Json& obj = doc_.ObjectAt(selected_);
        const ObjectKind kind = prop_kind_;
        if (IsSpecialKind(kind)) {
            const int platform = BoundPlatformIndex(selected_);
            const ImVec4 color = Color4(platform >= 0 ? theme::kBinding : theme::kMuted);
            if (platform >= 0) {
                const std::string text =
                    "绑定移动平台：#" + ObjIdText(doc_.ObjectAt(platform)) + "（随平台移动）";
                ImGui::TextColored(color, "%s", text.c_str());
            } else {
                ImGui::TextColored(color, "绑定移动平台：无（静止）");
            }
        }
        if (kind == ObjectKind::Wormhole) {
            const std::string text = "虫洞配对：对 #" + std::to_string(WormholePairId(obj)) +
                                     "（总是一对，删除其一将成对删除）";
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(Color4(theme::kBinding), "%s", text.c_str());
            ImGui::PopTextWrapPos();
        }
        if (kind == ObjectKind::RotatingBoard) {
            const std::string text =
                std::string("旋转方向：") + (RotatingBoardDirection(obj) == "ccw" ? "逆时针 (ccw)" : "顺时针 (cw)");
            ImGui::TextColored(Color4(theme::kRotatingBoardPivot), "%s", text.c_str());
        }
        if (kind == ObjectKind::MovingPlatform) {
            const std::vector<int> bound = BoundSpecials(selected_);
            if (!bound.empty()) {
                std::string ids;
                for (std::size_t i = 0; i < bound.size(); ++i) {
                    const Json& special = doc_.ObjectAt(bound[i]);
                    const ObjectKind special_kind = ClassifyObject(special);
                    const char* type_name = "虫洞";
                    if (special_kind == ObjectKind::Spring) {
                        type_name = "弹簧";
                    } else if (special_kind == ObjectKind::Spike) {
                        type_name = "尖刺";
                    } else if (special_kind == ObjectKind::AccelLane) {
                        type_name = "加速通道";
                    }
                    if (i != 0) {
                        ids += ", ";
                    }
                    ids += std::string(type_name) + "#" + ObjIdText(special);
                }
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(Color4(theme::kBinding), "已绑定特殊地形：%s", ids.c_str());
                ImGui::PopTextWrapPos();
            }
        }
        ImGui::Dummy(ImVec2(0.0f, S(2.0f)));
        ImGui::TextColored(Color4(theme::kMuted), "修改属性后按 Enter 确认");
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();
}

} // namespace sf::maped
