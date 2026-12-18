#include <algorithm>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

// 光剑：按 assets/data/weapons/刀剑/lightsaber_schema.json 的轮廓绘制。
// 灰色梯形柄帽 + 深灰色剑柄 + 金色护手 + 人物颜色剑身叠加浅白高光。
// 设计坐标原点为主握点，+X 指向剑尖，+Y 垂直剑身向上；草图基准长度为 48。
void DrawLightsaber(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }

    const Color bladeColor = ctx.actorColor; // 剑身主色 = 持武器人物颜色
    constexpr Color kBladeHighlight{245, 250, 255, 225}; // 浅白叠加高光
    constexpr Color kPommelColor{150, 156, 166, 255};    // 灰色梯形柄帽
    constexpr Color kHiltColor{58, 64, 74, 255};         // 深灰色剑柄
    constexpr Color kGuardColor{238, 190, 52, 255};      // 金色护手
    constexpr Color kOutlineColor{25, 31, 40, 255};

    const float s = ctx.length / 48.0f; // 草图坐标按调参长度等比缩放
    const float zoom = ctx.cam->zoom;
    const float outlineW = std::max(1.0f, 0.55f * zoom);

    // 1) 外发光（半透明人物颜色），位于剑身最底层。
    const Color glowColor{bladeColor.r, bladeColor.g, bladeColor.b, 64};
    const Vec2 glowPts[] = {
        {10.0f * s, -2.8f * s}, {45.2f * s, -2.8f * s}, {48.6f * s, 0.0f},
        {45.2f * s, 2.8f * s},  {10.0f * s, 2.8f * s},
    };
    DrawLocalPolygon(ctx, glowPts, 5, glowColor);

    // 2) 剑身：人物颜色主体 + 浅白叠加。
    const Vec2 bladePts[] = {
        {10.0f * s, -1.5f * s}, {46.0f * s, -1.5f * s}, {48.0f * s, 0.0f},
        {46.0f * s, 1.5f * s},  {10.0f * s, 1.5f * s},
    };
    DrawLocalPolygon(ctx, bladePts, 5, bladeColor);

    const Vec2 highlightPts[] = {
        {10.0f * s, -0.8f * s}, {46.3f * s, -0.8f * s}, {47.7f * s, 0.0f},
        {46.3f * s, 0.8f * s},  {10.0f * s, 0.8f * s},
    };
    DrawLocalPolygon(ctx, highlightPts, 5, kBladeHighlight);

    // 3) 剑柄（深灰色，x 0.5..8.5，半宽 1.5）。
    const Vec2 hiltPts[] = {
        {0.5f * s, -1.5f * s}, {8.5f * s, -1.5f * s},
        {8.5f * s, 1.5f * s},  {0.5f * s, 1.5f * s},
    };
    DrawLocalPolygon(ctx, hiltPts, 4, kHiltColor);
    const Vec2 hiltOutline[] = {hiltPts[0], hiltPts[1], hiltPts[2], hiltPts[3], hiltPts[0]};
    DrawLocalPolyline(ctx, hiltOutline, 5, outlineW, kOutlineColor);

    // 4) 柄帽（灰色梯形，x 0..0.5，端部半高 1 -> 1.5）。
    const Vec2 pommelPts[] = {
        {0.0f, -1.0f * s},     {0.5f * s, -1.5f * s},
        {0.5f * s, 1.5f * s},  {0.0f, 1.0f * s},
    };
    DrawLocalPolygon(ctx, pommelPts, 4, kPommelColor);
    const Vec2 pommelOutline[] = {pommelPts[0], pommelPts[1], pommelPts[2], pommelPts[3],
                                  pommelPts[0]};
    DrawLocalPolyline(ctx, pommelOutline, 5, outlineW, kOutlineColor);

    // 5) 护手（金色，x 8.5..10，半宽 4）。
    const Vec2 guardPts[] = {
        {8.5f * s, -4.0f * s}, {10.0f * s, -4.0f * s},
        {10.0f * s, 4.0f * s}, {8.5f * s, 4.0f * s},
    };
    DrawLocalPolygon(ctx, guardPts, 4, kGuardColor);
}

} // namespace sf::front::weapon
