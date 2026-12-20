#include <algorithm>

#include "front/camera.h"

namespace sf::front {

void Camera::FitWorld(float worldW, float worldH, float padding) {
    if (worldW <= 0.0f || worldH <= 0.0f || screenW <= 0 || screenH <= 0) {
        return;
    }
    const float sx = static_cast<float>(screenW) / worldW;
    const float sy = static_cast<float>(screenH) / worldH;
    zoom = std::min(sx, sy) * padding;
    centerX = worldW * 0.5f;
    centerY = worldH * 0.5f;
}

void Camera::FocusView(float cx, float cy, float viewW, float viewH) {
    if (viewW <= 0.0f || viewH <= 0.0f || screenW <= 0 || screenH <= 0) {
        return;
    }
    const float sx = static_cast<float>(screenW) / viewW;
    const float sy = static_cast<float>(screenH) / viewH;
    zoom = std::min(sx, sy);
    centerX = cx;
    centerY = cy;
}

float Camera::ToScreenX(float worldX) const {
    return (worldX - centerX) * zoom + static_cast<float>(screenW) * 0.5f;
}

float Camera::ToScreenY(float worldY) const {
    return static_cast<float>(screenH) * 0.5f - (worldY - centerY) * zoom;
}

Vector2 Camera::ToScreen(sf::Vec2 world) const {
    return {ToScreenX(world.x), ToScreenY(world.y)};
}

} // namespace sf::front
