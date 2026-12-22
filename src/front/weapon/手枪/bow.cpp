#include <algorithm>
#include <initializer_list>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

constexpr float kBowBaseLength = 38.0f; // 弓箭设计基准长度（握点到基准轮廓，与 JSON pendulum.length 对应）

Color BowMix(Color from, Color to, float t) {
    const float k = Clamp(t, 0.0f, 1.0f);
    auto mix = [k](unsigned char a, unsigned char b) -> unsigned char {
        const float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * k;
        return static_cast<unsigned char>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return {mix(from.r, to.r), mix(from.g, to.g), mix(from.b, to.b), from.a};
}

} // namespace

// 弓箭：木色弯弓（上下对称弓臂与深色握把）+ 中间持有者颜色菱形水晶 + 白色弓弦。
// 设计坐标原点为握点，+X 指向瞄准方向，+Y 向上；弓臂主要沿 +Y/-Y 展开。
void DrawBow(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    const float scale = ctx.length / kBowBaseLength; // 整体随 pendulum.length 等比缩放
    const float zoom = ctx.cam->zoom;
    constexpr Color kWoodMain{151, 98, 48, 255};       // 木弓主体
    constexpr Color kWoodShade{99, 61, 29, 255};       // 木弓内侧阴影
    constexpr Color kWoodLight{201, 148, 88, 255};     // 木纹亮面
    constexpr Color kWoodEdge{63, 38, 17, 255};        // 深色木弓描边
    constexpr Color kGripDark{72, 44, 25, 255};        // 握把深木色
    constexpr Color kGripWrap{124, 79, 42, 255};       // 握把缠绕亮条
    constexpr Color kStringWhite{248, 246, 237, 255};  // 白色弓弦
    constexpr Color kCrystalEdge{32, 30, 36, 255};     // 水晶深色边框

    Vec2 buffer[64];
    auto drawPolygon = [&](std::initializer_list<Vec2> points, Color color) {
        int count = 0;
        for (const Vec2& p : points) {
            if (count >= 64) {
                break;
            }
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        DrawLocalPolygon(ctx, buffer, count, color);
    };
    auto drawPolyline = [&](std::initializer_list<Vec2> points, float thickness, Color color) {
        int count = 0;
        for (const Vec2& p : points) {
            if (count >= 64) {
                break;
            }
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        DrawLocalPolyline(ctx, buffer, count, thickness, color);
    };

    // 1) 白色弓弦：位于最底层，从下弓梢连到上弓梢；深色细描边保证浅色背景下可见。
    drawPolyline({{-2.6f, -18.4f}, {-2.6f, 18.4f}}, std::max(1.6f, 1.45f * scale * zoom),
                 Color{55, 43, 31, 135});
    drawPolyline({{-2.6f, -18.4f}, {-2.6f, 18.4f}}, std::max(1.0f, 0.95f * scale * zoom),
                 kStringWhite);

    // 2) 上下木弓臂：从中部握把向两侧弯出，再在弓梢处回收，形成对称反曲弯弓。
    // 弓臂是凹的弯曲带状多边形，而 DrawPolygon 使用 DrawTriangleFan（只适合凸多边形），
    // 因此按横截面拆成若干凸四边形 + 弓梢三角形分别填充，避免填充溢出轮廓。
    const Vec2 upperLimb[] = {
        {0.0f, 3.0f},   {2.4f, 6.8f},   {3.4f, 10.6f},  {2.9f, 14.2f},  {0.8f, 16.8f},
        {-2.6f, 18.4f}, {-1.7f, 16.8f}, {-0.1f, 14.0f}, {0.2f, 10.6f},  {-0.7f, 7.0f},
        {-1.7f, 3.0f},
    };
    const Vec2 lowerLimb[] = {
        {0.0f, -3.0f},   {2.4f, -6.8f},   {3.4f, -10.6f},  {2.9f, -14.2f},  {0.8f, -16.8f},
        {-2.6f, -18.4f}, {-1.7f, -16.8f}, {-0.1f, -14.0f}, {0.2f, -10.6f},  {-0.7f, -7.0f},
        {-1.7f, -3.0f},
    };
    const Vec2 upperOuter[] = {{0.0f, 3.0f},  {2.4f, 6.8f},   {3.4f, 10.6f},
                               {2.9f, 14.2f}, {0.8f, 16.8f}};
    const Vec2 upperInner[] = {{-1.7f, 3.0f}, {-0.7f, 7.0f},  {0.2f, 10.6f},
                               {-0.1f, 14.0f}, {-1.7f, 16.8f}};
    const Vec2 upperTip{-2.6f, 18.4f};
    auto drawLimbFill = [&](float ySign, Color color) {
        for (int i = 0; i < 4; ++i) {
            drawPolygon({{upperOuter[i].x, upperOuter[i].y * ySign},
                         {upperOuter[i + 1].x, upperOuter[i + 1].y * ySign},
                         {upperInner[i + 1].x, upperInner[i + 1].y * ySign},
                         {upperInner[i].x, upperInner[i].y * ySign}},
                        color);
        }
        drawPolygon({{upperOuter[4].x, upperOuter[4].y * ySign},
                     {upperTip.x, upperTip.y * ySign},
                     {upperInner[4].x, upperInner[4].y * ySign}},
                    color);
    };
    drawLimbFill(1.0f, kWoodMain);
    drawLimbFill(-1.0f, kWoodShade);

    // 3) 木弓内外缘高光与深色描边。
    drawPolyline({{2.1f, 7.2f}, {2.9f, 10.6f}, {2.4f, 13.8f}, {0.7f, 16.1f}},
                 std::max(0.8f, 0.85f * scale * zoom), kWoodLight);
    drawPolyline({{2.1f, -7.2f}, {2.9f, -10.6f}, {2.4f, -13.8f}, {0.7f, -16.1f}},
                 std::max(0.8f, 0.85f * scale * zoom), kWoodLight);
    {
        int count = 0;
        for (const Vec2& p : upperLimb) {
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        buffer[count] = {upperLimb[0].x * scale, upperLimb[0].y * scale};
        DrawLocalPolyline(ctx, buffer, count + 1, std::max(1.0f, 0.72f * scale * zoom),
                          kWoodEdge);
    }
    {
        int count = 0;
        for (const Vec2& p : lowerLimb) {
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        buffer[count] = {lowerLimb[0].x * scale, lowerLimb[0].y * scale};
        DrawLocalPolyline(ctx, buffer, count + 1, std::max(1.0f, 0.72f * scale * zoom),
                          kWoodEdge);
    }

    // 4) 中央握把与缠绕条。
    drawPolygon({{-1.9f, -4.2f}, {1.0f, -4.2f}, {1.5f, -2.0f}, {1.5f, 2.0f}, {1.0f, 4.2f},
                 {-1.9f, 4.2f}, {-2.3f, 2.0f}, {-2.3f, -2.0f}},
                kGripDark);
    drawPolyline({{-2.1f, -2.5f}, {1.3f, -2.5f}}, std::max(0.8f, 0.70f * scale * zoom),
                 kGripWrap);
    drawPolyline({{-2.1f, 0.0f}, {1.3f, 0.0f}}, std::max(0.8f, 0.70f * scale * zoom),
                 kGripWrap);
    drawPolyline({{-2.1f, 2.5f}, {1.3f, 2.5f}}, std::max(0.8f, 0.70f * scale * zoom),
                 kGripWrap);

    // 5) 中央菱形水晶：持有者颜色主晶体 + 浅色/深色切面 + 白色高光。
    const float cx = 2.0f;
    const Color crystalMain = ctx.actorColor;
    const Color crystalLight = BowMix(ctx.actorColor, Color{255, 255, 255, 255}, 0.46f);
    const Color crystalBright = BowMix(ctx.actorColor, Color{255, 255, 255, 255}, 0.78f);
    const Color crystalDeep = BowMix(ctx.actorColor, Color{18, 20, 28, 255}, 0.22f);
    Color crystalGlow = BowMix(ctx.actorColor, Color{255, 255, 255, 255}, 0.30f);
    crystalGlow.a = 76;

    // 半透明菱形光晕。
    drawPolygon({{cx, 5.4f}, {5.4f, 0.0f}, {cx, -5.4f}, {-0.9f, 0.0f}}, crystalGlow);
    // 深色边框 + 持有者颜色菱形主体。
    drawPolygon({{cx, 4.6f}, {5.1f, 0.0f}, {cx, -4.6f}, {-0.2f, 0.0f}}, kCrystalEdge);
    drawPolygon({{cx, 3.9f}, {4.6f, 0.0f}, {cx, -3.9f}, {0.2f, 0.0f}}, crystalMain);
    // 左上亮切面与右下暗切面。
    drawPolygon({{cx, 3.9f}, {cx, 0.0f}, {0.2f, 0.0f}}, crystalLight);
    drawPolygon({{cx, 0.0f}, {4.6f, 0.0f}, {cx, -3.9f}}, crystalDeep);
    // 中心白色高光切面与小亮点。
    drawPolygon({{cx, 2.6f}, {cx, 0.3f}, {1.2f, 0.1f}}, crystalBright);
    const Vec2 glintWorld = WeaponLocalToWorld(ctx, (cx - 0.9f) * scale, 1.4f * scale);
    DrawFilledCircle(ctx.cam->ToScreen(glintWorld), std::max(0.9f, 0.72f * scale * zoom),
                     Color{255, 255, 255, 235});
}

} // namespace sf::front::weapon
