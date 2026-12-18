#include <algorithm>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

// 打刀：后方握柄 + 前方刀身 + 握点处小护手。
// 设计坐标原点为主握点，+X 指向刀尖，+Y 垂直刀身向上。
void DrawKatana(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr Color kHiltColor{52, 62, 82, 255};
    constexpr Color kBladeColor{52, 62, 82, 255};
    constexpr Color kGuardColor{120, 132, 154, 255};

    const float zoom = ctx.cam->zoom;
    const float length = ctx.length;
    const float shaftW = std::max(2.0f, 3.6f * zoom);
    const float guardW = std::max(1.6f, 2.6f * zoom);
    const float hiltLen = std::min(10.0f, length * 0.22f);

    DrawLocalBone(ctx, -hiltLen, 0.0f, 0.0f, 0.0f, shaftW, kHiltColor);
    DrawLocalBone(ctx, 0.0f, 0.0f, length, 0.0f, shaftW, kBladeColor);

    const float guardHalf = std::min(5.0f, std::max(2.0f, length * 0.10f));
    DrawLocalBone(ctx, 0.0f, -guardHalf, 0.0f, guardHalf, guardW, kGuardColor);
}

} // namespace sf::front::weapon
