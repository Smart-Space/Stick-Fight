#pragma once

// D13 训练/推理共用的观测特征构造（v1）。
//
// 只依赖 sim/types.h 的只读 POD，不链接 raylib / 前端 / 模拟库。
// 训练环境（tools/train）与未来的 bot_master 模块必须调用这里的同一个函数，
// 避免训练与部署特征不一致。
//
// 特征布局（按顺序，全部为归一化 float）：
//   1. 全局 4 维：tick、地图宽高比例、存活敌人数
//   2. 自身 42 维：位置/速度/血量/朝向/跳跃蓄力/冷却/武器物理与技能状态
//   3. 角色槽位 4 × 22 维：存在/死亡/同队/相对位置与速度/血量/武器状态
//   4. 局部地形 9×7 格：0 空、0.5 单向、1 实体（越界按实体）
//   5. 8 方向地形射线：每个方向 2 维（到实体/单向平台的距离）
//   6. 最近地图实体：6 种类型 × 3 维（存在、相对 dx、相对 dy）
//   7. 最近技能实体 4 个 × 7 维：相对位置/速度/半径/同队/是否大招
//
// 修改布局时必须递增 BOT_OBS_VERSION，并同步更新训练环境与模型检查点兼容检查。

#include <cmath>
#include <cstdint>

#include "sim/types.h"

namespace sf {

constexpr int BOT_OBS_VERSION = 1;

constexpr int OBS_GLOBAL_COUNT = 4;
constexpr int OBS_SELF_COUNT = 42;
constexpr int OBS_ACTOR_SLOTS = MAX_ACTORS;
constexpr int OBS_PER_ACTOR = 22;
constexpr int OBS_PATCH_W = 9;
constexpr int OBS_PATCH_H = 7;
constexpr int OBS_PATCH_COUNT = OBS_PATCH_W * OBS_PATCH_H;
constexpr int OBS_RAY_COUNT = 8;
constexpr int OBS_RAY_FEATURES = 2;
constexpr int OBS_ENTITY_KINDS = 6; // spring/spike/platform/accel/wormhole/board
constexpr int OBS_PER_ENTITY = 3;
constexpr int OBS_SKILL_SLOTS = 4;
constexpr int OBS_PER_SKILL = 7;

constexpr int BOT_OBS_DIM =
    OBS_GLOBAL_COUNT + OBS_SELF_COUNT + OBS_ACTOR_SLOTS * OBS_PER_ACTOR + OBS_PATCH_COUNT +
    OBS_RAY_COUNT * OBS_RAY_FEATURES + OBS_ENTITY_KINDS * OBS_PER_ENTITY +
    OBS_SKILL_SLOTS * OBS_PER_SKILL;

namespace bot_obs_detail {

struct ObsWriter {
    float* out = nullptr;
    int count = 0;

