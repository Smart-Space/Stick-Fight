#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "sim/ability.h"
#include "sim/types.h"
#include "sim/weapon/weapons.h"

namespace sf::front {

// 一个可切换的地图：name 用于下拉显示，path 为空表示内置回退地图。
struct MapEntry {
    std::string name;
    std::string path;
};

struct UiState {
    bool showDebug = false;

    int fps = 0;
    int tick = 0;
    float alpha = 0.0f;

    int weaponCount = 0;
    int abilityCount = 0;
    int selectedWeapon = 0; // 当前预览/调参的武器索引（对应 WeaponDB::weapons）

    std::vector<MapEntry> maps; // assets/maps 下发现的地图（Debug 构建填充）
    int selectedMap = 0;        // 当前下拉选中的地图索引（对应 maps）
    std::string currentMapName; // 当前已加载地图的显示名

    std::string statusMessage;
};

struct UiActions {
    bool reset = false;
    bool loadMap = false;
    std::string mapPath; // loadMap 时要用 WorldInit 加载的地图路径（空 = 内置回退）
    bool saveTuning = false;
    bool reloadTuning = false;
};

// Draws the ImGui debug/tuning panel. Must be called between rlImGuiBegin/rlImGuiEnd.
// Only available in Debug configuration (SF_DEBUG_UI); no-op otherwise.
void DrawUi(World& world, Tuning& liveTune, WeaponDB& weapons, const AbilityDB& abilities,
            UiState& state, UiActions& actions, float uiScale);

} // namespace sf::front
