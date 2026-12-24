#include <algorithm>
#include <cmath>
#include <cstdint>

#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/world.h"

namespace sf {

namespace {

// 弓箭小技能 / 大招参数（世界单位、tick、rad）。
constexpr float kBowArrowRestDistance = 5.0f; // 箭矢/激光从握点沿瞄准方向移出的架箭点距离

// 小技能 1：抛物弓矢（50%）—— 无视地形、无限射程，可被角色与武器格挡。
constexpr float kBowArrowSpeed = 760.0f;          // 弓矢初速度（世界单位/秒）
constexpr float kBowArrowGravity = 380.0f;        // 弓矢重力加速度（世界单位/秒²，形成抛物线）
constexpr float kBowArrowRadius = 3.5f;           // 弓矢碰撞半径（世界单位）
constexpr float kBowArrowKnockback = 720.0f;      // 弓矢命中时沿飞行方向施加的撞击冲量
constexpr float kBowArrowOutOfBoundsMargin = 160.0f; // 无限射程弓矢飞出地图后的回收边距
constexpr float kBowArrowMass = 0.5f;             // 弓矢被手持武器格挡时的等效质量
constexpr float kBowArrowProbabilityFallback = 50.0f; // JSON 未配置时弓矢分支概率（百分比）
constexpr int kBowArrowDamageFallback = 15;       // JSON 未配置时弓矢伤害

// 小技能 2：激光箭（50%）—— 复用激光枪细小激光的折线形态，只随地形反射，不可阻挡。
constexpr float kBowLaserRadius = 2.4f;           // 小技能激光箭碰撞/光晕半径（世界单位）
constexpr float kBowLaserMaxDistance = 720.0f;    // 小技能激光箭有限总射程（含地形反射，世界单位）
constexpr float kBowLaserRestitution = 1.0f;      // 地形反射完全弹性（方向镜像、速度保持）
constexpr int kBowLaserLifeTicks = 30;            // 激光箭持续/淡出 tick（约 0.5 秒）
constexpr float kBowLaserTerrainSweepStep = 1.5f; // 激光箭地形扫掠采样间距（世界单位）
constexpr float kBowLaserCollisionSkin = 0.75f;   // 反射后离开表面的额外偏移（世界单位）
constexpr int kBowLaserMaxBounces = MAX_SKILL_ENTITY_PATH_POINTS - 1; // 最大地形反射次数
constexpr float kBowLaserKnockback = 480.0f;      // 小技能激光箭命中时沿光束方向施加的冲量
constexpr int kBowLaserDamageFallback = 12;       // JSON 未配置时小技能激光箭伤害

// 大招：三枚激光箭矢（Space）—— 相邻夹角 15°，持有者颜色，考虑地形、无限射程、不可阻挡。
constexpr int kBowUltArrowCount = 3;              // 大招激光箭矢数量
constexpr float kBowUltAngleStep = kPi / 12.0f;   // 相邻激光箭矢夹角 15°
constexpr float kBowLaserUltRadius = 3.0f;        // 大招激光箭碰撞/光晕半径（世界单位）
constexpr float kBowLaserUltKnockback = 960.0f;   // 大招激光箭命中时沿光束方向施加的冲量
constexpr int kBowUltDamageFallback = 23;         // JSON 未配置时大招激光箭单发伤害

float BowArrowProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return kBowArrowProbabilityFallback;
}

int BowArrowDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kBowArrowDamageFallback;
}

int BowLaserDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kBowLaserDamageFallback;
}

int BowUltDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                : kBowUltDamageFallback;
}

Vec2 BowNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

