#include <algorithm>
#include <cmath>

#include "front/shapes.h"
#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

constexpr float kPoisonBaseLength = 32.0f; // 毒药罐设计基准长度（握点到瓶身最右端）
constexpr float kBulbCenterX = 21.5f;      // 圆底烧杯球心相对握点的本地 x 坐标
constexpr float kBulbRadius = 10.5f;       // 圆底烧杯球体半径（设计单位）
constexpr float kLiquidSurfaceOffsetX = -1.8f; // 毒液液面沿瓶颈轴相对球心的偏移（负值靠瓶颈一侧）
constexpr Color kPoisonGreen{64, 198, 96, 255}; // 毒液主绿色

Color MixRgb(Color from, Color to, float t) {
    const float k = Clamp(t, 0.0f, 1.0f);
    auto mix = [k](unsigned char a, unsigned char b) -> unsigned char {
        const float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * k;
        return static_cast<unsigned char>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return {mix(from.r, to.r), mix(from.g, to.g), mix(from.b, to.b), from.a};
}

Color WithOpacity(Color color, float opacity) {
    color.a = static_cast<unsigned char>(
        Clamp(static_cast<float>(color.a) * opacity, 0.0f, 255.0f));
    return color;
}

// 圆底烧杯造型：短瓶颈 + 圆底球体；球内盛放绿色毒液并与持有者颜色混合。
// 注意：WeaponRenderContext::alpha 是渲染插值系数（每 tick 在 0..1 间变化），
// 不是透明度；这里必须用显式 opacity，避免手持武器随帧插值忽隐忽现。
void DrawPoisonJarInternal(const WeaponRenderContext& ctx, float opacity) {
    const float scale = ctx.length / kPoisonBaseLength;
    const float zoom = ctx.cam->zoom;
    opacity = Clamp(opacity, 0.0f, 1.0f);
    if (opacity <= 0.001f) {
        return;
    }

    Vec2 buffer[40];
    auto drawPolygon = [&](const Vec2* points, int count, Color color) {
        if (count > 40) {
            count = 40;
        }
        for (int i = 0; i < count; ++i) {
            buffer[i] = {points[i].x * scale, points[i].y * scale};
        }
        DrawLocalPolygon(ctx, buffer, count, WithOpacity(color, opacity));
    };
    auto drawPolyline = [&](const Vec2* points, int count, float thickness, Color color) {
        if (count > 40) {
            count = 40;
        }
        for (int i = 0; i < count; ++i) {
            buffer[i] = {points[i].x * scale, points[i].y * scale};
        }
        DrawLocalPolyline(ctx, buffer, count, thickness, WithOpacity(color, opacity));
    };

    // 由毒液绿色与持有者颜色混合得到烧杯内毒液色系。
    const Color liquid = MixRgb(kPoisonGreen, ctx.actorColor, 0.34f); // 绿色为主，混入持有者颜色
    const Color liquidShade = MixRgb(liquid, Color{18, 78, 52, 255}, 0.38f);
    const Color liquidLight = MixRgb(liquid, Color{255, 255, 255, 255}, 0.48f);
    const Color bubbleColor = MixRgb(liquid, Color{255, 255, 255, 255}, 0.68f);
    const Color holderSwirl = MixRgb(ctx.actorColor, Color{255, 255, 255, 255}, 0.28f);

    const Color glassFill{208, 240, 230, 104};     // 半透明玻璃瓶身
    const Color glassEdge{30, 92, 78, 224};        // 玻璃描边
    const Color glassHighlight{246, 255, 251, 178}; // 玻璃高光

    // 瓶颈（握点附近，向瓶身延伸）与瓶口外翻杯沿。
    const Vec2 neck[] = {{-1.5f, -3.8f}, {13.0f, -4.0f}, {13.0f, 4.0f}, {-1.5f, 3.8f}};
    drawPolygon(neck, 4, glassFill);
    const Vec2 lip[] = {{-3.2f, -5.0f}, {-0.6f, -4.4f}, {-0.6f, 4.4f}, {-3.2f, 5.0f}};
    drawPolygon(lip, 4, Color{222, 246, 238, 150});

    // 圆底球体玻璃底。
    Vec2 bulb[28];
    constexpr int kBulbSegments = 24; // 球体圆周分段数
    for (int i = 0; i < kBulbSegments; ++i) {
        const float angle = kTwoPi * static_cast<float>(i) / static_cast<float>(kBulbSegments);
        bulb[i] = {kBulbCenterX + std::cos(angle) * kBulbRadius,
                   std::sin(angle) * kBulbRadius};
    }
    drawPolygon(bulb, kBulbSegments, glassFill);

    // 毒液填充球体远离瓶颈的一侧（圆形区域）；液面弦线沿本地 Y 轴方向，
    // 即垂直于瓶颈轴，静态液面不随 tick 晃动。
    Vec2 liquidPoly[30];
    int liquidCount = 0;
    const float surfaceRatio = Clamp(kLiquidSurfaceOffsetX / kBulbRadius, -0.98f, 0.98f);
    const float surfaceHalfArc = std::acos(surfaceRatio); // 液面两侧交点相对 +X 轴的夹角
    const float startAngle = -surfaceHalfArc;             // 上方交点
    const float endAngle = surfaceHalfArc;                // 下方交点
    constexpr int kLiquidArcSegments = 20; // 毒液远离瓶颈一侧的圆弧分段数
    liquidPoly[liquidCount++] = {kBulbCenterX + std::cos(startAngle) * kBulbRadius,
                                 std::sin(startAngle) * kBulbRadius};
    for (int i = 1; i < kLiquidArcSegments; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kLiquidArcSegments);
        const float angle = startAngle + (endAngle - startAngle) * u;
        liquidPoly[liquidCount++] = {kBulbCenterX + std::cos(angle) * kBulbRadius,
                                     std::sin(angle) * kBulbRadius};
    }
    liquidPoly[liquidCount++] = {kBulbCenterX + std::cos(endAngle) * kBulbRadius,
                                 std::sin(endAngle) * kBulbRadius};
    drawPolygon(liquidPoly, liquidCount, Color{liquid.r, liquid.g, liquid.b, 228});

    // 毒液远离瓶颈一端的暗部：沿瓶底（本地 +X 方向）画一段较窄的弧带，增加液体体积感。
    constexpr int kShadeSegments = 10; // 瓶底暗部弧段数
    Vec2 shadePoly[(kShadeSegments + 1) * 2]; // 弧带外沿+内沿顶点（上下两条弧）
    int shadeCount = 0;
    const float shadeStart = -0.78f; // 以瓶底方向（+X）为中心对称展开
    const float shadeEnd = 0.78f;
    for (int i = 0; i <= kShadeSegments; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kShadeSegments);
        const float angle = shadeStart + (shadeEnd - shadeStart) * u;
        shadePoly[shadeCount++] = {kBulbCenterX + std::cos(angle) * (kBulbRadius - 0.7f),
                                   std::sin(angle) * (kBulbRadius - 0.7f)};
    }
    for (int i = kShadeSegments; i >= 0; --i) {
        const float u = static_cast<float>(i) / static_cast<float>(kShadeSegments);
        const float angle = shadeStart + (shadeEnd - shadeStart) * u;
        shadePoly[shadeCount++] = {kBulbCenterX + std::cos(angle) * (kBulbRadius - 3.0f),
                                   std::sin(angle) * (kBulbRadius - 3.0f)};
    }
    drawPolygon(shadePoly, shadeCount, Color{liquidShade.r, liquidShade.g, liquidShade.b, 150});

    // 液面亮线：一条沿本地 Y 轴横跨球体液面的浅色弧线（垂直于瓶颈轴）。
    {
        Vec2 surface[7];
        constexpr int kSurfaceSegments = 6; // 液面亮线分段数
        const float chord = std::sqrt(std::max(
            0.0f, kBulbRadius * kBulbRadius -
                      kLiquidSurfaceOffsetX * kLiquidSurfaceOffsetX));
        const float surfaceX = kBulbCenterX + kLiquidSurfaceOffsetX;
        for (int i = 0; i <= kSurfaceSegments; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(kSurfaceSegments);
            const float y = -chord * 0.86f + chord * 1.72f * u;
            const float x = surfaceX + std::sin(u * kPi) * 1.0f;
            surface[i] = {x, y};
        }
        drawPolyline(surface, kSurfaceSegments + 1, std::max(1.0f, 0.58f * scale * zoom),
                     Color{liquidLight.r, liquidLight.g, liquidLight.b, 215});
    }

    // 持有者颜色混合的旋涡/小气泡，使不同角色的毒液呈现各自配色。
    {
        Vec2 swirl[9];
        constexpr int kSwirlSegments = 8; // 毒液内部彩色旋涡分段数
        for (int i = 0; i <= kSwirlSegments; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(kSwirlSegments);
            const float angle = 0.35f + u * kPi * 1.55f;
            const float r = 2.6f - 1.5f * u;
            swirl[i] = {kBulbCenterX + 2.4f + std::cos(angle) * r + u * 2.8f,
                        -0.8f + std::sin(angle) * r * 0.60f};
        }
        drawPolyline(swirl, kSwirlSegments + 1, std::max(1.0f, 0.68f * scale * zoom),
                     Color{holderSwirl.r, holderSwirl.g, holderSwirl.b, 188});
    }

    // 毒液中的小气泡（位置固定，保持静态外观）。
    struct PoisonBubble {
        float x;
        float y;
        float radius;
    };
    const PoisonBubble bubbles[] = {{kBulbCenterX + 1.2f, -4.8f, 1.40f},
                                    {kBulbCenterX + 4.6f, -2.2f, 1.05f},
                                    {kBulbCenterX + 2.8f, 3.4f, 1.15f},
                                    {kBulbCenterX + 6.4f, 2.6f, 0.85f}};
    for (const PoisonBubble& bubble : bubbles) {
        const Vec2 local{bubble.x * scale, bubble.y * scale};
        const float radius = bubble.radius * scale * zoom;
        const Vector2 screen = ctx.cam->ToScreen(WeaponLocalToWorld(ctx, local.x, local.y));
        DrawFilledCircle(screen, std::max(0.7f, radius), WithOpacity(bubbleColor, opacity));
    }

    // 玻璃高光：球体左上侧一条弧线 + 瓶颈右侧细高光。
    {
        Vec2 highlight[6];
        constexpr int kHighlightSegments = 5; // 球体高光弧分段数
        for (int i = 0; i <= kHighlightSegments; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(kHighlightSegments);
            const float angle = 2.18f + u * 0.72f;
            highlight[i] = {kBulbCenterX + std::cos(angle) * (kBulbRadius - 2.1f),
                            std::sin(angle) * (kBulbRadius - 2.1f)};
        }
        drawPolyline(highlight, kHighlightSegments + 1, std::max(1.0f, 0.78f * scale * zoom),
                     glassHighlight);
    }
    const Vec2 neckHighlight[] = {{1.6f, 2.4f}, {10.6f, 2.6f}};
    drawPolyline(neckHighlight, 2, std::max(1.0f, 0.56f * scale * zoom),
                 Color{glassHighlight.r, glassHighlight.g, glassHighlight.b, 145});

    // 深绿色外描边：球体圆环 + 瓶颈两条侧边 + 瓶口杯沿。
    Vec2 bulbOutline[kBulbSegments + 1];
    for (int i = 0; i < kBulbSegments; ++i) {
        bulbOutline[i] = bulb[i];
    }
    bulbOutline[kBulbSegments] = bulb[0];
    drawPolyline(bulbOutline, kBulbSegments + 1, std::max(1.2f, 0.86f * scale * zoom),
                 glassEdge);
    const Vec2 neckSides[] = {{-1.5f, -3.8f}, {12.2f, -4.0f}};
    drawPolyline(neckSides, 2, std::max(1.1f, 0.7f * scale * zoom), glassEdge);
    const Vec2 neckSidesBottom[] = {{-1.5f, 3.8f}, {12.2f, 4.0f}};
    drawPolyline(neckSidesBottom, 2, std::max(1.1f, 0.7f * scale * zoom), glassEdge);
    const Vec2 lipOutline[] = {{-3.2f, -5.0f}, {-3.2f, 5.0f}};
    drawPolyline(lipOutline, 2, std::max(1.2f, 0.84f * scale * zoom), glassEdge);
}

} // namespace

// 毒药罐：圆底烧杯（短瓶颈 + 球体）+ 绿色毒液，毒液与持有者颜色混合。
void DrawPoisonJar(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    DrawPoisonJarInternal(ctx, 1.0f); // 手持武器始终保持完全不透明
}

// 供技能渲染复用：绘制一个居中于 bulbCenter、球体视觉半径为 bulbRadius 的毒药罐小瓶。
void DrawPoisonJarBottle(const Camera& cam, Vec2 bulbCenter, float bulbRadius, float angle,
                         Color actorColor, float alpha) {
    const float scale = std::max(0.1f, bulbRadius / kBulbRadius);
    const float length = kPoisonBaseLength * scale;
    const Vec2 dir{std::cos(angle), std::sin(angle)};
    const Vec2 perp{-dir.y, dir.x};

    WeaponRenderContext ctx{};
    ctx.cam = &cam;
    ctx.grip = bulbCenter - dir * (kBulbCenterX * scale);
    ctx.dir = dir;
    ctx.perp = perp;
    ctx.angle = angle;
    ctx.length = length;
    ctx.actorColor = actorColor;
    DrawPoisonJarInternal(ctx, alpha);
}

} // namespace sf::front::weapon
