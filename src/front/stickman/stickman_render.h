#pragma once

#include <cstdint>

#include <raylib.h>

#include "front/camera.h"
#include "sim/types.h"

namespace sf::front {

// Look/customization hooks for stickmen. Rendering-only; the simulation does
// not care about colors or headgear.
enum class StickHeadgear : uint8_t {
    None = 0,
    Band,
    Count,
};

struct StickmanLook {
    Color body{255, 150, 60, 255};
    Color accent{255, 255, 255, 255}; // future headgear / accessories
    StickHeadgear headgear = StickHeadgear::None;
};

StickmanLook DefaultStickmanLook(int actorIndex);
// D11 对局配色：人机 1v3 用户蓝/敌人红；正常多人使用玩家色板。
StickmanLook MatchStickmanLook(const World& world, int actorIndex);

// Solves the render-interpolated skeleton (frac pose between prev/current tick, or ragdoll).
void SolveInterpolatedStickSkeleton(const World& world, const Actor& actor, float alpha,
                                    StickSkeleton& out);

// Draws one stickman (bent-knee IK legs, symmetric limbs, interpolated pose) in world space.
// Must be called between BeginDrawing/EndDrawing.
void DrawStickman(const World& world, const Actor& actor, int actorIndex, float alpha, const Camera& cam);

// Same drawing routine with an explicit render-only look (menu preview / local player color).
void DrawStickmanWithLook(const World& world, const Actor& actor, float alpha, const Camera& cam,
                          StickmanLook look);

} // namespace sf::front