// 架箭点：与枪械一致取武器二级摆（枪管/弓臂）方向，但发射点位于弓身中央略靠前，
// 而不是越过整把武器长度，使箭矢从弯弓中心自然射出。
Vec2 BowArrowRest(const Actor& actor, const StickSkeleton& skeleton, Vec2& outDirection) {
    Vec2 hand{};
    Vec2 handDir{};
    skill::SolveWeaponHandAim(actor, skeleton, hand, handDir);
    const Vec2 rawDirection{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    outDirection = BowNormalizeOr(rawDirection,
                                  {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    return hand + outDirection * kBowArrowRestDistance;
}

// 扫掠圆 vs 静态圆：返回最早接触的进度、法向（从静态圆指向弹道圆心）与穿透深度。
bool BowSweptCircleVsCircle(Vec2 start, Vec2 end, float radius, Vec2 center, float centerRadius,
                            float& outFraction, Vec2& outNormal, float& outDepth,
                            Vec2& outHitPos) {
    const Vec2 segment = end - start;
    const float lenSq = LengthSq(segment);
    const float fraction =
        (lenSq > 1e-10f) ? Clamp(Dot(center - start, segment) / lenSq, 0.0f, 1.0f) : 0.0f;
    const Vec2 hit = start + segment * fraction;
    const Vec2 delta = hit - center;
    const float sumRadius = radius + centerRadius;
    const float distSq = LengthSq(delta);
    if (distSq >= sumRadius * sumRadius) {
        return false;
    }
    const float dist = std::sqrt(distSq);
    outFraction = fraction;
    outNormal = (dist > 1e-4f)
                    ? (delta / dist)
                    : ((lenSq > 1e-10f) ? (-segment / std::sqrt(lenSq)) : Vec2{0.0f, 1.0f});
    outDepth = sumRadius - dist;
    outHitPos = hit;
    return true;
}

// 扫掠圆 vs 角色身体节点：返回最早接触、体表接触点与从弹道指向身体的法向。
bool FindBowActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end, float radius,
                     float& outFraction, Vec2& outPoint, Vec2& outNormal) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    bool found = false;
    float bestFraction = 1.0f;
    float bestDepth = 0.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        float fraction = 1.0f;
        Vec2 surfaceNormal{};
        Vec2 hitPos{};
        float depth = 0.0f;
        if (!BowSweptCircleVsCircle(start, end, radius, node.center, node.radius, fraction,
                                    surfaceNormal, depth, hitPos)) {
            continue;
        }
        if (found && (fraction > bestFraction ||
                      (fraction == bestFraction && depth <= bestDepth))) {
            continue;
        }
        found = true;
        bestFraction = fraction;
        bestDepth = depth;
        // BowSweptCircleVsCircle 的法向指向弹道；角色命中需要从弹道指向身体的法向。
        outNormal = -surfaceNormal;
        outPoint = node.center + surfaceNormal * node.radius;
    }
    if (!found) {
        return false;
    }
    outFraction = bestFraction;
    return true;
}

enum BowArrowCollisionKind : uint8_t {
    BOW_ARROW_COLLISION_NONE = 0,
    BOW_ARROW_COLLISION_ACTOR = 1,
    BOW_ARROW_COLLISION_WEAPON = 2,
    BOW_ARROW_COLLISION_SKILL_ENTITY = 3,
};

struct BowArrowCollision {
    uint8_t kind = BOW_ARROW_COLLISION_NONE;
    int index = -1;
    float fraction = 1.0f;
    Vec2 point{};  // 角色为体表接触点，武器为弹体圆心接触点
    Vec2 normal{}; // 从被撞目标指向弓矢
};

