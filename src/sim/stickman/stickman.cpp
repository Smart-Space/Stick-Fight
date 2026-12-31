#include <algorithm>
#include <cmath>

#include "sim/pose.h"
#include "sim/sim.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {

namespace {

// 髋部弹簧的水平滞后上限（相对腿长），避免冲刺时双腿被拉直到 IK 无法够到。
constexpr float kMaxHorizontalLagRatio = 0.5f;

// 落地速度低于该阈值时不触发 squash（站立时每帧的微小接地冲击忽略）。
constexpr float kMinLandImpactSpeed = 60.0f;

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

// 脚下支撑线（水平地面或可步行坡面的虚拟平面）。YAt(x) 给平面在任意 x 处的高度；
// 平地分支保持与旧逻辑完全一致的标量运算。
struct GroundLine {
    bool sloped = false;
    Vec2 point{};
    Vec2 normal{0.0f, 1.0f};
    float flatY = 0.0f;
    float YAt(float x) const {
        if (!sloped) {
            return flatY;
        }
        return point.y - (normal.x / normal.y) * (x - point.x);
    }
};

// 把一只位于地面/坡面上的脚点限制在髋部可达范围内（不修改髋）。平地保持旧的水平夹取，
// 坡面沿平面切向/法向求解。返回夹取后的脚点。
Vec2 ClampFootReachOnGround(const Tuning& t, const StickPose& p, const GroundLine& ground,
                            Vec2 foot) {
    const float legLen = std::max(4.0f, t.legLen);
    const float maxReach = std::max(0.0f, legLen - 1e-3f);
    if (!ground.sloped) {
        const float vertical = p.hip.y - ground.flatY;
        float horizReach = 0.0f;
        if (vertical <= 0.0f) {
            horizReach = maxReach;
        } else if (vertical < maxReach) {
            horizReach = std::sqrt(maxReach * maxReach - vertical * vertical);
        }
        foot.y = ground.flatY;
        const float dx = foot.x - p.hip.x;
        if (dx > horizReach) {
            foot.x = p.hip.x + horizReach;
        } else if (dx < -horizReach) {
            foot.x = p.hip.x - horizReach;
        }
        return foot;
    }
    // 坡面：沿平面法向/切向计算髋到脚的最大切向可达距离，再把脚沿坡面滑回边界。
    const Vec2 n = ground.normal;
    const Vec2 tangent{n.y, -n.x};
    const Vec2 planeAtHipX{p.hip.x, ground.YAt(p.hip.x)};
    const Vec2 hipRel = p.hip - planeAtHipX;
    const float perp = Dot(hipRel, n);
    const float remainSq = maxReach * maxReach - perp * perp;
    const float tangentReach = (remainSq > 0.0f) ? std::sqrt(remainSq) : 0.0f;
    const float hipTangent = Dot(hipRel, tangent);
    foot.y = ground.YAt(foot.x);
    float s = Dot(foot - planeAtHipX, tangent);
    if (s > hipTangent + tangentReach) {
        s = hipTangent + tangentReach;
    } else if (s < hipTangent - tangentReach) {
        s = hipTangent - tangentReach;
    }
    return planeAtHipX + tangent * s;
}

// 落地脚必须留在腿的可达范围内：窄空间碰撞/惯性会让脚被留在身体后面，
// 若继续固定不动，步态会超过腿长并把整个人顶起、产生拉长和粘滞感。
// 超出时沿地面/坡面把脚向前滑到可达边界，保证腿不被拉长且身体保持贴地。
void ClampGroundedFeetReach(const Tuning& t, StickPose& p, const GroundLine& ground) {
    p.footL = ClampFootReachOnGround(t, p, ground, p.footL);
    p.footR = ClampFootReachOnGround(t, p, ground, p.footR);
}

// 手臂静止姿态：上臂固定在躯干上、向外张开（沿用 D3 的张开角度），随躯干倾斜一起旋转。
// outAngle[0] = 左臂，outAngle[1] = 右臂。
void ArmRestUpperAngles(const Tuning& t, float torsoLean, float outAngle[2]) {
    const float armLen = std::max(4.0f, t.armLen);
    const float upperLen = armLen * 0.5f;
    const float outX = armLen * 0.32f; // 上臂外张幅度（与之前静止姿态一致）
    const float upperY = std::sqrt(std::max(0.0f, upperLen * upperLen - outX * outX));
    float s = 0.0f;
    float c = 0.0f;
    CachedSinCos(torsoLean, s, c);
    // 与躯干 up=(sin,cos) 相同的顺时针旋转。
    auto Rot = [&](float x, float y) -> Vec2 {
        return {x * c + y * s, -x * s + y * c};
    };
    const Vec2 l = Rot(-outX, -upperY);
    const Vec2 r = Rot(outX, -upperY);
    outAngle[0] = std::atan2(l.y, l.x);
    outAngle[1] = std::atan2(r.y, r.x);
}

// 瞄准时肘部弯曲方向：横向瞄准时双肘朝下；垂直瞄准时双肘向外。
float ElbowSignForAim(Vec2 aimDir, int side) {
    if (std::fabs(aimDir.x) > 0.35f) {
        return (aimDir.x > 0.0f) ? -1.0f : 1.0f;
    }
    const float sideOut = (side == 0) ? 1.0f : -1.0f;
    return sideOut * ((aimDir.y >= 0.0f) ? 1.0f : -1.0f);
}

// 手臂物理（D5）：
// - 上臂与小臂组成双摆（各段质量各占一半，不含武器前端附加质量），两段绝对角度独立积分，
//   受重力、阻尼、肩部加速度耦合与科氏项影响，无硬性角度限制。
// - 放松时靠上臂姿态弹簧（含重力补偿）最终收敛到静止姿态：上臂向外张开（随躯干倾斜），
//   小臂竖直向下；运动过程中仍是完整的双摆摆动。
// - WASD 指向：单手武器只有持握手上臂+小臂被 IK 弹簧驱动，另一只手保持双摆物理（自然向后飘）；
//   双手武器两只手分别握在平行于指向的握点上，保持固定的上臂夹角且手连线平行于指向。
void UpdateArmPhysics(const Tuning& t, const Actor& actor, StickPose& p, bool holdElbowSide) {
    // 手臂双摆/指向弹簧/颤抖都按人物动作时间积分：worldSpeed 变慢时手臂动画同步变慢。
    const float dt = DT * MotionScale(t);
    const bool left = Held(actor.prevButtons, BTN_LEFT);
    const bool right = Held(actor.prevButtons, BTN_RIGHT);
    const bool up = Held(actor.prevButtons, BTN_UP);
    const bool down = Held(actor.prevButtons, BTN_DOWN);
    const int aimX = (right ? 1 : 0) - (left ? 1 : 0);
    const int aimY = (up ? 1 : 0) - (down ? 1 : 0);
    const bool buttonAimAllowed = (actor.aimIgnoreButtons == 0);
    const bool aiming = buttonAimAllowed && (aimX != 0 || aimY != 0);
    const bool analogAim = (actor.aimAnalog != 0);

    if (analogAim) {
        // 鼠标指向或分离后的键盘指向：直接使用输入层给出的世界绝对角度。
        p.armAimAngle = WrapAngle(actor.aimAngle);
        p.armHold = MoveToward(p.armHold, 1.0f, dt / 0.08f); // ~80ms 上升
    } else if (aiming) {
        p.armAimAngle = std::atan2(static_cast<float>(aimY), static_cast<float>(aimX));
        p.armHold = MoveToward(p.armHold, 1.0f, dt / 0.08f); // ~80ms 上升
    } else {
        p.armHold = MoveToward(p.armHold, 0.0f, dt / 0.20f); // ~200ms 衰减
    }
    // 非持武器手臂只跟水平指向联动，不响应上下指向。
    const bool horizontalAim =
        analogAim ? (std::fabs(std::cos(actor.aimAngle)) > 0.35f)
                  : (aiming && aimX != 0);
    if (horizontalAim) {
        p.armOffhandHold = MoveToward(p.armOffhandHold, 1.0f, dt / 0.10f);
    } else {
        p.armOffhandHold = MoveToward(p.armOffhandHold, 0.0f, dt / 0.20f);
    }

    const float armLen = std::max(4.0f, t.armLen);
    const float segLen = armLen * 0.5f;
    const float m = std::max(0.01f, t.armMass);
    const float m1 = m * 0.5f; // 上臂等效质量（肘部质点）
    const float m2 = m * 0.5f; // 小臂等效质量（手部质点），没有额外武器前端质量
    const float g = std::max(0.0f, t.gravity);
    const float kAim = std::max(0.0f, t.armAimStiffness);
    const float cAim = std::max(0.0f, t.armDamping);
    const float cIdle = std::max(0.0f, t.armIdleDamping);      // 自然摆动阻尼
    const float kRest = std::max(0.0f, t.armRestStiffness);   // 上臂回静止张开角的姿态刚度

    // 肩部加速度：由角色速度变化估计；限幅避免落地/起跳瞬间把手臂甩飞。
    Vec2 shoulderAccel = (actor.vel - p.lastActorVel) / dt;
    p.lastActorVel = actor.vel;
    const float accelLen = Length(shoulderAccel);
    constexpr float kMaxShoulderAccel = 3000.0f;
    if (accelLen > kMaxShoulderAccel && accelLen > 1e-4f) {
        shoulderAccel *= kMaxShoulderAccel / accelLen;
    }

    // 上臂从躯干肩点出发：左右臂共用躯干上的同一个肩点，保证上臂与躯干连接。
    float leanS = 0.0f, leanC = 0.0f;
    CachedSinCos(p.torsoLean, leanS, leanC);
    const Vec2 upVec = {leanS, leanC};
    const Vec2 shoulderCenter = p.hip + upVec * (std::max(4.0f, t.torsoLen) * 0.86f);
    // WASD 指向是地图绝对坐标系角度。
    const float aimLocalAngle = WrapAngle(p.armAimAngle + p.bodyAngle);
    float aimS = 0.0f, aimC = 0.0f;
    CachedSinCos(aimLocalAngle, aimS, aimC);
    const Vec2 aimDir = {aimC, aimS};

    float restUpper[2] = {};
    ArmRestUpperAngles(t, p.torsoLean, restUpper);

    // 基础目标姿态：静止时上臂张开、小臂竖直；指向时持武器手用 IK 指向，
    // 另一只手上臂与持武器手上臂关于躯干轴对称，小臂向上抬起，再叠加双摆物理。
    float targetUpper[2] = {restUpper[0], restUpper[1]};
    float targetFore[2] = {-kPi * 0.5f, -kPi * 0.5f};
    float aimWeight[2] = {0.0f, 0.0f};
    if (p.armHold > 0.0f) {
        const int weaponHand = (actor.weaponHand != 0) ? 1 : 0;
        const bool twoHand = (actor.weaponGrip == WEAPON_GRIP_TWO_HAND);
        if (twoHand) {
            // 双手武器：两手握点沿指向排列，手连线与指向平行；上臂夹角由握距/前伸比例固定。
            const float reach = Clamp(t.twoHandReach, 0.20f, 0.90f) * armLen;
            const float span = Clamp(t.twoHandSpan, 0.05f, 0.60f) * armLen;
            for (int s = 0; s < 2; ++s) {
                const float along = (s == weaponHand) ? (reach + span * 0.5f) : (reach - span * 0.5f);
                const Vec2 handTarget = shoulderCenter + aimDir * along;
                Vec2 elbow{};
                // 双肘始终位于指向线的同一侧：整个双手姿态随指向刚性旋转，上臂夹角保持恒定。
                SolveKnee(shoulderCenter, handTarget, segLen, segLen, -1.0f, &elbow);
                targetUpper[s] = std::atan2(elbow.y - shoulderCenter.y, elbow.x - shoulderCenter.x);
                targetFore[s] = std::atan2(handTarget.y - elbow.y, handTarget.x - elbow.x);
                aimWeight[s] = p.armHold;
            }
        } else {
            // 单手武器：持握手指向接近伸直的瞄准点。
            const float aimReach = Clamp(t.armAimReach, 0.50f, 0.999f) * armLen;
            const Vec2 handTarget = shoulderCenter + aimDir * aimReach;
            Vec2 elbow{};
            // 主动起跳翻滚期间固定肘弯曲侧：否则 bodyAngle 每转一圈 aimDir（本地角）
            // 会扫过肘侧切换阈值，两个 IK 解的微小差异会让手/武器指向来回跳动。
            float elbowSign = ElbowSignForAim(aimDir, weaponHand);
            if (holdElbowSide) {
                if (p.jumpRollElbowSign == 0) {
                    p.jumpRollElbowSign = static_cast<int8_t>(elbowSign);
                }
                elbowSign = static_cast<float>(p.jumpRollElbowSign);
            } else {
                p.jumpRollElbowSign = 0;
            }
            SolveKnee(shoulderCenter, handTarget, segLen, segLen, elbowSign, &elbow);
            targetUpper[weaponHand] = std::atan2(elbow.y - shoulderCenter.y, elbow.x - shoulderCenter.x);
            targetFore[weaponHand] = std::atan2(handTarget.y - elbow.y, handTarget.x - elbow.x);
            aimWeight[weaponHand] = p.armHold;

            // 另一只手：上臂与水平持武器时的手上臂关于躯干轴对称（不受 W/S 上下指向影响）；
            // 小臂向上抬起，作为基础姿态，其上再叠加双摆物理。
            const int freeHand = 1 - weaponHand;
            const float torsoAxis = kPi * 0.5f - p.torsoLean; // 躯干向上轴的角度
            const float faceDir = (actor.facing >= 0) ? 0.0f : kPi;
            float faceS = 0.0f, faceC = 0.0f;
            CachedSinCos(faceDir, faceS, faceC);
            const Vec2 faceDirVec = {faceC, faceS};
            const Vec2 horizTarget = shoulderCenter + faceDirVec * aimReach;
            Vec2 horizElbow{};
            SolveKnee(shoulderCenter, horizTarget, segLen, segLen,
                      ElbowSignForAim(faceDirVec, weaponHand), &horizElbow);
            const float horizUpper =
                std::atan2(horizElbow.y - shoulderCenter.y, horizElbow.x - shoulderCenter.x);
            const float symUpper = 2.0f * torsoAxis - horizUpper;
            const float bend = Clamp(t.armOffhandBend, 0.0f, 2.2f);
            // 小臂向上抬起：在左右两个弯曲方向中取更朝上（y 更大）的那个。
            const float bendA = WrapAngle(symUpper + bend);
            const float bendB = WrapAngle(symUpper - bend);
            const float symFore = (std::sin(bendA) >= std::sin(bendB)) ? bendA : bendB;
            const float w = p.armHold * p.armOffhandHold;
            targetUpper[freeHand] = WrapAngle(restUpper[freeHand] + WrapAngle(symUpper - restUpper[freeHand]) * w);
            targetFore[freeHand] = WrapAngle(-kPi * 0.5f + WrapAngle(symFore + kPi * 0.5f) * w);
        }
    }

    // 指向时持武器手的持续颤抖：
    // - 自激项 sin(phase) 以振荡器固有频率驱动，静止站立时也持续抖动（可控且明显）；
    // - 肩部加速度、髋部速度与躯干角速度作为身体物理激励，跑动/落地/受击时抖动更大；
    // - 结果作为角度偏移叠加到持武器手的目标角，再交给原有双摆弹簧积分，
    //   因此跟随手部角度的武器也会一起抖。相位按固定 tick 累加，保持模拟确定性。
    const float tremorAmp = std::max(0.0f, t.armAimTremor);
    if (tremorAmp > 0.0f && p.armHold > 0.0f) {
        const int hand = (actor.weaponHand != 0) ? 1 : 0;
        const float hz = Clamp(t.armAimTremorHz, 1.0f, 20.0f);
        const float omega = 2.0f * kPi * hz;
        p.aimTremorPhase = WrapAngle(p.aimTremorPhase + omega * dt);

        // 身体物理激励量（肩部加速度已在上面按限幅算出）。
        const float bodyDrive = shoulderAccel.x * 0.0006f + p.hipVel.x * 0.0015f + p.torsoLeanVel * 0.05f;
        const float drive = omega * omega * (0.7f * tremorAmp * std::sin(p.aimTremorPhase) + bodyDrive * 0.02f);
        // ζ = 0.5 的轻阻尼振荡器：共振稳态幅度约等于 tremorAmp。
        const float acc = drive - omega * omega * p.aimTremor - omega * p.aimTremorVel;
        p.aimTremorVel += acc * dt;
        p.aimTremor += p.aimTremorVel * dt;
        const float limit = 2.0f * tremorAmp;
        p.aimTremor = Clamp(p.aimTremor, -limit, limit);

        const float w = Clamp(p.armHold, 0.0f, 1.0f);
        targetUpper[hand] = WrapAngle(targetUpper[hand] + 0.5f * w * p.aimTremor);
        targetFore[hand] = WrapAngle(targetFore[hand] + w * p.aimTremor);
    } else {
        p.aimTremor = 0.0f;
        p.aimTremorVel = 0.0f;
    }

    const int kSubSteps = 16;
    const float subDt = dt / static_cast<float>(kSubSteps);
    const float mA = m1 + m2;
    const float A = mA * segLen * segLen;
    const float C = m2 * segLen * segLen;
    const float mAseg = mA * segLen;
    const float m2seg = m2 * segLen;
    const float qgACoef = -g * mA * segLen;
    const float qgBCoef = -g * m2 * segLen;
    const bool aimGrounded = (actor.onGround != 0);
    // 在肩部参考系下按等效重力补偿基础姿态（含肩部加速度带来的惯性力），
    // 使目标姿态是精确平衡；运动的瞬态摆荡仍作为物理效果叠加。
    const float gEff = g + shoulderAccel.y;

    for (int s = 0; s < 2; ++s) {
        float a = p.armUpperAngle[s];
        float b = p.armForeAngle[s];
        float va = p.armUpperVel[s];
        float vb = p.armForeVel[s];
        const float aw = aimWeight[s];
        const float restW = 1.0f - aw;
        const float restTargetA = targetUpper[s];
        const float restTargetB = targetFore[s];
        float compA = 0.0f;
        float compB = 0.0f;
        if (restW > 0.0f) {
            float restSinA = 0.0f, restCosA = 0.0f, restSinB = 0.0f, restCosB = 0.0f;
            CachedSinCos(restTargetA, restSinA, restCosA);
            CachedSinCos(restTargetB, restSinB, restCosB);
            compA = mAseg * (gEff * restCosA - shoulderAccel.x * restSinA);
            compB = m2seg * (gEff * restCosB - shoulderAccel.x * restSinB);
        }
        float sinA = 0.0f, cosA = 1.0f, sinB = 0.0f, cosB = 1.0f;
        CachedSinCos(a, sinA, cosA);
        CachedSinCos(b, sinB, cosB);

        if (aw == 0.0f) {
            // 常见静止模式：restW == 1，跳过指向弹簧分支。
            for (int step = 0; step < kSubSteps; ++step) {
                const float sinRel = sinA * cosB - cosA * sinB;
                const float cosRel = cosA * cosB + sinA * sinB;
                const Vec2 tangA{-sinA, cosA};
                const Vec2 tangB{-sinB, cosB};
                const float qgA = qgACoef * cosA;
                const float qgB = qgBCoef * cosB;
                float qa = qgA - mAseg * Dot(shoulderAccel, tangA);
                float qb = qgB - m2seg * Dot(shoulderAccel, tangB);
                const float restDeltaA = WrapAngle(a - restTargetA);
                const float restDeltaB = WrapAngle(b - restTargetB);
                qa += -kRest * restDeltaA + compA;
                qb += -kRest * restDeltaB + compB;
                if (std::fabs(WrapAngle(a - kPi * 0.5f)) < 0.25f) qa += 40.0f;
                if (std::fabs(WrapAngle(b - kPi * 0.5f)) < 0.25f) qb += 40.0f;
                qa -= cIdle * va;
                qb -= cIdle * vb;
                const float B = C * cosRel;
                const float coriolis = C * sinRel;
                const float rhsA = qa - coriolis * vb * vb;
                const float rhsB = qb + coriolis * va * va;
                const float det = A * C - B * B;
                if (std::fabs(det) < 1e-6f) {
                    break;
                }
                const float aAcc = (C * rhsA - B * rhsB) / det;
                const float bAcc = (A * rhsB - B * rhsA) / det;
                va += aAcc * subDt;
                vb += bAcc * subDt;
                const float da = va * subDt;
                const float db = vb * subDt;
                a += da;
                b += db;
                float sinDa = 0.0f, cosDa = 1.0f, sinDb = 0.0f, cosDb = 1.0f;
                SmallAngleSinCos(da, sinDa, cosDa);
                SmallAngleSinCos(db, sinDb, cosDb);
                const float nextSinA = sinA * cosDa + cosA * sinDa;
                const float nextCosA = cosA * cosDa - sinA * sinDa;
                const float nextSinB = sinB * cosDb + cosB * sinDb;
                const float nextCosB = cosB * cosDb - sinB * sinDb;
                sinA = nextSinA;
                cosA = nextCosA;
                sinB = nextSinB;
                cosB = nextCosB;
            }
        } else if (aw == 1.0f) {
            // 常见满瞄准模式：restW == 0，跳过静止弹簧分支。
            for (int step = 0; step < kSubSteps; ++step) {
                const float sinRel = sinA * cosB - cosA * sinB;
                const float cosRel = cosA * cosB + sinA * sinB;
                const Vec2 tangA{-sinA, cosA};
                const Vec2 tangB{-sinB, cosB};
                const float qgA = qgACoef * cosA;
                const float qgB = qgBCoef * cosB;
                float qa = qgA - mAseg * Dot(shoulderAccel, tangA);
                float qb = qgB - m2seg * Dot(shoulderAccel, tangB);
                qa -= cIdle * va;
                qb -= cIdle * vb;
                const float gravFeedA = aimGrounded ? qgA : 0.0f;
                const float gravFeedB = aimGrounded ? qgB : 0.0f;
                qa += kAim * WrapAngle(targetUpper[s] - a) - cAim * va - gravFeedA;
                qb += kAim * WrapAngle(targetFore[s] - b) - cAim * vb - gravFeedB;
                const float B = C * cosRel;
                const float coriolis = C * sinRel;
                const float rhsA = qa - coriolis * vb * vb;
                const float rhsB = qb + coriolis * va * va;
                const float det = A * C - B * B;
                if (std::fabs(det) < 1e-6f) {
                    break;
                }
                const float aAcc = (C * rhsA - B * rhsB) / det;
                const float bAcc = (A * rhsB - B * rhsA) / det;
                va += aAcc * subDt;
                vb += bAcc * subDt;
                const float da = va * subDt;
                const float db = vb * subDt;
                a += da;
                b += db;
                float sinDa = 0.0f, cosDa = 1.0f, sinDb = 0.0f, cosDb = 1.0f;
                SmallAngleSinCos(da, sinDa, cosDa);
                SmallAngleSinCos(db, sinDb, cosDb);
                const float nextSinA = sinA * cosDa + cosA * sinDa;
                const float nextCosA = cosA * cosDa - sinA * sinDa;
                const float nextSinB = sinB * cosDb + cosB * sinDb;
                const float nextCosB = cosB * cosDb - sinB * sinDb;
                sinA = nextSinA;
                cosA = nextCosA;
                sinB = nextSinB;
                cosB = nextCosB;
            }
        } else {
            for (int step = 0; step < kSubSteps; ++step) {
                const float sinRel = sinA * cosB - cosA * sinB;
                const float cosRel = cosA * cosB + sinA * sinB;
                const Vec2 tangA{-sinA, cosA};
                const Vec2 tangB{-sinB, cosB};
                const float qgA = qgACoef * cosA;
                const float qgB = qgBCoef * cosB;
                float qa = qgA - mAseg * Dot(shoulderAccel, tangA);
                float qb = qgB - m2seg * Dot(shoulderAccel, tangB);
                if (restW > 0.0f) {
                    const float restDeltaA = WrapAngle(a - restTargetA);
                    const float restDeltaB = WrapAngle(b - restTargetB);
                    qa += restW * (-kRest * restDeltaA + compA);
                    qb += restW * (-kRest * restDeltaB + compB);
                    if (std::fabs(WrapAngle(a - kPi * 0.5f)) < 0.25f) qa += restW * 40.0f;
                    if (std::fabs(WrapAngle(b - kPi * 0.5f)) < 0.25f) qb += restW * 40.0f;
                }
                qa -= cIdle * va;
                qb -= cIdle * vb;
                if (aw > 0.0f) {
                    const float gravFeedA = aimGrounded ? qgA : 0.0f;
                    const float gravFeedB = aimGrounded ? qgB : 0.0f;
                    qa += aw * (kAim * WrapAngle(targetUpper[s] - a) - cAim * va - gravFeedA);
                    qb += aw * (kAim * WrapAngle(targetFore[s] - b) - cAim * vb - gravFeedB);
                }
                const float B = C * cosRel;
                const float coriolis = C * sinRel;
                const float rhsA = qa - coriolis * vb * vb;
                const float rhsB = qb + coriolis * va * va;
                const float det = A * C - B * B;
                if (std::fabs(det) < 1e-6f) {
                    break;
                }
                const float aAcc = (C * rhsA - B * rhsB) / det;
                const float bAcc = (A * rhsB - B * rhsA) / det;
                va += aAcc * subDt;
                vb += bAcc * subDt;
                const float da = va * subDt;
                const float db = vb * subDt;
                a += da;
                b += db;
                float sinDa = 0.0f, cosDa = 1.0f, sinDb = 0.0f, cosDb = 1.0f;
                SmallAngleSinCos(da, sinDa, cosDa);
                SmallAngleSinCos(db, sinDb, cosDb);
                const float nextSinA = sinA * cosDa + cosA * sinDa;
                const float nextCosA = cosA * cosDa - sinA * sinDa;
                const float nextSinB = sinB * cosDb + cosB * sinDb;
                const float nextCosB = cosB * cosDb - sinB * sinDb;
                sinA = nextSinA;
                cosA = nextCosA;
                sinB = nextSinB;
                cosB = nextCosB;
            }
        }

        p.armUpperAngle[s] = WrapAngle(a);
        p.armForeAngle[s] = WrapAngle(b);
        p.armUpperVel[s] = va;
        p.armForeVel[s] = vb;
    }
}



// 落地后本帧只贴地，不做闲立归位迈步。
void UpdateGroundedFeet(const World& world, const Tuning& t, const Actor& actor, StickPose& p,
                        const GroundLine& ground, bool justLanded, bool holdStand) {
    // 动作时间步长：脚部摩擦/滑步与迈步进度都随 worldSpeed 变慢；
    // 步幅/步时推算仍在“动作时间”下进行，因此继续使用 DT。
    const float motionSpeed = MotionScale(t);
    const float dt = DT * motionSpeed;
    const float spread = std::max(0.0f, t.footSpread);
    const float legLen = std::max(4.0f, t.legLen);
    const float standRatio = Clamp(t.hipHeightRatio, 0.2f, 0.96f);
    const float walkRatio = std::min(standRatio, Clamp(t.walkHipHeightRatio, 0.2f, 0.96f));
    const bool movingState = !holdStand && std::fabs(actor.vel.x) > 8.0f;
    const float hipHeight = legLen * (movingState ? walkRatio : standRatio);
    // 移动时双脚几乎走同一条直线（避免螃蟹步），只在前进方向前后交替落步。
    const float moveSpread = std::min(spread, legLen * 0.03f);
    const float maxHorizReach = std::sqrt(std::max(0.0f, legLen * legLen - hipHeight * hipHeight));
    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);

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

