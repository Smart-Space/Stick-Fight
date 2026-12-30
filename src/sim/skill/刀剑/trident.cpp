#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {

namespace {

// 三叉戟小技能 1（60%）：三叉戟虚拟幻影，持有者颜色半透明剑气，仅放大一号的戟刃
// 沿指向方向冲出固定距离，命中造成伤害并击退。
constexpr float kTridentPhantomProbabilityFallback = 60.0f; // JSON 未配置时幻影分支概率（%）
constexpr int kTridentPhantomDamageFallback = 14;           // JSON 未配置时幻影伤害
constexpr float kTridentPhantomSpeed = 780.0f;              // 幻影冲刺速度（世界单位/秒）
constexpr float kTridentPhantomRadius = 18.0f;              // 幻影碰撞半径（世界单位）
constexpr float kTridentPhantomMaxDistance = 260.0f;        // 幻影剑气冲刺距离（世界单位）
constexpr float kTridentPhantomHeadLength = 34.0f;          // 幻影戟刃长度（比手持戟刃放大一号）
constexpr int kTridentPhantomLifeTicks = 180;               // 幻影安全存活上限（tick）
constexpr float kTridentPhantomKnockback = 620.0f;          // 幻影命中时沿冲刺方向施加的冲量
constexpr float kTridentPhantomMass = 1.2f;                 // 幻影等效质量（供盾牌光圈等使用）

// 三叉戟小技能 2（40%）：水龙卷冲向指向方向，无视地形，有限射程，
// 沿路径命中敌人造成伤害并击退，水纹渲染为持有者颜色。
constexpr int kTridentWaterDamageFallback = 12;             // JSON 未配置时水龙卷伤害
constexpr float kTridentWaterSpeed = 640.0f;                // 水龙卷冲刺速度（世界单位/秒）
constexpr float kTridentWaterRadius = 26.0f;                // 水龙卷碰撞半径（世界单位）
constexpr float kTridentWaterMaxDistance = 560.0f;          // 水龙卷有限射程（世界单位）
constexpr float kTridentWaterLength = 74.0f;                // 水龙卷锥身视觉长度（世界单位）
constexpr int kTridentWaterLifeTicks = 240;                 // 水龙卷安全存活上限（tick）
constexpr float kTridentWaterKnockback = 560.0f;            // 水龙卷命中时沿冲刺方向施加的冲量
constexpr float kTridentWaterMass = 2.0f;                   // 水龙卷等效质量

// 通用参数。
constexpr uint32_t kTridentRollRange = 100u;                // 概率抽取取模范围（0..99）
constexpr float kTridentWeaponLengthMin = 4.0f;             // 武器长度下限（世界单位）
constexpr float kTridentOutOfBoundsMargin = 160.0f;         // 飞出地图该距离后回收实体（世界单位）

// 三叉戟大招（Space）：刀剑类通用三道新月冲击波，冷却与伤害由当前武器数据决定。
constexpr int kTridentUltDamageFallback = 12;               // JSON 未配置时大招伤害

Vec2 TridentNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

float TridentPhantomProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return kTridentPhantomProbabilityFallback;
}

int TridentPhantomDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kTridentPhantomDamageFallback;
}

int TridentWaterDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kTridentWaterDamageFallback;
}

int TridentUltDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kTridentUltDamageFallback;
}

// 扫掠圆 vs 一个角色的身体节点：返回最早接触、体表接触点与从弹道指向身体的法向。
bool FindTridentActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end,
                         float radius, float& outFraction, Vec2& outPoint, Vec2& outNormal) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    const Vec2 segment = end - start;
    const float lenSq = LengthSq(segment);
    bool found = false;
    float bestFraction = 1.0f;
    Vec2 bestPoint{};
    Vec2 bestNormal{0.0f, 1.0f};
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        const float fraction =
            (lenSq > 1e-10f) ? Clamp(Dot(node.center - start, segment) / lenSq, 0.0f, 1.0f) : 0.0f;
        if (found && fraction >= bestFraction) {
            continue;
        }
        const Vec2 closest = start + segment * fraction;
        const Vec2 delta = node.center - closest;
        const float rSum = radius + node.radius;
        const float distSq = LengthSq(delta);
        if (distSq >= rSum * rSum) {
            continue;
        }
        const float dist = std::sqrt(distSq);
        const Vec2 normal = (dist > 1e-4f) ? (delta / dist) : Vec2{0.0f, 1.0f};
        found = true;
        bestFraction = fraction;
        bestNormal = normal;
        bestPoint = node.center - normal * node.radius;
    }
    if (!found) {
        return false;
    }
    outFraction = bestFraction;
    outPoint = bestPoint;
    outNormal = bestNormal;
    return true;
}

