#pragma once

#include <raylib.h>

#include "sim/math.h"

namespace sf::front {

// Render-layer camera. World space is Y-up, screen space is Y-down.
struct Camera {
    float centerX = 0.0f;
    float centerY = 0.0f;
    float zoom = 1.0f;
    int screenW = 1280;
    int screenH = 800;

    void FitWorld(float worldW, float worldH, float padding = 0.97f);

    Vector2 ToScreen(sf::Vec2 world) const;
    float ToScreenX(float worldX) const;
    float ToScreenY(float worldY) const;
};

} // namespace sf::front
