#include <algorithm>
#include <cmath>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

constexpr float kIceConeBaseLength = 46.0f; // 冰锥设计基准长度（握点到尖端）

Color IceConeMix(Color from, Color to, float t) {
    const float k = Clamp(t, 0.0f, 1.0f);
    auto mix = [k](unsigned char a, unsigned char b) -> unsigned char {
        const float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * k;
        return static_cast<unsigned char>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return {mix(from.r, to.r), mix(from.g, to.g), mix(from.b, to.b), from.a};
}

} // namespace

// 冰锥：尖细长的淡蓝色三角形冰锥主体，配短深蓝握柄与持有者颜色碎冰。
// 设计坐标原点为握点，+X 指向冰锥尖端，+Y 垂直冰锥向上；草图基准长度 46。
// 握柄（x < 4）不参与普通攻击，冰锥主体（x 4..46）对应 sim 刃部区间。
void DrawIceCone(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    const float scale = ctx.length / kIceConeBaseLength;
    const float zoom = ctx.cam->zoom;
    constexpr Color kGripDark{34, 62, 90, 255};        // 深蓝握柄主体
    constexpr Color kGripEdge{16, 34, 52, 255};        // 握柄深色边缘
    constexpr Color kGripHighlight{104, 148, 178, 180}; // 握柄上缘细高光
    constexpr Color kIceOuter{154, 216, 246, 238};     // 外层淡蓝冰体
    constexpr Color kIceLight{224, 246, 255, 225};     // 受光面浅白冰层
    constexpr Color kIceDeep{98, 174, 224, 210};       // 背光面淡蓝阴影
    constexpr Color kIceEdge{112, 188, 232, 230};      // 冰锥轮廓冷蓝细边
    constexpr Color kIceCore{246, 253, 255, 195};      // 冰锥内部白色反光线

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

    // 1) 淡蓝色冰晕（置于最底层）：比主体略大一圈的半透明三角形。
    {
        const Vec2 glow[] = {{3.2f, -5.4f}, {47.2f, 0.0f}, {3.2f, 5.4f}};
        const Color glowColor = IceConeMix(kIceOuter, Color{255, 255, 255, 255}, 0.25f);
        drawPolygon(glow, 3, Color{glowColor.r, glowColor.g, glowColor.b, 46});
    }

    // 2) 深蓝握柄：位于握点附近及后方，握点前端与冰锥主体相接。
    {
        const Vec2 grip[] = {
            {-5.6f, -0.95f}, {-4.5f, -1.7f}, {4.2f, -1.7f}, {4.2f, 1.7f},
            {-4.5f, 1.7f},  {-5.6f, 0.95f},
        };
        drawPolygon(grip, 6, kGripDark);
        const Vec2 gripOutline[] = {
            {-5.6f, -0.95f}, {-4.5f, -1.7f}, {4.2f, -1.7f}, {4.2f, 1.7f},
            {-4.5f, 1.7f},   {-5.6f, 0.95f}, {-5.6f, -0.95f},
        };
        drawPolyline(gripOutline, 7, std::max(0.9f, 0.45f * scale * zoom), kGripEdge);
        const Vec2 shine[] = {{-4.0f, 0.85f}, {3.6f, 0.85f}};
        drawPolyline(shine, 2, std::max(0.7f, 0.40f * scale * zoom), kGripHighlight);
    }

    // 3) 淡蓝色冰锥主体：尖细长三角形，从 x=4 一直收尖到 x=46。
    {
        const Vec2 body[] = {{4.0f, -4.2f}, {46.0f, 0.0f}, {4.0f, 4.2f}};
        drawPolygon(body, 3, kIceOuter);

        // 上侧受光面与下侧背光面：沿同一尖端收窄，让冰体有棱面层次。
        const Vec2 highlight[] = {{5.0f, 0.55f}, {35.2f, 0.55f}, {5.0f, 3.35f}};
        drawPolygon(highlight, 3, kIceLight);
        const Vec2 shadow[] = {{5.0f, -3.3f}, {35.2f, -0.55f}, {5.0f, -0.55f}};
        drawPolygon(shadow, 3, kIceDeep);

        // 冷蓝色细轮廓与内部白色反光线。
        const Vec2 outline[] = {{4.0f, -4.2f}, {46.0f, 0.0f}, {4.0f, 4.2f}};
        drawPolyline(outline, 3, std::max(1.0f, 0.52f * scale * zoom), kIceEdge);
        const Vec2 core[] = {{7.0f, 1.85f}, {34.0f, 0.55f}};
        drawPolyline(core, 2, std::max(0.8f, 0.42f * scale * zoom), kIceCore);
    }

    // 4) 持有者颜色碎冰：附着在冰锥两侧及基部的尖锐小冰片。
    {
        const Color shard = ctx.actorColor;
        const Color shardLight = IceConeMix(ctx.actorColor, Color{255, 255, 255, 255}, 0.28f);
        const Vec2 lowerBase[] = {{4.8f, -3.5f}, {11.8f, -7.0f}, {13.2f, -3.9f}};
        drawPolygon(lowerBase, 3, shard);
        const Vec2 upperBase[] = {{6.0f, 3.3f}, {4.0f, 6.6f}, {10.8f, 4.2f}};
        drawPolygon(upperBase, 3, shardLight);
        const Vec2 upperMid[] = {{17.0f, 2.4f}, {20.3f, 4.7f}, {23.0f, 1.8f}};
        drawPolygon(upperMid, 3, shard);
        const Vec2 lowerMid[] = {{23.5f, -1.7f}, {27.2f, -3.9f}, {29.5f, -1.2f}};
        drawPolygon(lowerMid, 3, shardLight);
        const Vec2 upperTip[] = {{32.5f, 0.9f}, {34.6f, 2.2f}, {36.4f, 0.55f}};
        drawPolygon(upperTip, 3, shard);

        // 握柄附近两枚脱离主体的细小碎冰，强调“碎冰”四散感。
        const Vec2 chipLow[] = {
            {-0.4f, -5.7f}, {1.1f, -6.9f}, {2.3f, -5.7f}, {0.9f, -4.9f},
        };
        drawPolygon(chipLow, 4, shard);
        const Vec2 chipHigh[] = {
            {-1.8f, 5.2f}, {-0.5f, 6.5f}, {0.6f, 5.4f}, {-0.3f, 4.6f},
        };
        drawPolygon(chipHigh, 4, shardLight);
    }
}

} // namespace sf::front::weapon
