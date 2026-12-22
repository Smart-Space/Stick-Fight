#include <algorithm>
#include <cmath>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

constexpr float kBrushBaseLength = 48.0f; // 毛笔设计基准长度（握点到笔尖）

} // namespace

// 毛笔：黑色圆润笔杆 + 深灰笔箍 + 白色毫毛笔头 + 持有者颜色墨迹与墨滴。
// 设计坐标原点为握点，+X 指向笔尖，+Y 垂直笔杆向上；基准长度 48。
// 普通攻击刃部对应 sim 的 0.62..1.0（白色毫毛区域），黑色笔杆不造成伤害。
void DrawBrush(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    const float scale = ctx.length / kBrushBaseLength;
    const float zoom = ctx.cam->zoom;
    constexpr Color kHandleDark{18, 19, 23, 255};       // 黑色笔杆主体
    constexpr Color kHandleEdge{4, 5, 7, 255};          // 笔杆深色描边
    constexpr Color kHandleHighlight{74, 78, 88, 170};  // 笔杆细高光
    constexpr Color kFerrule{70, 72, 80, 255};          // 深灰笔箍
    constexpr Color kFerruleEdge{28, 29, 34, 255};      // 笔箍描边
    constexpr Color kFerruleLight{132, 136, 146, 185};  // 笔箍高光
    constexpr Color kBristleWhite{247, 245, 239, 255};  // 白色毫毛亮面
    constexpr Color kBristleShade{218, 215, 207, 255};  // 白色毫毛背光面
    constexpr Color kBristleEdge{112, 106, 96, 210};    // 毫毛轮廓细边

    Vec2 buffer[64];
    auto drawPolygon = [&](const Vec2* points, int count, Color color) {
        if (points == nullptr || count <= 0) {
            return;
        }
        if (count > 64) {
            count = 64;
        }
        for (int i = 0; i < count; ++i) {
            buffer[i] = {points[i].x * scale, points[i].y * scale};
        }
        DrawLocalPolygon(ctx, buffer, count, color);
    };
    auto drawPolyline = [&](const Vec2* points, int count, float thickness, Color color) {
        if (points == nullptr || count <= 0) {
            return;
        }
        if (count > 64) {
            count = 64;
        }
        for (int i = 0; i < count; ++i) {
            buffer[i] = {points[i].x * scale, points[i].y * scale};
        }
        DrawLocalPolyline(ctx, buffer, count, thickness, color);
    };

    // 1) 黑色笔杆：圆角长条（凸多边形），后段握点附近略收圆。
    {
        const Vec2 handle[] = {
            {-6.0f, -1.45f}, {-4.7f, -2.35f}, {27.4f, -2.35f}, {29.0f, -1.55f},
            {29.0f, 1.55f},  {27.4f, 2.35f},  {-4.7f, 2.35f},  {-6.0f, 1.45f},
        };
        drawPolygon(handle, 8, kHandleDark);
        const Vec2 outline[] = {
            {-6.0f, -1.45f}, {-4.7f, -2.35f}, {27.4f, -2.35f}, {29.0f, -1.55f},
            {29.0f, 1.55f},  {27.4f, 2.35f},  {-4.7f, 2.35f},  {-6.0f, 1.45f},
            {-6.0f, -1.45f},
        };
        drawPolyline(outline, 9, std::max(0.9f, 0.42f * scale * zoom), kHandleEdge);
        const Vec2 shine[] = {{-3.8f, 1.05f}, {26.4f, 1.05f}};
        drawPolyline(shine, 2, std::max(0.7f, 0.42f * scale * zoom), kHandleHighlight);
    }

    // 2) 深灰笔箍：连接笔杆与毫毛的短环，比笔杆略粗。
    {
        const Vec2 ferrule[] = {
            {29.0f, -2.9f}, {33.2f, -2.9f}, {33.2f, 2.9f}, {29.0f, 2.9f},
        };
        drawPolygon(ferrule, 4, kFerrule);
        const Vec2 ferruleEdge[] = {
            {29.0f, -2.9f}, {33.2f, -2.9f}, {33.2f, 2.9f}, {29.0f, 2.9f}, {29.0f, -2.9f},
        };
        drawPolyline(ferruleEdge, 5, std::max(0.8f, 0.38f * scale * zoom), kFerruleEdge);
        const Vec2 ferruleShine[] = {{30.0f, 1.7f}, {32.4f, 1.7f}};
        drawPolyline(ferruleShine, 2, std::max(0.7f, 0.45f * scale * zoom), kFerruleLight);
    }

    // 3) 白色毫毛：基部略鼓、向前收尖的笔头，拆分为两个凸四边形与两个三角形，
    //    避免凹多边形在三角扇填充时溢出到轮廓外。
    {
        const Vec2 bristleBase[] = {
            {33.2f, -3.7f}, {38.0f, -5.0f}, {38.0f, 5.0f}, {33.2f, 3.7f},
        };
        drawPolygon(bristleBase, 4, kBristleWhite);
        const Vec2 upperTip[] = {{38.0f, 0.0f}, {38.0f, 5.0f}, {47.8f, 0.0f}};
        drawPolygon(upperTip, 3, kBristleWhite);
        const Vec2 lowerTip[] = {{38.0f, 0.0f}, {47.8f, 0.0f}, {38.0f, -5.0f}};
        drawPolygon(lowerTip, 3, kBristleShade);
        // 毫毛纹理：几条沿笔头方向的浅色细线。
        const Vec2 texUpper[] = {{34.2f, 1.5f}, {41.8f, 1.0f}};
        drawPolyline(texUpper, 2, std::max(0.6f, 0.30f * scale * zoom), Color{255, 255, 250, 170});
        const Vec2 texLower[] = {{34.2f, -1.9f}, {40.4f, -1.35f}};
        drawPolyline(texLower, 2, std::max(0.6f, 0.30f * scale * zoom), Color{150, 146, 136, 130});
        const Vec2 bristleOutline[] = {
            {33.2f, -3.7f}, {38.0f, -5.0f}, {47.8f, 0.0f}, {38.0f, 5.0f},
            {33.2f, 3.7f},
        };
        drawPolyline(bristleOutline, 5, std::max(0.8f, 0.40f * scale * zoom), kBristleEdge);
    }

    // 4) 持有者颜色墨水：浸染笔尖与毫毛边缘墨痕，并带一滴悬在笔尖的墨滴。
    {
        const Color ink = ctx.actorColor;
        const Vec2 inkUpperTip[] = {{39.0f, 0.0f}, {39.0f, 3.45f}, {47.7f, 0.0f}};
        drawPolygon(inkUpperTip, 3, ink);
        const Vec2 inkLowerTip[] = {{39.0f, 0.0f}, {47.7f, 0.0f}, {39.0f, -3.45f}};
        drawPolygon(inkLowerTip, 3, Color{ink.r, ink.g, ink.b, 235});
        // 毫毛上侧与下侧的墨迹条带。
        const Vec2 inkUpperStreak[] = {
            {34.4f, 2.75f}, {40.4f, 2.15f}, {41.0f, 1.28f}, {35.0f, 1.82f},
        };
        drawPolygon(inkUpperStreak, 4, Color{ink.r, ink.g, ink.b, 225});
        const Vec2 inkLowerStreak[] = {
            {35.4f, -1.65f}, {41.6f, -1.25f}, {41.6f, -2.05f}, {35.7f, -2.48f},
        };
        drawPolygon(inkLowerStreak, 4, Color{ink.r, ink.g, ink.b, 205});
        // 笔尖墨滴与分离的小墨点。
        const Vec2 inkDrop[] = {
            {48.3f, 0.35f}, {49.2f, -0.55f}, {48.2f, -1.35f}, {47.35f, -0.45f},
        };
        drawPolygon(inkDrop, 4, ink);
        const Vec2 inkDrip[] = {
            {50.1f, -1.15f}, {50.55f, -1.85f}, {50.0f, -2.4f}, {49.45f, -1.8f},
        };
        drawPolygon(inkDrip, 4, Color{ink.r, ink.g, ink.b, 220});
    }
}

} // namespace sf::front::weapon
