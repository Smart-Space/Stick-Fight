#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "sim/weapons.h"

namespace sf {

namespace {

using JsonW = nlohmann::json;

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

} // namespace

const WeaponDef* WeaponDB::Find(std::string_view id) const {
    for (const WeaponDef& w : weapons) {
        if (std::string_view(w.id) == id) {
            return &w;
        }
    }
    return nullptr;
}

bool LoadWeaponsJson(const char* path, WeaponDB& outDb, std::string* outErr) {
    try {
        std::ifstream file(path);
        if (!file) {
            throw std::runtime_error(std::string("cannot open ") + (path != nullptr ? path : "<null>"));
        }

        JsonW root = JsonW::parse(file);
        const auto& list = root.at("weapons");
        if (!list.is_array()) {
            throw std::runtime_error("'weapons' must be an array");
        }

        WeaponDB db;
        db.weapons.reserve(list.size());

        for (const auto& item : list) {
            WeaponDef def;
            def.id = item.at("id").get<std::string>();
            if (def.id.empty()) {
                throw std::runtime_error("weapon with empty id");
            }
            def.name = item.value("name", def.id);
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

            if (def.windup < 0 || def.active <= 0 || def.recovery < 0) {
                throw std::runtime_error("invalid tick counts for weapon: " + def.id);
            }

            db.weapons.push_back(std::move(def));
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

} // namespace sf
