#include <algorithm>
#include <cmath>

#include <raylib.h>

#include "front/shapes.h"
#include "front/weapon/weapon_render.h"
#include "sim/math.h"

namespace sf::front {

namespace weapon {

void DrawBone(const Camera& cam, Vec2 a, Vec2 b, float thickness, Color color) {
    const Vector2 sa = cam.ToScreen(a);
    const Vector2 sb = cam.ToScreen(b);
    DrawLineEx(sa, sb, thickness, color);
    const float r = thickness * 0.5f;
    DrawFilledCircle(sa, r, color);
    DrawFilledCircle(sb, r, color);
}

void DrawPolygon(const Camera& cam, const Vec2* worldPoints, int count, Color color) {
    if (worldPoints == nullptr || count < 3) {
        return;
    }
    constexpr int kMaxPolygonPoints = 64;
    if (count > kMaxPolygonPoints) {
        count = kMaxPolygonPoints;
    }
    Vector2 screenPoints[kMaxPolygonPoints];
    for (int i = 0; i < count; ++i) {
        screenPoints[i] = cam.ToScreen(worldPoints[i]);
    }
    // raylib 默认开启背面剔除，正面为屏幕坐标下的顺时针（有向面积为负）。
    // 武器轮廓是手工点序，绕向不统一：先统一绕向，避免某个多边形整片被剔除。
    float doubleArea = 0.0f;
    for (int i = 0; i < count; ++i) {
        const Vector2& a = screenPoints[i];
        const Vector2& b = screenPoints[(i + 1) % count];
        doubleArea += a.x * b.y - b.x * a.y;
    }
    if (doubleArea > 0.0f) {
        std::reverse(screenPoints, screenPoints + count);
    }
    DrawTriangleFan(screenPoints, count, color);
}

void DrawPolyline(const Camera& cam, const Vec2* worldPoints, int count, float thickness,
                  Color color) {
    if (worldPoints == nullptr || count < 2) {
        return;
    }
    const float half = std::max(0.5f, thickness * 0.5f);
    for (int i = 0; i + 1 < count; ++i) {
        const Vector2 a = cam.ToScreen(worldPoints[i]);
        const Vector2 b = cam.ToScreen(worldPoints[i + 1]);
        DrawLineEx(a, b, thickness, color);
        DrawFilledCircle(a, half, color);
    }
    DrawFilledCircle(cam.ToScreen(worldPoints[count - 1]), half, color);
}

void DrawLocalBone(const WeaponRenderContext& ctx, float x0, float y0, float x1, float y1,
                   float thickness, Color color) {
    if (ctx.cam == nullptr) {
        return;
    }
    DrawBone(*ctx.cam, WeaponLocalToWorld(ctx, x0, y0), WeaponLocalToWorld(ctx, x1, y1), thickness,
             color);
}

void DrawLocalPolygon(const WeaponRenderContext& ctx, const Vec2* localPoints, int count,
                      Color color) {
    if (ctx.cam == nullptr || localPoints == nullptr || count < 3) {
        return;
    }
    constexpr int kMaxPolygonPoints = 64;
    if (count > kMaxPolygonPoints) {
        count = kMaxPolygonPoints;
    }
    Vec2 worldPoints[kMaxPolygonPoints];
    for (int i = 0; i < count; ++i) {
        worldPoints[i] = WeaponLocalToWorld(ctx, localPoints[i].x, localPoints[i].y);
    }
    DrawPolygon(*ctx.cam, worldPoints, count, color);
}

void DrawLocalPolyline(const WeaponRenderContext& ctx, const Vec2* localPoints, int count,
                       float thickness, Color color) {
    if (ctx.cam == nullptr || localPoints == nullptr || count < 2) {
        return;
    }
    constexpr int kMaxPolylinePoints = 64;
    if (count > kMaxPolylinePoints) {
        count = kMaxPolylinePoints;
    }
    Vec2 worldPoints[kMaxPolylinePoints];
    for (int i = 0; i < count; ++i) {
        worldPoints[i] = WeaponLocalToWorld(ctx, localPoints[i].x, localPoints[i].y);
    }
    DrawPolyline(*ctx.cam, worldPoints, count, thickness, color);
}

void DrawGeneric(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr Color kWeaponColor{52, 62, 82, 255};
    constexpr Color kWeaponGuardColor{120, 132, 154, 255};
    const Camera& cam = *ctx.cam;
    const float length = ctx.length;
    const Vec2 tip = ctx.grip + ctx.dir * length;
    const Vec2 butt = ctx.grip - ctx.dir * std::min(10.0f, length * 0.22f);

    const float shaftW = std::max(2.0f, 3.6f * cam.zoom);
    const float guardW = std::max(1.6f, 2.6f * cam.zoom);
    DrawBone(cam, butt, ctx.grip, shaftW, kWeaponColor);
    DrawBone(cam, ctx.grip, tip, shaftW, kWeaponColor);

    // 小护手：在握点处垂直于武器方向，作为通用武器识别特征。
    const float guardHalf = std::min(5.0f, std::max(2.0f, length * 0.10f));
    DrawBone(cam, ctx.grip - ctx.perp * guardHalf, ctx.grip + ctx.perp * guardHalf, guardW,
             kWeaponGuardColor);
}

} // namespace weapon

void DrawWeapon(const World& world, const Actor& actor, const StickSkeleton& skeleton, float alpha,
                const Camera& cam, Color actorColor) {
    if (actor.active == 0) {
        return;
    }
    if (actor.weaponThrown != 0) {
        return; // D9：武器掷出离手期间隐藏手持绘制，飞行实体由技能渲染层绘制
    }
    const WeaponTuning wt = EffectiveWeaponTuning(actor);
    const WeaponPose& wp = actor.weaponPose;
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle = WrapAngle(wp.prevAngle + WrapAngle(wp.angle - wp.prevAngle) * a);
    const int hand = (actor.weaponHand != 0) ? 1 : 0;
    const Vec2 grip = (hand == 0) ? skeleton.handL : skeleton.handR;

    WeaponRenderContext ctx{};
    ctx.world = &world;
    ctx.actor = &actor;
    ctx.cam = &cam;
    ctx.grip = grip;
    ctx.angle = angle;
    ctx.dir = {std::cos(angle), std::sin(angle)};
    ctx.perp = {-ctx.dir.y, ctx.dir.x};
    ctx.length = std::max(4.0f, wt.length);
    ctx.alpha = a;
    ctx.actorColor = actorColor;

    switch (actor.weaponKind) {
    case WeaponKind::Katana:
        weapon::DrawKatana(ctx);
        break;
    case WeaponKind::Lightsaber:
        weapon::DrawLightsaber(ctx);
        break;
    case WeaponKind::RuyiStaff:
        weapon::DrawRuyiStaff(ctx);
        break;
    case WeaponKind::ThrowingKnife:
        weapon::DrawThrowingKnife(ctx);
        break;
    case WeaponKind::Boomerang:
        weapon::DrawBoomerang(ctx);
        break;
    case WeaponKind::Pistol:
        weapon::DrawPistol(ctx);
        break;
    case WeaponKind::AK47:
        weapon::DrawAk47(ctx);
        break;
    case WeaponKind::Laser:
        weapon::DrawLaser(ctx);
        break;
    case WeaponKind::Shield:
        weapon::DrawShield(ctx);
        break;
    case WeaponKind::Hammer:
        weapon::DrawHammer(ctx);
        break;
    case WeaponKind::Generic:
    default:
        weapon::DrawGeneric(ctx);
        break;
    }
}

} // namespace sf::front
