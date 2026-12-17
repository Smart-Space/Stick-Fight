#include <algorithm>
#include <cmath>

#include "sim/pose.h"
#include "sim/sim.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {

namespace {

// 髋部弹簧的水平滞后上限（相对腿长），避免冲刺时双腿被拉直到 IK 无法够到。
constexpr float kMaxHorizontalLagRatio = 0.5f;

// 落地速度低于该阈值时不触发 squash（站立时每帧的微小接地冲击忽略）。
constexpr float kMinLandImpactSpeed = 60.0f;

// 空中收腿时脚目标跟随髋部的平滑系数（0..1，每帧）。
constexpr float kAirFootFollow = 0.22f;

// 躯干前倾跟随速度的平滑系数（0..1，每帧）。
constexpr float kTorsoLeanFollow = 0.18f;

} // namespace

void SolveStickSkeleton(Vec2 hip, Vec2 footL, Vec2 footR, float torsoLean, const Tuning& tune,
                        StickSkeleton& out) {
    out.hip = hip;
    out.footL = footL;
    out.footR = footR;

    // Symmetric legs: left knee bends outward to -X, right knee to +X.
    // With the default foot spread this yields outward thighs and vertical shins at rest.
    const float legLen = std::max(4.0f, tune.legLen);
    const float legSeg = legLen * 0.5f;
    out.kneeL = SolveKnee(hip, footL, legSeg, legSeg, -1.0f, nullptr);
    out.kneeR = SolveKnee(hip, footR, legSeg, legSeg, +1.0f, nullptr);

    const float torsoLen = std::max(4.0f, tune.torsoLen);
    const float headRadius = std::max(1.0f, tune.headRadius);
    const Vec2 up = {std::sin(torsoLean), std::cos(torsoLean)};
    out.neck = hip + up * torsoLen;
    out.head = out.neck + up * (headRadius * 0.82f);
    out.shoulder = hip + up * (torsoLen * 0.86f);

    // Symmetric arms: upper arms slant outward, forearms drop vertically.
    const float armLen = std::max(4.0f, tune.armLen);
    const float upperArm = armLen * 0.5f;
    const float lowerArm = armLen * 0.5f;
    const float outX = armLen * 0.25f;
    const float upperY = std::sqrt(std::max(0.0f, upperArm * upperArm - outX * outX));
    out.elbowL = out.shoulder + Vec2{-outX, -upperY};
    out.handL = out.elbowL + Vec2{0.0f, -lowerArm};
    out.elbowR = out.shoulder + Vec2{outX, -upperY};
    out.handR = out.elbowR + Vec2{0.0f, -lowerArm};
}

void InitStickPose(const World& world, Actor& actor) {
    const Tuning& t = world.tune;
    StickPose& p = actor.pose;
    p = StickPose{};

    const float legLen = std::max(4.0f, t.legLen);
    const float ratio = Clamp(t.hipHeightRatio, 0.2f, 0.96f);
    const float groundY = actor.pos.y - ACTOR_HALF_H;

    // 初始即放置在曲腿站立的平衡位置，避免开局抖动。
    p.hip = {actor.pos.x, groundY + legLen * ratio};
    p.footL = {actor.pos.x - t.footSpread, groundY};
    p.footR = {actor.pos.x + t.footSpread, groundY};
    p.prevHip = p.hip;
    p.prevFootL = p.footL;
    p.prevFootR = p.footR;
    p.prevTorsoLean = 0.0f;
    p.groundedLast = 0;
}

void HoldStickPose(Actor& actor) {
    StickPose& p = actor.pose;
    p.prevHip = p.hip;
    p.prevFootL = p.footL;
    p.prevFootR = p.footR;
    p.prevTorsoLean = p.torsoLean;
}