    void Put(float v) {
        if (out != nullptr) {
            out[count] = std::isfinite(v) ? v : 0.0f;
        }
        ++count;
    }
};

inline float Clip(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline float SafeRatio(float num, float den) {
    return den > 1e-6f ? num / den : 0.0f;
}

inline float CooldownRatio(int remaining, int fullTicks) {
    if (fullTicks <= 0) {
        return 0.0f;
    }
    return Clip(static_cast<float>(remaining) / static_cast<float>(fullTicks), 0.0f, 1.0f);
}

inline float WaveKindNorm(uint8_t kind) {
    return static_cast<float>(kind) / 20.0f;
}

inline float WeaponKindNorm(WeaponKind kind) {
    return static_cast<float>(static_cast<uint8_t>(kind)) / 20.0f;
}

inline bool InBounds(const TileMap& map, int tx, int ty) {
    return tx >= 0 && ty >= 0 && tx < map.width && ty < map.height;
}

// 返回：0 空、0.5 单向、1 实体（越界按实体）。
inline float TileCellValue(const TileMap& map, int tx, int ty) {
    if (!InBounds(map, tx, ty)) {
        return 1.0f;
    }
    if (map.solid[ty][tx] != 0) {
        return 1.0f;
    }
    if (map.oneWay[ty][tx] != 0) {
        return 0.5f;
    }
    return 0.0f;
}

struct RayHit {
    float solidDist = 1.0f;
    float oneWayDist = 1.0f;
};

inline RayHit CastTerrainRay(const TileMap& map, Vec2 origin, Vec2 dir, float maxDist) {
    RayHit hit;
    constexpr float kStep = 8.0f;
    const int steps = static_cast<int>(maxDist / kStep);
    bool solidDone = false;
    bool oneWayDone = false;
    for (int i = 1; i <= steps; ++i) {
        const float dist = static_cast<float>(i) * kStep;
        const Vec2 p = origin + dir * dist;
        const int tx = static_cast<int>(std::floor(p.x / static_cast<float>(TILE_SIZE)));
        const int ty = static_cast<int>(std::floor(p.y / static_cast<float>(TILE_SIZE)));
        if (!InBounds(map, tx, ty)) {
            if (!solidDone) {
                hit.solidDist = Clip(dist / maxDist, 0.0f, 1.0f);
                solidDone = true;
            }
            if (!oneWayDone) {
                hit.oneWayDist = Clip(dist / maxDist, 0.0f, 1.0f);
                oneWayDone = true;
            }
        } else {
            if (!solidDone && map.solid[ty][tx] != 0) {
                hit.solidDist = Clip(dist / maxDist, 0.0f, 1.0f);
                solidDone = true;
            }
            if (!oneWayDone && map.oneWay[ty][tx] != 0) {
                hit.oneWayDist = Clip(dist / maxDist, 0.0f, 1.0f);
                oneWayDone = true;
            }
        }
        if (solidDone && oneWayDone) {
            break;
        }
    }
    return hit;
}

} // namespace bot_obs_detail

// 从 selfIndex 的视角写入 BOT_OBS_DIM 个特征。out 必须至少有 BOT_OBS_DIM 个 float。
inline void BuildBotObs(const World& world, int selfIndex, float* out) {
    using namespace bot_obs_detail;
    const int selfSlot = ClampInt(selfIndex, 0, MAX_ACTORS - 1);
    const Actor& self = world.actors[selfSlot];
    const TileMap& map = world.map;
    const float mapW = static_cast<float>(map.width * TILE_SIZE);
    const float mapH = static_cast<float>(map.height * TILE_SIZE);
    constexpr float kMaxRayDist = 10.0f * static_cast<float>(TILE_SIZE);

    ObsWriter w{out, 0};

    int enemyAlive = 0;
    for (int i = 0; i < MAX_ACTORS; ++i) {
        const Actor& a = world.actors[i];
        if (a.active != 0 && a.dead == 0 && world.match.actorTeam[i] != world.match.actorTeam[selfSlot]) {
            ++enemyAlive;
        }
    }

    // 1. 全局
    w.Put(Clip(static_cast<float>(world.tick) / 3600.0f, 0.0f, 2.0f));
    w.Put(SafeRatio(mapW, static_cast<float>(MAP_MAX_W * TILE_SIZE)));
    w.Put(SafeRatio(mapH, static_cast<float>(MAP_MAX_H * TILE_SIZE)));
    w.Put(static_cast<float>(enemyAlive) / 3.0f);

    // 2. 自身
    const float selfHpRatio = SafeRatio(static_cast<float>(self.hp),
                                        static_cast<float>(self.maxHp > 0 ? self.maxHp : 1));
    const int hurtAge = world.tick - self.lastHurtTick;
    const float skillCdRatio =
        CooldownRatio(self.skillCooldown, self.weaponSkills.skillCooldownTicks);
    const float ultCdRatio =
        CooldownRatio(self.ultimateCooldown, self.weaponSkills.ultimateCooldownTicks);
    w.Put(self.active != 0 ? 1.0f : 0.0f);
    w.Put((self.active != 0 && self.dead == 0) ? 1.0f : 0.0f);
    w.Put(Clip(SafeRatio(self.pos.x, mapW) * 2.0f - 1.0f, -1.5f, 1.5f));
    w.Put(Clip(SafeRatio(self.pos.y, mapH) * 2.0f - 1.0f, -1.5f, 1.5f));
    w.Put(Clip(self.vel.x / 400.0f, -4.0f, 4.0f));
    w.Put(Clip(self.vel.y / 400.0f, -4.0f, 4.0f));
    w.Put(self.onGround != 0 ? 1.0f : 0.0f);
    w.Put(static_cast<float>(self.facing));
    w.Put(selfHpRatio);
    w.Put(Clip(static_cast<float>(hurtAge) / 120.0f, 0.0f, 1.0f));
    w.Put(Clip(static_cast<float>(self.coyoteTicks) / 8.0f, 0.0f, 1.0f));
    w.Put(Clip(static_cast<float>(self.jumpBufferTicks) / 8.0f, 0.0f, 1.0f));
    w.Put(Clip(static_cast<float>(self.jumpCharge) /
                   static_cast<float>(JUMP_CHARGE_TICKS),
               0.0f, 1.0f));
    w.Put(self.jumpActive != 0 ? 1.0f : 0.0f);
    w.Put(skillCdRatio);
    w.Put(ultCdRatio);
    w.Put(self.skillCooldown <= 0 ? 1.0f : 0.0f);
    w.Put(self.ultimateCooldown <= 0 ? 1.0f : 0.0f);
    w.Put(Clip(static_cast<float>(self.skillInputBufferTicks) / 10.0f, 0.0f, 1.0f));
    w.Put(Clip(static_cast<float>(self.ultimateInputBufferTicks) / 10.0f, 0.0f, 1.0f));
    w.Put(self.weaponThrown != 0 ? 1.0f : 0.0f);
    w.Put(Clip(static_cast<float>(self.katanaRushTicks) / 60.0f, 0.0f, 1.0f));
    w.Put(Clip(static_cast<float>(self.ruyiStaffExtendTicks) / 60.0f, 0.0f, 1.0f));
    w.Put(Clip(static_cast<float>(self.poisonLingerTicks) / 240.0f, 0.0f, 1.0f));
    w.Put(Clip(static_cast<float>(self.weaponDmg) / 50.0f, 0.0f, 3.0f));
    w.Put(Clip(self.weaponTuning.length / 120.0f, 0.0f, 3.0f));
    w.Put(Clip(self.weaponTuning.weight / 5.0f, 0.0f, 4.0f));
    w.Put(Clip(self.weaponTuning.force / 5.0f, 0.0f, 4.0f));
    w.Put(WeaponKindNorm(self.weaponKind));
    w.Put(static_cast<float>(self.weaponGrip));
    w.Put(static_cast<float>(self.weaponHand));
    w.Put(std::sin(self.weaponPose.angle));
    w.Put(std::cos(self.weaponPose.angle));
    w.Put(Clip(self.weaponPose.angularVel / 30.0f, -6.0f, 6.0f));
    w.Put(Clip((self.weaponPose.grip.x - self.pos.x) / 64.0f, -2.0f, 2.0f));
    w.Put(Clip((self.weaponPose.grip.y - self.pos.y) / 64.0f, -2.0f, 2.0f));
    w.Put(Clip(static_cast<float>(self.weaponSkills.ultimateDamage) / 100.0f, 0.0f, 4.0f));
    w.Put(Clip(static_cast<float>(self.weaponSkills.skillCooldownTicks) / 900.0f, 0.0f, 4.0f));
    w.Put(Clip(static_cast<float>(self.weaponSkills.ultimateCooldownTicks) / 900.0f, 0.0f, 4.0f));
    w.Put(static_cast<float>(self.weaponSkills.smallCount));
    w.Put(self.weaponContactMask != 0 ? 1.0f : 0.0f);
    w.Put(Clip(self.landingImpact / 500.0f, 0.0f, 2.0f));

    // 3. 角色槽位
    for (int i = 0; i < MAX_ACTORS; ++i) {
        const Actor& a = world.actors[i];
        const bool present = a.active != 0;
        const bool sameTeam = present && world.match.actorTeam[i] == world.match.actorTeam[selfSlot];
        const float hpRatio = SafeRatio(static_cast<float>(a.hp),
                                        static_cast<float>(a.maxHp > 0 ? a.maxHp : 1));
        w.Put(present ? 1.0f : 0.0f);
        w.Put(a.dead != 0 ? 1.0f : 0.0f);
        w.Put(sameTeam ? 1.0f : 0.0f);
        w.Put(i == selfSlot ? 1.0f : 0.0f);
        w.Put(Clip((a.pos.x - self.pos.x) / 128.0f, -6.0f, 6.0f));
        w.Put(Clip((a.pos.y - self.pos.y) / 128.0f, -6.0f, 6.0f));
        w.Put(Clip((a.vel.x - self.vel.x) / 400.0f, -4.0f, 4.0f));
        w.Put(Clip((a.vel.y - self.vel.y) / 400.0f, -4.0f, 4.0f));
        w.Put(hpRatio);
        w.Put(a.onGround != 0 ? 1.0f : 0.0f);
        w.Put(static_cast<float>(a.facing));
        w.Put(Clip(static_cast<float>(a.jumpCharge) /
                       static_cast<float>(JUMP_CHARGE_TICKS),
                   0.0f, 1.0f));
        w.Put(a.jumpActive != 0 ? 1.0f : 0.0f);
        w.Put(CooldownRatio(a.skillCooldown, a.weaponSkills.skillCooldownTicks));
        w.Put(CooldownRatio(a.ultimateCooldown, a.weaponSkills.ultimateCooldownTicks));
        w.Put(a.weaponThrown != 0 ? 1.0f : 0.0f);
        w.Put(WeaponKindNorm(a.weaponKind));
        w.Put(Clip(static_cast<float>(a.weaponDmg) / 50.0f, 0.0f, 3.0f));
        w.Put(Clip(a.weaponTuning.length / 120.0f, 0.0f, 3.0f));
        w.Put(std::sin(a.weaponPose.angle));
        w.Put(std::cos(a.weaponPose.angle));
        const float dx = a.pos.x - self.pos.x;
        const float dy = a.pos.y - self.pos.y;
        w.Put(Clip(std::sqrt(dx * dx + dy * dy) / 256.0f, 0.0f, 3.0f));
    }

    // 4. 局部地形 9×7
    const int selfTx = static_cast<int>(std::floor(self.pos.x / static_cast<float>(TILE_SIZE)));
    const int selfTy = static_cast<int>(std::floor(self.pos.y / static_cast<float>(TILE_SIZE)));
    for (int dy = -(OBS_PATCH_H / 2); dy <= (OBS_PATCH_H / 2); ++dy) {
        for (int dx = -(OBS_PATCH_W / 2); dx <= (OBS_PATCH_W / 2); ++dx) {
            w.Put(TileCellValue(map, selfTx + dx, selfTy + dy));
        }
    }

    // 5. 8 方向地形射线
    constexpr Vec2 kRays[OBS_RAY_COUNT] = {
        {1.0f, 0.0f},
        {0.70710678f, 0.70710678f},
        {0.0f, 1.0f},
        {-0.70710678f, 0.70710678f},
        {-1.0f, 0.0f},
        {-0.70710678f, -0.70710678f},
        {0.0f, -1.0f},
        {0.70710678f, -0.70710678f},
    };
    for (int r = 0; r < OBS_RAY_COUNT; ++r) {
        const RayHit hit = CastTerrainRay(map, self.pos, kRays[r], kMaxRayDist);
        w.Put(hit.solidDist);
        w.Put(hit.oneWayDist);
    }

    // 6. 最近地图实体（每种类型一个）
    constexpr uint8_t kEntityTypes[OBS_ENTITY_KINDS] = {
        MAP_ENTITY_SPRING,   MAP_ENTITY_SPIKE, MAP_ENTITY_MOVING_PLATFORM,
        MAP_ENTITY_ACCEL_LANE, MAP_ENTITY_WORMHOLE, MAP_ENTITY_ROTATING_BOARD,
    };
    for (int k = 0; k < OBS_ENTITY_KINDS; ++k) {
        const MapEntity* best = nullptr;
        float bestDistSq = 3.402823466e+38f;
        const int entityCount = ClampInt(map.entityCount, 0, MAX_MAP_ENTITIES);
        for (int e = 0; e < entityCount; ++e) {
            const MapEntity& ent = map.entities[e];
            if (ent.active == 0 || ent.type != kEntityTypes[k]) {
                continue;
            }
            const Vec2 c = MapEntityVisualCenter(ent);
            const float dx = c.x - self.pos.x;
            const float dy = c.y - self.pos.y;
            const float d2 = dx * dx + dy * dy;
            if (d2 < bestDistSq) {
                bestDistSq = d2;
                best = &ent;
            }
        }
        if (best != nullptr) {
            const Vec2 c = MapEntityVisualCenter(*best);
            w.Put(1.0f);
            w.Put(Clip((c.x - self.pos.x) / 128.0f, -6.0f, 6.0f));
            w.Put(Clip((c.y - self.pos.y) / 128.0f, -6.0f, 6.0f));
        } else {
            w.Put(0.0f);
            w.Put(0.0f);
            w.Put(0.0f);
        }
    }

    // 7. 最近技能实体（按距离取前 4 个）
    int nearestIdx[OBS_SKILL_SLOTS];
    float nearestDistSq[OBS_SKILL_SLOTS];
    for (int s = 0; s < OBS_SKILL_SLOTS; ++s) {
        nearestIdx[s] = -1;
        nearestDistSq[s] = 3.402823466e+38f;
    }
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        const SkillEntity& e = world.skillEntities[i];
        if (e.active == 0) {
            continue;
        }
        const float dx = e.pos.x - self.pos.x;
        const float dy = e.pos.y - self.pos.y;
        const float d2 = dx * dx + dy * dy;
        for (int s = 0; s < OBS_SKILL_SLOTS; ++s) {
            if (d2 < nearestDistSq[s]) {
                for (int t = OBS_SKILL_SLOTS - 1; t > s; --t) {
                    nearestIdx[t] = nearestIdx[t - 1];
                    nearestDistSq[t] = nearestDistSq[t - 1];
                }
                nearestIdx[s] = i;
                nearestDistSq[s] = d2;
                break;
            }
        }
    }
    for (int s = 0; s < OBS_SKILL_SLOTS; ++s) {
        if (nearestIdx[s] < 0) {
            for (int f = 0; f < OBS_PER_SKILL; ++f) {
                w.Put(0.0f);
            }
            continue;
        }
        const SkillEntity& e = world.skillEntities[nearestIdx[s]];
        const bool ownedBySelfTeam =
            e.ownerIndex < MAX_ACTORS &&
            world.match.actorTeam[e.ownerIndex] == world.match.actorTeam[selfSlot];
        w.Put(Clip((e.pos.x - self.pos.x) / 128.0f, -6.0f, 6.0f));
        w.Put(Clip((e.pos.y - self.pos.y) / 128.0f, -6.0f, 6.0f));
        w.Put(Clip(e.vel.x / 400.0f, -4.0f, 4.0f));
        w.Put(Clip(e.vel.y / 400.0f, -4.0f, 4.0f));
        w.Put(Clip(e.radius / 64.0f, 0.0f, 4.0f));
        w.Put(ownedBySelfTeam ? 1.0f : -1.0f);
        w.Put(e.isUltimate != 0 ? 1.0f : 0.0f);
    }
}

} // namespace sf
