#include <algorithm>
#include <cmath>

#include "front/shapes.h"
#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

// 回旋镖：褐色 V 形边框，握点在其中一端；外 V 与内 V 围成带，弯折的圆角处
// 嵌持有者颜色圆形。整体尺寸明显小于原先的对称大 V。
void DrawBoomerang(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr Color kBrown{122, 78, 40, 255};     // 褐色主体
    constexpr Color kBrownInner{86, 52, 26, 255}; // 内边框深色描边
    const float zoom = ctx.cam->zoom;
    const float len = ctx.length;

    // 握点在 (0,0)（回旋镖的一端）：两臂等长，第一段沿 +X 到弯折点，
    // 第二段以 120° 内角折向前上方。
    const float arm = len * 0.60f; // 两臂共同长度
    const Vec2 grip{0.0f, 0.0f};
    const Vec2 elbow{arm, 0.0f};
    const Vec2 tip{arm + arm * 0.5f, arm * 0.8660254f}; // cos60° / sin60°

    // 带状折线：圆头绘制让弯折处与两端都带圆角。
    const float band = std::max(4.0f, len * 0.18f * zoom); // 边框带宽度（半宽 0.09*len）
    const Vec2 spine[] = {grip, elbow, tip};
    DrawLocalPolyline(ctx, spine, 3, band, kBrown);

    // 内 V：沿两臂朝内等距偏移，确保始终落在带内、不会冒出外边框。
    const float inset = len * 0.06f; // 内 V 偏移（小于带半宽 0.09*len）
    const Vec2 innerSpine[] = {
        {0.0f, inset},                                       // 握点端内缘
        {arm - 0.5773503f * inset, inset},                   // 弯折处内角
        {tip.x - 0.8660254f * inset, tip.y + 0.5f * inset},  // 另一端内缘
    };
    DrawLocalPolyline(ctx, innerSpine, 3, std::max(1.0f, 1.2f * zoom), kBrownInner);

    // 中心圆形：落在弯折处两 V 边框之间，半径小于带半宽，确保不溢出边框。
    const Vec2 circleWorld = WeaponLocalToWorld(ctx, arm, 0.0f);
    DrawFilledCircle(ctx.cam->ToScreen(circleWorld), std::max(1.2f, len * 0.07f * zoom),
                     ctx.actorColor);
}

} // namespace sf::front::weapon