// 扫掠弓矢 vs 其他角色的手持武器：可被任意手持武器格挡，返回最早接触。
bool FindBowHeldWeaponHit(const World& world, const SkillEntity& entity, Vec2 start, Vec2 end,
                          BowArrowCollision& result) {
    bool found = false;
    float bestDepth = 0.0f;
    constexpr int kBowWeaponClashSamples = 6; // 手持武器格挡采样点数量
    for (int ownerIndex = 0; ownerIndex < MAX_ACTORS; ++ownerIndex) {
        if (ownerIndex == entity.ownerIndex) {
            continue;
        }
        const Actor& owner = world.actors[ownerIndex];
        if (owner.active == 0 || owner.dead != 0 || owner.weaponThrown != 0) {
            continue;
        }
        const WeaponTuning heldTuning = EffectiveWeaponTuning(owner);
        const WeaponStrikeProfile heldStrike = ResolveWeaponStrike(owner.weaponKind, heldTuning);
        float heldStart = 0.25f;
        float heldEnd = 1.0f;
        WeaponPhysicalSampleRange(heldStrike, heldStart, heldEnd);
        Vec2 heldPoints[kBowWeaponClashSamples];
        float heldRadii[kBowWeaponClashSamples];
        const int heldCount = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, heldStart, heldEnd,
            kBowWeaponClashSamples, heldPoints, heldRadii, nullptr);
        for (int sample = 0; sample < heldCount; ++sample) {
            float fraction = 1.0f;
            Vec2 normal{};
            float depth = 0.0f;
            Vec2 hitPos{};
            if (!BowSweptCircleVsCircle(start, end, entity.radius, heldPoints[sample],
                                        heldRadii[sample], fraction, normal, depth, hitPos)) {
                continue;
            }
            if (found && (fraction > result.fraction ||
                          (fraction == result.fraction && depth <= bestDepth))) {
                continue;
            }
            found = true;
            bestDepth = depth;
            result.kind = BOW_ARROW_COLLISION_WEAPON;
            result.index = ownerIndex;
            result.fraction = fraction;
            result.point = hitPos;
            result.normal = normal;
        }
    }
    return found;
}

// 弓矢综合碰撞：角色、手持武器与其他角色武器类技能实体；不查询地形（无视地形）。
void TraceBowArrowCollision(const World& world, const SkillEntity& entity, int selfIndex,
                            Vec2 start, Vec2 end, BowArrowCollision& result) {
    result = BowArrowCollision{};

    for (int actorIndex = 0; actorIndex < MAX_ACTORS; ++actorIndex) {
        if (actorIndex == entity.ownerIndex) {
            continue;
        }
        const Actor& target = world.actors[actorIndex];
        if (target.active == 0) {
            continue;
        }
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        if (!FindBowActorHit(world, target, start, end, entity.radius, fraction, point, normal)) {
            continue;
        }
        if (result.kind != BOW_ARROW_COLLISION_NONE && fraction >= result.fraction) {
            continue;
        }
        result.kind = BOW_ARROW_COLLISION_ACTOR;
        result.index = actorIndex;
        result.fraction = fraction;
        result.point = point;
        result.normal = normal;
    }

    BowArrowCollision weaponHit{};
    if (FindBowHeldWeaponHit(world, entity, start, end, weaponHit) &&
        (result.kind == BOW_ARROW_COLLISION_NONE || weaponHit.fraction < result.fraction)) {
        result = weaponHit;
    }

    // 武器类技能实体（投掷武器/飞盾/流星锤，公共层 SCOL_WEAPON_BODY）同样能格挡弓矢。
    SkillEntityHit skillHit{};
    if (QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, entity.radius,
                            SCOL_WEAPON_BODY, SSQ_CIRCLE_OR_SPIN, false, skillHit) &&
        (result.kind == BOW_ARROW_COLLISION_NONE || skillHit.fraction < result.fraction)) {
        result.kind = BOW_ARROW_COLLISION_SKILL_ENTITY;
        result.index = skillHit.entityIndex;
        result.fraction = skillHit.fraction;
        result.point = skillHit.point;
        result.normal = skillHit.normal;
    }
}

// 弓箭命中伤害与冲量：沿弓矢当前速度方向施加冲量。
void ApplyBowHitDamage(World& world, SkillEntity& entity, int targetIndex, Vec2 point,
                       Vec2 normal, Vec2 impulseDir) {
    const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
    entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
    skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, point, normal,
                            entity.weaponKind, entity.spawnHitEffect != 0,
                            entity.isUltimate != 0);
    if (entity.knockback > 0.0f && LengthSq(impulseDir) > 1e-8f) {
        const Vec2 dir = Normalize(impulseDir);
        ApplyActorBodyImpulse(world, targetIndex, dir * (entity.knockback * entity.knockbackScale),
                              point, BODY_TORSO, LIMB_NONE, 0, 0.5f, dir);
    }
}

