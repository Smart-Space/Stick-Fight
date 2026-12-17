#include <algorithm>
#include <cmath>

#include <raylib.h>

#include "front/weapon/weapon_render.h"
#include "sim/math.h"

namespace sf::front {

namespace {

constexpr Color kWeaponColor{52, 62, 82, 255};
constexpr Color kWeaponGuardColor{120, 132, 154, 255};

void DrawWeaponBone(const Camera& cam, Vec2 a, Vec2 b, float thickness, Color color) {
    const Vector2 sa = cam.ToScreen(a);
    const Vector2 sb = cam.ToScreen(b);
    DrawLineEx(sa, sb, thickness, color);
    const float r = thickness * 0.5f;
    DrawCircleV(sa, r, color);
    DrawCircleV(sb, r, color);
}

} // namespace

void DrawWeapon(const World& world, const Actor& actor, const StickSkeleton& skeleton, float alpha,
                const Camera& cam) {
    if (actor.active == 0) {
        return;
    }
    (void)world;
    const WeaponTuning& wt = actor.weaponTuning;
    const WeaponPose& wp = actor.weaponPose;
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle =
        WrapAngle(wp.prevAngle + WrapAngle(wp.angle - wp.prevAngle) * a);
    const int hand = (actor.weaponHand != 0) ? 1 : 0;
    const Vec2 grip = (hand == 0) ? skeleton.handL : skeleton.handR;

    const float length = std::max(4.0f, wt.length);
    const Vec2 dir = {std::cos(angle), std::sin(angle)};
    const Vec2 perp = {-dir.y, dir.x};
    const Vec2 tip = grip + dir * length;
    const Vec2 butt = grip - dir * std::min(10.0f, length * 0.22f);

    const float shaftW = std::max(2.0f, 3.6f * cam.zoom);
    const float guardW = std::max(1.6f, 2.6f * cam.zoom);
    DrawWeaponBone(cam, butt, grip, shaftW, kWeaponColor);
    DrawWeaponBone(cam, grip, tip, shaftW, kWeaponColor);

    // 小护手：在握点处垂直于武器方向，作为通用武器识别特征。
    const float guardHalf = std::min(5.0f, std::max(2.0f, length * 0.10f));
    DrawWeaponBone(cam, grip - perp * guardHalf, grip + perp * guardHalf, guardW, kWeaponGuardColor);
}

} // namespace sf::front
