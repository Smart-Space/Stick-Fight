#include <initializer_list>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

// AK47：单手长枪，绘图只用单一纯色剪影（不做明暗/光泽），且不画扳机。
// 以握点（握把手心）为原点、+X 指向枪口、+Y 向上的设计坐标落笔。
void DrawAk47(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr float kBaseLength = 42.0f; // 轮廓设计基准长度
    const float scale = ctx.length / kBaseLength;
    constexpr Color kSilhouette{58, 62, 68, 255}; // 单一纯色剪影

    Vec2 buffer[12];
    auto draw = [&](std::initializer_list<Vec2> points) {
        int count = 0;
        for (const Vec2& p : points) {
            if (count >= 12) {
                break;
            }
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        DrawLocalPolygon(ctx, buffer, count, kSilhouette);
    };

    // 枪托（握点后方，略向下倾斜）。
    draw({{-18.0f, 1.8f}, {-8.0f, 1.8f}, {-8.0f, -4.2f}, {-15.0f, -6.0f}, {-18.0f, -3.0f}});
    // 机匣主体。
    draw({{-8.0f, -3.0f}, {16.0f, -3.0f}, {16.0f, 3.0f}, {-8.0f, 3.0f}});
    // 表尺凸起。
    draw({{8.0f, 3.0f}, {11.0f, 3.0f}, {11.0f, 4.2f}, {8.0f, 4.2f}});
    // 握把（不画扳机与扳机护圈）。
    draw({{-6.0f, -2.0f}, {0.5f, -2.0f}, {-1.0f, -10.5f}, {-5.5f, -10.5f}});
    // 香蕉弹匣（向前下方弯曲）。
    draw({{3.0f, -2.5f}, {10.0f, -2.5f}, {11.5f, -6.0f}, {13.0f, -11.5f}, {9.0f, -12.5f},
          {7.5f, -7.0f}, {3.5f, -5.0f}});
    // 护木。
    draw({{16.0f, -2.0f}, {26.0f, -2.0f}, {26.0f, 2.2f}, {16.0f, 2.2f}});
    // 导气管。
    draw({{24.0f, 2.2f}, {32.0f, 2.2f}, {32.0f, 3.6f}, {24.0f, 3.6f}});
    // 枪管。
    draw({{26.0f, 0.2f}, {38.5f, 0.2f}, {38.5f, 1.8f}, {26.0f, 1.8f}});
    // 准星座。
    draw({{32.0f, 1.0f}, {34.5f, 1.0f}, {34.5f, 6.0f}, {32.0f, 6.0f}});
    // 枪口。
    draw({{38.5f, -0.2f}, {40.0f, -0.2f}, {40.0f, 2.0f}, {38.5f, 2.0f}});
}

} // namespace sf::front::weapon
