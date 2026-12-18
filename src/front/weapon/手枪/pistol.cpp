#include <initializer_list>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

// 手枪：深灰宽枪身配银色握把，外形按武器长度等比缩放。
void DrawPistol(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr float kBaseLength = 28.0f; // 轮廓设计基准长度
    const float scale = ctx.length / kBaseLength;
    constexpr Color kBody{50, 54, 60, 255};       // 深灰枪身
    constexpr Color kBodyShade{34, 38, 43, 255};  // 枪身下沿阴影
    constexpr Color kSlide{76, 82, 89, 255};      // 套筒顶部灰面
    constexpr Color kGripFrame{30, 34, 39, 255}; // 手把深色描边
    constexpr Color kGrip{205, 211, 218, 255}; // 银色手把
    constexpr Color kGripShade{139, 148, 157, 255}; // 手把侧面阴影

    // 以握点为原点、+X 指向枪口、+Y 向上的设计坐标落笔，统一缩放后直接绘制。
    Vec2 buffer[10];
    auto draw = [&](std::initializer_list<Vec2> points, Color color) {
        int count = 0;
        for (const Vec2& p : points) {
            if (count >= 10) {
                break;
            }
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        DrawLocalPolygon(ctx, buffer, count, color);
    };

    draw({{0.0f, -2.6f}, {1.8f, -4.0f}, {20.0f, -4.0f}, {25.0f, -2.1f}, {28.0f, -1.7f},
          {28.0f, 2.4f}, {23.0f, 3.1f}, {4.0f, 3.1f}, {1.0f, 2.0f}, {0.0f, 0.8f}},
         kBody);
    draw({{2.0f, -2.6f}, {20.0f, -2.6f}, {24.5f, -1.5f}, {27.0f, -1.2f}, {27.0f, 0.0f},
          {5.0f, 0.0f}, {2.0f, -0.5f}},
         kBodyShade);
    draw({{3.0f, 2.0f}, {22.0f, 2.0f}, {25.0f, 1.8f}, {25.0f, 2.7f}, {22.0f, 2.9f},
          {4.0f, 2.9f}},
         kSlide);
    draw({{7.0f, -3.4f}, {12.4f, -3.4f}, {11.3f, -7.0f}, {8.8f, -8.0f}, {7.4f, -6.0f}},
         kBodyShade);
    draw({{-3.2f, -2.0f}, {6.2f, -2.0f}, {5.2f, -10.6f}, {3.4f, -14.6f}, {-1.8f, -14.6f},
          {-3.5f, -10.6f}},
         kGripFrame);
    draw({{-1.9f, -3.3f}, {4.7f, -3.3f}, {4.0f, -10.3f}, {2.8f, -13.4f}, {-1.0f, -13.4f},
          {-2.3f, -10.3f}},
         kGrip);
    draw({{2.9f, -4.0f}, {4.0f, -4.0f}, {3.4f, -9.9f}, {2.6f, -11.6f}}, kGripShade);
}

} // namespace sf::front::weapon
