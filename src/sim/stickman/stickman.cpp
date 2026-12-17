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

// 躯干前倾跟随速度的平滑系数（0..1，每帧）。
constexpr float kTorsoLeanFollow = 0.18f;

// 空中自然腿型：只比站立姿态张开角度略大一点；按 S 才收腿。
constexpr float kAirNaturalSpreadMul = 1.08f; // 相对静止脚间距略大
constexpr float kAirNaturalDropExtra = 0.02f; // 比静止时髋高比例略伸直一点
constexpr float kAirTuckSpreadMul = 0.45f;
constexpr float kAirTuckDropRatio = 0.30f;

// 空中物理脚与髋部的最大距离（相对腿长），避免 IK 完全拉直后脱节。
constexpr float kAirFootReachRatio = 0.98f;

// 双腿大腿夹角限制：两段大腿在髋部的夹角不能超过 120 度（cos120 = -0.5）。
// 落地压缩时髋部过低会把大腿向两侧抬成蜘蛛腿；这里向上抬髋到满足限制的最低高度。
void EnforceThighSpreadLimit(const Tuning& t, StickPose& p, float maxHipY) {
    const float legLen = std::max(4.0f, t.legLen);
    const float legSeg = legLen * 0.5f;
    const float signL = (p.kneeMode == 0) ? -1.0f : static_cast<float>(p.kneeMode);
    const float signR = (p.kneeMode == 0) ? +1.0f : static_cast<float>(p.kneeMode);

    auto WithinLimit = [&](float hipY) {
        const Vec2 hip = {p.hip.x, hipY};
        const Vec2 kneeL = SolveKnee(hip, p.footL, legSeg, legSeg, signL, nullptr);
        const Vec2 kneeR = SolveKnee(hip, p.footR, legSeg, legSeg, signR, nullptr);
        const Vec2 dirL = (kneeL - hip) / legSeg;
        const Vec2 dirR = (kneeR - hip) / legSeg;
        return Dot(dirL, dirR) >= -0.5f - 1e-4f;
    };

    if (WithinLimit(p.hip.y)) {
        return;
    }
    const float lo = p.hip.y;
    const float hiLimit = std::max(p.hip.y, maxHipY);
    if (!WithinLimit(hiLimit)) {
        // 极端情况下抬到上限仍不满足：至少不要继续往下压。
        p.hip.y = hiLimit;
        if (p.hipVel.y < 0.0f) {
            p.hipVel.y = 0.0f;
        }
        return;
    }
    float loSearch = lo;
    float hiSearch = hiLimit;
    for (int i = 0; i < 10; ++i) {
        const float mid = (loSearch + hiSearch) * 0.5f;
        if (WithinLimit(mid)) {
            hiSearch = mid;
        } else {
            loSearch = mid;
        }
    }
    p.hip.y = hiSearch;
    if (p.hipVel.y < 0.0f) {
        p.hipVel.y = 0.0f;
    }
}

