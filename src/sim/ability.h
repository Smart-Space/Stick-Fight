#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sf {

// Abilities share one data-driven shape; E and Space only differ by slot
// and resource threshold (see docs/总规划.md section 4).
struct AbilityPhase {
    std::string tag;
    int ticks = 0;
};

struct AbilityDef {
    std::string id;
    std::string name;
    std::string slot; // "E" or "Space"
    int cost = 0;
    int cooldown = 0; // ticks
    std::vector<AbilityPhase> phases;
    std::vector<std::string> tags;
    float power = 0.0f;
    float range = 0.0f;
    float knock = 0.0f;
    int hitstop = 0;
};

struct AbilityDB {
    std::vector<AbilityDef> abilities;

    const AbilityDef* Find(std::string_view id) const;
};

bool LoadAbilitiesJson(const char* path, AbilityDB& outDb, std::string* outErr = nullptr);

} // namespace sf
