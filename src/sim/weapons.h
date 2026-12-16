#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sf {

// Three weapon families are enough for the first playable (D6-D8).
// Extra weapons are just more rows in assets/data/weapons.json.
enum class WeaponClass : uint8_t {
    MeleeSwing,
    Projectile,
    Hitscan,
};

struct WeaponDef {
    std::string id;
    std::string name;
    WeaponClass cls = WeaponClass::MeleeSwing;
    int dmg = 0;
    float range = 0.0f;
    float arc = 0.0f;
    int windup = 0;   // ticks
    int active = 0;   // ticks
    int recovery = 0; // ticks
    float knock = 0.0f;
    float weight = 1.0f;
    float moveMul = 1.0f;

    // Projectile / hitscan extras
    float projSpeed = 0.0f;
    float projGravity = 0.0f;
    int pierce = 0;
};

struct WeaponDB {
    std::vector<WeaponDef> weapons;

    const WeaponDef* Find(std::string_view id) const;
};

bool LoadWeaponsJson(const char* path, WeaponDB& outDb, std::string* outErr = nullptr);

} // namespace sf