// 落地后本帧只贴地，不做闲立归位迈步。
void UpdateGroundedFeet(const Tuning& t, const Actor& actor, StickPose& p, float groundY, bool justLanded) {
    const float spread = std::max(0.0f, t.footSpread);
    const float legLen = std::max(4.0f, t.legLen);
    const float standRatio = Clamp(t.hipHeightRatio, 0.2f, 0.96f);
    const float walkRatio = std::min(standRatio, Clamp(t.walkHipHeightRatio, 0.2f, 0.96f));
    const bool movingState = std::fabs(actor.vel.x) > 8.0f;
    const float hipHeight = legLen * (movingState ? walkRatio : standRatio);
    // 移动时双脚几乎走同一条直线（避免螃蟹步），只在前进方向前后交替落步。
    const float moveSpread = std::min(spread, legLen * 0.03f);
    const float maxHorizReach = std::sqrt(std::max(0.0f, legLen * legLen - hipHeight * hipHeight));
    const float worldW = static_cast<float>(MAP_W * TILE_SIZE);

    // 根据移动速度限制单步时长：步幅不能超过腿的可达范围，速度越快步频自动加快。
    const float speedAbs = std::fabs(actor.vel.x);
    auto PickStepDuration = [&](bool movingNow) {
        const int configured = std::max(1, t.stepDurationTicks);
        if (!movingNow || speedAbs < 1.0f) {
            return configured;
        }
        const float maxStride = maxHorizReach * 1.6f;
        const int maxTicks = static_cast<int>(std::floor((maxStride / speedAbs) / DT));
        return std::min(configured, std::max(2, maxTicks));
    };

    auto ComputeLandingTargetX = [&](bool movingNow, int side, int duration, int remaining) {
        if (!movingNow) {
            return Clamp(actor.pos.x + static_cast<float>(side) * spread, 1.0f, worldW - 1.0f);
        }
        const float durationSec = static_cast<float>(duration) * DT;
        const float predictedLandingX = actor.pos.x + actor.vel.x * static_cast<float>(remaining) * DT;
        const float landOffset = Clamp(
            static_cast<float>(side) * moveSpread + actor.vel.x * durationSec * 0.5f,
            -maxHorizReach * 0.9f, maxHorizReach * 0.9f);
        return Clamp(predictedLandingX + landOffset, 1.0f, worldW - 1.0f);
    };

    p.footVelL = {};
    p.footVelR = {};

    if (justLanded) {
        p.stepActive = 0;
        p.footL.y = groundY;
        p.footR.y = groundY;
        return;
    }

    if (p.stepActive != 0) {
        ++p.stepElapsed;
        const bool movingNow = std::fabs(actor.vel.x) > 8.0f;
        if (movingNow && p.stepElapsed < p.stepDuration) {
            // 迈步途中加速时同步压缩步时，避免落脚前来不及换脚。
            const int allowed = PickStepDuration(true);
            if (allowed < p.stepDuration) {
                p.stepDuration = allowed;
            }
        }
        const int side = (p.stepFoot == 0) ? -1 : 1;
        const int remaining = std::max(0, p.stepDuration - p.stepElapsed);
        // 摆腿过程中持续按当前速度修正落点，加速时也不会踩到身体后面。
        p.stepTarget.x = ComputeLandingTargetX(movingNow, side, p.stepDuration, remaining);
        p.stepTarget.y = groundY;

        const float duration = static_cast<float>(std::max(1, p.stepDuration));
        const float u = Clamp(static_cast<float>(p.stepElapsed) / duration, 0.0f, 1.0f);
        Vec2 pos = Lerp(p.stepFrom, p.stepTarget, u);
        pos.y += 4.0f * u * (1.0f - u) * std::max(0.0f, t.stepLift);
        if (p.stepFoot == 0) {
            p.footL = pos;
            p.footR.y = groundY;
        } else {
            p.footR = pos;
            p.footL.y = groundY;
        }
        if (p.stepElapsed >= p.stepDuration) {
            if (p.stepFoot == 0) {
                p.footL = p.stepTarget;
            } else {
                p.footR = p.stepTarget;
            }
            p.stepActive = 0;
            // 落地的同一帧继续检查另一只脚，避免多等一帧造成过度拉伸。
        } else {
            return;
        }
    }

    // 已落地的双脚固定在原地，只保证贴地。
    p.footL.y = groundY;
    p.footR.y = groundY;

    const bool moving = std::fabs(actor.vel.x) > 8.0f;
    const float stanceSpread = moving ? moveSpread : spread;
    const float desiredLX = actor.pos.x - stanceSpread;
    const float desiredRX = actor.pos.x + stanceSpread;
    const float errL = p.footL.x - desiredLX;
    const float errR = p.footR.x - desiredRX;

    bool needL = false;
    bool needR = false;
    const int duration = PickStepDuration(moving);
    if (moving) {
        const float threshold = std::max(0.5f, t.walkStepThreshold);
        const int dir = (actor.vel.x > 0.0f) ? 1 : -1;
        // 只让落在身体后方的脚迈步；前方的脚自然会被身体越过。
        needL = (dir > 0) ? (errL < -threshold) : (errL > threshold);
        needR = (dir > 0) ? (errR < -threshold) : (errR > threshold);
    } else {
        const float threshold = std::max(0.2f, t.idleStepThreshold);
        needL = std::fabs(errL) > threshold;
        needR = std::fabs(errR) > threshold;
    }
    if (!needL && !needR) {
        return;
    }

    bool useLeft = false;
    if (needL && needR) {
        const int dir = moving ? ((actor.vel.x > 0.0f) ? 1 : -1) : 0;
        if (dir > 0) {
            useLeft = errL <= errR;
        } else if (dir < 0) {
            useLeft = errL >= errR;
        } else {
            useLeft = std::fabs(errL) >= std::fabs(errR);
        }
    } else {
        useLeft = needL;
    }

    const int side = useLeft ? -1 : 1;
    const float targetX = ComputeLandingTargetX(moving, side, duration, duration);

    p.stepActive = 1;
    p.stepFoot = useLeft ? 0 : 1;
    p.stepElapsed = 0;
    p.stepDuration = duration;
    p.stepFrom = useLeft ? p.footL : p.footR;
    p.stepTarget = {targetX, groundY};
}

