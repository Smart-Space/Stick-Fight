#pragma once

#include <cstddef>
#include <cstdint>

#include "front/camera.h"
#include "sim/types.h"

namespace sf::front {

struct HudInfo {
    int fps = 0;
    int tick = 0;
};

// World-space drawing only (no ImGui, no simulation state mutation).
void DrawWorld(const World& world, float alpha, const Camera& cam, bool debugDraw);

// Lightweight raylib HUD (always visible, independent from the ImGui toggle).
// All sizes are authored in logical pixels and multiplied by uiScale (host DPI).
void DrawHud(const HudInfo& hud, const Camera& cam, float uiScale);

} // namespace sf::front
