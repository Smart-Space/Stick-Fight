#include <algorithm>
#include <cmath>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

constexpr float kMagicWandBaseLength = 40.0f; // 魔法棒设计基准长度（握点到星头尖端）
constexpr float kStarCenterX = 31.6f;         // 顶部五角星中心相对握点的本 x 坐标
constexpr float kStarOuterRadius = 8.4f;      // 五角星外顶点半径（设计单位）
constexpr float kStarInnerRadius = 3.25f;     // 五角星内凹顶点半径（设计单位，约 0.387 倍保持标准五角星）
constexpr float kStarGlowOuterRadius = 9.8f;  // 五角星光晕外顶点半径（设计单位）
constexpr float kStarGlowInnerRadius = 4.15f; // 五角星光晕内凹顶点半径（设计单位）

Color MagicWandMix(Color from, Color to, float t) {
    const float k = Clamp(t, 0.0f, 1.0f);
    auto mix = [k](unsigned char a, unsigned char b) -> unsigned char {
        const float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * k;
        return static_cast<unsigned char>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return {mix(from.r, to.r), mix(from.g, to.g), mix(from.b, to.b), from.a};
}

} // namespace

// 魔法棒：黑色细手柄 + 黄色小护手与金色连接段 + 顶部持有者颜色的五角星。
// 设计坐标原点为握点，+X 指向星头，+Y 垂直魔杖向上；草图基准长度 40。
// 与星头同段的部分对应 sim 刃部 23.5..40 的普通攻击伤害区间。
void DrawMagicWand(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    const float scale = ctx.length / kMagicWandBaseLength;
    const float zoom = ctx.cam->zoom;
    constexpr Color kHandleDark{18, 19, 23, 255};       // 黑色手柄主体
    constexpr Color kHandleEdge{4, 5, 7, 255};          // 手柄深色描边
    constexpr Color kHandleHighlight{78, 82, 94, 175};  // 手柄细高光
    constexpr Color kGuardYellow{250, 204, 21, 255};    // 黄色护手主体
    constexpr Color kGuardLight{254, 240, 138, 255};    // 黄色护手亮面
    constexpr Color kGuardEdge{132, 86, 4, 255};        // 黄色护手深金描边
    constexpr Color kGoldStem{234, 176, 16, 255};       // 护手到星头的金色连接段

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
    auto buildStar = [](Vec2* points, float outerRadius, float innerRadius) {
        for (int i = 0; i < 10; ++i) {
            const float radius = (i & 1) == 0 ? outerRadius : innerRadius;
            const float angle = static_cast<float>(i) * (kPi / 5.0f);
            points[i] = {kStarCenterX + std::cos(angle) * radius,
                         std::sin(angle) * radius};
        }
    };
    // 凹五角星不能用三角扇直接填充：从星心向 10 条边逐个三角剖分。
    auto drawStarFilled = [&](const Vec2* starPoints, Color color) {
        const Vec2 center{kStarCenterX, 0.0f};
        for (int i = 0; i < 10; ++i) {
            const Vec2 triangle[] = {center, starPoints[i], starPoints[(i + 1) % 10]};
            drawPolygon(triangle, 3, color);
        }
    };

    // 1) 五角星光晕（恢复原样式）：置于最底层，使用持有者颜色与白色混合的半透明星形。
    {
        Vec2 glowStar[10];
        buildStar(glowStar, kStarGlowOuterRadius, kStarGlowInnerRadius);
        const Color glowColor = MagicWandMix(ctx.actorColor, Color{255, 255, 255, 255}, 0.45f);
        drawStarFilled(glowStar, Color{glowColor.r, glowColor.g, glowColor.b, 68});
    }

    // 2) 黑色手柄：比旧版更短、更细，保持圆角端帽与上缘细高光。
    {
        const Vec2 handle[] = {
            {-4.8f, -0.95f}, {-3.9f, -1.65f}, {18.7f, -1.65f}, {19.8f, -1.00f},
            {19.8f, 1.00f},  {18.7f, 1.65f},  {-3.9f, 1.65f},  {-4.8f, 0.95f},
        };
        drawPolygon(handle, 8, kHandleDark);
        const Vec2 outline[] = {
            {-4.8f, -0.95f}, {-3.9f, -1.65f}, {18.7f, -1.65f}, {19.8f, -1.00f},
            {19.8f, 1.00f},  {18.7f, 1.65f},  {-3.9f, 1.65f},  {-4.8f, 0.95f},
            {-4.8f, -0.95f},
        };
        drawPolyline(outline, 9, std::max(0.9f, 0.42f * scale * zoom), kHandleEdge);
        const Vec2 shine[] = {{-3.2f, 0.82f}, {18.0f, 0.82f}};
        drawPolyline(shine, 2, std::max(0.7f, 0.45f * scale * zoom), kHandleHighlight);
    }

    // 3) 金色连接段：从护手伸入五角星左侧内凹处，位于星体下层。
    {
        const Vec2 stem[] = {
            {22.8f, -1.25f}, {29.6f, -1.55f}, {29.6f, 1.55f}, {22.8f, 1.25f},
        };
        drawPolygon(stem, 4, kGoldStem);
    }

    // 4) 黄色小护手：垂直于魔杖轴线的对称护手，缩短并收窄。
    {
        const Vec2 guard[] = {
            {19.9f, -4.0f}, {20.8f, -6.5f}, {22.4f, -6.5f}, {23.4f, -4.0f}, {23.8f, 0.0f},
            {23.4f, 4.0f},  {22.4f, 6.5f},  {20.8f, 6.5f},  {19.9f, 4.0f},  {19.4f, 0.0f},
        };
        drawPolygon(guard, 10, kGuardYellow);
        const Vec2 guardLight[] = {
            {20.5f, 1.7f}, {21.2f, 5.3f}, {22.1f, 5.3f}, {21.6f, 1.7f},
        };
        drawPolygon(guardLight, 4, kGuardLight);
        const Vec2 guardOutline[] = {
            {19.9f, -4.0f}, {20.8f, -6.5f}, {22.4f, -6.5f}, {23.4f, -4.0f}, {23.8f, 0.0f},
            {23.4f, 4.0f},  {22.4f, 6.5f},  {20.8f, 6.5f},  {19.9f, 4.0f},  {19.4f, 0.0f},
            {19.9f, -4.0f},
        };
        drawPolyline(guardOutline, 11, std::max(0.9f, 0.55f * scale * zoom), kGuardEdge);
    }

    // 5) 顶部五角星：标准五角星比例（外/内半径约 0.387），一尖朝 +X；
    //    去掉深色描边，恢复为持有者颜色纯色星形填充 + 原样式浅色内部高光。
    {
        Vec2 star[10];
        buildStar(star, kStarOuterRadius, kStarInnerRadius);
        drawStarFilled(star, ctx.actorColor);

        // 原样式内部浅色高光块（保持持有者主色，不改变五角星轮廓）。
        const Color glintColor = MagicWandMix(ctx.actorColor, Color{255, 255, 255, 255}, 0.58f);
        const Vec2 leftGlint[] = {
            {28.7f, 0.94f}, {29.5f, 0.14f}, {30.2f, 0.24f}, {29.3f, 1.27f},
        };
        drawPolygon(leftGlint, 4, Color{glintColor.r, glintColor.g, glintColor.b, 205});
    }
}

} // namespace sf::front::weapon