void UpdateBowArrow(World& world, SkillEntity& entity, int selfIndex) {
    entity.vel.y -= kBowArrowGravity * DT; // 抛物：每 tick 受重力影响
    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;

    BowArrowCollision collision{};
    TraceBowArrowCollision(world, entity, selfIndex, start, end, collision);
    if (collision.kind != BOW_ARROW_COLLISION_NONE) {
        entity.pos = start + (end - start) * collision.fraction;
        if (collision.kind == BOW_ARROW_COLLISION_ACTOR && collision.index >= 0 &&
            collision.index < MAX_ACTORS) {
            ApplyBowHitDamage(world, entity, collision.index, collision.point, collision.normal,
                              entity.vel);
        } else if (collision.kind == BOW_ARROW_COLLISION_WEAPON && collision.index >= 0 &&
                   collision.index < MAX_ACTORS) {
            // 被手持武器格挡：给武器反作用并让弓矢停在接触点，随后消散。
            Vec2 posCopy = entity.pos;
            Vec2 velCopy = entity.vel;
            (void)ResolveWeaponVsCircleEntity(world, collision.index, posCopy, entity.radius,
                                              velCopy, kBowArrowMass);
        }
        entity.active = 0;
        return;
    }

    entity.pos = end;
    entity.angle = std::atan2(entity.vel.y, entity.vel.x);
    entity.traveled += Length(end - start);

    // 无限射程：不按时间/距离过期，只在飞出地图足够远后回收，避免永久占用技能池。
    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    if (entity.pos.x < -kBowArrowOutOfBoundsMargin ||
        entity.pos.x > worldW + kBowArrowOutOfBoundsMargin ||
        entity.pos.y < -kBowArrowOutOfBoundsMargin ||
        entity.pos.y > worldH + kBowArrowOutOfBoundsMargin) {
        entity.active = 0;
    }
}

float BowInfiniteTraceRange(const World& world) {
    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    return std::max(512.0f, std::sqrt(worldW * worldW + worldH * worldH) * 2.0f);
}

// 激光箭折线路径：只查询地形（TCOL_MASK_WEAPON_BOUNCE），不查询武器/技能实体，因此不可阻挡；
// 总射程有限时按 maxDistance 截止，maxDistance<=0 表示大招无限射程（覆盖整张地图及其外侧）。
void RefreshBowLaserPath(World& world, SkillEntity& entity) {
    int pointCount = 1;
    entity.pathPoints[0] = entity.origin;
    Vec2 traceDir = BowNormalizeOr(entity.dir, {1.0f, 0.0f});
    Vec2 traceStart = entity.origin;
    float remaining = entity.maxDistance > 0.0f ? entity.maxDistance : BowInfiniteTraceRange(world);
    int bounces = 0;

    while (remaining > 1e-4f && pointCount < MAX_SKILL_ENTITY_PATH_POINTS &&
           bounces <= kBowLaserMaxBounces) {
        const Vec2 traceEnd = traceStart + traceDir * remaining;
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        float depth = 0.0f;
        if (!FindSweptTerrainHit(world, traceStart, traceEnd, entity.radius,
                                 TCOL_MASK_WEAPON_BOUNCE, kBowLaserTerrainSweepStep, false,
                                 fraction, point, normal, depth)) {
            entity.pathPoints[pointCount++] = traceEnd;
            break;
        }

        fraction = Clamp(fraction, 0.0f, 1.0f);
        const Vec2 hitCenter = traceStart + (traceEnd - traceStart) * fraction;
        entity.pathPoints[pointCount++] = hitCenter;
        remaining = std::max(0.0f, remaining - Length(hitCenter - traceStart));
        if (remaining <= 1e-4f || pointCount >= MAX_SKILL_ENTITY_PATH_POINTS) {
            break;
        }

        const Vec2 terrainNormal = BowNormalizeOr(normal, -traceDir);
        const float vn = Dot(traceDir, terrainNormal);
        if (vn < 0.0f) {
            const float restitution = Clamp(entity.restitution, 0.0f, 1.0f);
            traceDir = BowNormalizeOr(
                traceDir - terrainNormal * ((1.0f + restitution) * vn), -traceDir);
        } else {
            // 起点贴面且方向没有指向表面时，轻轻偏转避免原地重复命中同一反射点。
            traceDir = BowNormalizeOr(traceDir + terrainNormal * 0.01f, traceDir);
        }
        ++bounces;
        traceStart =
            hitCenter + terrainNormal * (std::max(0.0f, depth) + kBowLaserCollisionSkin);
    }

    entity.pathPointCount = static_cast<uint8_t>(pointCount);
    entity.bounceCount = bounces;
    entity.pos = entity.pathPoints[pointCount - 1];
    entity.prevPos = entity.pos;
}

