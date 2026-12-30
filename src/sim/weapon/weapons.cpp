#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "sim/types.h"
#include "sim/weapon/weapons.h"

namespace sf {

namespace {

using JsonW = nlohmann::json;
namespace fs = std::filesystem;

std::string Utf8FromPath(const fs::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path PathFromUtf8(const std::string& s) {
    const std::u8string u8(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u8);
}

void ApplyPendulumJson(const JsonW& j, WeaponTuning& t) {
    if (!j.is_object()) {
        throw std::runtime_error("'pendulum' must be an object");
    }
    t.length = j.value("length", t.length);
    t.weight = j.value("weight", t.weight);
    t.force = j.value("force", t.force);
    t.followStiffness = j.value("followStiffness", t.followStiffness);
    t.followDamping = j.value("followDamping", t.followDamping);
    t.aimFollowMul = j.value("aimFollowMul", t.aimFollowMul);
    t.gravityScale = j.value("gravityScale", t.gravityScale);
    t.accelCoupling = j.value("accelCoupling", t.accelCoupling);
    t.collisionRadius = j.value("collisionRadius", t.collisionRadius);
    t.restitution = j.value("restitution", t.restitution);
}

JsonW PendulumToJson(const WeaponTuning& t) {
    JsonW j;
    j["length"] = t.length;
    j["weight"] = t.weight;
    j["force"] = t.force;
    j["followStiffness"] = t.followStiffness;
    j["followDamping"] = t.followDamping;
    j["aimFollowMul"] = t.aimFollowMul;
    j["gravityScale"] = t.gravityScale;
    j["accelCoupling"] = t.accelCoupling;
    j["collisionRadius"] = t.collisionRadius;
    j["restitution"] = t.restitution;
    return j;
}

// 读取武器 JSON 中以秒为单位的冷却字段，换算为固定 tick；缺省时使用该武器类别的默认 tick。
int ParseCooldownTicks(const JsonW& item, const char* key, int fallbackTicks) {
    if (!item.contains(key)) {
        return fallbackTicks;
    }
    const auto& value = item.at(key);
    if (!value.is_number()) {
        throw std::runtime_error(std::string("'") + key + "' must be a number");
    }
    const float seconds = value.get<float>();
    if (!std::isfinite(seconds) || seconds < 0.0f || seconds > 3600.0f) {
        throw std::runtime_error(std::string("'") + key + "' out of range (0..3600 seconds)");
    }
    return static_cast<int>(
        std::lround(static_cast<double>(seconds) * static_cast<double>(TICK_RATE)));
}

WeaponClass ParseWeaponClass(const std::string& cls) {
    if (cls == "swing" || cls == "melee") {
        return WeaponClass::MeleeSwing;
    }
    if (cls == "projectile") {
        return WeaponClass::Projectile;
    }
    if (cls == "hitscan") {
        return WeaponClass::Hitscan;
    }
    throw std::runtime_error("unknown weapon class: " + cls);
}

std::optional<WeaponDef> ParseWeaponFile(const fs::path& filePath, const std::string& type) {
    std::ifstream file(filePath);
    if (!file) {
        throw std::runtime_error("cannot open " + Utf8FromPath(filePath));
    }
    const JsonW item = JsonW::parse(file);
    if (!item.is_object()) {
        throw std::runtime_error("weapon json root must be an object: " + Utf8FromPath(filePath));
    }

    // 跳过武器外观草图等非武器记录，只加载真正注册在武器目录里的武器数据。
    if (item.value("schema", std::string()) == "weapon-sketch/v1" || !item.contains("id")) {
        return std::nullopt;
    }

    WeaponDef def;
    def.id = item.at("id").get<std::string>();
    if (def.id.empty()) {
        throw std::runtime_error("weapon with empty id: " + Utf8FromPath(filePath));
    }
    def.name = item.value("name", def.id);
    def.type = type;
    def.sourcePath = Utf8FromPath(filePath);
    def.kind = WeaponKindFromId(def.id);
    def.cls = ParseWeaponClass(item.value("class", std::string("swing")));
    def.dmg = item.value("dmg", 0);
    def.range = item.value("range", 0.0f);
    def.arc = item.value("arc", 0.0f);
    def.windup = item.value("windup", 0);
    def.active = item.value("active", 0);
    def.recovery = item.value("recovery", 0);
    def.knock = item.value("knock", 0.0f);
    def.weight = item.value("weight", 1.0f);
    def.moveMul = item.value("moveMul", 1.0f);
    def.pierce = item.value("pierce", 0);

    if (item.contains("projectile")) {
        const auto& proj = item.at("projectile");
        def.projSpeed = proj.value("speed", 0.0f);
        def.projGravity = proj.value("gravity", 0.0f);
    }
    if (item.contains("pendulum")) {
        ApplyPendulumJson(item.at("pendulum"), def.pendulum);
    }

    // D9 武器技能：读取顶层 skills（最多两个小技能的触发概率/伤害）与 ultimate_dmg。
    if (item.contains("skills")) {
        const auto& skillsJson = item.at("skills");
        if (!skillsJson.is_array()) {
            throw std::runtime_error("'skills' must be an array for weapon: " + def.id);
        }
        for (const auto& skillJson : skillsJson) {
            if (def.weaponSkills.smallCount >= MAX_WEAPON_SMALL_SKILLS) {
                break; // 只读取配置池上限内的前两个小技能
            }
            if (!skillJson.is_object()) {
                throw std::runtime_error("weapon skill entry must be an object: " + def.id);
            }
            WeaponSkillDef skillDef;
            skillDef.probability = skillJson.value("probability", 0.0f); // 概率百分比
            skillDef.damage = skillJson.value("dmg", 0);                 // 技能伤害
            skillDef.altDamage = skillJson.value("alt_dmg", 0);          // 附加弹体伤害（可选）
            if (skillDef.probability < 0.0f || skillDef.probability > 100.0f) {
                throw std::runtime_error("weapon skill probability out of range: " + def.id);
            }
            if (skillDef.damage < 0 || skillDef.altDamage < 0) {
                throw std::runtime_error("weapon skill damage must be non-negative: " + def.id);
            }
            def.weaponSkills.small[def.weaponSkills.smallCount++] = skillDef;
        }
    }
    def.weaponSkills.ultimateDamage = item.value("ultimate_dmg", 0); // 大招（Space）伤害
    if (def.weaponSkills.ultimateDamage < 0) {
        throw std::runtime_error("weapon ultimate damage must be non-negative: " + def.id);
    }
    // D9 每把武器独立的技能冷却（秒 -> tick）：刀剑等各自在 JSON 中特例化配置。
    def.weaponSkills.skillCooldownTicks = ParseCooldownTicks(
        item, "skill_cooldown_sec", DEFAULT_WEAPON_SKILL_COOLDOWN_TICKS); // M 小技能冷却
    def.weaponSkills.ultimateCooldownTicks = ParseCooldownTicks(
        item, "ultimate_cooldown_sec", DEFAULT_WEAPON_ULTIMATE_COOLDOWN_TICKS); // Space 大招冷却

    if (def.windup < 0 || def.active <= 0 || def.recovery < 0) {
        throw std::runtime_error("invalid tick counts for weapon: " + def.id);
    }
    return def;
}

} // namespace

WeaponKind WeaponKindFromId(std::string_view id) {
    if (id == "katana") {
        return WeaponKind::Katana;
    }
    if (id == "lightsaber") {
        return WeaponKind::Lightsaber;
    }
    if (id == "ruyi_staff") {
        return WeaponKind::RuyiStaff;
    }
    if (id == "magic_wand") {
        return WeaponKind::MagicWand;
    }
    if (id == "throwing_knife") {
        return WeaponKind::ThrowingKnife;
    }
    if (id == "boomerang") {
        return WeaponKind::Boomerang;
    }
    if (id == "pistol") {
        return WeaponKind::Pistol;
    }
    if (id == "shield") {
        return WeaponKind::Shield;
    }
    if (id == "ak47") {
        return WeaponKind::AK47;
    }
    if (id == "laser") {
        return WeaponKind::Laser;
    }
    if (id == "hammer") {
        return WeaponKind::Hammer;
    }
    if (id == "meteor_hammer") {
        return WeaponKind::MeteorHammer;
    }
    if (id == "poison_jar") {
        return WeaponKind::PoisonJar;
    }
    if (id == "ice_cone") {
        return WeaponKind::IceCone;
    }
    if (id == "bow") {
        return WeaponKind::Bow;
    }
    if (id == "playing_card") {
        return WeaponKind::PlayingCard;
    }
    if (id == "brush") {
        return WeaponKind::Brush;
    }
    if (id == "magnet" || id == "u_magnet") {
        return WeaponKind::Magnet;
    }
    if (id == "shuriken") {
        return WeaponKind::Shuriken;
    }
    if (id == "bomb") {
        return WeaponKind::Bomb;
    }
    if (id == "trident") {
        return WeaponKind::Trident;
    }
    return WeaponKind::Generic;
}

const WeaponDef* WeaponDB::Find(std::string_view id) const {
    for (const WeaponDef& w : weapons) {
        if (std::string_view(w.id) == id) {
            return &w;
        }
    }
    return nullptr;
}

bool LoadWeaponsDir(const char* dirPath, WeaponDB& outDb, std::string* outErr) {
    try {
        if (dirPath == nullptr || dirPath[0] == '\0') {
            throw std::runtime_error("invalid weapons directory");
        }
        const fs::path root = PathFromUtf8(dirPath);
        std::error_code ec;
        if (!fs::exists(root, ec) || ec || !fs::is_directory(root, ec)) {
            throw std::runtime_error(std::string("weapons directory not found: ") + dirPath);
        }

        struct Entry {
            fs::path path;
            std::string type;
        };
        std::vector<Entry> entries;
        for (const fs::directory_entry& typeDir : fs::directory_iterator(root)) {
            if (!typeDir.is_directory()) {
                continue;
            }
            const std::string type = Utf8FromPath(typeDir.path().filename());
            for (const fs::directory_entry& file : fs::directory_iterator(typeDir.path())) {
                if (!file.is_regular_file() || file.path().extension() != ".json") {
                    continue;
                }
                entries.push_back({file.path(), type});
            }
        }
        if (entries.empty()) {
            throw std::runtime_error(std::string("no weapon json found under ") + dirPath);
        }
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            return Utf8FromPath(a.path) < Utf8FromPath(b.path);
        });

