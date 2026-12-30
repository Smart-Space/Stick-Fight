#pragma once

#include <cstdint>

#include "sim/types.h"

namespace sf {

inline Tuning DefaultTuning() {
    return Tuning{};
}

// Deterministic xorshift32 PRNG.
inline uint32_t NextRandom(uint32_t& state) {
    uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

// 瞒天过海：每名存活角色轮流隐身的持续 tick（5 秒）。
constexpr int INVISIBLE_TURN_TICKS = 5 * TICK_RATE;
// 黑暗森林：视野光圈半径（世界单位），渲染与 Bot 视野共用。
constexpr float DARK_FOREST_VISION_RADIUS = 190.0f;
// 移花接木：攻击造成实际伤害后回复给攻击者的百分比（向下取整）。
constexpr int LIFESTEAL_PERCENT = 80;

// Reset the whole world (map + actors + tick counters) for a fresh run.
// `tune` is copied into the world; the map is loaded from `mapPath`
// (.tmj Tiled map or .txt ASCII map) when available, otherwise a built-in
// fallback map is used.
void WorldInit(World& world, uint32_t seed, const Tuning& tune, const char* mapPath,
               const MatchSetup* setup = nullptr);

// Release 对局规则推进（当前仅推进瞒天过海隐身轮换）。
void StepGameRule(World& world);
// 统一的攻击扣血入口：扣血并返回目标实际减少的血量；移花接木模式下
// 将实际伤害的 80%（向下取整）回复给攻击者（不超过最大生命值）。
int ApplyGameRuleDamage(World& world, int attackerIndex, int targetIndex, int damage);
// 当前隐身角色槽位（未启用/无有效角色时返回 -1）。
int CurrentInvisibleActor(const World& world);
// 下一个将隐身的角色槽位（未启用或不足 2 名存活角色时返回 -1）。
int NextInvisibleActor(const World& world);
bool IsActorInvisible(const World& world, int actorIndex);
// 按当前游戏规则裁剪传给 Bot 的观察世界副本：
// - 瞒天过海：隐藏除自己外的当前隐身角色；
// - 黑暗森林：仅保留自己视野光圈内的其他角色与技能实体。
void ApplyBotVisionRules(World& view, int actorIndex);

// Advance the simulation by exactly one fixed tick.
void SimStep(World& world, const InputCmd (&cmds)[MAX_ACTORS]);
void SimStep(World& world, const InputCmd (&cmds)[MAX_ACTORS],
             const AimInput (&aims)[MAX_ACTORS]);

} // namespace sf
