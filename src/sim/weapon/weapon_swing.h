#pragma once

#include <cstdint>
#include <type_traits>

#include "sim/math.h"
#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapons.h"

namespace sf {

struct Actor;
struct World;

// 武器二级摆状态（D5）。世界空间角度 + 绕握点的角速度。
// 武器不碰撞平台和持有者自身，只与其他角色（以及未来实体）交换冲量。
struct WeaponPose {
    float angle = -kPi * 0.5f;      // 武器从握点指向尖端的绝对角度（sim Y 向上）
    float prevAngle = -kPi * 0.5f;  // 上一 tick 角度，用于渲染插值
    float angularVel = 0.0f;

    Vec2 grip{};      // 本 tick 握点世界坐标（持有者手部）
    Vec2 prevGrip{};  // 上一 tick 握点世界坐标，用于估计握点加速度
    Vec2 gripVel{};   // 握点速度（由相邻 tick 位置估计）
};
static_assert(std::is_trivially_copyable_v<WeaponPose>, "WeaponPose must stay trivially copyable");

struct WeaponSkeleton {
    Vec2 grip{};
    Vec2 tip{};
    float angle = 0.0f;
};

// 初始化武器姿态：从持握手的静止位置与方向开始，无初速度。
void InitWeaponPose(const World& world, Actor& actor);

// 单 tick 更新武器二级摆（角度弹簧 + 阻尼 + 重力力矩 + 握点加速度耦合），
// 并在子步内解算武器与其他角色身体、其他武器的碰撞：交换受“力道”影响的冲量并修正穿透。
// 不与地形格子碰撞，也不与持有者自身碰撞。
// 必须在 StepStickPose 之前调用（使用上一 tick 的手臂姿态作为目标，位姿随后统一推进）。
void StepWeapon(World& world, int actorIndex);
// 同一 tick 内批量推进所有角色的武器，按角色顺序复用共享身体缓存。
void StepWeapons(World& world);

// 武器与一个动态圆形实体（技能特效 / 投射物等）的通用碰撞接口：
// 命中时实体获得受武器力道放大的冲量，武器角度/角速度获得反作用。
// 当前世界暂无实体，供 D9 技能 / 后续实体系统调用。
bool ResolveWeaponVsCircleEntity(World& world, int ownerIndex, Vec2& entityPos, float entityRadius,
                                 Vec2& entityVel, float entityMass);

// 手持武器本体的碰撞采样（武器-身体 / 武器-武器 / 武器-技能实体共用）：
// - 长条武器（默认）：沿握点到尖端在 [startRatio, endRatio] 均匀取 count 个点，
//   每个采样点半径为 pendulum.collisionRadius；
// - 圆盘武器（盾牌）：盾面以握点为圆心，只返回 1 个采样点，
//   半径为 Length * bodyRadiusScale。
// outAlong 输出各采样点沿武器方向到握点的有符号距离（旋转力臂；圆盘与横向弓臂为 0），可为 nullptr。
// 返回实际写入的采样点数（圆盘为 1，长条/横向弓臂为 count）。
// 手持武器本体的物理碰撞采样区间：默认与刃部区间一致；fullLengthBodyCollision 时覆盖整把武器。
void WeaponPhysicalSampleRange(const WeaponStrikeProfile& strike, float& outStart, float& outEnd);

int SampleHeldWeaponBody(const WeaponTuning& wt, const WeaponPose& pose,
                         const WeaponStrikeProfile& strike, float startRatio, float endRatio,
                         int count, Vec2* outPoints, float* outRadii, float* outAlong);

// 根据握点与武器角度求出尖端位置。
void SolveWeaponSkeleton(const WeaponTuning& weaponTuning, const WeaponPose& pose, Vec2 grip,
                         WeaponSkeleton& out);

} // namespace sf
