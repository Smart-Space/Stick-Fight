#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {

namespace {

// 锤子小技能 1：抛掷（M，50%）——类似盾牌飞掷，受地形/角色/武器/其他实体反弹后飞回手中。
constexpr float kHammerThrowSpeed = 620.0f;            // 抛掷初速度（世界单位/秒）
constexpr float kHammerThrowOutboundDistance = 500.0f; // 去程最大路程（超过后进入返程）
constexpr float kHammerThrowReturnSpeed = 660.0f;      // 返程追手速度（世界单位/秒）
constexpr float kHammerThrowReturnSteerAccel = 3200.0f; // 返程追手转向加速度（世界单位/秒²）
constexpr float kHammerThrowCatchRadius = 20.0f;       // 回到手心的捕获半径（世界单位）
constexpr int kHammerThrowLifeTicks = 480;             // 飞锤安全存活上限（8 秒）
constexpr float kHammerThrowRadiusMin = 8.0f;          // 飞锤碰撞半径下限（世界单位）
constexpr float kHammerThrowRadiusScale = 0.30f;       // 飞锤碰撞半径 = 武器长度 * 该比例
constexpr float kHammerThrowMass = 3.0f;               // 飞锤等价质量（角色总质量记为 1）
constexpr float kHammerThrowRestitution = 0.55f;       // 撞墙/平台/角色/武器后的反弹恢复系数
constexpr float kHammerThrowAngularInherit = 1.0f;     // 出手角速度继承倍率
constexpr float kHammerThrowSpinBias = 6.0f;           // 飞行基础自旋角速度（rad/s，仅视觉）
constexpr float kHammerThrowAngularDamping = 0.30f;    // 飞行自旋阻尼（1/s）
constexpr float kHammerThrowAngularSpeedLimit = 22.0f; // 飞行自旋角速度上限（rad/s）
constexpr int kHammerThrowDamageFallback = 13;         // JSON 未配置时的抛掷伤害

// 锤子小技能 2：闪电（M，50%）——参考激光枪闪电：短距离、无视地形与阻挡、贯穿沿途敌人。
constexpr float kHammerLightningRange = 340.0f;      // 闪电最大射程（世界单位）
constexpr float kHammerLightningRadius = 5.0f;       // 闪电命中判定半径（世界单位）
constexpr int kHammerLightningLifeTicks = 12;        // 闪电特效存活 tick
constexpr int kHammerLightningDamageFallback = 8;    // JSON 未配置时的闪电伤害

// 锤子大招：大激光闪电流（Space）——先显示三箭头 >>> 预警，随后从自身发射，
// 无视地形、无限射程，贯穿沿途所有敌人。
constexpr int kHammerUltWarningTicks = 24;       // 三箭头预警持续 tick（约 0.4 秒）
constexpr int kHammerUltBeamTicks = 16;          // 光束特效持续 tick
constexpr float kHammerUltRadius = 12.0f;        // 光束半宽 / 命中判定半径（世界单位）
constexpr float kHammerUltKnockback = 360.0f;    // 光束命中击退冲量
constexpr int kHammerUltDamageFallback = 23;     // JSON 未配置时的光束伤害

int ResolveHammerThrowDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kHammerThrowDamageFallback;
}

int ResolveHammerLightningDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kHammerLightningDamageFallback;
}

int ResolveHammerUltDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kHammerUltDamageFallback;
}

// 第一个小技能（抛掷）的触发概率；第二个（闪电）为其补集，两者等概率。
float HammerThrowProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return 50.0f;
}

Vec2 HammerNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

// 扫掠圆 vs 一个角色的身体节点：返回最早接触的身体表面点与从弹道指向身体的法向。
bool FindHammerActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end,
                        float radius, Vec2& outPoint, Vec2& outNormal) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    const Vec2 segment = end - start;
    const float lenSq = LengthSq(segment);
    bool found = false;
    float bestFraction = 1.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        const float fraction =
            (lenSq > 1e-10f) ? Clamp(Dot(node.center - start, segment) / lenSq, 0.0f, 1.0f) : 0.0f;
        const Vec2 hit = start + segment * fraction;
        const Vec2 delta = hit - node.center;
        const float rSum = radius + node.radius;
        const float distSq = LengthSq(delta);
        if (distSq >= rSum * rSum) {
            continue;
        }
        if (found && fraction > bestFraction) {
            continue;
        }
        found = true;
        bestFraction = fraction;
        const float dist = std::sqrt(distSq);
        // surfaceNormal 从身体指向弹道；对外输出的法向反过来，从弹道指向身体。
        const Vec2 surfaceNormal = (dist > 1e-4f) ? (delta / dist) : Vec2{0.0f, 1.0f};
        outNormal = -surfaceNormal;
        outPoint = node.center + surfaceNormal * node.radius;
    }
    return found;
}

