#include <algorithm>
#include <cmath>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

constexpr float kTridentBaseLength = 56.0f;     // 三叉戟设计基准长度（握点到戟尖）
constexpr float kTridentHeadBaseLength = 20.0f; // 戟刃部分设计基准长度（x 0..20）
constexpr float kTridentHeadStart = 36.0f;      // 戟刃相对握点的设计起点 x

Color MixTridentColor(Color from, Color to, float t) {
    const float k = Clamp(t, 0.0f, 1.0f);
    auto mix = [k](unsigned char a, unsigned char b) -> unsigned char {
        const float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * k;
        return static_cast<unsigned char>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return {mix(from.r, to.r), mix(from.g, to.g), mix(from.b, to.b), from.a};
}

struct TridentHeadPalette {
    Color main{};
    Color light{};
    Color dark{};
    Color outline{};
};

// 戟刃几何：三根向前收尖的戟齿（中央主齿 + 上下对称侧齿），
// base 为戟刃根部中心，+X 沿 dir 指向戟尖，+Y 沿 perp 向上。
void DrawTridentHeadGeometry(const Camera& cam, Vec2 base, Vec2 dir, Vec2 perp, float scale,
                             const TridentHeadPalette& palette) {
    auto P = [&](const Vec2& local) -> Vec2 {
        return base + dir * (local.x * scale) + perp * (local.y * scale);
    };
    auto fill = [&](const Vec2* localPts, int count, Color color) {
        Vec2 worldPts[10];
        for (int i = 0; i < count && i < 10; ++i) {
            worldPts[i] = P(localPts[i]);
        }
        DrawPolygon(cam, worldPts, count, color);
    };
    auto outlineClosed = [&](const Vec2* localPts, int count, Color color) {
        Vec2 worldPts[12];
        for (int i = 0; i < count && i < 11; ++i) {
            worldPts[i] = P(localPts[i]);
        }
        worldPts[count] = worldPts[0];
        const float thickness = std::max(1.0f, 0.62f * cam.zoom * Clamp(scale, 0.75f, 1.5f));
        DrawPolyline(cam, worldPts, count + 1, thickness, color);
    };

    // 中央主齿
    const Vec2 central[] = {{0.0f, -2.2f}, {9.8f, -1.8f}, {20.0f, 0.0f},
                            {9.8f, 1.8f},  {0.0f, 2.2f}};
    const Vec2 upperRoot[] = {{0.4f, 1.2f}, {3.6f, 6.2f}, {3.0f, 7.8f}, {0.0f, 3.2f}};
    const Vec2 upperTine[] = {{3.6f, 6.2f},  {15.8f, 6.2f}, {19.8f, 7.05f},
                              {15.4f, 7.8f}, {3.0f, 7.8f}};
    const Vec2 lowerRoot[] = {{0.4f, -1.2f}, {3.6f, -6.2f}, {3.0f, -7.8f}, {0.0f, -3.2f}};
    const Vec2 lowerTine[] = {{3.6f, -6.2f},  {15.8f, -6.2f}, {19.8f, -7.05f},
                              {15.4f, -7.8f}, {3.0f, -7.8f}};
    const Vec2 upperOutline[] = {{0.4f, 1.2f},  {3.6f, 6.2f},  {15.8f, 6.2f}, {19.8f, 7.05f},
                                 {15.4f, 7.8f}, {3.0f, 7.8f},  {0.0f, 3.2f}};
    const Vec2 lowerOutline[] = {{0.4f, -1.2f},  {3.6f, -6.2f},  {15.8f, -6.2f}, {19.8f, -7.05f},
                                 {15.4f, -7.8f}, {3.0f, -7.8f},  {0.0f, -3.2f}};
    const Vec2 centralLight[] = {{0.8f, -1.1f}, {9.6f, -0.8f}, {17.6f, 0.0f}, {9.6f, 0.0f}};
    const Vec2 upperLight[] = {{3.0f, 6.75f}, {15.6f, 6.75f}, {18.0f, 7.05f},
                               {15.3f, 7.35f}, {3.0f, 7.35f}};
    const Vec2 lowerDark[] = {{3.0f, -7.35f}, {15.3f, -7.35f}, {18.0f, -7.05f},
                              {15.6f, -6.75f}, {3.0f, -6.75f}};

    fill(upperRoot, 4, palette.main);
    fill(upperTine, 5, palette.main);
    fill(lowerRoot, 4, palette.main);
    fill(lowerTine, 5, palette.main);
    fill(central, 5, palette.main);
    fill(upperLight, 5, palette.light);
    fill(lowerDark, 5, palette.dark);
    fill(centralLight, 4, palette.light);
    outlineClosed(central, 5, palette.outline);
    outlineClosed(upperOutline, 7, palette.outline);
    outlineClosed(lowerOutline, 7, palette.outline);
}

} // namespace

