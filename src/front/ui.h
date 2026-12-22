#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "sim/ability.h"
#include "sim/bot_api.h"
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

    // D11 对局设置（待应用；Apply 时通过 WorldInit 按规则解析出生点随机顺序）。
    int matchMode = MATCH_BOT_1V3;     // MATCH_BOT_1V3 / MATCH_MULTIPLAYER
    int multiPlayerCount = 2;          // 正常多人 2..4
    int actorControl[MAX_ACTORS] = {ACTOR_CONTROL_HUMAN, ACTOR_CONTROL_BOT, ACTOR_CONTROL_BOT,
                                    ACTOR_CONTROL_BOT};
    std::vector<std::string> botModules; // 已加载的 Bot 动态模块显示名
    int selectedBotModule = 0;           // 0 = Idle（不动）；1..N = botModules[index-1]
    // Bot 可调参数（Debug 面板滑块/复选框）：
    int botReactionTicks = SF_BOT_DEFAULT_REACTION_TICKS; // 反应延迟 tick（1~24，越小反应越快）
    float botAimNoiseRad = SF_BOT_DEFAULT_AIM_NOISE_RADIANS; // 瞄准噪声 rad（0~0.8，越小瞄得越准）
    int botDecisionTicks = SF_BOT_DEFAULT_DECISION_TICKS; // 决策间隔 tick（2~12，越小决策越勤）
    bool botUseSkills = true;            // 是否允许 Bot 释放 M / Space 技能

    std::string statusMessage;
};

struct UiActions {
    bool reset = false;
    bool loadMap = false;
    std::string mapPath; // loadMap 时要用 WorldInit 加载的地图路径（空 = 内置回退）
    bool saveTuning = false;
    bool reloadTuning = false;
    bool applyMatch = false;  // D11：按面板设置重新开局
    bool reloadBots = false;  // D11：重新扫描 bots/ 动态模块
};

// Draws the ImGui debug/tuning panel. Must be called between rlImGuiBegin/rlImGuiEnd.
// Only available in Debug configuration (SF_DEBUG_UI); no-op otherwise.
void DrawUi(World& world, Tuning& liveTune, WeaponDB& weapons, const AbilityDB& abilities,
            UiState& state, UiActions& actions, float uiScale);

} // namespace sf::front