// 闪电伤害：沿起点到终点贯穿所有存活敌人，每个目标只结算一次；无视地形与阻挡。
void ApplyHammerLightningDamage(World& world, int ownerIndex, SkillEntity& entity, Vec2 end) {
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        if ((entity.hitMask & bit) != 0) {
            continue;
        }
        Vec2 point{};
        Vec2 normal{};
        if (!FindHammerActorHit(world, target, entity.origin, end, entity.radius, point, normal)) {
            continue;
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        skill::ApplySkillDamage(world, ownerIndex, ti, entity.damage, point, normal,
                                entity.weaponKind,
                                entity.spawnHitEffect != 0, entity.isUltimate != 0);
    }
}

// 大招光束伤害：无限射程贯穿沿途所有敌人，同一连续接触每个目标只结算一次伤害并沿光束
// 方向击退；目标离开光束范围后清除掩码位，再次进入光束可再次造成伤害。
void ApplyHammerUltDamage(World& world, SkillEntity& entity, Vec2 end) {
    const Vec2 dir = HammerNormalizeOr(entity.dir, {1.0f, 0.0f});
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        Vec2 point{};
        Vec2 normal{};
        if (!FindHammerActorHit(world, target, entity.origin, end, entity.radius, point, normal)) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            continue;
        }
        if ((entity.hitMask & bit) != 0) {
            continue;
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        skill::ApplySkillDamage(world, entity.ownerIndex, ti, entity.damage, point, normal,
                                entity.weaponKind,
                                entity.spawnHitEffect != 0, entity.isUltimate != 0);
        if (entity.knockback > 0.0f) {
            ApplyActorBodyImpulse(world, ti, dir * (entity.knockback * entity.knockbackScale),
                                  point, BODY_TORSO, LIMB_NONE, 0, 0.5f, dir);
        }
    }
}

} // namespace

namespace skill {

bool ActivateHammerSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);

    // 50% 抛掷锤子，50% 闪电（概率取 JSON 第一个技能配置，第二个为补集）。
    const uint32_t roll = NextRandom(world.rngState) % 100u;
    const bool throwHammer = static_cast<float>(roll) < HammerThrowProbability(actor);

    if (throwHammer) {
        if (actor.weaponThrown != 0) {
            return false; // 锤子离手飞行期间不能再次抛掷
        }
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            return false;
        }
        const float length = std::max(4.0f, actor.weaponTuning.length);
        const float radius = std::max(kHammerThrowRadiusMin, length * kHammerThrowRadiusScale);
        const float releaseAngle = WrapAngle(actor.weaponPose.angle);
        // 复用盾牌飞掷实体：可弹射并飞回的投掷武器本体，推进逻辑与武器无关；
        // 渲染层按 weaponKind 画锤子而不是盾牌。
        entity->kind = SKILL_ENTITY_SHIELD_THROWN;
        ConfigureSkillCollision(*entity);
        entity->ownerIndex = static_cast<uint8_t>(actorIndex);
        entity->weaponKind = static_cast<uint8_t>(WeaponKind::Hammer);
        entity->phase = 0; // 0 = 飞出弹射，1 = 飞回持有者
        entity->hitMask = 0;
        entity->weaponHitMask = 0;
        entity->spawnHitEffect = 1; // 命中沿用锤子（盾牌参考）打击特效
        entity->damage = ResolveHammerThrowDamage(actor);
        entity->ageTicks = 0;
        entity->lifeTicks = kHammerThrowLifeTicks;
        entity->pos = handPos; // 飞锤中心与握点/手心重合
        entity->prevPos = handPos;
        entity->origin = handPos;
        entity->dir = handDir;
        entity->vel = handDir * kHammerThrowSpeed;
        entity->angle = releaseAngle;
        entity->prevAngle = releaseAngle;
        entity->angularVel = Clamp(actor.weaponPose.angularVel * kHammerThrowAngularInherit +
                                       kHammerThrowSpinBias,
                                   -kHammerThrowAngularSpeedLimit, kHammerThrowAngularSpeedLimit);
        entity->angularDamping = kHammerThrowAngularDamping;
        entity->angularSpeedLimit = kHammerThrowAngularSpeedLimit;
        entity->radius = radius;
        entity->length = length;
        entity->bladeRadius = radius;
        entity->traveled = 0.0f;
        entity->maxDistance = kHammerThrowOutboundDistance;
        entity->returnSpeed = kHammerThrowReturnSpeed;
        entity->catchRadius = kHammerThrowCatchRadius;
        entity->returnSteerAccel = kHammerThrowReturnSteerAccel;
        entity->restitution = kHammerThrowRestitution;
        entity->knockMass = kHammerThrowMass;
        actor.weaponThrown = 1; // 离手期间隐藏手持锤子并禁用普通接触
        return true;
    }

    // 闪电：从手心沿小臂方向射出短距离闪电，无视地形、贯穿沿途敌人。
    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    const Vec2 dir = HammerNormalizeOr(
        handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    const Vec2 end = handPos + dir * kHammerLightningRange;
    entity->kind = SKILL_ENTITY_LASER_LIGHTNING; // 复用激光枪闪电的推进与渲染
    ConfigureSkillCollision(*entity);
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Hammer);
    entity->spawnHitEffect = 1;
    entity->damage = ResolveHammerLightningDamage(actor);
    entity->radius = kHammerLightningRadius;
    entity->lifeTicks = kHammerLightningLifeTicks;
    entity->maxDistance = kHammerLightningRange;
    entity->origin = handPos;
    entity->pos = end;
    entity->prevPos = end;
    entity->dir = dir;
    entity->angle = std::atan2(dir.y, dir.x);
    entity->prevAngle = entity->angle;
    entity->spawnTick = world.tick;
    ApplyHammerLightningDamage(world, actorIndex, *entity, end);
    return true;
}

