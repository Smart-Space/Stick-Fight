#pragma once

#include <cstdint>
#include <type_traits>

#include "sim/math.h"
#include "sim/stickman/stickman.h"

namespace sf {

struct Actor;
struct World;

// D7 死亡布娃娃：12 个质点 + 距离约束（全部 POD，直接随 World 快照复制）。
// 躯干由 head/neck/shoulder/hip 三角/共线约束保持刚直，四肢两段用固定长度连接；
// 死亡后不再执行站立/步伐控制器，只受重力、地面/角色/武器碰撞与冲量影响。
constexpr int RAGDOLL_NODE_COUNT = 12;
constexpr int MAX_RAGDOLL_CONSTRAINTS = 16;

enum RagdollNodeId : uint8_t {
    RAGDOLL_HEAD = 0,
    RAGDOLL_NECK,
    RAGDOLL_SHOULDER,
    RAGDOLL_HIP,
    RAGDOLL_ELBOW_L,
    RAGDOLL_HAND_L,
    RAGDOLL_ELBOW_R,
    RAGDOLL_HAND_R,
    RAGDOLL_KNEE_L,
    RAGDOLL_FOOT_L,
    RAGDOLL_KNEE_R,
    RAGDOLL_FOOT_R,
};

struct RagdollNode {
    Vec2 pos{};
    Vec2 prevPos{};
    Vec2 vel{};
    float radius = 0.0f;
    uint8_t part = 0;   // BodyPart（ragdoll.cpp 内映射）
    uint8_t limb = 0;   // BodyLimbLink
    int8_t side = 0;    // 0 = 左 / 1 = 右
    float along = 0.0f; // 对应肢段上的位置（0..1）
};
static_assert(std::is_trivially_copyable_v<RagdollNode>, "RagdollNode must stay trivially copyable");

struct RagdollConstraint {
    uint8_t a = 0;
    uint8_t b = 0;
    float restLength = 0.0f;
    float stiffness = 1.0f;
};
static_assert(std::is_trivially_copyable_v<RagdollConstraint>,
              "RagdollConstraint must stay trivially copyable");

struct RagdollState {
    RagdollNode nodes[RAGDOLL_NODE_COUNT] = {};
    RagdollConstraint constraints[MAX_RAGDOLL_CONSTRAINTS] = {};
    int constraintCount = 0;
    uint8_t active = 0;
    uint8_t grounded = 0;
    uint8_t headDetached = 0; // 1 = 被大招击杀断头：头部不受颈部/躯干约束，独立做刚体物理
};
static_assert(std::is_trivially_copyable_v<RagdollState>, "RagdollState must stay trivially copyable");

// 由当前站立/行走/翻滚姿态初始化布娃娃并标记死亡（一局内不可逆，直到 WorldInit）。
// fallDir 只用于给身体一个倒向（不改变中心水平速度），使站立死亡也会自然瘫倒。
// decapitate=true（被大招击杀）时不连接头部约束，并让头部沿 fallDir 被额外击飞。
void InitRagdoll(World& world, int actorIndex, Vec2 fallDir, bool decapitate = false);

// 布娃娃积分、距离约束、地形约束与速度更新；每 tick 在角色碰撞前调用。
void StepRagdoll(World& world, int actorIndex);

// 角色/武器碰撞后把布娃娃节点推离地形，防止被推进平台里。
void ResolveRagdollTiles(World& world, Actor& actor);

// 平移整个布娃娃（位置修正用），同步当前/上一 tick 位置以不破坏渲染插值。
void RagdollTranslate(Actor& actor, Vec2 delta);

// 分段平移布娃娃并在每段后约束到地形，避免直接位置修正把节点推穿薄墙。
void RagdollTranslateSafely(World& world, Actor& actor, Vec2 delta);

// 取身体指定部位当前速度（供布娃娃参与角色/武器动量交换时估算接触点速度）。
Vec2 RagdollBodyPointVelocity(const Actor& actor, uint8_t part, uint8_t limb, int side, float along,
                              Vec2 contactPoint);

// 把归一化到角色总质量（=1）的冲量应用到布娃娃对应部位，再由距离约束带动全身。
void ApplyRagdollImpulse(Actor& actor, Vec2 impulseOnActor, Vec2 contactPoint, uint8_t part,
                         uint8_t limb, int side, float along, Vec2 normal);

// 由布娃娃当前节点（alpha=1）或上一/当前 tick 插值位置解算火柴人骨架。
void SolveRagdollSkeleton(const RagdollState& ragdoll, float alpha, StickSkeleton& out);

} // namespace sf
