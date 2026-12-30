#include <algorithm>
#include <cmath>
#include <utility>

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

// Headgear overlay is drawn in screen pixels so in-match stickmen, menu previews
// and HUD busts all share the same lightweight vector primitives (no textures).
void DrawHeadgearWorld(const Camera& cam, const StickmanLook& look, Vec2 headCenter,
                       float headRadius, float facing) {
    DrawStickmanHeadgear(cam.ToScreen(headCenter), std::max(1.0f, headRadius * cam.zoom), facing,
                         look);
}

} // namespace

void DrawStickmanHeadgear(Vector2 c, float r, float facing, const StickmanLook& look) {
    if (look.headgear == StickHeadgear::None) {
        return;
    }
    r = std::max(1.5f, r);
    const float f = (facing >= 0.0f) ? 1.0f : -1.0f;
    const float whiten = Clamp(look.whiten, 0.0f, 1.0f);
    const Color body = look.body;

    auto Tone = [whiten](Color color) {
        return LerpColor(color, Color{255, 255, 255, 255}, whiten);
    };
    auto Thick = [r](float ratio) { return std::max(1.0f, r * ratio); };
    // Local coordinates: +X is forward (facing direction), +Y is screen-down.
    auto F = [&](float x, float y) -> Vector2 { return {c.x + f * x * r, c.y + y * r}; };
    // Screen/world coordinates independent of facing (for symmetric or backdrop shapes).
    auto P = [&](float x, float y) -> Vector2 { return {c.x + x * r, c.y + y * r}; };
    auto Tri = [](Vector2 a, Vector2 b, Vector2 d, Color color) {
        const float area = (b.x - a.x) * (d.y - a.y) - (b.y - a.y) * (d.x - a.x);
        if (area > 0.0f) {
            std::swap(b, d);
        }
        DrawTriangle(a, b, d, color);
    };

    switch (look.headgear) {
    case StickHeadgear::Goatee: {
        const Color beard = Tone(Color{62, 38, 26, 255});
        const Color beardHi = Tone(Color{96, 62, 42, 255});
        // Bold symmetric moustache arms meeting at the center below the nose.
        DrawLineEx(P(-0.56f, 0.30f), P(-0.04f, 0.44f), Thick(0.14f), beard);
        DrawLineEx(P(0.56f, 0.30f), P(0.04f, 0.44f), Thick(0.14f), beard);
        // Large centered chin tuft extending below the chin.
        const Vector2 tuftCenter = P(0.0f, 0.66f);
        Vector2 tuft[7] = {
            P(0.50f, 0.54f),  P(0.42f, 0.88f),  P(0.22f, 1.20f), P(0.0f, 1.58f),
            P(-0.22f, 1.20f), P(-0.42f, 0.88f), P(-0.50f, 0.54f),
        };
        for (int i = 0; i < 6; ++i) {
            Tri(tuftCenter, tuft[i], tuft[i + 1], beard);
        }
        DrawLineEx(P(0.0f, 0.76f), P(0.0f, 1.22f), Thick(0.07f), beardHi);
        break;
    }
    case StickHeadgear::SantaHat: {
        const Color red = Tone(Color{218, 48, 58, 255});
        const Color white = Tone(Color{250, 250, 250, 255});
        const Color whiteShade = Tone(Color{212, 220, 232, 255});
        // Cone base is wider than the head and sits low enough that the head
        // never pokes through the hat sides.
        const Vector2 a = P(-1.08f, -0.34f);
        const Vector2 b = P(1.08f, -0.34f);
        const Vector2 peak = P(0.0f, -1.52f);
        Tri(a, b, peak, red);
        // Fluffy brim covers the seam across the forehead, with rounded ends.
        const Vector2 brimL = P(-1.08f, -0.24f);
        const Vector2 brimR = P(1.08f, -0.24f);
        const float brimW = Thick(0.34f);
        DrawLineEx(brimL, brimR, brimW, white);
        DrawFilledCircle(brimL, brimW * 0.5f, white);
        DrawFilledCircle(brimR, brimW * 0.5f, white);
        // Centered pom-pom at the peak.
        const Vector2 pom = P(0.0f, -1.62f);
        DrawFilledCircle(pom, r * 0.28f, whiteShade);
        DrawFilledCircle(pom, r * 0.22f, white);
        break;
    }
    case StickHeadgear::MedievalHelmet: {
        const Color steelDark = Tone(Color{58, 66, 80, 255});
        const Color steel = Tone(Color{152, 164, 180, 255});
        const Color steelHi = Tone(Color{196, 206, 220, 255});
        const Color visorPlate = Tone(Color{82, 94, 110, 255});
        // Outer rim + steel dome (slightly wider than the head).
        DrawFilledCircle(c, r * 1.14f, steelDark);
        DrawFilledCircle(c, r * 1.05f, steel);
        DrawFilledCircle(P(0.0f, -0.52f), r * 0.20f, steelHi);
        // Rounded visor plate across the middle of the face.
        DrawRectangleRounded({c.x - r * 0.88f, c.y - r * 0.25f, r * 1.76f, r * 0.80f}, 0.30f, 6,
                             steelDark);
        DrawRectangleRounded({c.x - r * 0.84f, c.y - r * 0.20f, r * 1.68f, r * 0.70f}, 0.28f, 6,
                             visorPlate);
        // Three vertical rounded-rectangle cutouts in a horizontal row; their
        // fill is the character body color so the face color shows through.
        constexpr float kSlotPitch = 0.40f;
        constexpr float kSlotW = 0.24f;
        constexpr float kSlotH = 0.46f;
        constexpr float kRimPad = 0.07f;
        const float slotCenterY = c.y + r * 0.15f;
        for (int i = -1; i <= 1; ++i) {
            const float sx = c.x + static_cast<float>(i) * kSlotPitch * r;
            const float rimW = (kSlotW + kRimPad) * r;
            const float rimH = (kSlotH + kRimPad) * r;
            DrawRectangleRounded({sx - rimW * 0.5f, slotCenterY - rimH * 0.5f, rimW, rimH}, 1.0f,
                                 8, steelDark);
            const float sw = kSlotW * r;
            const float sh = kSlotH * r;
            DrawRectangleRounded({sx - sw * 0.5f, slotCenterY - sh * 0.5f, sw, sh}, 1.0f, 8, body);
        }
        break;
    }
    case StickHeadgear::Sunglasses: {
        const Color frame = Tone(Color{20, 22, 28, 255});
        const Color glint = Tone(Color{255, 255, 255, 170});
        constexpr float kLensW = 0.56f;
        constexpr float kLensH = 0.38f;
        constexpr float kLensX = 0.36f;
        constexpr float kLensY = -0.03f;
        // Symmetric temple arms on both sides.
        DrawLineEx(P(-0.60f, -0.06f), P(-0.84f, -0.04f), Thick(0.11f), frame);
        DrawLineEx(P(0.60f, -0.06f), P(0.84f, -0.04f), Thick(0.11f), frame);
        auto Lens = [&](float side) {
            const Vector2 p = P(side * kLensX, kLensY);
            DrawRectangleRounded({p.x - kLensW * r * 0.5f, p.y - kLensH * r * 0.5f, kLensW * r,
                                  kLensH * r},
                                 0.55f, 6, frame);
            DrawLineEx(P(side * (kLensX + 0.12f), kLensY - kLensH * 0.10f),
                       P(side * (kLensX + 0.04f), kLensY - kLensH * 0.30f), Thick(0.055f), glint);
        };
        Lens(-1.0f);
        Lens(1.0f);
        DrawLineEx(P(-0.08f, -0.05f), P(0.08f, -0.05f), Thick(0.10f), frame);
        break;
    }
    case StickHeadgear::SpikyHair: {
        const Color hair = Tone(Color{42, 44, 58, 255});
        const Color hairHi = Tone(Color{68, 72, 94, 255});
        // Five symmetric spikes around the upper arc.
        constexpr float kSpikeAngles[5] = {198.0f, 234.0f, 270.0f, 306.0f, 342.0f};
        constexpr float kHalfSpan = 0.19f;
        for (float deg : kSpikeAngles) {
            const float a = deg * DEG2RAD;
            const Vector2 baseL = P(std::cos(a - kHalfSpan) * 0.88f, std::sin(a - kHalfSpan) * 0.88f);
            const Vector2 baseR = P(std::cos(a + kHalfSpan) * 0.88f, std::sin(a + kHalfSpan) * 0.88f);
            const Vector2 tip = P(std::cos(a) * 1.62f, std::sin(a) * 1.62f);
            Tri(baseL, baseR, tip, hair);
        }
        // Hair cap covers the top/back of the head and hides the spike roots.
        constexpr int kArcSegments = 8;
        constexpr float kStartDeg = 180.0f;
        constexpr float kEndDeg = 360.0f;
        Vector2 cap[kArcSegments + 2];
        cap[0] = P(0.0f, -0.12f);
        for (int i = 0; i <= kArcSegments; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kArcSegments);
            const float a = (kStartDeg + (kEndDeg - kStartDeg) * t) * DEG2RAD;
            cap[i + 1] = P(std::cos(a) * 0.99f, std::sin(a) * 0.99f);
        }
        DrawTriangleFan(cap, kArcSegments + 2, hair);
        DrawLineEx(P(-0.32f, -0.64f), P(-0.14f, -0.86f), Thick(0.08f), hairHi);
        DrawLineEx(P(0.32f, -0.64f), P(0.14f, -0.86f), Thick(0.08f), hairHi);
        break;
    }
    case StickHeadgear::Band: {
        const float rBand = r * 1.02f;
        const float y = c.y + r * 0.25f;
        const Color accent = look.accent;
        DrawLineEx({c.x - rBand, y}, {c.x + rBand, y}, Thick(0.225f), accent);
        // Small tails behind the head, opposite to facing.
        const Vector2 knot{c.x - f * rBand, y};
        const Vector2 tailA{c.x - f * (rBand + r * 0.44f), y + r * 0.25f};
        const Vector2 tailB{c.x - f * (rBand + r * 0.52f), y - r * 0.20f};
        DrawLineEx(knot, tailA, Thick(0.19f), accent);
        DrawLineEx(knot, tailB, Thick(0.19f), accent);
        break;
    }
    case StickHeadgear::None:
    default:
        break;
    }
}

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
        look.whiten = ease;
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

    DrawHeadgearWorld(cam, look, skel.head, t.headRadius, facing);
}

void DrawStickman(const World& world, const Actor& actor, int actorIndex, float alpha,
                  const Camera& cam) {
    if (actor.active == 0) {
        return;
    }
    DrawStickmanWithLook(world, actor, alpha, cam, MatchStickmanLook(world, actorIndex));
}

} // namespace sf::front
