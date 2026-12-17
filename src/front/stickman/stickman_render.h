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

// Draws one stickman (bent-knee IK legs, symmetric limbs, interpolated pose) in world space.
// Must be called between BeginDrawing/EndDrawing.
void DrawStickman(const World& world, const Actor& actor, int actorIndex, float alpha, const Camera& cam);

} // namespace sf::front
