#include <cmath>
#include <initializer_list>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

Color MixLaserColor(Color from, Color to, float t, unsigned char alpha) {
    const float k = Clamp(t, 0.0f, 1.0f);
    auto mix = [k](unsigned char a, unsigned char b) -> unsigned char {
        const float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * k;
        return static_cast<unsigned char>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return {mix(from.r, to.r), mix(from.g, to.g), mix(from.b, to.b), alpha};
}

} // namespace

// 激光枪：参考 laser_schema.json 的枪身轮廓，以蓝色为主体、黄色作饰条；
// 中央凹槽里的发射水晶使用持有者颜色叠加白色半透明，并随 tick 轻微呼吸发光。
void DrawLaser(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr float kBaseLength = 34.0f; // 设计基准长度（与 schema guides.length 一致）
    const float scale = ctx.length / kBaseLength;
    const float lineZoom = ctx.cam->zoom; // 折线宽度为屏幕像素，需要随相机缩放
    constexpr Color kBodyBlue{37, 99, 235, 255};        // 枪身主体蓝
    constexpr Color kBodyBlueShade{21, 62, 166, 255};   // 枪身下侧深蓝阴影
    constexpr Color kBodyBlueLight{96, 165, 250, 255};  // 枪身上缘亮蓝
    constexpr Color kAccentYellow{250, 204, 21, 255};   // 黄色饰条
    constexpr Color kAccentYellowSoft{253, 224, 71, 255}; // 黄色高光
    constexpr Color kOutline{17, 46, 112, 255};         // 深蓝描边

    Vec2 buffer[32];
    auto drawPolygon = [&](std::initializer_list<Vec2> points, Color color) {
        int count = 0;
        for (const Vec2& p : points) {
            if (count >= 32) {
                break;
            }
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        DrawLocalPolygon(ctx, buffer, count, color);
    };
    auto drawPolyline = [&](std::initializer_list<Vec2> points, float thickness, Color color) {
        int count = 0;
        for (const Vec2& p : points) {
            if (count >= 32) {
                break;
            }
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        DrawLocalPolyline(ctx, buffer, count, thickness, color);
    };

    // 外轮廓：上/下双臂围出中间开放的能量通道（schema 1~3 号折线合并）。
    const Vec2 shell[] = {
        {0.0f, 0.0f},  {0.0f, 1.0f},  {1.0f, 3.0f},  {3.0f, 5.0f},  {5.0f, 6.0f},
        {34.0f, 6.0f}, {30.0f, 2.0f}, {8.0f, 2.0f},  {6.0f, 1.0f},  {5.0f, 0.0f},
        {6.0f, -1.0f}, {8.0f, -2.0f}, {30.0f, -2.0f}, {34.0f, -6.0f}, {5.0f, -6.0f},
        {3.0f, -5.0f}, {1.0f, -3.0f}, {0.0f, -1.0f},
    };
    {
        int count = 0;
        for (const Vec2& p : shell) {
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        DrawLocalPolygon(ctx, buffer, count, kBodyBlue);
    }
    // 下侧深蓝阴影，让蓝色主体更有层次。
    drawPolygon({{0.0f, 0.0f}, {0.0f, -1.0f}, {1.0f, -3.0f}, {3.0f, -5.0f}, {5.0f, -6.0f},
                 {34.0f, -6.0f}, {30.0f, -2.0f}, {8.0f, -2.0f}, {6.0f, -1.0f}, {5.0f, 0.0f}},
                kBodyBlueShade);
    // 上缘亮蓝面板。
    drawPolygon({{2.8f, 4.7f}, {5.0f, 5.6f}, {33.0f, 5.6f}, {31.5f, 4.4f}, {5.5f, 4.4f}},
                kBodyBlueLight);

    // 黄色饰条：沿上/下外缘与通道内缘排列，蓝色仍占主体面积。
    drawPolyline({{3.0f, 5.0f}, {5.0f, 6.0f}, {34.0f, 6.0f}},
                 std::max(1.0f, 0.95f * scale * lineZoom), kAccentYellow);
    drawPolyline({{3.0f, -5.0f}, {5.0f, -6.0f}, {34.0f, -6.0f}},
                 std::max(1.0f, 0.85f * scale * lineZoom), kAccentYellow);
    drawPolyline({{30.0f, 2.0f}, {8.0f, 2.0f}, {6.0f, 1.0f}, {5.0f, 0.0f}, {6.0f, -1.0f},
                  {8.0f, -2.0f}, {30.0f, -2.0f}},
                 std::max(1.0f, 0.72f * scale * lineZoom), kAccentYellowSoft);
    // 枪尾 / 握把附近的小块黄色点缀。
    drawPolygon({{0.8f, 0.6f}, {1.4f, 1.9f}, {2.1f, 2.9f}, {1.5f, 2.4f}, {0.6f, 1.0f}},
                kAccentYellowSoft);

    // 深蓝外描边。
    {
        int count = 0;
        for (const Vec2& p : shell) {
            buffer[count++] = {p.x * scale, p.y * scale};
        }
        buffer[count] = buffer[0];
        DrawLocalPolyline(ctx, buffer, count + 1, std::max(1.0f, 0.62f * scale * lineZoom),
                          kOutline);
    }

    // 中央发射水晶：持有者颜色叠加白色半透明，静态切面 + 高光，不随 tick 呼吸闪烁。
    const Color crystalMain =
        MixLaserColor(ctx.actorColor, Color{255, 255, 255, 255}, 0.52f, 205);
    const Color crystalFacet =
        MixLaserColor(ctx.actorColor, Color{255, 255, 255, 255}, 0.74f, 225);
    const Color crystalGlow =
        MixLaserColor(ctx.actorColor, Color{255, 255, 255, 255}, 0.28f, 72);
    const Color crystalCore{255, 255, 255, 215};

    // 光晕三角形（比水晶略大）。
    drawPolygon({{6.6f, 3.2f}, {15.5f, 0.0f}, {6.6f, -3.2f}}, crystalGlow);
    // 水晶主体：schema 4 号折线 (8,2)->(14,0)->(8,-2)。
    drawPolygon({{8.0f, 2.0f}, {14.0f, 0.0f}, {8.0f, -2.0f}}, crystalMain);
    // 左半切面提亮，表现晶体折面。
    drawPolygon({{8.0f, 2.0f}, {11.0f, 0.0f}, {8.0f, -2.0f}}, crystalFacet);
    // 中线高光与晶体棱线。
    drawPolyline({{8.6f, 0.0f}, {13.4f, 0.0f}}, std::max(1.0f, 0.55f * scale * lineZoom),
                 crystalCore);
    drawPolyline({{8.0f, 2.0f}, {14.0f, 0.0f}, {8.0f, -2.0f}},
                 std::max(1.0f, 0.48f * scale * lineZoom), crystalCore);
    // 水晶底座（枪身连接处的小蓝块）。
    drawPolygon({{5.6f, 1.1f}, {8.2f, 1.5f}, {8.2f, -1.5f}, {5.6f, -1.1f}}, kBodyBlueShade);
}

} // namespace sf::front::weapon