        WeaponDB db;
        db.weapons.reserve(entries.size());
        for (const Entry& entry : entries) {
            const std::optional<WeaponDef> def = ParseWeaponFile(entry.path, entry.type);
            if (def.has_value()) {
                db.weapons.push_back(*def);
            }
        }
        if (db.weapons.empty()) {
            throw std::runtime_error(std::string("no weapon record found under ") + dirPath);
        }

        outDb = std::move(db);
        return true;
    } catch (const std::exception& e) {
        if (outErr != nullptr) {
            *outErr = e.what();
        }
        return false;
    }
}

bool SaveWeaponPendulumFile(const WeaponDef& weapon, std::string* outErr) {
    try {
        if (weapon.sourcePath.empty()) {
            throw std::runtime_error("weapon " + weapon.id + " has no source path");
        }
        const fs::path filePath = PathFromUtf8(weapon.sourcePath);
        std::ifstream in(filePath);
        if (!in) {
            throw std::runtime_error("cannot open " + weapon.sourcePath);
        }
        JsonW root = JsonW::parse(in);
        in.close();
        if (!root.is_object()) {
            throw std::runtime_error("weapon json root must be an object: " + weapon.sourcePath);
        }
        root["pendulum"] = PendulumToJson(weapon.pendulum);

        std::ofstream out(filePath, std::ios::trunc);
        if (!out) {
            throw std::runtime_error("cannot write " + weapon.sourcePath);
        }
        out << root.dump(2) << '\n';
        if (!out.good()) {
            throw std::runtime_error("failed writing " + weapon.sourcePath);
        }
        return true;
    } catch (const std::exception& e) {
        if (outErr != nullptr) {
            *outErr = e.what();
        }
        return false;
    }
}

} // namespace sf
