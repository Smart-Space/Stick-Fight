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

namespace {

struct WeaponPreviewBounds {
    float minX;
    float minY;
    float maxX;
    float maxY;
};

// 各武器专属渲染器使用设计坐标（原点为握点，+X 指向尖端）；这里给出包含描边余量的
// 近似外接框，供图标预览等比缩放并居中。
WeaponPreviewBounds PreviewBoundsFor(WeaponKind kind, float length) {
    const float L = std::max(4.0f, length);
    switch (kind) {
    case WeaponKind::Katana: {
        const float hilt = std::min(10.0f, L * 0.22f);
        const float guard = std::min(5.0f, std::max(2.0f, L * 0.10f)) + 2.0f;
        return {-hilt - 1.2f, -guard, L + 1.2f, guard};
    }
    case WeaponKind::Lightsaber: {
        const float sc = L / 48.0f;
        return {0.0f, -4.4f * sc, L + 0.4f * sc, 4.4f * sc};
    }
    case WeaponKind::RuyiStaff:
        return {-0.5f, -3.0f, L + 0.5f, 3.0f};
    case WeaponKind::MagicWand: {
        const float sc = L / 40.0f;
        return {-5.6f * sc, -8.6f * sc, L + 0.8f * sc, 8.6f * sc};
    }
    case WeaponKind::IceCone: {
        const float sc = L / 46.0f;
        return {-6.2f * sc, -8.6f * sc, L + 1.6f * sc, 8.6f * sc};
    }
    case WeaponKind::ThrowingKnife: {
        const float hilt = std::min(5.0f, L * 0.24f);
        return {-hilt - 3.2f, -2.2f, L + 0.5f, 2.2f};
    }
    case WeaponKind::Boomerang:
        return {-L * 0.12f, -L * 0.12f, L * 1.00f, L * 0.64f};
    case WeaponKind::MeteorHammer: {
        const float sc = L / 42.0f;
        return {-1.5f * sc, -13.8f * sc, 46.8f * sc, 13.8f * sc};
    }
    case WeaponKind::Pistol: {
        const float sc = L / 28.0f;
        return {-4.0f * sc, -15.2f * sc, 28.4f * sc, 3.6f * sc};
    }
    case WeaponKind::Shield: {
        const float R = std::max(5.0f, L);
        return {-0.45f * R, -1.09f * R, 0.45f * R, 1.09f * R};
    }
    case WeaponKind::AK47: {
        const float sc = L / 42.0f;
        return {-18.5f * sc, -13.0f * sc, 40.5f * sc, 6.5f * sc};
    }
    case WeaponKind::Laser: {
        const float sc = L / 34.0f;
        return {-0.5f * sc, -6.6f * sc, 34.5f * sc, 6.6f * sc};
    }
    case WeaponKind::PoisonJar: {
        const float sc = L / 32.0f;
        return {-4.0f * sc, -12.0f * sc, 34.0f * sc, 12.0f * sc};
    }
    case WeaponKind::Bow: {
        const float sc = L / 38.0f;
        return {-5.0f * sc, -20.0f * sc, 6.2f * sc, 20.0f * sc};
    }
    case WeaponKind::PlayingCard:
        return {-0.8f, -L * 0.36f, L + 0.8f, L * 0.36f};
    case WeaponKind::Brush: {
        const float sc = L / 48.0f;
        return {-7.0f * sc, -7.2f * sc, L + 3.5f * sc, 7.2f * sc};
    }
    case WeaponKind::Magnet: {
        const float sc = L / 40.0f;
        return {-2.0f * sc, -8.0f * sc, L + 2.2f * sc, 8.0f * sc};
    }
    case WeaponKind::Shuriken: {
        const float R = std::max(2.0f, L * 0.5f) * 1.22f;
        return {-R, -R, R, R};
    }
    case WeaponKind::Bomb: {
        const float R = std::max(3.0f, L * (10.0f / 24.0f));
        return {-R * 1.18f, -R * 1.18f, R * 1.28f, R * 1.98f};
    }
    case WeaponKind::Trident: {
        const float sc = L / 56.0f;
        return {-8.8f * sc, -8.8f * sc, L + 1.2f * sc, 8.8f * sc};
    }
    case WeaponKind::Hammer: {
        const float sc = L / 42.0f;
        return {-5.5f * sc, -13.5f * sc, 42.5f * sc, 13.5f * sc};
    }
    case WeaponKind::Generic:
    default: {
        const float hilt = std::min(10.0f, L * 0.22f) + 1.2f;
        const float guard = std::min(5.0f, std::max(2.0f, L * 0.10f)) + 2.0f;
        return {-hilt, -guard, L + 1.2f, guard};
    }
    }
}

void DispatchWeaponDraw(WeaponKind kind, const WeaponRenderContext& ctx) {
    switch (kind) {
    case WeaponKind::Katana:
        weapon::DrawKatana(ctx);
        break;
    case WeaponKind::Lightsaber:
        weapon::DrawLightsaber(ctx);
        break;
    case WeaponKind::RuyiStaff:
        weapon::DrawRuyiStaff(ctx);
        break;
    case WeaponKind::MagicWand:
        weapon::DrawMagicWand(ctx);
        break;
    case WeaponKind::IceCone:
        weapon::DrawIceCone(ctx);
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
    case WeaponKind::PoisonJar:
        weapon::DrawPoisonJar(ctx);
        break;
    case WeaponKind::Bow:
        weapon::DrawBow(ctx);
        break;
    case WeaponKind::PlayingCard:
        weapon::DrawPlayingCard(ctx);
        break;
    case WeaponKind::Brush:
        weapon::DrawBrush(ctx);
        break;
    case WeaponKind::Magnet:
        weapon::DrawMagnet(ctx);
        break;
    case WeaponKind::Shuriken:
        weapon::DrawShuriken(ctx);
        break;
    case WeaponKind::Bomb:
        weapon::DrawBomb(ctx);
        break;
    case WeaponKind::Trident:
        weapon::DrawTrident(ctx);
        break;
    case WeaponKind::MeteorHammer:
        weapon::DrawMeteorHammer(ctx);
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

} // namespace

void DrawWeaponPreview(WeaponKind kind, const WeaponTuning& tuning, Rectangle bounds,
                       Color actorColor, float uiScale) {
    if (bounds.width <= 0.0f || bounds.height <= 0.0f || uiScale <= 0.0f) {
        return;
    }
    const float L = std::max(4.0f, tuning.length);
    const WeaponPreviewBounds b = PreviewBoundsFor(kind, L);
    const float localW = std::max(0.001f, b.maxX - b.minX);
    const float localH = std::max(0.001f, b.maxY - b.minY);
    const float pixelW = bounds.width * uiScale;
    const float pixelH = bounds.height * uiScale;
    const float zoom = std::min(pixelW / localW, pixelH / localH) * 0.90f;
    if (zoom <= 0.0f) {
        return;
    }

    Camera previewCam{};
    const float centerPx = (bounds.x + bounds.width * 0.5f) * uiScale;
    const float centerPy = (bounds.y + bounds.height * 0.5f) * uiScale;
    previewCam.screenW = static_cast<int>(std::lround(centerPx * 2.0f));
    previewCam.screenH = static_cast<int>(std::lround(centerPy * 2.0f));
    previewCam.centerX = (b.minX + b.maxX) * 0.5f;
    previewCam.centerY = (b.minY + b.maxY) * 0.5f;
    previewCam.zoom = zoom;

    WeaponRenderContext ctx{};
    ctx.cam = &previewCam;
    ctx.grip = {0.0f, 0.0f};
    ctx.dir = {1.0f, 0.0f};
    ctx.perp = {0.0f, 1.0f};
    ctx.angle = 0.0f;
    ctx.length = L;
    ctx.alpha = 1.0f;
    ctx.actorColor = actorColor;
    DispatchWeaponDraw(kind, ctx);
}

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
    DispatchWeaponDraw(actor.weaponKind, ctx);
}

} // namespace sf::front
