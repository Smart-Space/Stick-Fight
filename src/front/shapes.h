#pragma once

#include <cmath>

#include <raylib.h>

#include "sim/math.h"

namespace sf::front {

// 实心圆的无纹理三角带画法：
// - 与 DrawLineEx（同样走无纹理 RL_TRIANGLES）留在同一个 raylib 批处理 draw call，
//   避免画一个粒子圆就切回 shapes 纹理 / RL_QUADS 造成大量批次刷新；
// - 分段数按屏幕半径自适应。
inline void DrawFilledCircle(Vector2 center, float radius, Color color, int segments = 0) {
    if (radius <= 0.0f) {
        return;
    }
    if (segments <= 0) {
        segments = ClampInt(static_cast<int>(std::lround(radius * 0.9f)) + 4, 6, 36);
    }
    segments = ClampInt(segments, 3, 36);
    Vector2 strip[2 * 36 + 2];
    const float step = kTwoPi / static_cast<float>(segments);
    strip[0] = center;
    for (int i = 0; i < segments; ++i) {
        // 屏幕坐标 Y 向下：顺时针（负角）绕序与 raylib DrawCircleSector 的正面一致。
        const float angle = -step * static_cast<float>(i);
        const Vector2 p{center.x + std::cos(angle) * radius, center.y + std::sin(angle) * radius};
        strip[i * 2 + 1] = p;
        strip[i * 2 + 2] = center;
    }
    strip[segments * 2 + 1] = {center.x + radius, center.y};
    DrawTriangleStrip(strip, segments * 2 + 2, color);
}

} // namespace sf::front