    auto ComputeLandingTargetX = [&](bool movingNow, int side, int durationTicks,
                                     float remaining) {
        float targetX = actor.pos.x + static_cast<float>(side) * spread;
        if (movingNow) {
            const float predictedLandingX = actor.pos.x + actor.vel.x * static_cast<float>(remaining) * DT;
            // 落脚点向运动前方带半步幅，让支撑脚在下一只脚摆动期间从身体前方
            // 随身体后移，而不是从身体正下方被拖到腿长之外（后迈腿被拉长/粘滞）。
            const float lead = actor.vel.x * static_cast<float>(durationTicks) * DT * 0.5f;
            const float landOffset = Clamp(static_cast<float>(side) * moveSpread + lead,
                                           -maxHorizReach * 0.9f, maxHorizReach * 0.9f);
            targetX = predictedLandingX + landOffset;
        }
        // 高速落地（弹簧/加速通道/击退）时预测落点可能远超腿长：夹在可达范围内，
        // 否则脚会被拉到髋部够不到的位置，腿被完全拉直、看起来像在乱转。
        if (ground.sloped) {
            Vec2 targetPoint{targetX, ground.YAt(targetX)};
            targetPoint = ClampFootReachOnGround(t, p, ground, targetPoint);
            targetX = targetPoint.x;
        } else {
            targetX = Clamp(targetX, actor.pos.x - maxHorizReach * 0.9f,
                            actor.pos.x + maxHorizReach * 0.9f);
        }
        return Clamp(targetX, 1.0f, worldW - 1.0f);
    };