// 沿本 tick 扫掠路径对角色结算伤害：同一连续接触每目标只结算一次，
// 离开路径后清除掩码位，再次接触可再次造成伤害。
void ApplyTridentSweptDamage(World& world, SkillEntity& entity, Vec2 start, Vec2 end) {
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        if (!FindTridentActorHit(world, target, start, end, entity.radius, fraction, point,
                                 normal)) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            continue;
        }
        if ((entity.hitMask & bit) != 0) {
            continue;
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        skill::ApplySkillDamage(world, entity.ownerIndex, ti, entity.damage, point, normal,
                                entity.weaponKind, entity.spawnHitEffect != 0,
                                entity.isUltimate != 0);
        if (entity.knockback > 0.0f) {
            const Vec2 knockDir =
                TridentNormalizeOr(entity.vel, TridentNormalizeOr(entity.dir, normal));
            ApplyActorBodyImpulse(world, ti, knockDir * (entity.knockback * entity.knockbackScale),
                                  point, BODY_TORSO, LIMB_NONE, 0, 0.5f, knockDir);
        }
    }
}

void DeactivateTridentIfOutOfBounds(const World& world, SkillEntity& entity) {
    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    if (entity.pos.x < -kTridentOutOfBoundsMargin ||
        entity.pos.x > worldW + kTridentOutOfBoundsMargin ||
        entity.pos.y < -kTridentOutOfBoundsMargin ||
        entity.pos.y > worldH + kTridentOutOfBoundsMargin) {
        entity.active = 0;
    }
}

void UpdateTridentForward(World& world, SkillEntity& entity) {
    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;
    ApplyTridentSweptDamage(world, entity, start, end);
    entity.pos = end;
    entity.traveled += Length(end - start);
    const float speed = Length(entity.vel);
    if (speed > 1e-4f) {
        entity.dir = entity.vel / speed;
    }
    if (entity.maxDistance > 0.0f && entity.traveled >= entity.maxDistance) {
        entity.active = 0;
        return;
    }
    if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
        entity.active = 0;
        return;
    }
    DeactivateTridentIfOutOfBounds(world, entity);
}

} // namespace

namespace skill {

bool ActivateTridentSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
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
    const Vec2 dir =
        TridentNormalizeOr(handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    const float weaponLength = std::max(kTridentWeaponLengthMin, actor.weaponTuning.length);
    const Vec2 weaponDir = TridentNormalizeOr(
        {std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)}, dir);
    const Vec2 tip = handPos + weaponDir * weaponLength;

    // 概率抽取：60% 三叉戟虚拟幻影；其余进入 40% 水龙卷分支。
    const uint32_t roll = NextRandom(world.rngState) % kTridentRollRange;
    const bool spawnPhantom = static_cast<float>(roll) < TridentPhantomProbability(actor);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Trident);
    entity->spawnHitEffect = 1; // 命中写入 HitEvent，复用打刀红色血丝特效
    entity->hitMask = 0;
    entity->ageTicks = 0;
    entity->spawnTick = world.tick;
    entity->phase = 0;
    entity->pos = tip;
    entity->prevPos = tip;
    entity->origin = tip;
    entity->dir = dir;
    entity->angle = std::atan2(dir.y, dir.x);
    entity->prevAngle = entity->angle;
    entity->traveled = 0.0f;
    entity->knockbackScale = 1.0f;
    entity->lifeTicks = 0;

    if (spawnPhantom) {
        // 60%：三叉戟虚拟幻影（仅放大一号的戟刃）沿指向方向冲出固定距离。
        entity->kind = SKILL_ENTITY_TRIDENT_PHANTOM;
        ConfigureSkillCollision(*entity);
        entity->damage = TridentPhantomDamage(actor);
        entity->knockback = kTridentPhantomKnockback;
        entity->knockMass = kTridentPhantomMass;
        entity->vel = dir * kTridentPhantomSpeed;
        entity->radius = kTridentPhantomRadius;
        entity->length = kTridentPhantomHeadLength;
        entity->maxDistance = kTridentPhantomMaxDistance;
        entity->lifeTicks = kTridentPhantomLifeTicks;
        return true;
    }

    // 40%：水龙卷冲向指向方向，无视地形，有限射程。
    entity->kind = SKILL_ENTITY_TRIDENT_WATER_TORNADO;
    ConfigureSkillCollision(*entity);
    entity->damage = TridentWaterDamage(actor);
    entity->knockback = kTridentWaterKnockback;
    entity->knockMass = kTridentWaterMass;
    entity->vel = dir * kTridentWaterSpeed;
    entity->radius = kTridentWaterRadius;
    entity->length = kTridentWaterLength;
    entity->maxDistance = kTridentWaterMaxDistance;
    entity->lifeTicks = kTridentWaterLifeTicks;
    return true;
}

bool ActivateTridentUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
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
    const Vec2 dir =
        TridentNormalizeOr(handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    return SpawnCrescentUltimate(world, actorIndex, handPos, dir, TridentUltDamage(actor),
                                 static_cast<uint8_t>(WeaponKind::Trident), true);
}

void UpdateTridentSkillEntity(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    if (entity.kind == SKILL_ENTITY_TRIDENT_PHANTOM ||
        entity.kind == SKILL_ENTITY_TRIDENT_WATER_TORNADO) {
        UpdateTridentForward(world, entity);
    }
}

} // namespace skill

} // namespace sf
