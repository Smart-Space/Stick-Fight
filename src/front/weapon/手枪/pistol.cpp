#include <algorithm>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

// 手枪：沿 +X 的枪管/套筒 + 向后下方倾斜的握把。
void DrawPistol(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr Color kSlideColor{58, 66, 82, 255};
    constexpr Color kGripColor{78, 88, 108, 255};

    const float zoom = ctx.cam->zoom;
    const float length = ctx.length;
    const float slideW = std::max(2.0f, 2.8f * zoom);
    const float gripW = std::max(2.0f, 3.2f * zoom);

    // 套筒/枪管沿武器指向延伸。
    DrawLocalBone(ctx, 0.0f, 0.8f, length, 0.8f, slideW, kSlideColor);
    // 握把从握点向后下方伸出。
    DrawLocalBone(ctx, 0.0f, 0.8f, -2.4f, -4.6f, gripW, kGripColor);
}

} // namespace sf::front::weapon
