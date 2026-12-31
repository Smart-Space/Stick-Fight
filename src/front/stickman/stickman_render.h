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
    Goatee,
    SantaHat,
    MedievalHelmet,
    Sunglasses,
    SpikyHair,
    PumpkinHead,
    SoldierHelmet,
    GoddessCrown,
    CowboyHat,
    AstronautHelmet,
    Clown,
    ThiefMask,
    SpiderMan,
    IronMan,
    CaptainAmerica,
    Batman,
    Catwoman,
    Band, // legacy/reserved render hook, not exposed in the Release selector
    Count,
};

// Selectable options are contiguous from None through Catwoman.
constexpr int kSelectableHeadgearCount = static_cast<int>(StickHeadgear::Band);

inline StickHeadgear StickHeadgearFromIndex(int index) {
    if (index < 0 || index >= kSelectableHeadgearCount) {
        return StickHeadgear::None;
    }
    return static_cast<StickHeadgear>(index);
}

struct StickmanLook {
    Color body{255, 150, 60, 255};
    Color accent{255, 255, 255, 255}; // Band / highlight color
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

// Draws only the headgear overlay in screen pixels (shared by in-match stickmen,
// menu previews and HUD/lobby busts). `headRadiusPx` is the on-screen head radius.
void DrawStickmanHeadgear(Vector2 headCenterPx, float headRadiusPx, float facing,
                          const StickmanLook& look);

} // namespace sf::front
