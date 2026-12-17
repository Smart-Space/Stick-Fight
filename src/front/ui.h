#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "sim/ability.h"
#include "sim/types.h"
#include "sim/weapon/weapons.h"

namespace sf::front {

struct UiState {
    bool showDebug = false;

    int fps = 0;
    int tick = 0;
    float alpha = 0.0f;

    int weaponCount = 0;
    int abilityCount = 0;
    int selectedWeapon = 0; // 当前预览/调参的武器索引（对应 WeaponDB::weapons）

    std::string statusMessage;
};

struct UiActions {
    bool reset = false;
    bool saveTuning = false;
    bool reloadTuning = false;
};

// Draws the ImGui debug/tuning panel. Must be called between rlImGuiBegin/rlImGuiEnd.
// Only available in Debug configuration (SF_DEBUG_UI); no-op otherwise.
void DrawUi(World& world, Tuning& liveTune, WeaponDB& weapons, const AbilityDB& abilities,
            UiState& state, UiActions& actions, float uiScale);

} // namespace sf::front
