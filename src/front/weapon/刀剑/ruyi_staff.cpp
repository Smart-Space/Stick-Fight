#include <algorithm>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

void DrawRuyiStaff(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr Color kOutlineColor{48, 24, 22, 255};
    constexpr Color kStaffColor{190, 38, 42, 255};
    constexpr Color kEndColor{255, 205, 48, 255};
    const float zoom = ctx.cam->zoom;
    const float shaftWidth = std::max(2.2f, 4.2f * zoom);
    const float outlineWidth = shaftWidth + std::max(1.0f, 1.3f * zoom);
    const float capLength = std::min(7.0f, ctx.length * 0.18f);

    DrawLocalBone(ctx, 0.0f, 0.0f, ctx.length, 0.0f, outlineWidth, kOutlineColor);
    DrawLocalBone(ctx, 0.0f, 0.0f, ctx.length, 0.0f, shaftWidth, kStaffColor);
    DrawLocalBone(ctx, 0.0f, 0.0f, capLength, 0.0f, shaftWidth, kEndColor);
    DrawLocalBone(ctx, ctx.length - capLength, 0.0f, ctx.length, 0.0f, shaftWidth, kEndColor);
}

} // namespace sf::front::weapon