    if (justLanded) {
        p.stepActive = 0;
        p.footL.y = ground.YAt(p.footL.x);
        p.footR.y = ground.YAt(p.footR.x);
        p.footVelL = {};
        p.footVelR = {};
        return;
    }

    // 落地脚也能受到外力：把碰撞给脚的水平速度积分进脚位置并受地面摩擦衰减，
    // 之后由正常站立/迈步逻辑把脚拉回站姿（外力可压弯双腿，最终站立收敛）。
    const float footFriction = std::max(0.0f, t.groundFriction * 0.25f);
    p.footVelL.x = MoveToward(p.footVelL.x, 0.0f, footFriction * dt);
    p.footVelR.x = MoveToward(p.footVelR.x, 0.0f, footFriction * dt);
    p.footL.x = Clamp(p.footL.x + p.footVelL.x * dt, 1.0f, worldW - 1.0f);
    p.footR.x = Clamp(p.footR.x + p.footVelR.x * dt, 1.0f, worldW - 1.0f);
    p.footL.y = ground.YAt(p.footL.x);
    p.footR.y = ground.YAt(p.footR.x);
    p.footVelL.y = 0.0f;
    p.footVelR.y = 0.0f;

    // 滑冰滑步：低重心单脚前伸滑行、后脚拖后并随相位轻微抬起/摆动，
    // 不再执行普通交替迈步；离开冰面后 slideBlend 平滑衰减回普通步态。
    if (p.slideBlend > 0.02f) {
        p.stepActive = 0;
        const int dir = (p.slideDir != 0) ? static_cast<int>(p.slideDir)
                                          : ((actor.vel.x >= 0.0f) ? 1 : -1);
        const float dirSign = static_cast<float>(dir);
        const float blend = Clamp(p.slideBlend, 0.0f, 1.0f);
        const float sway = std::sin(p.slidePhase) * legLen * 0.055f * blend;
        const float backLift =
            (0.5f + 0.5f * std::sin(p.slidePhase * 1.0f + kPi * 0.5f)) * 3.0f * blend;
        const float frontX = actor.pos.x + dirSign * (legLen * 0.34f * blend + sway);
        const float backX = actor.pos.x - dirSign * (legLen * 0.26f * blend - sway * 0.7f);
        const float frontY = ground.YAt(frontX);
        const float backY = ground.YAt(backX) + backLift;

        Vec2& frontFoot = (dir > 0) ? p.footR : p.footL;
        Vec2& backFoot = (dir > 0) ? p.footL : p.footR;
        const float follow = 1.0f - std::exp(-50.0f * dt);
        const float rate = Clamp(follow * std::max(blend, 0.25f), 0.0f, 1.0f);
        frontFoot.x += (Clamp(frontX, 1.0f, worldW - 1.0f) - frontFoot.x) * rate;
        frontFoot.y += (frontY - frontFoot.y) * rate;
        backFoot.x += (Clamp(backX, 1.0f, worldW - 1.0f) - backFoot.x) * rate;
        backFoot.y += (backY - backFoot.y) * rate;
        p.footVelL = {};
        p.footVelR = {};
        return;
    }

