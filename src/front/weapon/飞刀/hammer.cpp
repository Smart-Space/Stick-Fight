#include <algorithm>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

// 锤子：深灰色手柄 + 灰色锤体 + 两侧银色锤面。
// 设计坐标原点为主握点，+X 指向锤头，+Y 垂直锤柄向上；基准长度 42。
void DrawHammer(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr float kBaseLength = 42.0f; // 设计基准长度（与 hammer.json pendulum.length 一致）
    const float scale = ctx.length / kBaseLength;
    const float zoom = ctx.cam->zoom;

    constexpr Color kHandleDark{70, 74, 80, 255};      // 深灰色手柄
    constexpr Color kHeadGray{128, 134, 142, 255};     // 灰色锤体
    constexpr Color kHeadShade{96, 101, 108, 255};     // 锤体阴影
    constexpr Color kFaceSilver{205, 211, 219, 255};   // 银色锤面
    constexpr Color kFaceBright{236, 240, 245, 255};   // 锤面高光
    constexpr Color kFaceShade{158, 165, 174, 255};    // 锤面暗部

    const float handleW = std::max(2.0f, 3.4f * scale * zoom);

    // 手柄：只有一根深灰色长柄（末端略短于握点，握在柄中后段）。
    DrawLocalBone(ctx, -5.0f * scale, 0.0f, 26.0f * scale, 0.0f, handleW, kHandleDark);

    // 锤颈：手柄与锤体之间的灰色过渡块。
    {
        const Vec2 collar[] = {
            {24.6f * scale, -3.6f * scale}, {27.0f * scale, -5.2f * scale},
            {27.0f * scale, 5.2f * scale},  {24.6f * scale, 3.6f * scale},
        };
        DrawLocalPolygon(ctx, collar, 4, kHeadShade);
    }

    // 灰色锤体：连接两侧锤面的主体。
    {
        const Vec2 body[] = {
            {26.0f * scale, -5.0f * scale}, {42.0f * scale, -5.0f * scale},
            {42.0f * scale, 5.0f * scale},  {26.0f * scale, 5.0f * scale},
        };
        DrawLocalPolygon(ctx, body, 4, kHeadGray);
        // 锤体下缘阴影，增加立体感。
        const Vec2 shade[] = {
            {26.0f * scale, -5.0f * scale}, {42.0f * scale, -5.0f * scale},
            {41.0f * scale, -2.2f * scale}, {27.0f * scale, -2.2f * scale},
        };
        DrawLocalPolygon(ctx, shade, 4, kHeadShade);
    }

    // 双头银色锤面：沿 ±Y 展开的梯形锤面，前后各一层明暗。
    for (int side = -1; side <= 1; side += 2) {
        const float s = static_cast<float>(side);
        const Vec2 face[] = {
            {27.4f * scale, 5.0f * s * scale},  {40.6f * scale, 5.0f * s * scale},
            {39.2f * scale, 13.0f * s * scale}, {28.8f * scale, 13.0f * s * scale},
        };
        DrawLocalPolygon(ctx, face, 4, kFaceSilver);
        // 锤面外缘暗部（朝向锤体外侧）。
        const Vec2 edge[] = {
            {28.8f * scale, 13.0f * s * scale}, {39.2f * scale, 13.0f * s * scale},
            {38.6f * scale, 10.4f * s * scale}, {29.4f * scale, 10.4f * s * scale},
        };
        DrawLocalPolygon(ctx, edge, 4, kFaceShade);
        // 锤面内侧亮面高光。
        const Vec2 bright[] = {
            {29.4f * scale, 6.0f * s * scale},  {34.0f * scale, 6.0f * s * scale},
            {33.4f * scale, 10.0f * s * scale}, {29.8f * scale, 10.0f * s * scale},
        };
        DrawLocalPolygon(ctx, bright, 4, kFaceBright);
    }

    // 锤体中线的金属亮边，把两侧锤面连成一体。
    DrawLocalBone(ctx, 26.0f * scale, 5.0f * scale, 42.0f * scale, 5.0f * scale,
                  std::max(1.0f, 1.2f * scale * zoom), kFaceBright);
    DrawLocalBone(ctx, 26.0f * scale, -5.0f * scale, 42.0f * scale, -5.0f * scale,
                  std::max(1.0f, 1.0f * scale * zoom), kFaceShade);
}

} // namespace sf::front::weapon
