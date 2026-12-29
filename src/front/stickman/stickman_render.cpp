#include <algorithm>
#include <cmath>

#include <raylib.h>

#include "front/shapes.h"
#include "front/stickman/stickman_render.h"
#include "front/weapon/weapon_render.h"
#include "sim/math.h"
#include "sim/stickman/stickman.h"

namespace sf::front {

namespace {

constexpr float kBodyThickness = 4.2f;
constexpr float kArmThickness = 3.4f;

Color LerpColor(Color from, Color to, float t) {
    const float k = Clamp(t, 0.0f, 1.0f);
    auto Mix = [k](unsigned char a, unsigned char b) -> unsigned char {
        const float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * k;
        return static_cast<unsigned char>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return {Mix(from.r, to.r), Mix(from.g, to.g), Mix(from.b, to.b), Mix(from.a, to.a)};
}

// Rounded-cap segment: the end caps blend into the line (no visible joint dots).
void DrawBone(const Camera& cam, Vec2 a, Vec2 b, float thickness, Color color) {
    const Vector2 sa = cam.ToScreen(a);
    const Vector2 sb = cam.ToScreen(b);
    DrawLineEx(sa, sb, thickness, color);
    const float r = thickness * 0.5f;
    DrawFilledCircle(sa, r, color);
    DrawFilledCircle(sb, r, color);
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

// D11 阵营/玩家配色：
// - 人机 1v3：用户固定蓝色，敌人固定红色；
// - 正常多人：按角色槽位使用蓝/橙/绿/紫区分（占位，后续由选人/用户配置接管）。
StickmanLook MatchStickmanLook(const World& world, int actorIndex) {
    StickmanLook look = DefaultStickmanLook(actorIndex);
    if (world.match.mode == MATCH_BOT_1V3) {
        if (world.match.actorTeam[actorIndex] == 0) {
            look.body = {64, 132, 240, 255}; // user blue
        } else {
            look.body = {228, 72, 86, 255}; // enemy red
        }
    } else {
        constexpr Color kPlayerPalette[MAX_ACTORS] = {
            {64, 132, 240, 255},  // P1 blue
            {255, 150, 60, 255},  // P2 orange
            {86, 196, 112, 255},  // P3 green
            {174, 112, 232, 255}, // P4 purple
        };
        look.body = kPlayerPalette[actorIndex & (MAX_ACTORS - 1)];
    }
    return look;
}

void SolveInterpolatedStickSkeleton(const World& world, const Actor& actor, float alpha,
                                    StickSkeleton& out) {
    out = StickSkeleton{};
    if (actor.active == 0) {
        return;
    }
    const float a = Clamp(alpha, 0.0f, 1.0f);
    if (actor.dead != 0) {
        SolveRagdollSkeleton(actor.ragdoll, a, out);
        return;
    }
    const Tuning& t = world.tune;
    const StickPose& pose = actor.pose;
    const Vec2 hipPos = Lerp(pose.prevHip, pose.hip, a);
    const Vec2 footL = Lerp(pose.prevFootL, pose.footL, a);
    const Vec2 footR = Lerp(pose.prevFootR, pose.footR, a);
    const float lean = pose.prevTorsoLean + (pose.torsoLean - pose.prevTorsoLean) * a;
    const float bodyAngle = pose.prevBodyAngle + WrapAngle(pose.bodyAngle - pose.prevBodyAngle) * a;

    StickPose view = pose;
    view.hip = hipPos;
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
    SolveStickSkeleton(t, view, out);
}

void DrawStickmanWithLook(const World& world, const Actor& actor, float alpha, const Camera& cam,
                          StickmanLook look) {
    if (actor.active == 0) {
        return;
    }

    const Tuning& t = world.tune;

    // Render interpolation between the previous and current simulation tick.
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float facing = (actor.facing >= 0) ? 1.0f : -1.0f;

    // D7 死亡：人物在约 0.2 秒内快速渐变为白，骨架改由布娃娃插值驱动。
    float deathFade = 0.0f;
    if (actor.dead != 0) {
        const float sinceDeath =
            static_cast<float>(world.tick - actor.deathTick - 1) + a;
        const float fadeT = Clamp(sinceDeath / static_cast<float>(DEATH_FADE_TICKS), 0.0f, 1.0f);
        const float ease = 1.0f - (1.0f - fadeT) * (1.0f - fadeT);
        constexpr Color kDeadWhite{255, 255, 255, 255};
        look.body = LerpColor(look.body, kDeadWhite, ease);
        look.accent = LerpColor(look.accent, kDeadWhite, ease);
        deathFade = ease;
    }

    StickSkeleton skel{};
    SolveInterpolatedStickSkeleton(world, actor, a, skel);

    const float bodyW = std::max(2.0f, kBodyThickness * cam.zoom);
    const float armW = std::max(1.6f, kArmThickness * cam.zoom);
    const float headScreenR = std::max(2.0f, t.headRadius * cam.zoom);

    auto DrawBodyBones = [&](float bodyThickness, float armThickness, Color color) {
        // 线段与关节点分离绘制：每个关节点只画一次圆帽，避免相邻骨骼端点重复叠画。
        auto Line = [&](Vec2 a, Vec2 b, float thickness) {
            DrawLineEx(cam.ToScreen(a), cam.ToScreen(b), thickness, color);
        };
        auto Joint = [&](Vec2 p, float thickness) {
            DrawFilledCircle(cam.ToScreen(p), thickness * 0.5f, color);
        };
        // Legs: outward thighs + vertical-ish shins from symmetric IK.
        // 布娃娃断腿后 hipL/hipR 指向随断腿飞出的根部节点，画成与躯干分离的整条腿。
        Line(skel.hipL, skel.kneeL, bodyThickness);
        Line(skel.kneeL, skel.footL, bodyThickness);
        Line(skel.hipR, skel.kneeR, bodyThickness);
        Line(skel.kneeR, skel.footR, bodyThickness);

        // Torso.
        Line(skel.hip, skel.neck, bodyThickness);

        // Arms: double-pendulum upper arm + forearm segments attached to the torso shoulder.
        Line(skel.shoulderL, skel.elbowL, armThickness);
        Line(skel.elbowL, skel.handL, armThickness);
        Line(skel.shoulderR, skel.elbowR, armThickness);
        Line(skel.elbowR, skel.handR, armThickness);

        Joint(skel.footL, bodyThickness);
        Joint(skel.kneeL, bodyThickness);
        Joint(skel.footR, bodyThickness);
        Joint(skel.kneeR, bodyThickness);
        Joint(skel.hip, bodyThickness);
        Joint(skel.neck, bodyThickness);
        Joint(skel.shoulder, armThickness);
        Joint(skel.elbowL, armThickness);
        Joint(skel.handL, armThickness);
        Joint(skel.elbowR, armThickness);
        Joint(skel.handR, armThickness);
    };

    // 浅蓝背景上的白色尸体对比度很低：只在死亡渐白时加一圈淡灰蓝描边，
    // 让瘫倒的白色人物仍然清晰可见（不改变任何模拟状态）。
    if (actor.dead != 0 && deathFade > 0.0f) {
        const Color outline{112, 132, 158,
                            static_cast<unsigned char>(Clamp(160.0f * deathFade, 0.0f, 255.0f))};
        DrawBodyBones(bodyW + 2.2f * cam.zoom, armW + 1.8f * cam.zoom, outline);
        DrawFilledCircle(cam.ToScreen(skel.head), headScreenR + 1.1f * cam.zoom, outline);
    }

    DrawBodyBones(bodyW, armW, look.body);

    // 武器 secondary pendulum (attached to the holding hand).
    DrawWeapon(world, actor, skel, a, cam, look.body);

    // Head (no eyes).
    DrawFilledCircle(cam.ToScreen(skel.head), headScreenR, look.body);

    DrawHeadgear(cam, look, skel.head, t.headRadius, facing);
}

void DrawStickman(const World& world, const Actor& actor, int actorIndex, float alpha,
                  const Camera& cam) {
    if (actor.active == 0) {
        return;
    }
    DrawStickmanWithLook(world, actor, alpha, cam, MatchStickmanLook(world, actorIndex));
}

} // namespace sf::front
