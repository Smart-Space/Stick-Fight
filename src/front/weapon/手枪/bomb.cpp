#include <algorithm>
#include <cmath>

#include "front/shapes.h"
#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

constexpr float kBombBaseLength = 24.0f; // 炸弹设计基准长度（握点到球形弹体中心）
constexpr float kBombBodyRadius = 10.0f; // 炸弹球形弹体基准半径（设计单位）

Vec2 BombLocalToWorld(Vec2 center, Vec2 dir, Vec2 perp, float x, float y) {
    return center + dir * x + perp * y;
}

} // namespace

// 炸弹共用造型：黑色球形弹体 + 顶部黄色引线口 + 灰色弯曲引线。
// 供手持、武器预览与技能投掷实体共用；angle 控制引线与高光随弹体旋转。
void DrawBombShape(const Camera& cam, Vec2 center, float bodyRadius, float angle) {
    const float R = std::max(3.0f, bodyRadius);
    const float scale = R / kBombBodyRadius;
    const float zoom = std::max(0.01f, cam.zoom);
    const Vec2 dir{std::cos(angle), std::sin(angle)};
    const Vec2 perp{-dir.y, dir.x};
    const Vector2 screenCenter = cam.ToScreen(center);

    auto local = [&](float x, float y) {
        return BombLocalToWorld(center, dir, perp, x * scale, y * scale);
    };
    auto localScreen = [&](float x, float y) {
        return cam.ToScreen(local(x, y));
    };
    auto bone = [&](float x0, float y0, float x1, float y1, float thickness, Color color) {
        const Vector2 a = localScreen(x0, y0);
        const Vector2 b = localScreen(x1, y1);
        const float width = std::max(1.0f, thickness * scale * zoom);
        DrawLineEx(a, b, width, color);
        DrawFilledCircle(a, width * 0.5f, color);
        DrawFilledCircle(b, width * 0.5f, color);
    };
    auto polyline = [&](const Vec2* points, int count, float thickness, Color color) {
        if (points == nullptr || count < 2) {
            return;
        }
        const float width = std::max(1.0f, thickness * scale * zoom);
        Vector2 previous = localScreen(points[0].x, points[0].y);
        DrawFilledCircle(previous, width * 0.5f, color);
        for (int i = 1; i < count; ++i) {
            const Vector2 current = localScreen(points[i].x, points[i].y);
            DrawLineEx(previous, current, width, color);
            DrawFilledCircle(current, width * 0.5f, color);
            previous = current;
        }
    };

    constexpr Color kOutline{4, 5, 7, 255};            // 最外圈深色描边
    constexpr Color kRim{38, 42, 49, 255};             // 黑球边缘背光，避免融入暗背景
    constexpr Color kBody{12, 13, 16, 255};            // 黑色球形弹体主体
    constexpr Color kBodyDeep{6, 7, 9, 255};           // 球体底部深色阴影
    constexpr Color kHighlight{112, 121, 136, 190};    // 球面冷灰高光
    constexpr Color kHighlightCore{226, 233, 242, 190}; // 高光最亮点
    constexpr Color kFusePortOutline{64, 43, 5, 255};  // 黄色引线口深色描边
    constexpr Color kFusePort{238, 190, 42, 255};      // 黄色引线口主体
    constexpr Color kFusePortLight{255, 229, 118, 235}; // 引线口亮面
    constexpr Color kFuseOutline{34, 36, 40, 255};     // 灰色引线深色描边
    constexpr Color kFuse{158, 163, 171, 255};         // 灰色引线主体
    constexpr Color kFuseLight{214, 219, 226, 210};    // 灰色引线高光

    // 1) 球形弹体：深色外描边 + 灰黑背光边缘 + 黑色球面 + 底部暗部。
    DrawFilledCircle(screenCenter, R * 1.10f * zoom + std::max(1.0f, zoom * 0.8f), kOutline);
    DrawFilledCircle(screenCenter, R * 1.04f * zoom, kRim);
    DrawFilledCircle(screenCenter, R * 0.99f * zoom, kBody);
    DrawFilledCircle(cam.ToScreen(local(-0.14f, -0.26f)), R * 0.58f * zoom, kBodyDeep);

    // 2) 球面高光弧与亮点，让黑球看起来有体积。
    {
        Vec2 highlightArc[6];
        for (int i = 0; i < 6; ++i) {
            const float theta = 2.02f + static_cast<float>(i) * 0.15f; // 左上象限弧段
            highlightArc[i] = {std::cos(theta) * 0.78f, std::sin(theta) * 0.78f};
        }
        polyline(highlightArc, 6, 0.62f, kHighlight);
        DrawFilledCircle(localScreen(-0.34f, 0.38f), std::max(0.8f, R * 0.13f * zoom),
                         kHighlight);
        DrawFilledCircle(localScreen(-0.38f, 0.43f), std::max(0.6f, R * 0.055f * zoom),
                         kHighlightCore);
    }

    // 3) 顶部灰色弯曲引线（在引线口后方，先画外描边再画灰色主体与高光）。
    const Vec2 fusePath[] = {{0.0f, 11.4f},  {1.3f, 13.8f},  {3.6f, 16.0f},
                             {6.2f, 17.2f},  {8.1f, 16.2f},  {8.4f, 14.9f}};
    polyline(fusePath, 6, 2.25f, kFuseOutline);
    polyline(fusePath, 6, 1.15f, kFuse);
    {
        Vec2 fuseHighlight[] = {{-0.25f, 12.0f}, {0.8f, 14.0f}, {3.0f, 16.0f}, {5.8f, 17.1f}};
        polyline(fuseHighlight, 4, 0.34f, kFuseLight);
    }

    // 4) 黄色引线口：套在球体顶部的短圆柱，带深色描边与亮面。
    bone(0.0f, 8.8f, 0.0f, 11.5f, 4.3f, kFusePortOutline);
    bone(0.0f, 8.9f, 0.0f, 11.35f, 3.1f, kFusePort);
    bone(-0.45f, 9.5f, -0.45f, 11.0f, 0.75f, kFusePortLight);
    // 引线口顶部的小暗环，表现引线插入位置。
    bone(0.0f, 11.25f, 0.0f, 11.55f, 1.35f, kFuseOutline);
    bone(0.0f, 11.35f, 0.0f, 11.55f, 0.75f, kFuse);
}

// 手持炸弹：以握点（手心）为球形弹体中心，半径按武器长度等比缩放。
void DrawBomb(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    const float radius =
        std::max(3.0f, ctx.length * (kBombBodyRadius / kBombBaseLength));
    const Vec2 center = WeaponLocalToWorld(ctx, 0.0f, 0.0f);
    DrawBombShape(*ctx.cam, center, radius, ctx.angle);
}

} // namespace sf::front::weapon
