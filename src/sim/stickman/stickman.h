#pragma once

#include <cstdint>
#include <type_traits>

#include "sim/math.h"

namespace sf {

struct Actor;
struct World;
struct Tuning;

// Per-actor stickman pose state. Plain old data so snapshots stay memcpy-able.
// All points are in world space (sim Y up); *_prev values feed render interpolation.
struct StickPose {
    Vec2 hip{};
    Vec2 prevHip{};
    Vec2 hipVel{};

    Vec2 footL{};
    Vec2 footR{};
    Vec2 prevFootL{};
    Vec2 prevFootR{};

    // Airborne foot physics (spring-damper attached to the hips).
    Vec2 footVelL{};
    Vec2 footVelR{};

    // Procedural gait: only one foot swings at a time.
    uint8_t stepActive = 0;
    uint8_t stepFoot = 0; // 0 = left, 1 = right
    // 程序化行走：迈步进度按人物动作时间推进（worldSpeed 变慢时迈步也更慢）。
    float stepElapsed = 0.0f; // 动作时间下的 tick 数（0..stepDuration）
    int stepDuration = 0;
    Vec2 stepFrom{};
    Vec2 stepTarget{};

    // 滑冰地形滑步姿态：slideBlend 在普通步态与低重心滑步之间平滑过渡；
    // slidePhase 驱动滑行时的前后摆动/后脚轻抬；slideDir 为滑行方向（+1 右 / -1 左）。
    float slideBlend = 0.0f;
    float slidePhase = 0.0f;
    int8_t slideDir = 0;
    // 坡面步态标志：0 = 无坡面步态，1 = 可步行坡面迈步，2 = 超过最大坡度纯物理滑落。
    uint8_t slopeWalkActive = 0;

    float torsoLean = 0.0f;
    float prevTorsoLean = 0.0f;
    float torsoLeanVel = 0.0f;

    // 全身倾翻/翻滚：绕髋部旋转（顺时针为正，弧度）。
    // 重心超出支撑区间时进入倾覆；空中保持角速度翻滚；落地后由回正弹簧收敛。
    float bodyAngle = 0.0f;
    float prevBodyAngle = 0.0f;
    float bodyAngVel = 0.0f;
    uint8_t bodyTipping = 0; // 1 = 正从平台边缘倾覆，直到离开平台
    int8_t bodyTipDir = 0;   // 倾覆方向：+1 向右，-1 向左

    // 主动起跳空中翻滚（A/D）：角色本体绕髋部完整翻一圈，手臂/武器仍由独立瞄准保持指向。
    uint8_t jumpRollActive = 0;    // 翻滚进行中
    uint8_t jumpRollUsed = 0;      // 本次主动起跳已经触发过翻滚（每次起跳一次）
    int8_t jumpRollDir = 0;        // +1 = D（顺时针向前翻），-1 = A（逆时针向后翻）
    int8_t jumpRollElbowSign = 0;  // 翻滚期间固定瞄准肘弯曲侧，避免本地指向翻转带动武器抖动
    float jumpRollElapsed = 0.0f;  // 翻滚已用动作时间（秒）
    float jumpRollStartAngle = 0.0f; // 开始翻滚时的 bodyAngle
    float jumpRollSweep = 0.0f;    // 本次翻滚总角度（带符号，结束回到直立）

    uint8_t groundedLast = 0;

    // 膝盖弯曲方向：0 = 静止正面对称外张；+1/-1 = 行走侧视平面内双膝朝该方向弯。
    int8_t kneeMode = 0;

    // 手臂双摆（D5）：0 = 左臂，1 = 右臂。
    // 上臂与小臂各有独立绝对角度和角速度；放松时最终收敛到上臂张开、小臂竖直的静止姿态。
    float armUpperAngle[2] = {-kPi * 0.5f, -kPi * 0.5f};
    float prevArmUpperAngle[2] = {-kPi * 0.5f, -kPi * 0.5f};
    float armUpperVel[2] = {0.0f, 0.0f};
    float armForeAngle[2] = {-kPi * 0.5f, -kPi * 0.5f};
    float prevArmForeAngle[2] = {-kPi * 0.5f, -kPi * 0.5f};
    float armForeVel[2] = {0.0f, 0.0f};

    float armHold = 0.0f;             // 0..1，按下 WASD 快速上升，松开缓慢衰减
    float armOffhandHold = 0.0f;      // 0..1，仅水平指向(A/D)时非持武器手臂进入对称抬臂姿态
    float armAimAngle = -kPi * 0.5f;  // 最后一次 WASD 指向角度
    Vec2 lastActorVel{};

    // 指向时持武器手的持续颤抖：轻阻尼振荡器（自激 + 身体物理激励），全部为 POD。
    float aimTremor = 0.0f;       // 当前振荡角（弧度），叠加到持武器手的目标角
    float aimTremorVel = 0.0f;    // 振荡角速度
    float aimTremorPhase = 0.0f;  // 自激相位，按固定 tick 累加保证确定性

    // 坡面虚拟平面（可步行坡度）：slopeWalkActive=1 时 groundNormal 为支撑面法向，
    // 脚碰撞节点按法向偏移并沿坡面迈步；超过最大坡度/离开坡面后回到普通物理姿态。
    Vec2 groundNormal{0.0f, 1.0f};
};
static_assert(std::is_trivially_copyable_v<StickPose>, "StickPose must stay trivially copyable");

// World-space skeleton points solved from the pose (shared by rendering and body collision).
// Static stance is symmetric: thighs slant outward, shins vertical; arms hang from the torso shoulder point.
struct StickSkeleton {
    Vec2 hip{};
    Vec2 hipL{}; // 左腿根部（活人 = hip；布娃娃断腿后为随断腿飞出的根部节点）
    Vec2 hipR{}; // 右腿根部（活人 = hip；布娃娃断腿后为随断腿飞出的根部节点）
    Vec2 neck{};
    Vec2 head{};
    Vec2 shoulder{};
    Vec2 shoulderL{};
    Vec2 shoulderR{};
    Vec2 kneeL{};
    Vec2 footL{};
    Vec2 kneeR{};
    Vec2 footR{};
    Vec2 elbowL{};
    Vec2 handL{};
    Vec2 elbowR{};
    Vec2 handR{};
};

void SolveStickSkeleton(const Tuning& tune, const StickPose& pose, StickSkeleton& out);
void SolveStickSkeletonOffset(const Tuning& tune, const StickPose& pose, Vec2 offset,
                              StickSkeleton& out);

// 由已解算骨架估算整体重心（躯干/头 + 双臂 + 双腿按质量加权）。
Vec2 SolveStickCenterOfMass(const Tuning& tune, const StickSkeleton& skeleton);

// Place the stickman in a settled standing pose at the actor's current position.
void InitStickPose(const World& world, Actor& actor);

// Advance the stickman physics by one fixed tick (hip spring, foot targets, torso, arms).
// Called after controller movement and actor-actor collision resolution.
void StepStickPose(World& world, int actorIndex);

// Apply a world-space impulse to an actor's torso physical state at contactPoint.
// Linear impulse goes into the hip/torso spring offset; angular impulse affects torsoLeanVel.
// Callers exchanging momentum with another dynamic entity must apply the opposite impulse to it.
void ApplyTorsoImpulse(StickPose& pose, const Tuning& tune, Vec2 impulse, Vec2 contactPoint);

} // namespace sf
