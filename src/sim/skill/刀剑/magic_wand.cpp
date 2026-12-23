#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {

namespace {

// 魔法棒小技能 1（40%）：以触发时持有者自身位置为中心，生成若干个星光团环绕自身一周，
// 整体攻击范围比单团更大；同一连续接触每个目标只结算一次伤害。
constexpr float kMagicWandStarProbabilityFallback = 40.0f; // JSON 未配置时星光场触发概率（%）
constexpr int kMagicWandStarDamageFallback = 15;           // JSON 未配置时星光场伤害
constexpr float kMagicWandStarFieldRadius = 256.0f;         // 环绕一周的星光场总碰撞半径（世界单位）
constexpr int kMagicWandStarFieldLifeTicks = 42;           // 星光场持续 tick（约 0.7 秒）

// 魔法棒小技能 2（60%）：流星闪电，有限射程、无视地形与阻挡，复用激光枪闪电推进与渲染。
constexpr float kMagicWandLightningRange = 340.0f;         // 流星闪电最大射程（世界单位）
constexpr float kMagicWandLightningRadius = 5.0f;          // 流星闪电命中判定半径（世界单位）
constexpr int kMagicWandLightningLifeTicks = 12;           // 闪电特效存活 tick
constexpr int kMagicWandLightningDamageFallback = 10;      // JSON 未配置时流星闪电伤害
constexpr float kMagicWandLightningKnockback = 520.0f;     // 流星闪电命中击退冲量
constexpr float kMagicWandWeaponLengthMin = 4.0f;          // 魔杖长度下限（世界单位）

// 魔法棒大招（Space）：刀剑类通用三道新月冲击波，冷却与伤害由当前武器数据决定。
constexpr int kMagicWandUltDamageFallback = 20;            // JSON 未配置时大招伤害

Vec2 MagicWandNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

float MagicWandStarProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return kMagicWandStarProbabilityFallback;
}

int MagicWandStarDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kMagicWandStarDamageFallback;
}

int MagicWandLightningDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kMagicWandLightningDamageFallback;
}

int MagicWandUltDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kMagicWandUltDamageFallback;
}

// 圆形星光场 vs 一个角色的身体节点：返回重叠最深节点的接触点与从星光场指向身体的法向。
bool FindMagicWandStarHit(const World& world, const Actor& actor, Vec2 center, float radius,
                          Vec2& outPoint, Vec2& outNormal) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    bool found = false;
    float bestDepth = 0.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        const Vec2 delta = node.center - center;
        const float rSum = radius + node.radius;
        const float distSq = LengthSq(delta);
        if (distSq >= rSum * rSum) {
            continue;
        }
        const float dist = std::sqrt(distSq);
        const Vec2 normal = (dist > 1e-4f) ? (delta / dist) : Vec2{0.0f, 1.0f};
        const float depth = rSum - dist;
        if (!found || depth > bestDepth) {
            found = true;
            bestDepth = depth;
            outNormal = normal;
            outPoint = node.center - normal * node.radius;
        }
    }
    return found;
}

// 扫掠线段 vs 一个角色的身体节点：返回最早接触点与从闪电轨迹指向身体的法向。
bool FindMagicWandLightningHit(const World& world, const Actor& actor, Vec2 start, Vec2 end,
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
        const Vec2 closest = start + segment * fraction;
        const Vec2 delta = closest - node.center;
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
        // surfaceNormal 从身体指向闪电轨迹；对外输出的法向反过来，从闪电指向身体。
        const Vec2 surfaceNormal = (dist > 1e-4f) ? (delta / dist) : Vec2{0.0f, 1.0f};
        outNormal = -surfaceNormal;
        outPoint = node.center + surfaceNormal * node.radius;
    }
    return found;
}

// 流星闪电伤害：沿起点到终点贯穿所有存活敌人，每个目标只结算一次并沿闪电方向击退；
// 无视地形与其他阻挡，命中时写入 MagicWand 类型的 HitEvent（银白星点特效）。
void ApplyMagicWandLightningDamage(World& world, int ownerIndex, SkillEntity& entity, Vec2 end) {
    const Vec2 dir = MagicWandNormalizeOr(entity.dir, {1.0f, 0.0f});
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
        if (!FindMagicWandLightningHit(world, target, entity.origin, end, entity.radius, point,
                                       normal)) {
            continue;
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        skill::ApplySkillDamage(world, ownerIndex, ti, entity.damage, point, normal,
                                entity.weaponKind, entity.spawnHitEffect != 0,
                                entity.isUltimate != 0);
        if (entity.knockback > 0.0f) {
            ApplyActorBodyImpulse(world, ti, dir * (entity.knockback * entity.knockbackScale),
                                  point, BODY_TORSO, LIMB_NONE, 0, 0.5f, dir);
        }
    }
}

