#include <algorithm>
#include <cmath>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

// 设计坐标中以 (0,0) 为中心画一只椭圆：rx 沿盾面法向（+X，短径），ry 沿盾面切向（+Y，长径）。
// 短径压缩后形成倾斜透视感，短径上的颜色环间隔自然比长径更小。
void DrawLocalEllipse(const WeaponRenderContext& ctx, float rx, float ry, Color color) {
    constexpr int kSegments = 28;
    Vec2 points[kSegments];
    for (int i = 0; i < kSegments; ++i) {
        const float theta = kTwoPi * static_cast<float>(i) / static_cast<float>(kSegments);
        points[i] = {std::cos(theta) * rx, std::sin(theta) * ry};
    }
    DrawLocalPolygon(ctx, points, kSegments, color);
}

// 偏移中心的椭圆（用于高光/阴影），偏移同样在武器设计坐标里。
void DrawLocalEllipseOffset(const WeaponRenderContext& ctx, float cx, float cy, float rx, float ry,
                            Color color) {
    constexpr int kSegments = 24;
    Vec2 points[kSegments];
    for (int i = 0; i < kSegments; ++i) {
        const float theta = kTwoPi * static_cast<float>(i) / static_cast<float>(kSegments);
        points[i] = {cx + std::cos(theta) * rx, cy + std::sin(theta) * ry};
    }
    DrawLocalPolygon(ctx, points, kSegments, color);
}

} // namespace

// 盾牌：以握点为中心的圆盾，指向方向（+X）为盾面法向，因此盾面投影为短径在 X、
// 长径在 Y 的同心椭圆。由内到外为蓝、银、红，多层椭圆叠加明暗/高光形成立体感。
void DrawShield(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    const float R = std::max(5.0f, ctx.length); // 长轴（切向）半径
    const float S = R * 0.38f;                  // 短轴（法向）半径，压缩表现盾面朝前倾斜
    const float zoom = ctx.cam->zoom;

    // 外缘暗红轮廓/阴影，让盾牌从浅色背景与人物上分离出来。
    DrawLocalEllipse(ctx, S * 1.06f, R * 1.04f, Color{128, 22, 32, 255});

    // 红色外环（更亮的红作为凸面，再叠一层高光边）。
    DrawLocalEllipse(ctx, S, R, Color{198, 32, 44, 255});
    DrawLocalEllipse(ctx, S * 0.94f, R * 0.94f, Color{222, 54, 62, 255});

    // 银色中环（暗银打底 + 亮银凸面）。
    DrawLocalEllipse(ctx, S * 0.68f, R * 0.68f, Color{142, 151, 164, 255});
    DrawLocalEllipse(ctx, S * 0.64f, R * 0.64f, Color{206, 213, 222, 255});
    DrawLocalEllipse(ctx, S * 0.60f, R * 0.60f, Color{232, 237, 243, 255});

    // 蓝色中心（深蓝外圈 + 亮蓝内面）。
    DrawLocalEllipse(ctx, S * 0.43f, R * 0.43f, Color{24, 62, 146, 255});
    DrawLocalEllipse(ctx, S * 0.38f, R * 0.38f, Color{42, 98, 196, 255});
    DrawLocalEllipse(ctx, S * 0.33f, R * 0.33f, Color{66, 132, 226, 255});

    // 立体高光：左上方（+Y 侧偏后）的浅色椭圆反光与右下方暗部。
    DrawLocalEllipseOffset(ctx, -S * 0.10f, R * 0.12f, S * 0.22f, R * 0.22f,
                           Color{255, 255, 255, 60});
    DrawLocalEllipseOffset(ctx, S * 0.08f, -R * 0.16f, S * 0.28f, R * 0.16f,
                           Color{8, 18, 38, 42});

    // 短径方向的一圈细亮边，强化盾牌金属厚度。
    const float edgeW = std::max(0.7f, 0.55f * zoom);
    Vec2 outline[29];
    for (int i = 0; i <= 28; ++i) {
        const float theta = kTwoPi * static_cast<float>(i) / 28.0f;
        outline[i] = {std::cos(theta) * S * 0.99f, std::sin(theta) * R * 0.99f};
    }
    DrawLocalPolyline(ctx, outline, 29, edgeW, Color{255, 226, 214, 72});
}

} // namespace sf::front::weapon