    if (p.stepActive != 0) {
        p.stepElapsed += motionSpeed;
        const bool movingNow = !holdStand && std::fabs(actor.vel.x) > 8.0f;
        if (movingNow && p.stepElapsed < static_cast<float>(p.stepDuration)) {
            // 迈步途中加速时同步压缩步时，避免落脚前来不及换脚。
            const int allowed = PickStepDuration(true);
            if (allowed < p.stepDuration) {
                p.stepDuration = allowed;
            }
        }
        const int side = (p.stepFoot == 0) ? -1 : 1;
        const float remaining =
            std::max(0.0f, static_cast<float>(p.stepDuration) - p.stepElapsed);
        // 摆腿过程中持续按当前速度修正落点，加速时也不会踩到身体后面。
        p.stepTarget.x = ComputeLandingTargetX(movingNow, side, p.stepDuration, remaining);
        p.stepTarget.y = ground.YAt(p.stepTarget.x);

        const float duration = static_cast<float>(std::max(1, p.stepDuration));
        const float u = Clamp(p.stepElapsed / duration, 0.0f, 1.0f);
        // 水平方向用 smoothstep：抬脚/落脚时水平速度归零，脚掌不会以全速贴地滑过；
        // 竖直抬脚仍用抛物线，保持原有的迈步弧线。坡面上抬脚沿坡面法向，
        // 落脚点与支撑脚都位于坡面直线上。
        const float smooth = u * u * (3.0f - 2.0f * u);
        Vec2 pos = Lerp(p.stepFrom, p.stepTarget, smooth);
        const float lift = 4.0f * u * (1.0f - u) * std::max(0.0f, t.stepLift);
        if (ground.sloped) {
            pos += ground.normal * lift;
        } else {
            pos.y += lift;
        }
        if (p.stepFoot == 0) {
            p.footL = pos;
            p.footR.y = ground.YAt(p.footR.x);
        } else {
            p.footR = pos;
            p.footL.y = ground.YAt(p.footL.x);
        }
        if (p.stepElapsed >= static_cast<float>(p.stepDuration)) {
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
    p.footL.y = ground.YAt(p.footL.x);
    p.footR.y = ground.YAt(p.footR.x);

    const bool moving = !holdStand && std::fabs(actor.vel.x) > 8.0f;
    const float stanceSpread = moving ? moveSpread : spread;
    // 坡面上竖直站姿的静止脚间距可能超出下坡侧腿长：先把期望站姿夹到可达位置，
    // 避免后脚被夹住后误差始终超过阈值、原地反复触发无效归位迈步。
    Vec2 desiredL{actor.pos.x - stanceSpread, ground.YAt(actor.pos.x - stanceSpread)};
    Vec2 desiredR{actor.pos.x + stanceSpread, ground.YAt(actor.pos.x + stanceSpread)};
    if (ground.sloped) {
        desiredL = ClampFootReachOnGround(t, p, ground, desiredL);
        desiredR = ClampFootReachOnGround(t, p, ground, desiredR);
    }
    const float desiredLX = desiredL.x;
    const float desiredRX = desiredR.x;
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
        if (ground.sloped) {
            // 坡面上后脚处于下坡侧，离髋的竖直距离更大，水平滞后还没到阈值就会被
            // 腿长可达性先拖住；落后于身体且接近完全伸直时立即抬脚迈步，
            // 左右脚都可能成为后脚，需分别判断，避免单侧脚一直被拖在坡面上。
            const float nearFull = legLen * 0.90f;
            const float nearFullSq = nearFull * nearFull;
            if (dir > 0) {
                if (errL < 0.0f && LengthSq(p.footL - p.hip) > nearFullSq) {
                    needL = true;
                }
                if (errR < 0.0f && LengthSq(p.footR - p.hip) > nearFullSq) {
                    needR = true;
                }
            } else {
                if (errL > 0.0f && LengthSq(p.footL - p.hip) > nearFullSq) {
                    needL = true;
                }
                if (errR > 0.0f && LengthSq(p.footR - p.hip) > nearFullSq) {
                    needR = true;
                }
            }
        }
    } else {
        // 坡面上髋部弹簧/支撑法向的细微变化会让可达边界持续小幅移动，
        // 静止时使用更宽容的归位阈值，避免原地反复触发无效迈步。
        const float threshold = ground.sloped ? std::max(3.0f, t.idleStepThreshold)
                                              : std::max(0.2f, t.idleStepThreshold);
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
    const float targetX = ComputeLandingTargetX(moving, side, duration, static_cast<float>(duration));

    p.stepActive = 1;
    p.stepFoot = useLeft ? 0 : 1;
    p.stepElapsed = 0.0f;
    p.stepDuration = duration;
    p.stepFrom = useLeft ? p.footL : p.footR;
    p.stepTarget = {targetX, ground.YAt(targetX)};
}

void UpdateAirFeet(const Tuning& t, const Actor& actor, StickPose& p, float legLen, Vec2 rootDelta) {
    const float dt = DT * MotionScale(t);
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
        vel += acc * dt;
        foot += vel * dt;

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

// 躯干物理：把冲量转成髋部偏移速度（弹簧）与躯干倾斜角速度。
void ApplyTorsoImpulse(StickPose& pose, const Tuning& tune, Vec2 impulse, Vec2 contactPoint) {
    pose.hipVel += impulse;
    const float torsoLen = std::max(4.0f, tune.torsoLen);
    const float massRatio = Clamp(tune.torsoMassRatio, 0.05f, 0.8f);
    const float inertia = std::max(1.0f, massRatio * torsoLen * torsoLen / 3.0f);
    const Vec2 lever = contactPoint - pose.hip;
    const float torqueImpulse = lever.x * impulse.y - lever.y * impulse.x;
    // 正 tilt 朝 +x（顺时针），二维叉积为逆时针，所以取负号。
    pose.torsoLeanVel = Clamp(pose.torsoLeanVel - torqueImpulse / inertia, -6.0f, 6.0f);
}

static void SolveStickSkeletonInternal(const Tuning& tune, const StickPose& pose, Vec2 hip,
                                       Vec2 footL, Vec2 footR, StickSkeleton& out) {
    out.hip = hip;
    out.hipL = hip;
    out.hipR = hip;

    // 全身翻滚/倾翻：先在身体局部坐标系解算，再绕髋部按 bodyAngle 顺时针旋转。
    float rotS = 0.0f;
    float rotC = 0.0f;
    CachedSinCos(pose.bodyAngle, rotS, rotC);
    auto RotBody = [&](Vec2 p) -> Vec2 {
        const Vec2 d = p - hip;
        return {hip.x + d.x * rotC + d.y * rotS, hip.y - d.x * rotS + d.y * rotC};
    };

    // 静止：双腿正面对称（左膝朝左、右膝朝右）。
    // 行走：平面侧视，双膝都朝前进方向弯曲，不做螃蟹式左右外张。
    const float legLen = std::max(4.0f, tune.legLen);
    const float legSeg = legLen * 0.5f;
    const float signL = (pose.kneeMode == 0) ? -1.0f : static_cast<float>(pose.kneeMode);
    const float signR = (pose.kneeMode == 0) ? +1.0f : static_cast<float>(pose.kneeMode);
    const Vec2 kneeL = SolveKnee(hip, footL, legSeg, legSeg, signL, nullptr);
    const Vec2 kneeR = SolveKnee(hip, footR, legSeg, legSeg, signR, nullptr);
    out.kneeL = RotBody(kneeL);
    out.kneeR = RotBody(kneeR);
    out.footL = RotBody(footL);
    out.footR = RotBody(footR);

    const float torsoLen = std::max(4.0f, tune.torsoLen);
    const float headRadius = std::max(1.0f, tune.headRadius);
    float leanS = 0.0f;
    float leanC = 0.0f;
    CachedSinCos(pose.torsoLean, leanS, leanC);
    const Vec2 up = {leanS, leanC};
    const Vec2 neck = hip + up * torsoLen;
    const Vec2 head = neck + up * (headRadius * 0.82f);
    const Vec2 shoulder = hip + up * (torsoLen * 0.86f);
    out.neck = RotBody(neck);
    out.head = RotBody(head);
    // 双臂共用躯干上的肩点：上臂直接连在躯干上（不再向两侧偏移形成空隙）。
    out.shoulder = RotBody(shoulder);
    out.shoulderL = out.shoulder;
    out.shoulderR = out.shoulder;

    // 双臂：上臂与小臂按双摆模拟的绝对角度绘制（角度随躯干一起翻滚）。
    const float armSeg = std::max(4.0f, tune.armLen) * 0.5f;
    float upperLS = 0.0f, upperLC = 0.0f, foreLS = 0.0f, foreLC = 0.0f;
    float upperRS = 0.0f, upperRC = 0.0f, foreRS = 0.0f, foreRC = 0.0f;
    CachedSinCos(pose.armUpperAngle[0], upperLS, upperLC);
    CachedSinCos(pose.armForeAngle[0], foreLS, foreLC);
    CachedSinCos(pose.armUpperAngle[1], upperRS, upperRC);
    CachedSinCos(pose.armForeAngle[1], foreRS, foreRC);
    const Vec2 upperL = {upperLC, upperLS};
    const Vec2 foreL = {foreLC, foreLS};
    const Vec2 upperR = {upperRC, upperRS};
    const Vec2 foreR = {foreRC, foreRS};
    const Vec2 elbowL = shoulder + upperL * armSeg;
    const Vec2 handL = elbowL + foreL * armSeg;
    const Vec2 elbowR = shoulder + upperR * armSeg;
    const Vec2 handR = elbowR + foreR * armSeg;
    out.elbowL = RotBody(elbowL);
    out.handL = RotBody(handL);
    out.elbowR = RotBody(elbowR);
    out.handR = RotBody(handR);
}

void SolveStickSkeleton(const Tuning& tune, const StickPose& pose, StickSkeleton& out) {
    SolveStickSkeletonInternal(tune, pose, pose.hip, pose.footL, pose.footR, out);
}

void SolveStickSkeletonOffset(const Tuning& tune, const StickPose& pose, Vec2 offset,
                              StickSkeleton& out) {
    SolveStickSkeletonInternal(tune, pose, pose.hip + offset, pose.footL + offset,
                               pose.footR + offset, out);
}

Vec2 SolveStickCenterOfMass(const Tuning& tune, const StickSkeleton& s) {
    const float wTorso = Clamp(tune.torsoMassRatio, 0.05f, 0.8f);
    const float wArms = 0.14f;
    const float wLegs = std::max(0.05f, 1.0f - wTorso - wArms);
    Vec2 c{};
    auto add = [&](Vec2 p, float w) { c += p * w; };
    // 躯干 + 头
    add(s.hip, wTorso * 0.35f);
    add(s.neck, wTorso * 0.35f);
    add(s.head, wTorso * 0.30f);
    // 双臂
    const float armEach = wArms * 0.5f;
    add(s.elbowL, armEach * 0.45f);
    add(s.handL, armEach * 0.55f);
    add(s.elbowR, armEach * 0.45f);
    add(s.handR, armEach * 0.55f);
    // 双腿
    const float legEach = wLegs * 0.5f;
    add(s.kneeL, legEach * 0.40f);
    add(s.footL, legEach * 0.60f);
    add(s.kneeR, legEach * 0.40f);
    add(s.footR, legEach * 0.60f);
    return c;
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
    p.torsoLeanVel = 0.0f;
    p.bodyAngle = 0.0f;
    p.prevBodyAngle = 0.0f;
    p.bodyAngVel = 0.0f;
    p.bodyTipping = 0;
    p.bodyTipDir = 0;
    p.jumpRollActive = 0;
    p.jumpRollUsed = 0;
    p.jumpRollDir = 0;
    p.jumpRollElbowSign = 0;
    p.jumpRollElapsed = 0.0f;
    p.jumpRollStartAngle = 0.0f;
    p.jumpRollSweep = 0.0f;
    p.groundedLast = 0;
    float restUpper[2] = {};
    ArmRestUpperAngles(t, 0.0f, restUpper);
    for (int s = 0; s < 2; ++s) {
        p.armUpperAngle[s] = restUpper[s];
        p.prevArmUpperAngle[s] = p.armUpperAngle[s];
        p.armUpperVel[s] = 0.0f;
        p.armForeAngle[s] = -kPi * 0.5f; // 小臂竖直向下
        p.prevArmForeAngle[s] = p.armForeAngle[s];
        p.armForeVel[s] = 0.0f;
    }
    p.armHold = 0.0f;
    p.armOffhandHold = 0.0f;
    p.armAimAngle = -kPi * 0.5f;
    p.lastActorVel = {};
    p.aimTremor = 0.0f;
    p.aimTremorVel = 0.0f;
    p.aimTremorPhase = 0.0f;
}

void StepStickPose(World& world, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return;
    }

    const Tuning& t = world.tune;
    // 姿态各弹簧（髋部、躯干、全身翻滚、手臂）统一按动作时间积分。
    const float dt = DT * MotionScale(t);
    StickPose& p = actor.pose;

    // 保存上一帧姿态用于渲染插值。
    p.prevHip = p.hip;
    p.prevFootL = p.footL;
    p.prevFootR = p.footR;
    p.prevTorsoLean = p.torsoLean;
    p.prevBodyAngle = p.bodyAngle;
    for (int s = 0; s < 2; ++s) {
        p.prevArmUpperAngle[s] = p.armUpperAngle[s];
        p.prevArmForeAngle[s] = p.armForeAngle[s];
    }

    // 髋部弹簧在角色局部坐标系内处理 squash/偏移；世界位移直接跟随根节点。
    // 双脚不跟随根位移：落地脚锁在世界坐标，空中脚由弹簧物理驱动。
    const Vec2 rootDelta = actor.pos - actor.prevPos;

    const float legLen = std::max(4.0f, t.legLen);
    const float ratio = Clamp(t.hipHeightRatio, 0.2f, 0.96f);
    const bool rawGrounded = actor.onGround != 0;
    const bool justLanded = rawGrounded && p.groundedLast == 0;

    // 主动起跳空中翻滚：仅当滞空来自蓄力起跳（actor.jumpActive）时生效；
    // 普通走下平台/被击飞等滞空（jumpActive=0）保持原有倾覆/翻滚模式。
    if (actor.jumpActive == 0 || rawGrounded) {
        p.jumpRollActive = 0;
        p.jumpRollUsed = 0;
        p.jumpRollDir = 0;
        p.jumpRollElbowSign = 0;
        p.jumpRollElapsed = 0.0f;
        p.jumpRollStartAngle = 0.0f;
        p.jumpRollSweep = 0.0f;
    }
    const int rollAxis = (Held(actor.prevButtons, BTN_RIGHT) ? 1 : 0) -
                         (Held(actor.prevButtons, BTN_LEFT) ? 1 : 0);
    bool rollDrivenThisTick = false;

    // 用候选根位移构建世界骨架，计算整体重心与平台顶面支撑区间。
    float supportMinX = 0.0f;
    float supportMaxX = 0.0f;
    bool hasSupport = false;
    Vec2 com{};
    if (rawGrounded) {
        StickSkeleton candidateSkel{};
        SolveStickSkeletonOffset(t, p, rootDelta, candidateSkel);
        com = SolveStickCenterOfMass(t, candidateSkel);
        StickBody candidateBody{};
        BuildStickBodyFromSkeleton(world, actor, candidateSkel, candidateBody);
        hasSupport = CollectActorSupportContactsBody(world, candidateBody, 1.0f,
                                                    supportMinX, supportMaxX);
    }

    p.hip += rootDelta;

    // 重心平衡：重心投影超出支撑区间时，人物绕支撑边缘倾覆并从平台滑落。
    if (!rawGrounded) {
        p.bodyTipping = 0;
        p.bodyTipDir = 0;
    } else if (p.bodyTipping == 0 && hasSupport) {
        const float angleAbs = std::fabs(WrapAngle(p.bodyAngle));
        if (angleAbs < 0.60f) {
            float minX = supportMinX;
            float maxX = supportMaxX;
            // 行走时动量会把下一只脚带到前方，支撑区间沿运动方向适度延伸。
            const float velX = actor.vel.x;
            if (std::fabs(velX) > 8.0f) {
                const float look = legLen * 0.75f;
                if (velX > 0.0f) {
                    maxX += look;
                } else {
                    minX -= look;
                }
            }
            const float margin = std::max(0.0f, t.bodyBalanceMargin);
            // 连续地面正下方仍有实地时不应倾覆：走路/停步/落地时双脚靠近但重心
            // 可能暂时略超出脚掌支撑区，这属于步态而非平台边缘失衡。
            const float supportSurfaceY = actor.pos.y - ACTOR_HALF_H;
            const bool groundUnderCom = HasGroundSupportAtX(world, com.x, supportSurfaceY);
            const bool tipRight = !groundUnderCom && com.x > maxX + margin;
            const bool tipLeft = !groundUnderCom && com.x < minX - margin;
            if (tipRight || tipLeft) {
                p.bodyTipping = 1;
                p.bodyTipDir = tipRight ? 1 : -1;
                p.stepActive = 0;
            }
        }
    }

    const float rootFootY = actor.pos.y - ACTOR_HALF_H;
    GroundSurface surf{};
    const float maxSlopeAngle = Clamp(t.slopeWalkMaxAngle, 0.05f, 1.2f);
    bool slopeWalkCandidate = false;
    bool slopeSlipCandidate = false;
    if (rawGrounded && world.map.rotatingBoardMask != 0u &&
        NearRotatingBoardSurface(world, actor.pos.x, rootFootY, 24.0f) &&
        ProbeGroundSurface(world, actor.pos.x, rootFootY, surf, 16.0f) &&
        std::fabs(surf.normal.x) > 1e-3f && surf.normal.y > 0.45f) {
        if (surf.normal.y >= std::cos(maxSlopeAngle)) {
            slopeWalkCandidate = true;
        } else {
            // 超过最大可步行坡度：不做坡面步态，按纯物理（空中的弹簧姿态/翻滚）滑落。
            slopeSlipCandidate = true;
        }
    }
    bool grounded = rawGrounded && !slopeSlipCandidate;
    bool recovering = false;
    // 重心已回到实地（倾覆后落到下方地面/平台）时结束倾覆，否则倾覆标志会一直粘住：
    // 身体持续绕髋部旋转、角色被推着滑动，落地后回正弹簧再大幅摆动。
    if (p.bodyTipping != 0 && rawGrounded &&
        HasGroundSupportAtX(world, com.x, actor.pos.y - ACTOR_HALF_H)) {
        p.bodyTipping = 0;
        p.bodyTipDir = 0;
    }
    if (p.bodyTipping != 0) {
        // 持续倾覆直到身体完全离开支撑：绕髋部旋转 + 重心向悬空侧加速。
        const int dir = (p.bodyTipDir >= 0) ? 1 : -1;
        float overhang = 4.0f;
        if (hasSupport) {
            overhang = (dir > 0) ? std::max(4.0f, com.x - supportMaxX)
                                 : std::max(4.0f, supportMinX - com.x);
        }
        const float height = std::max(12.0f, legLen + std::max(4.0f, t.torsoLen));
        const float inertiaK2 = std::max(64.0f, height * height * 0.32f);
        const float gain = std::max(0.0f, t.bodyTippingStrength);
        const float alpha = gain * t.gravity * overhang / inertiaK2;
        p.bodyAngVel = Clamp(p.bodyAngVel + static_cast<float>(dir) * alpha * dt, -10.0f, 10.0f);
        p.bodyAngle = WrapAngle(p.bodyAngle + p.bodyAngVel * dt);
        const float push = static_cast<float>(dir) * gain * t.gravity * overhang / std::max(8.0f, height * 0.65f);
        actor.vel.x += push * dt;
        actor.onGround = 0;
        grounded = false;
    } else if (grounded) {
        // 落地/站立：无论静止还是按方向键，全身倾角都持续向直立恢复动作收敛。
        const float recK = std::max(0.0f, t.bodyRecoverStiffness);
        const float recC = std::max(0.0f, t.bodyRecoverDamping);
        const float err = WrapAngle(p.bodyAngle);
        p.bodyAngVel = Clamp(p.bodyAngVel + (-recK * err - recC * p.bodyAngVel) * dt, -12.0f, 12.0f);
        p.bodyAngle = WrapAngle(p.bodyAngle + p.bodyAngVel * dt);
        recovering = (std::fabs(err) > 0.12f || std::fabs(p.bodyAngVel) > 0.8f);
    } else {
        // 主动起跳中按 A/D：本体绕髋部完整翻滚一圈（D 顺时针前翻，A 逆时针后翻）。
        // 本函数只改 bodyAngle/bodyAngVel；手臂与武器的世界指向由 UpdateArmPhysics /
        // WeaponTargetAngle 里对 bodyAngle 的补偿保持不变。每次主动起跳最多翻滚一次。
        if (actor.jumpActive != 0 && p.jumpRollActive == 0 && p.jumpRollUsed == 0 &&
            rollAxis != 0) {
            const int dir = (rollAxis > 0) ? 1 : -1;
            const float startAngle = WrapAngle(p.bodyAngle);
            p.jumpRollActive = 1;
            p.jumpRollDir = static_cast<int8_t>(dir);
            p.jumpRollElapsed = 0.0f;
            p.jumpRollStartAngle = startAngle;
            // 从当前倾角出发翻到 ±2π（直立），翻滚结束时不会留下残余倾角。
            p.jumpRollSweep = (dir > 0) ? (kTwoPi - startAngle) : (-kTwoPi - startAngle);
        }
        if (p.jumpRollActive != 0) {
            rollDrivenThisTick = true;
            const float duration = std::max(0.05f, t.jumpRollDuration);
            p.jumpRollElapsed += dt;
            const float u = Clamp(p.jumpRollElapsed / duration, 0.0f, 1.0f);
            const float eased = u * u * (3.0f - 2.0f * u);
            p.bodyAngle = WrapAngle(p.jumpRollStartAngle + p.jumpRollSweep * eased);
            p.bodyAngVel =
                Clamp(p.jumpRollSweep * (6.0f * u * (1.0f - u) / duration), -24.0f, 24.0f);
            if (u >= 1.0f) {
                p.bodyAngle = 0.0f;
                p.bodyAngVel = 0.0f;
                p.jumpRollActive = 0;
                p.jumpRollUsed = 1;
                p.jumpRollDir = 0;
            }
        } else {
            // 普通空中翻滚（或主动起跳未按 A/D）：保持角速度（轻微空气阻尼），
            // 落地后由上面的回正弹簧接管。
            const float damp = Clamp(t.bodyAirDamping, 0.0f, 20.0f);
            p.bodyAngVel =
                Clamp(p.bodyAngVel * std::max(0.0f, 1.0f - damp * dt), -10.0f, 10.0f);
            p.bodyAngle = WrapAngle(p.bodyAngle + p.bodyAngVel * dt);
        }
    }

    const bool slopeWalk = grounded && slopeWalkCandidate;
    const bool slopeSlip = rawGrounded && slopeSlipCandidate;
    GroundLine ground{};
    if (slopeWalk) {
        ground.sloped = true;
        ground.point = surf.point;
        ground.normal = surf.normal;
    } else {
        ground.flatY = rootFootY;
    }
    const float groundY = ground.YAt(actor.pos.x);
    p.slopeWalkActive = slopeWalk ? 1 : (slopeSlip ? 2 : 0);
    p.groundNormal = (slopeWalk || slopeSlip) ? surf.normal : Vec2{0.0f, 1.0f};

    // 滑冰滑步状态：仅在接地、未被击飞且存在明显水平速度时进入。
    const bool onIce =
        grounded && (QueryTerrainContact(world, actor.pos, Vec2{ACTOR_HALF_W, ACTOR_HALF_H}) &
                     ACTOR_TERRAIN_ICE) != 0;
    const float poseSpeedAbs = std::fabs(actor.vel.x);
    const bool slidingNow = grounded && onIce && !recovering && poseSpeedAbs > 30.0f;
    p.slideBlend = MoveToward(p.slideBlend, slidingNow ? 1.0f : 0.0f,
                              dt * (slidingNow ? 10.0f : 7.0f));
    if (slidingNow) {
        p.slideDir = (actor.vel.x >= 0.0f) ? static_cast<int8_t>(1) : static_cast<int8_t>(-1);
    } else if (p.slideBlend <= 0.001f) {
        p.slideBlend = 0.0f;
        if (poseSpeedAbs < 10.0f) {
            p.slideDir = 0;
        }
    }
    if (p.slideBlend > 0.0f || slidingNow) {
        p.slidePhase += dt * (4.5f + std::min(poseSpeedAbs, 450.0f) * 0.025f);
    }

    // 髋部目标高度 = 地面 + legLen * hipHeightRatio（曲腿的来源）。
    // 空中沿用地面对应的相对偏移，使髋部目标随碰撞盒连续移动。
    const float airOffsetY = ACTOR_HALF_H - legLen * ratio;
    Vec2 hipTarget = {actor.pos.x, actor.pos.y - airOffsetY};
    if (grounded) {
        // 行走时略微下蹲：增加腿部水平可达范围，让步频可以更慢、步幅更自然；
        // 滑冰滑步时进一步压低重心，形成低姿态滑行。
        const float walkRatio = std::min(ratio, Clamp(t.walkHipHeightRatio, 0.2f, 0.96f));
        const bool walking = !recovering && std::fabs(actor.vel.x) > 8.0f;
        float activeRatio = walking ? walkRatio : ratio;
        const float slideRatio = std::max(0.25f, walkRatio * 0.82f);
        activeRatio += (slideRatio - activeRatio) * Clamp(p.slideBlend, 0.0f, 1.0f);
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
    p.hipVel += acc * dt;
    p.hip += p.hipVel * dt;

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

    // 膝盖朝向：行走/滑冰时采用平面侧视（双膝朝移动方向），其余时候保持静止对称腿型。
    if (grounded && !recovering && p.slideBlend > 0.25f && p.slideDir != 0) {
        p.kneeMode = p.slideDir;
    } else if (grounded && !recovering && std::fabs(actor.vel.x) > 8.0f) {
        p.kneeMode = (actor.vel.x > 0.0f) ? 1 : -1;
    } else if (!grounded && Held(actor.prevButtons, BTN_DOWN)) {
        p.kneeMode = actor.facing;
    } else {
        p.kneeMode = 0;
    }

    // Feet: world-locked gait on ground, spring-damper physics in air.
    if (grounded) {
        UpdateGroundedFeet(world, t, actor, p, ground, justLanded, recovering);
        EnforceThighSpreadLimit(t, p, groundY + legLen * 0.96f);
        ClampGroundedFeetReach(t, p, ground);
    } else {
        UpdateAirFeet(t, actor, p, legLen, rootDelta);
        EnforceThighSpreadLimit(t, p, p.hip.y + legLen * 0.25f);
    }

    // 躯干物理：弹簧阻尼回正 + 速度前倾目标；碰撞冲量会直接改写 torsoLeanVel。
    const float maxLean = std::fabs(t.maxTorsoLean);
    float targetLean = Clamp(actor.vel.x * t.torsoLeanGain, -maxLean, maxLean);
    if (p.slideBlend > 0.0f && p.slideDir != 0) {
        targetLean = Clamp(targetLean + static_cast<float>(p.slideDir) * 0.12f * p.slideBlend,
                           -maxLean, maxLean);
    }
    const float leanK = std::max(0.0f, t.torsoLeanStiffness);
    const float leanC = std::max(0.0f, t.torsoLeanDamping);
    p.torsoLeanVel += (leanK * (targetLean - p.torsoLean) - leanC * p.torsoLeanVel) * dt;
    p.torsoLean += p.torsoLeanVel * dt;
    p.torsoLean = Clamp(p.torsoLean, -1.2f, 1.2f);
    if (p.torsoLean >= 1.2f && p.torsoLeanVel > 0.0f) p.torsoLeanVel = 0.0f;
    if (p.torsoLean <= -1.2f && p.torsoLeanVel < 0.0f) p.torsoLeanVel = 0.0f;

    // 主动翻滚时把手/武器从“随身体局部旋转”中解耦：手臂角同步补偿本 tick 的
    // bodyAngle 增量，使世界指向保持连续；否则高角速度下瞄准弹簧会明显滞后于身体旋转。
    // 武器角度在 WeaponTargetAngle 中已同步减去 bodyAngle，因此武器也保持原指向。
    if (rollDrivenThisTick) {
        const float bodyDelta = WrapAngle(p.bodyAngle - p.prevBodyAngle);
        if (bodyDelta != 0.0f) {
            for (int s = 0; s < 2; ++s) {
                p.armUpperAngle[s] = WrapAngle(p.armUpperAngle[s] + bodyDelta);
                p.armForeAngle[s] = WrapAngle(p.armForeAngle[s] + bodyDelta);
            }
        }
    }

    UpdateArmPhysics(t, actor, p, rollDrivenThisTick);

    p.groundedLast = grounded ? 1 : 0;
    actor.landingImpact = 0.0f;
}

} // namespace sf
