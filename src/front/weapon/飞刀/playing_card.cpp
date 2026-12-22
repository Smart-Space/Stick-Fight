#include <algorithm>

#include "front/shapes.h"
#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

// 扑克牌：白底牌面 + 深色描边，中央花纹使用持有者颜色；设计坐标 +X 指向牌的长边。
void DrawPlayingCard(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr Color kCardFace{242, 240, 232, 255};
    constexpr Color kCardEdge{42, 42, 50, 255};

    const float length = ctx.length;
    const float halfH = length * 0.32f;
    const float zoom = ctx.cam->zoom;

    // 牌面。
    const Vec2 face[] = {
        {0.0f, -halfH},
        {length, -halfH},
        {length, halfH},
        {0.0f, halfH},
    };
    DrawLocalPolygon(ctx, face, 4, kCardFace);

    // 描边。
    const float edgeW = std::max(1.0f, 1.1f * zoom);
    DrawLocalBone(ctx, 0.0f, -halfH, length, -halfH, edgeW, kCardEdge);
    DrawLocalBone(ctx, 0.0f, halfH, length, halfH, edgeW, kCardEdge);
    DrawLocalBone(ctx, 0.0f, -halfH, 0.0f, halfH, edgeW, kCardEdge);
    DrawLocalBone(ctx, length, -halfH, length, halfH, edgeW, kCardEdge);

    // 中央花纹：持有者颜色（内层小菱形 + 外框）。
    const Vec2 pattern[] = {
        {length * 0.28f, -halfH * 0.44f},
        {length * 0.72f, -halfH * 0.44f},
        {length * 0.72f, halfH * 0.44f},
        {length * 0.28f, halfH * 0.44f},
    };
    DrawLocalPolygon(ctx, pattern, 4, ctx.actorColor);
    const Vec2 inner[] = {
        {length * 0.50f, -halfH * 0.26f},
        {length * 0.62f, 0.0f},
        {length * 0.50f, halfH * 0.26f},
        {length * 0.38f, 0.0f},
    };
    DrawLocalPolygon(ctx, inner, 4, kCardFace);
}

} // namespace sf::front::weapon