// 激光箭伤害：贯穿整条折线路径；同一连续接触对每目标只结算一次，离开光束后清除掩码位，
// 再次进入可再次命中。命中沿所在光束段的前进方向施加冲量。
void ApplyBowLaserDamage(World& world, SkillEntity& entity) {
    const int pointCount =
        ClampInt(static_cast<int>(entity.pathPointCount), 0, MAX_SKILL_ENTITY_PATH_POINTS);
    if (pointCount < 2) {
        return;
    }
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        bool hit = false;
        Vec2 hitPoint{};
        Vec2 hitNormal{};
        Vec2 hitDir = BowNormalizeOr(entity.dir, {1.0f, 0.0f});
        for (int pi = 0; pi + 1 < pointCount; ++pi) {
            const Vec2 a = entity.pathPoints[pi];
            const Vec2 b = entity.pathPoints[pi + 1];
            if (LengthSq(b - a) < 1e-8f) {
                continue;
            }
            float fraction = 1.0f;
            Vec2 point{};
            Vec2 normal{};
            if (FindBowActorHit(world, target, a, b, entity.radius, fraction, point, normal)) {
                hit = true;
                hitPoint = point;
                hitNormal = normal;
                hitDir = BowNormalizeOr(b - a, hitDir);
                break;
            }
        }
        if (!hit) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            continue;
        }
        if ((entity.hitMask & bit) != 0) {
            continue;
        }
        ApplyBowHitDamage(world, entity, ti, hitPoint, hitNormal, hitDir);
    }
}

void InitBowLaserEntity(World& world, SkillEntity& entity, int actorIndex, Vec2 origin, Vec2 dir,
                        float radius, int damage, float knockback, float maxDistance, uint8_t phase) {
    entity.kind = SKILL_ENTITY_BOW_LASER_ARROW;
    ConfigureSkillCollision(entity);
    entity.ownerIndex = static_cast<uint8_t>(actorIndex);
    entity.weaponKind = static_cast<uint8_t>(WeaponKind::Bow);
    entity.spawnHitEffect = 1; // 命中写入 HitEvent，渲染层播放弓箭专属打击特效
    entity.phase = phase;      // 0 = 小技能有限射程激光箭；1 = 大招无限射程激光箭
    entity.hitMask = 0;
    entity.damage = damage;
    entity.knockback = knockback;
    entity.knockbackScale = 1.0f;
    entity.lifeTicks = kBowLaserLifeTicks;
    entity.maxDistance = maxDistance;
    entity.restitution = kBowLaserRestitution;
    entity.bounceCount = 0;
    entity.pos = origin;
    entity.prevPos = origin;
    entity.origin = origin;
    entity.dir = dir;
    entity.angle = std::atan2(dir.y, dir.x);
    entity.prevAngle = entity.angle;
    entity.radius = radius;
    entity.pathPointCount = 1;
    entity.pathPoints[0] = origin;
    entity.spawnTick = world.tick;
}

