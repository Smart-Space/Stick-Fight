#pragma once

#include "front/camera.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"

namespace sf::front {

// 绘制角色手中的武器（D5）：握点取插值后的持握手骨架点，武器角度在
// prevAngle/angle 间做最短角插值。形状为数据无关的通用长条武器轮廓。
void DrawWeapon(const World& world, const Actor& actor, const StickSkeleton& skeleton, float alpha,
                const Camera& cam);

} // namespace sf::front
