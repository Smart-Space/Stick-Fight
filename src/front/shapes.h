#pragma once

#include <cmath>

#include <raylib.h>

#include "sim/math.h"

namespace sf::front {

// 实心圆的无纹理三角带画法：
// - 与 DrawLineEx（同样走无纹理 RL_TRIANGLES）留在同一个 raylib 批处理 draw call，
//   避免画一个粒子圆就切换 shapes 纹理 / RL_QUADS 造成大量批次刷新；
// - 分段数按屏幕半径自适应（6..36）；
// - 单位圆顶点表只初始化一次，逐帧逐粒子只做缩放/平移，不再重复 sin/cos。
inline void DrawFilledCircle(Vector2 center, float radius, Color color, int segments = 0) {
    if (radius <= 0.0f) {
        return;
    }
    if (segments <= 0) {
        segments = ClampInt(static_cast<int>(std::lround(radius * 0.9f)) + 4, 6, 36);
    }
    segments = ClampInt(segments, 3, 36);

    // [segments][i] 缓存屏幕坐标 Y 向下时顺时针（负角）的单位圆顶点。
    static Vector2 unitCircle[37][36];
    static bool unitCircleReady = false;
    if (!unitCircleReady) {
        for (int count = 3; count <= 36; ++count) {
            const float step = kTwoPi / static_cast<float>(count);
            for (int i = 0; i < count; ++i) {
                const float angle = -step * static_cast<float>(i);
                unitCircle[count][i] = {std::cos(angle), std::sin(angle)};
            }
        }
        unitCircleReady = true;
    }

    Vector2 strip[2 * 36 + 2];
    strip[0] = center;
    const Vector2* unit = unitCircle[segments];
    for (int i = 0; i < segments; ++i) {
        strip[i * 2 + 1] = {center.x + unit[i].x * radius, center.y + unit[i].y * radius};
        strip[i * 2 + 2] = center;
    }
    strip[segments * 2 + 1] = {center.x + unit[0].x * radius, center.y + unit[0].y * radius};
    DrawTriangleStrip(strip, segments * 2 + 2, color);
}

} // namespace sf::front
