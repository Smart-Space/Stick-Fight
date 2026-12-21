#include <algorithm>
#include <cmath>

#include "front/camera.h"

namespace sf::front {
namespace {

// 临界阻尼弹簧的精确离散步进：不产生过冲，且结果与帧率无关。
float SmoothDampCritical(float current, float target, float& velocity, float smoothTime, float dt) {
    if (dt <= 0.0f) {
        return current;
    }
    if (smoothTime <= 0.0f) {
        velocity = 0.0f;
        return target;
    }
    const float omega = 2.0f / smoothTime;
    const float offset = current - target;
    const float b = velocity + omega * offset;
    const float decay = std::exp(-omega * dt);
    velocity = (velocity - omega * b * dt) * decay;
    return target + (offset + b * dt) * decay;
}

constexpr float kSmoothTime = 0.30f;
constexpr float kSettleDuration = 0.75f;
constexpr float kJumpThreshold = 64.0f;

} // namespace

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

void SmoothView::Snap(float cx, float cy, float width, float height) {
    centerX = cx;
    centerY = cy;
    viewW = width;
    viewH = height;
    velCenterX = 0.0f;
    velCenterY = 0.0f;
    velViewW = 0.0f;
    velViewH = 0.0f;
    prevCx = cx;
    prevCy = cy;
    prevW = width;
    prevH = height;
    settleTimer = 0.0f;
    initialized = true;
}

void SmoothView::Update(float cx, float cy, float width, float height, float dt) {
    if (!initialized) {
        Snap(cx, cy, width, height);
        return;
    }
    if (std::fabs(cx - prevCx) > kJumpThreshold || std::fabs(cy - prevCy) > kJumpThreshold ||
        std::fabs(width - prevW) > kJumpThreshold || std::fabs(height - prevH) > kJumpThreshold) {
        settleTimer = kSettleDuration;
    }
    prevCx = cx;
    prevCy = cy;
    prevW = width;
    prevH = height;

    settleTimer = std::max(0.0f, settleTimer - dt);
    if (settleTimer <= 0.0f) {
        Snap(cx, cy, width, height);
        return;
    }
    if (dt <= 0.0f) {
        return;
    }
    centerX = SmoothDampCritical(centerX, cx, velCenterX, kSmoothTime, dt);
    centerY = SmoothDampCritical(centerY, cy, velCenterY, kSmoothTime, dt);
    viewW = SmoothDampCritical(viewW, width, velViewW, kSmoothTime, dt);
    viewH = SmoothDampCritical(viewH, height, velViewH, kSmoothTime, dt);
}

} // namespace sf::front