void UpdateAirFeet(const Tuning& t, const Actor& actor, StickPose& p, float legLen, Vec2 rootDelta) {
    p.stepActive = 0;

    // 空中脚在角色局部坐标系内做弹簧模拟：跟随根位移，避免下落时世界惯性把脚甩到髋部上方。
    p.footL += rootDelta;
    p.footR += rootDelta;

    const float spread = std::max(0.0f, t.footSpread);
    const bool tuck = Held(actor.prevButtons, BTN_DOWN);

    Vec2 targetL{};
    Vec2 targetR{};
    if (tuck) {
        targetL = {p.hip.x - spread * kAirTuckSpreadMul, p.hip.y - legLen * kAirTuckDropRatio};
        targetR = {p.hip.x + spread * kAirTuckSpreadMul, p.hip.y - legLen * kAirTuckDropRatio};
    } else {
        // 自然空中腿型只比静止站姿张开角度略大一点。
        const float airDropRatio = std::min(0.96f, Clamp(t.hipHeightRatio, 0.2f, 0.96f) + kAirNaturalDropExtra);
        targetL = {p.hip.x - spread * kAirNaturalSpreadMul, p.hip.y - legLen * airDropRatio};
        targetR = {p.hip.x + spread * kAirNaturalSpreadMul, p.hip.y - legLen * airDropRatio};
    }

    // 按 S 收腿时用更强的弹簧，保证上升阶段也能把脚收回来。
    const float baseK = std::max(0.0f, t.airFootSpringK);
    const float baseC = std::max(0.0f, t.airFootSpringDamping);
    const float k = tuck ? std::max(baseK * 6.0f, 1200.0f) : baseK;
    const float c = tuck ? std::max(baseC * 1.8f, 28.0f) : baseC;
    const float maxDist = legLen * kAirFootReachRatio;

    auto stepFoot = [&](Vec2& foot, Vec2& vel, Vec2 target) {
        const Vec2 acc = (target - foot) * k - vel * c;
        vel += acc * DT;
        foot += vel * DT;

        const Vec2 delta = foot - p.hip;
        const float dist = Length(delta);
        if (dist > maxDist && dist > 1e-4f) {
            const Vec2 dir = delta / dist;
            foot = p.hip + dir * maxDist;
            const float vn = Dot(vel, dir);
            if (vn > 0.0f) {
                vel -= dir * vn;
            }
        }
    };

    stepFoot(p.footL, p.footVelL, targetL);
    stepFoot(p.footR, p.footVelR, targetR);
}

} // namespace