// 三叉戟共用戟刃造型（仅戟刃，不含长柄）：供小技能虚拟幻影以持有者颜色半透明放大绘制。
// center 为戟刃视觉中心，headLength 为戟刃设计长度，angle 为戟尖方向。
void DrawTridentHeadShape(const Camera& cam, Vec2 center, float headLength, float angle,
                          Color color) {
    const float length = std::max(3.0f, headLength);
    const float scale = length / kTridentHeadBaseLength;
    const Vec2 dir{std::cos(angle), std::sin(angle)};
    const Vec2 perp{-dir.y, dir.x};
    const Vec2 base = center - dir * (length * 0.5f);
    TridentHeadPalette palette{};
    palette.main = color;
    palette.light = MixTridentColor(color, Color{255, 255, 255, 255}, 0.52f);
    palette.dark = MixTridentColor(color, Color{8, 14, 24, 255}, 0.34f);
    palette.outline = MixTridentColor(color, Color{255, 255, 255, 255}, 0.16f);
    DrawTridentHeadGeometry(cam, base, dir, perp, scale, palette);
}

// 三叉戟：深蓝长柄 + 金色戟格 + 银白三叉戟刃；握点为原点，+X 指向戟尖。
// 设计基准长度 56，戟刃从 x=36 延伸到 x=56（与 sim 普通攻击刃部区间一致）。
void DrawTrident(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    const float scale = ctx.length / kTridentBaseLength;
    const float zoom = ctx.cam->zoom;
    const float shaftW = std::max(2.0f, 3.8f * scale * zoom);
    const float outlineW = shaftW + std::max(1.0f, 1.15f * scale * zoom);

    constexpr Color kShaftOutline{10, 20, 32, 255};     // 长柄深色描边
    constexpr Color kShaftMain{46, 78, 106, 255};       // 深蓝长柄主体
    constexpr Color kShaftDeep{24, 44, 66, 255};        // 长柄尾段暗部
    constexpr Color kShaftHighlight{132, 176, 206, 190}; // 长柄上缘细高光
    constexpr Color kCollarOutline{56, 38, 14, 255};    // 金色戟格描边
    constexpr Color kCollar{214, 174, 82, 255};         // 金色戟格主体
    constexpr Color kCollarLight{255, 232, 160, 220};   // 金色戟格高光
    constexpr Color kHeadOutline{18, 28, 42, 255};      // 戟刃深色描边
    constexpr Color kHeadMain{198, 216, 232, 255};      // 银白戟刃主体
    constexpr Color kHeadLight{244, 250, 255, 240};     // 戟刃受光面
    constexpr Color kHeadDark{118, 148, 176, 240};      // 戟刃背光面

    // 1) 长柄：尾端一小段更深，整段带深色描边与上缘高光。
    const float buttX = -8.0f * scale;
    const float headBaseX = kTridentHeadStart * scale;
    DrawLocalBone(ctx, buttX, 0.0f, headBaseX, 0.0f, outlineW, kShaftOutline);
    DrawLocalBone(ctx, buttX, 0.0f, headBaseX, 0.0f, shaftW, kShaftMain);
    DrawLocalBone(ctx, buttX, 0.0f, -5.0f * scale, 0.0f, shaftW, kShaftDeep);
    {
        const Vec2 shine[] = {{-6.4f * scale, 0.72f * scale}, {32.0f * scale, 0.72f * scale}};
        DrawLocalPolyline(ctx, shine, 2, std::max(0.7f, 0.42f * scale * zoom), kShaftHighlight);
    }

    // 2) 金色戟格：位于长柄与戟刃连接处，带描边与高光。
    {
        const Vec2 collarPts[] = {
            {30.5f * scale, -2.4f * scale}, {37.2f * scale, -2.9f * scale},
            {37.2f * scale, 2.9f * scale},  {30.5f * scale, 2.4f * scale},
        };
        DrawLocalPolygon(ctx, collarPts, 4, kCollarOutline);
        const Vec2 collarInner[] = {
            {31.2f * scale, -1.8f * scale}, {36.6f * scale, -2.15f * scale},
            {36.6f * scale, 2.15f * scale}, {31.2f * scale, 1.8f * scale},
        };
        DrawLocalPolygon(ctx, collarInner, 4, kCollar);
        const Vec2 collarShine[] = {
            {31.8f * scale, 0.75f * scale}, {36.0f * scale, 0.9f * scale},
            {36.0f * scale, 1.45f * scale}, {31.8f * scale, 1.3f * scale},
        };
        DrawLocalPolygon(ctx, collarShine, 4, kCollarLight);
    }

    // 3) 持有者颜色小宝石：嵌在戟格中央，呼应技能幻影配色。
    {
        const Vec2 gem[] = {
            {34.1f * scale, 0.0f}, {35.2f * scale, 1.15f * scale},
            {36.3f * scale, 0.0f}, {35.2f * scale, -1.15f * scale},
        };
        DrawLocalPolygon(ctx, gem, 4, ctx.actorColor);
    }

    // 4) 三叉戟刃：银白三齿，与手持/技能幻影共用同一几何。
    TridentHeadPalette palette{};
    palette.main = kHeadMain;
    palette.light = kHeadLight;
    palette.dark = kHeadDark;
    palette.outline = kHeadOutline;
    const Vec2 headBase = WeaponLocalToWorld(ctx, headBaseX, 0.0f);
    DrawTridentHeadGeometry(*ctx.cam, headBase, ctx.dir, ctx.perp, scale, palette);
}

} // namespace sf::front::weapon