int FreeBowSkillSlots(const World& world) {
    int freeCount = 0;
    for (const SkillEntity& entity : world.skillEntities) {
        freeCount += entity.active == 0 ? 1 : 0;
    }
    return freeCount;
}

} // namespace

namespace skill {

bool ActivateBowSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = BowArrowRest(actor, skeleton, direction);
    const float roll = static_cast<float>(NextRandom(world.rngState) % 100u); // 确定性 0..99
    const bool fireArrow = roll < BowArrowProbability(actor);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }

    if (fireArrow) {
        // 50%：抛物弓矢，无视地形、无限射程，会被武器格挡。
        entity->kind = SKILL_ENTITY_BOW_ARROW;
        ConfigureSkillCollision(*entity);
        entity->ownerIndex = static_cast<uint8_t>(actorIndex);
        entity->weaponKind = static_cast<uint8_t>(WeaponKind::Bow);
        entity->spawnHitEffect = 1;
        entity->damage = BowArrowDamage(actor);
        entity->knockback = kBowArrowKnockback;
        entity->knockbackScale = 1.0f;
        entity->lifeTicks = 0;    // 无限射程：不按时间过期
        entity->maxDistance = 0;  // 无限射程：不按距离过期
        entity->pos = origin;
        entity->prevPos = origin;
        entity->origin = origin;
        entity->dir = direction;
        entity->vel = direction * kBowArrowSpeed;
        entity->angle = std::atan2(direction.y, direction.x);
        entity->prevAngle = entity->angle;
        entity->radius = kBowArrowRadius;
        entity->knockMass = kBowArrowMass;
        entity->spawnTick = world.tick;
        return true;
    }

    // 50%：有限射程、随地形反射、不可阻挡的激光箭。
    InitBowLaserEntity(world, *entity, actorIndex, origin, direction, kBowLaserRadius,
                       BowLaserDamage(actor), kBowLaserKnockback, kBowLaserMaxDistance, 0);
    return true;
}

bool ActivateBowUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (FreeBowSkillSlots(world) < kBowUltArrowCount) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = BowArrowRest(actor, skeleton, direction);
    const Vec2 base = BowNormalizeOr(direction,
                                     {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});

    SkillEntity* spawned[kBowUltArrowCount] = {};
    for (int i = 0; i < kBowUltArrowCount; ++i) {
        spawned[i] = SpawnSkillEntity(world);
        if (spawned[i] == nullptr) {
            for (int j = 0; j < i; ++j) {
                spawned[j]->active = 0;
            }
            return false;
        }
    }

    for (int i = 0; i < kBowUltArrowCount; ++i) {
        // 以瞄准方向为中心对称展开：-15° / 0° / +15°，相邻夹角 15°。
        const float offset = (static_cast<float>(i) - 1.0f) * kBowUltAngleStep;
        const float c = std::cos(offset);
        const float s = std::sin(offset);
        const Vec2 dir{base.x * c - base.y * s, base.x * s + base.y * c};
        InitBowLaserEntity(world, *spawned[i], actorIndex, origin, dir, kBowLaserUltRadius,
                           BowUltDamage(actor), kBowLaserUltKnockback, 0.0f, 1);
        spawned[i]->isUltimate = 1; // 弓箭大招激光箭：致命击杀会断头
    }
    return true;
}

void UpdateBowSkillEntity(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    if (entity.kind == SKILL_ENTITY_BOW_ARROW) {
        UpdateBowArrow(world, entity, entityIndex);
        return;
    }
    if (entity.kind == SKILL_ENTITY_BOW_LASER_ARROW) {
        if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
            entity.active = 0;
            return;
        }
        RefreshBowLaserPath(world, entity);
        ApplyBowLaserDamage(world, entity);
    }
}

} // namespace skill

} // namespace sf
