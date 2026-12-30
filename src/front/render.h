#pragma once

#include <cstddef>
#include <cstdint>

#include "front/camera.h"
#include "front/stickman/stickman_render.h"
#include "sim/types.h"

namespace sf::front {

struct HudInfo {
    int fps = 0;
    int tick = 0;

    // D9 右下角技能 HUD：玩家（Actor 0）的武器技能只读状态（由 app.cpp 从 World 填充）。
    bool playerAlive = true;         // 玩家存活且槽位激活
    bool smallSkillReady = false;    // 当前可立即施放（存活、冷却为 0、不在施放占用中）
    bool ultimateReady = false;      // 当前可立即施放（存活且冷却为 0）
    int smallCooldown = 0;           // M 剩余冷却 tick
    int smallCooldownTotal = 1;      // M 完整冷却 tick（绘制扇形比例）
    int ultimateCooldown = 0;        // Space 剩余冷却 tick
    int ultimateCooldownTotal = 1;   // Space 完整冷却 tick（绘制扇形比例）
    const char* smallSkillKeyLabel = "M";     // 小技能按键标签（Release 可自定义）
    const char* ultimateKeyLabel = "Space";   // 大招按键标签（Release 可自定义）
};

// Optional render-only overrides (never touches simulation state).
// 按角色槽位覆盖主色，同时作用于人物本体、手持武器、投掷武器与技能实体。
struct WorldRenderStyle {
    bool overrideActorColor[MAX_ACTORS] = {};
    Color actorColors[MAX_ACTORS] = {};
    // 头部装饰覆盖（仅渲染层；联机从 roster、人机从本地设置填充）。
    bool overrideActorHeadgear[MAX_ACTORS] = {};
    StickHeadgear actorHeadgear[MAX_ACTORS] = {};
    // 联机开局本地玩家高亮（仅渲染层，不参与模拟）。
    int highlightActor = -1;
    Color highlightColor{255, 255, 255, 255};
    float highlightStrength = 0.0f;
    // 本地观察者角色槽位：瞒天过海模式中始终显示自己，隐身仅对其他角色生效。
    int viewerActor = -1;
};

// World-space drawing only (no ImGui, no simulation state mutation).
void DrawWorld(const World& world, float alpha, const Camera& cam,
               const WorldRenderStyle* style = nullptr, bool drawMapBoundary = true);

// D13 结算：在仅剩的胜者头顶绘制王冠（不增加积分）。
void DrawCrownOverhead(const World& world, int actorIndex, float alpha, const Camera& cam);

// Lightweight raylib HUD (always visible, independent from the ImGui toggle).
// All sizes are authored in logical pixels and multiplied by uiScale (host DPI).
void DrawHud(const HudInfo& hud, const Camera& cam, float uiScale);

} // namespace sf::front