void StepStickPose(World& world, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0) {
        return;
    }

    const Tuning& t = world.tune;
    StickPose& p = actor.pose;

    // 保存上一帧姿态用于渲染插值。
    p.prevHip = p.hip;
    p.prevFootL = p.footL;
    p.prevFootR = p.footR;
    p.prevTorsoLean = p.torsoLean;

    // 髋部弹簧只在角色局部坐标系内处理 squash/偏移；世界位移直接跟随根节点，
    // 避免高速下落或冲刺时弹簧滞后导致身体脱离碰撞根位置。
    const Vec2 rootDelta = actor.pos - actor.prevPos;
    p.hip += rootDelta;
    p.footL += rootDelta;
    p.footR += rootDelta;

    const float legLen = std::max(4.0f, t.legLen);
    const float ratio = Clamp(t.hipHeightRatio, 0.2f, 0.96f);
    const bool grounded = actor.onGround != 0;
    const bool justLanded = grounded && p.groundedLast == 0;
    const float groundY = actor.pos.y - ACTOR_HALF_H;

    // 站立时髋部目标高度 = 地面 + legLen * hipHeightRatio（曲腿的来源）。
    // 空中沿用地面对应的相对偏移，使髋部目标随碰撞盒连续移动。
    const float airOffsetY = ACTOR_HALF_H - legLen * ratio;
    Vec2 hipTarget = {actor.pos.x, actor.pos.y - airOffsetY};

    if (grounded) {
        hipTarget.y = groundY + legLen * ratio;

        // D3: 站立时双脚锁定在地面；D4 会在这里加入世界坐标锁脚与迈步。
        p.footL = {actor.pos.x - t.footSpread, groundY};
        p.footR = {actor.pos.x + t.footSpread, groundY};

        // 落地时给髋部一个向下冲量 -> squash。
        if (justLanded && actor.landingImpact > kMinLandImpactSpeed) {
            const float squash = std::max(0.0f, t.landSquashImpulse);
            p.hipVel.y -= actor.landingImpact * squash;
        }
    } else {
        // 空中：双脚收向髋部下方（收腿）。
        const float curl = legLen * 0.62f;
        const Vec2 tuckL = {hipTarget.x - t.footSpread * 0.6f, hipTarget.y - curl};
        const Vec2 tuckR = {hipTarget.x + t.footSpread * 0.6f, hipTarget.y - curl};
        p.footL = Lerp(p.footL, tuckL, kAirFootFollow);
        p.footR = Lerp(p.footR, tuckR, kAirFootFollow);
    }

    // 髋部弹簧阻尼系统：a = k * (target - hip) - c * v
    const float k = std::max(0.0f, t.hipSpringK);
    const float c = std::max(0.0f, t.hipSpringDamping);
    const Vec2 acc = (hipTarget - p.hip) * k - p.hipVel * c;
    p.hipVel += acc * DT;
    p.hip += p.hipVel * DT;

    // 限制水平滞后，保证双腿始终在可达范围内。
    const float maxLag = legLen * kMaxHorizontalLagRatio;
    const float dx = p.hip.x - actor.pos.x;
    if (dx > maxLag) {
        p.hip.x = actor.pos.x + maxLag;
        if (p.hipVel.x > 0.0f) {
            p.hipVel.x = 0.0f;
        }
    } else if (dx < -maxLag) {
        p.hip.x = actor.pos.x - maxLag;
        if (p.hipVel.x < 0.0f) {
            p.hipVel.x = 0.0f;
        }
    }

    // 空中收腿时保证双脚仍在腿长可达范围内，避免 IK 被拉直脱节。
    if (!grounded) {
        const float maxFootDist = legLen * 0.95f;
        for (Vec2* foot : {&p.footL, &p.footR}) {
            const Vec2 delta = *foot - p.hip;
            const float dist = Length(delta);
            if (dist > maxFootDist && dist > 1e-4f) {
                *foot = p.hip + delta * (maxFootDist / dist);
            }
        }
    }

    // 站立时限制髋部高度，避免弹簧过冲把腿拉直或压进地面。
    if (grounded) {
        const float minY = groundY + legLen * 0.25f;
        const float maxY = groundY + legLen * 0.96f;
        if (p.hip.y < minY) {
            p.hip.y = minY;
            if (p.hipVel.y < 0.0f) {
                p.hipVel.y = 0.0f;
            }
        } else if (p.hip.y > maxY) {
            p.hip.y = maxY;
            if (p.hipVel.y > 0.0f) {
                p.hipVel.y = 0.0f;
            }
        }
    }

    // 躯干轻微前倾：由水平速度决定，平滑跟随。
    const float maxLean = std::fabs(t.maxTorsoLean);
    const float targetLean = Clamp(actor.vel.x * t.torsoLeanGain, -maxLean, maxLean);
    p.torsoLean += (targetLean - p.torsoLean) * kTorsoLeanFollow;

    p.groundedLast = grounded ? 1 : 0;
    actor.landingImpact = 0.0f;
}

} // namespace sf
