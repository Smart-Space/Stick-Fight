#include <algorithm>
#include <cmath>

#include <raylib.h>

#include "front/stickman/stickman_render.h"
#include "front/weapon/weapon_render.h"
#include "sim/math.h"
#include "sim/stickman/stickman.h"

namespace sf::front {

namespace {

constexpr float kBodyThickness = 4.2f;
constexpr float kArmThickness = 3.4f;

// Rounded-cap segment: the end caps blend into the line (no visible joint dots).
void DrawBone(const Camera& cam, Vec2 a, Vec2 b, float thickness, Color color) {
    const Vector2 sa = cam.ToScreen(a);
    const Vector2 sb = cam.ToScreen(b);
    DrawLineEx(sa, sb, thickness, color);
    const float r = thickness * 0.5f;
    DrawCircleV(sa, r, color);
    DrawCircleV(sb, r, color);
}

// Reserved headgear hook: add new cases here without touching the simulation.
void DrawHeadgear(const Camera& cam, const StickmanLook& look, Vec2 headCenter, float headRadius,
                  float facing) {
    switch (look.headgear) {
    case StickHeadgear::Band: {
        const float r = headRadius * 1.02f;
        const Vec2 left{headCenter.x - r, headCenter.y + headRadius * 0.25f};
        const Vec2 right{headCenter.x + r, headCenter.y + headRadius * 0.25f};
        DrawLineEx(cam.ToScreen(left), cam.ToScreen(right), std::max(1.0f, 1.8f * cam.zoom), look.accent);
        // Small tails behind the head, opposite to facing.
        const Vec2 knot{headCenter.x - facing * r, headCenter.y + headRadius * 0.25f};
        const Vec2 tailA = knot + Vec2{-facing * 3.5f, 2.0f};
        const Vec2 tailB = knot + Vec2{-facing * 4.2f, -1.6f};
        DrawLineEx(cam.ToScreen(knot), cam.ToScreen(tailA), std::max(1.0f, 1.5f * cam.zoom), look.accent);
        DrawLineEx(cam.ToScreen(knot), cam.ToScreen(tailB), std::max(1.0f, 1.5f * cam.zoom), look.accent);
        break;
    }
    case StickHeadgear::None:
    default:
        break;
    }
}

} // namespace

StickmanLook DefaultStickmanLook(int actorIndex) {
    StickmanLook look{};
    switch (actorIndex) {
    case 0:
        look.body = {255, 150, 60, 255}; // player - vivid orange
        break;
    case 1:
        look.body = {232, 92, 108, 255}; // vivid red
        break;
    case 2:
        look.body = {86, 142, 240, 255}; // vivid blue
        break;
    default:
        look.body = {86, 196, 112, 255}; // vivid green
        break;
    }
    look.accent = {255, 255, 255, 255};
    look.headgear = StickHeadgear::None;
    return look;
}

void DrawStickman(const World& world, const Actor& actor, int actorIndex, float alpha, const Camera& cam) {
    if (actor.active == 0) {
        return;
    }

    const StickmanLook look = DefaultStickmanLook(actorIndex);
    const Tuning& t = world.tune;
    const StickPose& pose = actor.pose;

    // Render interpolation between the previous and current simulation tick.
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const Vec2 hip = Lerp(pose.prevHip, pose.hip, a);
    const Vec2 footL = Lerp(pose.prevFootL, pose.footL, a);
    const Vec2 footR = Lerp(pose.prevFootR, pose.footR, a);
    const float lean = pose.prevTorsoLean + (pose.torsoLean - pose.prevTorsoLean) * a;
    const float bodyAngle = pose.prevBodyAngle + WrapAngle(pose.bodyAngle - pose.prevBodyAngle) * a;
    const float facing = (actor.facing >= 0) ? 1.0f : -1.0f;

    StickPose view = pose;
    view.hip = hip;
    view.footL = footL;
    view.footR = footR;
    view.torsoLean = lean;
    view.bodyAngle = bodyAngle;
    for (int s = 0; s < 2; ++s) {
        view.armUpperAngle[s] = WrapAngle(
            pose.prevArmUpperAngle[s] + WrapAngle(pose.armUpperAngle[s] - pose.prevArmUpperAngle[s]) * a);
        view.armForeAngle[s] = WrapAngle(
            pose.prevArmForeAngle[s] + WrapAngle(pose.armForeAngle[s] - pose.prevArmForeAngle[s]) * a);
    }
    StickSkeleton skel{};
    SolveStickSkeleton(t, view, skel);

    const float bodyW = std::max(2.0f, kBodyThickness * cam.zoom);
    const float armW = std::max(1.6f, kArmThickness * cam.zoom);
    const float headScreenR = std::max(2.0f, t.headRadius * cam.zoom);

    // Legs: outward thighs + vertical-ish shins from symmetric IK.
    DrawBone(cam, skel.hip, skel.kneeL, bodyW, look.body);
    DrawBone(cam, skel.kneeL, skel.footL, bodyW, look.body);
    DrawBone(cam, skel.hip, skel.kneeR, bodyW, look.body);
    DrawBone(cam, skel.kneeR, skel.footR, bodyW, look.body);

    // Torso.
    DrawBone(cam, skel.hip, skel.neck, bodyW, look.body);

    // Arms: double-pendulum upper arm + forearm segments attached to the torso shoulder.
    DrawBone(cam, skel.shoulderL, skel.elbowL, armW, look.body);
    DrawBone(cam, skel.elbowL, skel.handL, armW, look.body);
    DrawBone(cam, skel.shoulderR, skel.elbowR, armW, look.body);
    DrawBone(cam, skel.elbowR, skel.handR, armW, look.body);

    // 武器 secondary pendulum (attached to the holding hand).
    DrawWeapon(world, actor, skel, a, cam, look.body);

    // Head (no eyes).
    DrawCircleV(cam.ToScreen(skel.head), headScreenR, look.body);

    DrawHeadgear(cam, look, skel.head, t.headRadius, facing);
}

} // namespace sf::front
