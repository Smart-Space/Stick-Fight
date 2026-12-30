#include <algorithm>
#include <cmath>

#include "front/shapes.h"
#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

Color ScaleShurikenColor(Color c, float mul) {
    auto clampByte = [](float v) {
        return static_cast<unsigned char>(Clamp(v, 0.0f, 255.0f));
    };
    return Color{clampByte(static_cast<float>(c.r) * mul),
                 clampByte(static_cast<float>(c.g) * mul),
                 clampByte(static_cast<float>(c.b) * mul), c.a};
}

// 四角星形（四个回旋角）：外顶点与内凹顶点交替，带轻微旋向偏移增强手里剑的旋转感。
void DrawFourPointStar(const Camera& cam, Vec2 center, float radius, float angle,
                       float innerRatio, Color color) {
    Vector2 screenPts[10];
    screenPts[0] = cam.ToScreen(center);
    for (int i = 0; i < 8; ++i) {
        const bool outer = (i % 2) == 0;
        const float theta = angle + static_cast<float>(i) * (kPi * 0.25f) +
                            (outer ? 0.0f : 0.10f);
        const float r = outer ? radius : radius * innerRatio;
        screenPts[i + 1] =
            cam.ToScreen(center + Vec2{std::cos(theta) * r, std::sin(theta) * r});
    }
    screenPts[9] = screenPts[1];
    DrawTriangleFan(screenPts, 10, color);
}

} // namespace

// 手里剑共用造型：四角星刃，银白蓝配色；pureColor=true 时全部使用持有者颜色系
// （大招拟色手里剑与普通手持/投掷共用同一轮廓）。
void DrawShurikenShape(const Camera& cam, Vec2 center, float radius, float angle,
                       Color actorColor, bool pureColor) {
    const float r = std::max(2.0f, radius);
    const Vector2 screen = cam.ToScreen(center);
    const float screenR = r * cam.zoom;

    if (pureColor) {
        const Color dark = ScaleShurikenColor(actorColor, 0.72f);
        const Color bright = ScaleShurikenColor(actorColor, 1.18f);
        DrawFourPointStar(cam, center, r * 1.12f, angle, 0.38f, dark);
        DrawFourPointStar(cam, center, r, angle, 0.36f, actorColor);
        DrawFourPointStar(cam, center, r * 0.56f, angle, 0.44f, bright);
        DrawFilledCircle(screen, std::max(1.0f, screenR * 0.22f), dark);
        DrawFilledCircle(screen, std::max(0.6f, screenR * 0.10f), bright);
        return;
    }

    constexpr Color kOutline{12, 22, 38, 255};        // 深蓝黑描边
    constexpr Color kSilver{222, 232, 242, 255};      // 银白刃身
    constexpr Color kSilverLight{248, 252, 255, 235}; // 刃缘高光
    constexpr Color kBlue{52, 120, 220, 255};         // 蓝色内星
    constexpr Color kBlueDark{22, 52, 104, 255};      // 中心深蓝
    constexpr Color kBlueLight{128, 194, 255, 235};   // 中心亮蓝

    // 1) 深色外描边，保证在浅色背景与角色身上轮廓清晰。
    DrawFourPointStar(cam, center, r * 1.14f, angle, 0.38f, kOutline);
    // 2) 银白主刃。
    DrawFourPointStar(cam, center, r, angle, 0.36f, kSilver);
    // 3) 蓝色内星，形成银白外刃 + 蓝色内芯的配色。
    DrawFourPointStar(cam, center, r * 0.64f, angle, 0.42f, kBlue);
    // 4) 四个外角上的白色高光短线。
    const float speed = std::max(1.0f, screenR * 0.09f);
    for (int i = 0; i < 4; ++i) {
        const float theta = angle + static_cast<float>(i) * (kPi * 0.5f);
        const Vec2 dir{std::cos(theta), std::sin(theta)};
        DrawLineEx(cam.ToScreen(center + dir * (r * 0.42f)),
                   cam.ToScreen(center + dir * (r * 0.86f)), speed, kSilverLight);
    }
    // 5) 中心圆孔/轴心：深蓝底 + 银白中心亮点。
    DrawFilledCircle(screen, std::max(1.2f, screenR * 0.24f), kOutline);
    DrawFilledCircle(screen, std::max(0.9f, screenR * 0.18f), kBlueDark);
    DrawFilledCircle(screen, std::max(0.6f, screenR * 0.08f), kBlueLight);
}

// 手持手里剑：以握点（手心）为星形中心，半径取武器长度的一半。
void DrawShuriken(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    const float radius = std::max(2.0f, ctx.length * 0.5f);
    const Vec2 center = WeaponLocalToWorld(ctx, 0.0f, 0.0f);
    DrawShurikenShape(*ctx.cam, center, radius, ctx.angle, ctx.actorColor, false);
}

} // namespace sf::front::weapon