void SolveStickSkeleton(Vec2 hip, Vec2 footL, Vec2 footR, float torsoLean, int8_t kneeMode,
                        const Tuning& tune, StickSkeleton& out) {
    out.hip = hip;
    out.footL = footL;
    out.footR = footR;

    // 静止：双腿正面对称（左膝朝左、右膝朝右）。
    // 行走：平面侧视，双膝都朝前进方向弯曲，不做螃蟹式左右外张。
    const float legLen = std::max(4.0f, tune.legLen);
    const float legSeg = legLen * 0.5f;
    const float signL = (kneeMode == 0) ? -1.0f : static_cast<float>(kneeMode);
    const float signR = (kneeMode == 0) ? +1.0f : static_cast<float>(kneeMode);
    out.kneeL = SolveKnee(hip, footL, legSeg, legSeg, signL, nullptr);
    out.kneeR = SolveKnee(hip, footR, legSeg, legSeg, signR, nullptr);

    const float torsoLen = std::max(4.0f, tune.torsoLen);
    const float headRadius = std::max(1.0f, tune.headRadius);
    const Vec2 up = {std::sin(torsoLean), std::cos(torsoLean)};
    out.neck = hip + up * torsoLen;
    out.head = out.neck + up * (headRadius * 0.82f);
    out.shoulder = hip + up * (torsoLen * 0.86f);

    // 双臂对称：上臂向外张开，小臂竖直向下。
    const float armLen = std::max(4.0f, tune.armLen);
    const float upperArm = armLen * 0.5f;
    const float lowerArm = armLen * 0.5f;
    const float outX = armLen * 0.32f; // 上臂外张幅度（越大张得越开）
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

    // 髋部弹簧在角色局部坐标系内处理 squash/偏移；世界位移直接跟随根节点。
    // 双脚不跟随根位移：落地脚锁在世界坐标，空中脚由弹簧物理驱动。
    const Vec2 rootDelta = actor.pos - actor.prevPos;
    p.hip += rootDelta;

    const float legLen = std::max(4.0f, t.legLen);
    const float ratio = Clamp(t.hipHeightRatio, 0.2f, 0.96f);
    const bool grounded = actor.onGround != 0;
    const bool justLanded = grounded && p.groundedLast == 0;
    const float groundY = actor.pos.y - ACTOR_HALF_H;

    // 髋部目标高度 = 地面 + legLen * hipHeightRatio（曲腿的来源）。
    // 空中沿用地面对应的相对偏移，使髋部目标随碰撞盒连续移动。
    const float airOffsetY = ACTOR_HALF_H - legLen * ratio;
    Vec2 hipTarget = {actor.pos.x, actor.pos.y - airOffsetY};
    if (grounded) {
        // 行走时略微下蹲：增加腿部水平可达范围，让步频可以更慢、步幅更自然。
        const float walkRatio = std::min(ratio, Clamp(t.walkHipHeightRatio, 0.2f, 0.96f));
        const bool walking = std::fabs(actor.vel.x) > 8.0f;
        const float activeRatio = walking ? walkRatio : ratio;
        hipTarget.y = groundY + legLen * activeRatio;

        // 落地时给髋部一个向下冲量 -> 腿部弹簧压缩。
        if (justLanded && actor.landingImpact > kMinLandImpactSpeed) {
            const float squash = std::max(0.0f, t.landSquashImpulse);
            p.hipVel.y -= actor.landingImpact * squash;
        }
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

    // 膝盖朝向：行走时采用平面侧视（双膝朝移动方向），其余时候保持静止对称腿型。
    if (grounded && std::fabs(actor.vel.x) > 8.0f) {
        p.kneeMode = (actor.vel.x > 0.0f) ? 1 : -1;
    } else if (!grounded && Held(actor.prevButtons, BTN_DOWN)) {
        p.kneeMode = actor.facing;
    } else {
        p.kneeMode = 0;
    }

    // Feet: world-locked gait on ground, spring-damper physics in air.
    if (grounded) {
        UpdateGroundedFeet(t, actor, p, groundY, justLanded);
        EnforceThighSpreadLimit(t, p, groundY + legLen * 0.96f);
    } else {
        UpdateAirFeet(t, actor, p, legLen, rootDelta);
        EnforceThighSpreadLimit(t, p, p.hip.y + legLen * 0.25f);
    }

    // 躯干轻微前倾：由水平速度决定，平滑跟随。
    const float maxLean = std::fabs(t.maxTorsoLean);
    const float targetLean = Clamp(actor.vel.x * t.torsoLeanGain, -maxLean, maxLean);
    p.torsoLean += (targetLean - p.torsoLean) * kTorsoLeanFollow;

    p.groundedLast = grounded ? 1 : 0;
    actor.landingImpact = 0.0f;
}

} // namespace sf
