#include <algorithm>

#include "front/shapes.h"
#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

// 飞刀：短小握柄 + 前端尖刃，尾部小圆环；设计坐标 +X 指向刀尖。
void DrawThrowingKnife(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr Color kHiltColor{52, 62, 82, 255};
    constexpr Color kBladeColor{110, 126, 152, 255};

    const float zoom = ctx.cam->zoom;
    const float length = ctx.length;
    const float hiltW = std::max(1.6f, 2.4f * zoom);
    const float hiltLen = std::min(5.0f, length * 0.24f);
    DrawLocalBone(ctx, -hiltLen, 0.0f, 0.0f, 0.0f, hiltW, kHiltColor);

    const Vec2 bladePts[] = {
        {0.0f, -1.5f}, {length * 0.70f, -1.5f}, {length, 0.0f},
        {length * 0.70f, 1.5f}, {0.0f, 1.5f},
    };
    DrawLocalPolygon(ctx, bladePts, 5, kBladeColor);

    // 尾部投掷环。
    const Vec2 ringCenter = WeaponLocalToWorld(ctx, -hiltLen - 1.2f, 0.0f);
    DrawFilledCircle(ctx.cam->ToScreen(ringCenter), std::max(1.2f, 1.6f * zoom), kHiltColor);
}

} // namespace sf::front::weapon