bool ActivateHammerUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);
    const Vec2 dir = HammerNormalizeOr(
        handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->kind = SKILL_ENTITY_HAMMER_ULT;
    ConfigureSkillCollision(*entity);
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Hammer);
    entity->isUltimate = 1; // 锤子大招光束：致命击杀会断头
    entity->spawnHitEffect = 1;
    entity->damage = ResolveHammerUltDamage(actor);
    entity->knockback = kHammerUltKnockback;
    entity->phase = 0; // 0 = 三箭头预警，1 = 光束发射
    entity->origin = actor.pos; // 从自身发出
    entity->pos = entity->origin;
    entity->prevPos = entity->origin;
    entity->dir = dir;
    entity->angle = std::atan2(dir.y, dir.x);
    entity->prevAngle = entity->angle;
    entity->radius = kHammerUltRadius;
    entity->lifeTicks = kHammerUltWarningTicks; // 预警阶段用 lifeTicks 记录预警时长
    entity->ageTicks = 0;
    entity->spawnTick = world.tick;
    return true;
}

void UpdateHammerUlt(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0 || entity.kind != SKILL_ENTITY_HAMMER_ULT) {
        return;
    }
    if (entity.phase == 0) {
        if (entity.ageTicks < entity.lifeTicks) {
            return; // 三箭头预警中
        }
        // 预警结束：切换为发射阶段，计算无限射程的光束终点并结算伤害。
        entity.phase = 1;
        entity.ageTicks = 0;
        entity.lifeTicks = kHammerUltBeamTicks;
        const Vec2 dir = HammerNormalizeOr(entity.dir, {1.0f, 0.0f});
        entity.dir = dir;
        entity.angle = std::atan2(dir.y, dir.x);
        entity.prevAngle = entity.angle;
        const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
        const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
        // 无限射程：光束长度取地图对角线两倍，足以覆盖整张地图。
        const float range = std::sqrt(worldW * worldW + worldH * worldH) * 2.0f;
        const Vec2 end = entity.origin + dir * range;
        entity.pos = end;
        entity.prevPos = end;
        entity.length = range;
        ApplyHammerUltDamage(world, entity, end);
        return;
    }
    if (entity.ageTicks >= entity.lifeTicks) {
        entity.active = 0;
        return;
    }
    // 光束持续期间每 tick 检查：连续接触不重复扣血，离开后再次进入可再次命中。
    ApplyHammerUltDamage(world, entity, entity.pos);
}

} // namespace skill

} // namespace sf