// 星光场内的星光点点：持续期间同一连续接触只结算一次伤害，离开后清除掩码位，
// 再次进入范围可再次造成伤害。
void ApplyMagicWandStarsDamage(World& world, SkillEntity& entity) {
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
        if (!FindMagicWandStarHit(world, target, entity.pos, entity.radius, point, normal)) {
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
    }
}

} // namespace

namespace skill {

bool ActivateMagicWandSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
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
        MagicWandNormalizeOr(handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});

    // 概率抽取：40% 星光点点；其余进入 60% 流星闪电分支。
    const uint32_t roll = NextRandom(world.rngState) % 100u;
    const bool spawnStars = static_cast<float>(roll) < MagicWandStarProbability(actor);

    // 魔杖星头位置：手心沿当前武器指向延伸一个武器长度。
    const float wandLength = std::max(kMagicWandWeaponLengthMin, actor.weaponTuning.length);
    const Vec2 wandDir{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    const Vec2 starTip = handPos + wandDir * wandLength;

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::MagicWand);
    entity->spawnHitEffect = 1; // 命中沿用魔法棒银白星点特效
    entity->knockback = 0.0f;   // 星光场不击退；流星闪电分支单独设置击退冲量
    entity->ageTicks = 0;
    entity->spawnTick = world.tick;

    if (spawnStars) {
        // 40% 分支：以触发时持有者自身位置为中心生成环绕一周的星光场，
        // 星光点点闪烁并碰触周围敌人造成伤害。
        const Vec2 fieldCenter = actor.pos;
        entity->kind = SKILL_ENTITY_MAGIC_WAND_STARS;
        ConfigureSkillCollision(*entity);
        entity->hitMask = 0;
        entity->damage = MagicWandStarDamage(actor);
        entity->lifeTicks = kMagicWandStarFieldLifeTicks;
        entity->pos = fieldCenter;
        entity->prevPos = fieldCenter;
        entity->origin = fieldCenter;
        entity->dir = dir;
        entity->angle = std::atan2(dir.y, dir.x);
        entity->prevAngle = entity->angle;
        entity->radius = kMagicWandStarFieldRadius;
        entity->maxDistance = 0.0f;
        return true;
    }

    // 60% 分支：从魔杖星头沿手方向释放流星闪电，有限射程、无视地形，复用激光枪闪电实体。
    const Vec2 end = starTip + dir * kMagicWandLightningRange;
    entity->kind = SKILL_ENTITY_LASER_LIGHTNING;
    ConfigureSkillCollision(*entity);
    entity->hitMask = 0;
    entity->damage = MagicWandLightningDamage(actor);
    entity->knockback = kMagicWandLightningKnockback;
    entity->lifeTicks = kMagicWandLightningLifeTicks;
    entity->origin = starTip;
    entity->pos = end;
    entity->prevPos = end;
    entity->dir = dir;
    entity->angle = std::atan2(dir.y, dir.x);
    entity->prevAngle = entity->angle;
    entity->radius = kMagicWandLightningRadius;
    entity->maxDistance = kMagicWandLightningRange;
    ApplyMagicWandLightningDamage(world, actorIndex, *entity, end);
    return true;
}

bool ActivateMagicWandUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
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
        MagicWandNormalizeOr(handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    return SpawnCrescentUltimate(world, actorIndex, handPos, dir, MagicWandUltDamage(actor),
                                 static_cast<uint8_t>(WeaponKind::MagicWand));
}

void UpdateMagicWandSkillEntity(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0 || entity.kind != SKILL_ENTITY_MAGIC_WAND_STARS) {
        return;
    }
    ApplyMagicWandStarsDamage(world, entity);
    if (entity.ageTicks >= entity.lifeTicks) {
        entity.active = 0;
    }
}

} // namespace skill

} // namespace sf
