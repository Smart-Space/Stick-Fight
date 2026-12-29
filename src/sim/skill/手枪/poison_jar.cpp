#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/world.h"

namespace sf {

namespace {

// 毒药罐小技能 / 大招参数（世界单位、tick、rad）。
constexpr float kPoisonJarMuzzleOffset = 2.0f; // 瓶口越过武器长度的距离（世界单位）

// 小技能 1：抛物线毒液滴（70%）—— 受重力影响的直线抛出毒滴，命中即造成一次伤害。
constexpr float kPoisonDropProbabilityFallback = 70.0f; // JSON 未配置时毒液滴分支概率（百分比）
constexpr int kPoisonDropDamageFallback = 15;           // JSON 未配置时毒液滴伤害
constexpr float kPoisonDropSpeed = 540.0f;              // 毒液滴初速度（世界单位/秒）
constexpr float kPoisonDropGravity = 480.0f;            // 毒液滴重力加速度（世界单位/秒²）
constexpr float kPoisonDropRadius = 5.5f;               // 毒液滴碰撞半径（世界单位）
constexpr int kPoisonDropLifeTicks = 600;               // 毒液滴安全存活上限（tick）

// 小技能 2：射线毒液（30%）—— 无限射程直线毒液，直接命中造成伤害；碰到任何实体
// （角色/武器/地形/墙壁）后原地化作一滩持续 2 秒的毒液，毒液滩每个目标结算一次伤害。
constexpr float kPoisonRaySpeed = 1600.0f;      // 射线毒液飞行速度（世界单位/秒）
constexpr float kPoisonRayRadius = 3.0f;        // 射线毒液碰撞半径（世界单位）
constexpr int kPoisonRayDamageFallback = 7;     // JSON 未配置时射线毒液直接伤害
constexpr int kPoisonPuddleDamage = 12;         // 毒液滩伤害（同一连续接触每个目标一次）
constexpr int kPoisonPuddleLifeTicks = 120;     // 毒液滩持续 tick（2 秒）
constexpr float kPoisonPuddleRadius = 42.0f;    // 毒液滩伤害半径（世界单位）

// 保底残留毒素：毒滩/毒气团命中后，目标即使立刻离开区域也会继续跳伤，
// 避免区域技能因对方走出范围而完全落空。每次区域命中只刷新，不叠加。
constexpr int kPoisonLingerDurationTicks = 180; // 残留毒素持续时间（3 秒）
constexpr int kPoisonLingerIntervalTicks = 30;  // 跳伤间隔（0.5 秒，共 6 跳）
constexpr int kPoisonLingerDamageDivisor = 4;   // 每跳伤害 = 区域单次伤害 / 该值（总跳伤约等于一次区域伤害）

// 大招：毒气罐（Space）—— 抛物线投出，达到有限射程或撞到角色/地形/墙壁后爆炸，
// 原地形成持续 4 秒的毒物气团，每个目标结算一次伤害。
constexpr int kPoisonUltDamageFallback = 28;    // JSON 未配置时毒气罐/毒物气团伤害
constexpr float kPoisonJarSpeed = 500.0f;       // 毒气罐初速度（世界单位/秒）
constexpr float kPoisonJarGravity = 400.0f;     // 毒气罐重力加速度（世界单位/秒²）
constexpr float kPoisonJarRadius = 5.5f;        // 毒气罐碰撞半径（世界单位）
constexpr float kPoisonJarMaxDistance = 360.0f; // 毒气罐有限射程（世界单位）
constexpr float kPoisonJarSpinSpeed = 12.0f;    // 毒气罐飞行自旋角速度（rad/s）
constexpr float kPoisonCloudRadius = 58.0f;     // 毒物气团伤害半径（世界单位）
constexpr int kPoisonCloudLifeTicks = 300;      // 毒物气团持续 tick（5 秒）

// 通用碰撞参数。
constexpr float kPoisonSweepStep = 2.0f;        // 毒药罐投射物地形扫掠采样间距（世界单位）
constexpr float kPoisonOutOfBoundsMargin = 96.0f; // 无限射程射线飞出地图后的回收边距（世界单位）
constexpr int kPoisonWeaponClashSamples = 6;    // 手持武器碰撞采样点数量
constexpr float kPoisonProjectileMass = 0.1f;   // 武器挡弹解算的投射物质量
constexpr float kPoisonDropKnockback = 850.0f;  // 毒液滴直接命中沿飞行方向施加的冲量
constexpr float kPoisonRayKnockback = 1100.0f;  // 射线毒液直接命中沿弹道方向施加的冲量
constexpr float kPoisonJarKnockback = 1500.0f;  // 毒气罐命中角色时沿飞行方向施加的冲量

enum PoisonCollisionKind : uint8_t {
    POISON_COLLISION_NONE = 0,
    POISON_COLLISION_ACTOR = 1,
    POISON_COLLISION_TERRAIN = 2,
    POISON_COLLISION_WEAPON = 3,
};

struct PoisonCollision {
    uint8_t kind = POISON_COLLISION_NONE;
    int actorIndex = -1;
    float fraction = 1.0f;
    Vec2 point{};
    Vec2 normal{};
    float depth = 0.0f;
};

float PoisonDropProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return kPoisonDropProbabilityFallback;
}

int PoisonDropDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kPoisonDropDamageFallback;
}

int PoisonRayDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kPoisonRayDamageFallback;
}

int PoisonUltDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                : kPoisonUltDamageFallback;
}

Vec2 PoisonNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

// 瓶口位置：手心沿瓶身（枪管）方向越过武器长度一点；方向取武器二级摆角度，与手枪/AK47 一致。
Vec2 PoisonJarMuzzle(const Actor& actor, const StickSkeleton& skeleton, Vec2& outDirection) {
    Vec2 hand{};
    Vec2 handDir{};
    skill::SolveWeaponHandAim(actor, skeleton, hand, handDir);
    const Vec2 rawDirection{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    outDirection = PoisonNormalizeOr(rawDirection,
                               {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    const float muzzleLength = std::max(4.0f, actor.weaponTuning.length) + kPoisonJarMuzzleOffset;
    return hand + outDirection * muzzleLength;
}

// 扫掠圆 vs 静态圆：返回最早接触的进度、法向（从静态圆指向弹道圆心）和穿透深度。
bool PoisonSweptCircleVsCircle(Vec2 start, Vec2 end, float radius, Vec2 center, float centerRadius,
                         float& outFraction, Vec2& outNormal, float& outDepth, Vec2& outHitPos) {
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

// 扫掠圆 vs 一个角色的身体节点：返回最早接触、体表接触点与从弹道指向身体的法向。
bool FindPoisonActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end, float radius,
                        float& outFraction, Vec2& outPoint, Vec2& outNormal,
                        const StickBody* cachedBody = nullptr) {
    StickBody localBody{};
    if (cachedBody == nullptr) {
        BuildStickBody(world, actor, {0.0f, 0.0f}, localBody);
    }
    const StickBody& body = (cachedBody != nullptr) ? *cachedBody : localBody;
    const Vec2 segment = end - start;
    const float lenSq = LengthSq(segment);
    bool found = false;
    outFraction = 1.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        const float fraction =
            (lenSq > 1e-8f) ? Clamp(Dot(node.center - start, segment) / lenSq, 0.0f, 1.0f)
                            : 0.0f;
        if (found && fraction >= outFraction) {
            continue;
        }
        const Vec2 center = start + segment * fraction;
        const Vec2 delta = node.center - center;
        const float combinedRadius = radius + node.radius;
        const float distSq = LengthSq(delta);
        if (distSq >= combinedRadius * combinedRadius) {
            continue;
        }
        const float dist = std::sqrt(distSq);
        outFraction = fraction;
        outNormal = (dist > 1e-4f) ? (delta / dist) : Vec2{0.0f, 1.0f};
        outPoint = node.center - outNormal * node.radius;
        found = true;
    }
    return found;
}

// 扫掠圆 vs 地形：沿线段分步采样，返回首次接触的进度、圆心位置、接触法向。
bool FindPoisonTerrainHit(const World& world, Vec2 start, Vec2 end, float radius,
                          PoisonCollision& result) {
    float fraction = 1.0f;
    Vec2 point{};
    Vec2 normal{};
    float depth = 0.0f;
    if (!FindSweptTerrainHit(world, start, end, radius, TCOL_MASK_WEAPON_BOUNCE, kPoisonSweepStep,
                             true, fraction, point, normal, depth)) {
        return false;
    }
    result.kind = POISON_COLLISION_TERRAIN;
    result.fraction = fraction;
    result.point = point;
    result.normal = normal;
    result.depth = depth;
    return true;
}

// 扫掠圆 vs 其他角色手持武器：只考虑存活且武器在手的角色，返回最早接触。
bool FindPoisonWeaponHit(const World& world, const SkillEntity& entity, Vec2 start, Vec2 end,
                         PoisonCollision& result) {
    bool found = false;
    Vec2 heldPoints[MAX_ACTORS][kPoisonWeaponClashSamples];
    float heldRadii[MAX_ACTORS][kPoisonWeaponClashSamples];
    int heldCounts[MAX_ACTORS] = {};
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
        heldCounts[ownerIndex] = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, heldStart, heldEnd,
            kPoisonWeaponClashSamples, heldPoints[ownerIndex], heldRadii[ownerIndex], nullptr);
    }

    for (int ownerIndex = 0; ownerIndex < MAX_ACTORS; ++ownerIndex) {
        for (int sample = 0; sample < heldCounts[ownerIndex]; ++sample) {
            float fraction = 1.0f;
            Vec2 normal{};
            float depth = 0.0f;
            Vec2 hitPos{};
            if (!PoisonSweptCircleVsCircle(start, end, entity.radius, heldPoints[ownerIndex][sample],
                                     heldRadii[ownerIndex][sample], fraction, normal, depth,
                                     hitPos)) {
                continue;
            }
            if (found && (fraction > result.fraction ||
                          (fraction == result.fraction && depth <= result.depth))) {
                continue;
            }
            found = true;
            result.kind = POISON_COLLISION_WEAPON;
            result.actorIndex = ownerIndex;
            result.fraction = fraction;
            result.point = hitPos;
            result.normal = normal;
            result.depth = depth;
        }
    }
    return found;
}

// 毒药罐投射物综合碰撞：取角色 / 地形 / 手持武器中最早发生的接触。
PoisonCollision TracePoisonCollision(const World& world, const SkillEntity& entity, Vec2 start,
                                     Vec2 end, StickBodyCache* actorBodies = nullptr) {
    PoisonCollision collision{};
    const float sweepMinX = std::min(start.x, end.x) - entity.radius;
    const float sweepMaxX = std::max(start.x, end.x) + entity.radius;
    const float sweepMinY = std::min(start.y, end.y) - entity.radius;
    const float sweepMaxY = std::max(start.y, end.y) + entity.radius;
    for (int actorIndex = 0; actorIndex < MAX_ACTORS; ++actorIndex) {
        if (actorIndex == entity.ownerIndex) {
            continue;
        }
        const Actor& target = world.actors[actorIndex];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        const StickBody* cachedBody = nullptr;
        if (actorBodies != nullptr) {
            StickBodyCache& cache = actorBodies[actorIndex];
            RefreshStickBodyCacheCurrentPose(world, target, cache);
            if (cache.maxX < sweepMinX || cache.minX > sweepMaxX || cache.maxY < sweepMinY ||
                cache.minY > sweepMaxY) {
                continue;
            }
            cachedBody = &cache.body;
        }
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        if (FindPoisonActorHit(world, target, start, end, entity.radius, fraction, point,
                               normal, cachedBody) &&
            (collision.kind == POISON_COLLISION_NONE || fraction < collision.fraction)) {
            collision.kind = POISON_COLLISION_ACTOR;
            collision.actorIndex = actorIndex;
            collision.fraction = fraction;
            collision.point = point;
            collision.normal = normal;
        }
    }
    PoisonCollision candidate{};
    if (FindPoisonTerrainHit(world, start, end, entity.radius, candidate) &&
        (collision.kind == POISON_COLLISION_NONE || candidate.fraction < collision.fraction)) {
        collision = candidate;
    }
    candidate = PoisonCollision{};
    if (FindPoisonWeaponHit(world, entity, start, end, candidate) &&
        (collision.kind == POISON_COLLISION_NONE || candidate.fraction < collision.fraction)) {
        collision = candidate;
    }
    return collision;
}

// 圆形范围（毒液滩/毒物气团）vs 角色身体节点：返回重叠最深的体表接触点/法向。
bool FindPoisonCircleBodyOverlap(const World& world, const Actor& actor, Vec2 center, float radius,
                                 Vec2& outPoint, Vec2& outNormal,
                                 const StickBody* cachedBody = nullptr) {
    StickBody localBody{};
    if (cachedBody == nullptr) {
        BuildStickBody(world, actor, {0.0f, 0.0f}, localBody);
    }
    const StickBody& body = (cachedBody != nullptr) ? *cachedBody : localBody;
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

void InitializePoisonProjectile(SkillEntity& entity, int actorIndex, uint8_t kind, Vec2 origin,
                                Vec2 direction, float speed, float radius, int damage,
                                float knockback, int lifeTicks, float maxDistance) {
    entity.kind = kind;
    ConfigureSkillCollision(entity);
    entity.ownerIndex = static_cast<uint8_t>(actorIndex);
    entity.weaponKind = static_cast<uint8_t>(WeaponKind::PoisonJar);
    entity.spawnHitEffect = 1; // 命中写入 HitEvent，渲染层播放毒药罐专属打击特效
    entity.damage = damage;
    entity.knockback = knockback; // 直接命中/罐体命中沿飞行方向施加冲量
    entity.knockbackScale = 1.0f;
    entity.lifeTicks = lifeTicks;
    entity.maxDistance = maxDistance;
    entity.traveled = 0.0f;
    entity.pos = origin;
    entity.prevPos = origin;
    entity.origin = origin;
    entity.dir = direction;
    entity.vel = direction * speed;
    entity.angle = std::atan2(direction.y, direction.x);
    entity.prevAngle = entity.angle;
    entity.radius = radius;
}

void ApplyPoisonDirectDamage(World& world, SkillEntity& entity, int targetIndex, Vec2 point,
                             Vec2 normal) {
    if (targetIndex < 0 || targetIndex >= MAX_ACTORS) {
        return;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
    entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
    skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, point, normal,
                            entity.weaponKind, entity.spawnHitEffect != 0,
                            entity.isUltimate != 0);
    if (entity.knockback > 0.0f) {
        const Vec2 knockDir = PoisonNormalizeOr(entity.vel, PoisonNormalizeOr(entity.dir, normal));
        ApplyActorBodyImpulse(world, targetIndex,
                              knockDir * (entity.knockback * entity.knockbackScale), point,
                              BODY_TORSO, LIMB_NONE, 0, 0.5f, knockDir);
    }
}

// 射线毒液命中墙壁/地形后原地转化为毒液滩（复用同一技能实体槽位，不额外占用池）。
void ConvertRayToPuddle(SkillEntity& entity, Vec2 point) {
    entity.kind = SKILL_ENTITY_POISON_PUDDLE;
    ConfigureSkillCollision(entity);
    entity.phase = 0;
    entity.hitMask = 0;
    entity.ageTicks = 0; // 下一 tick 开始结算毒液滩，持续完整 2 秒
    entity.lifeTicks = kPoisonPuddleLifeTicks;
    entity.damage = kPoisonPuddleDamage;
    entity.knockback = 0.0f;
    entity.radius = kPoisonPuddleRadius;
    entity.pos = point;
    entity.prevPos = point;
    entity.origin = point;
    entity.vel = {};
    entity.traveled = 0.0f;
    entity.maxDistance = 0.0f;
    entity.angle = 0.0f;
    entity.prevAngle = 0.0f;
}

// 毒气罐达到射程/撞到障碍后原地转化为毒物气团（同样复用当前槽位）。
void ConvertJarToCloud(SkillEntity& entity, Vec2 point) {
    entity.kind = SKILL_ENTITY_POISON_CLOUD;
    ConfigureSkillCollision(entity);
    entity.phase = 0;
    entity.hitMask = 0;
    entity.ageTicks = 0; // 下一 tick 开始结算毒物气团，持续完整 4 秒
    entity.lifeTicks = kPoisonCloudLifeTicks;
    entity.knockback = 0.0f;
    entity.radius = kPoisonCloudRadius;
    entity.pos = point;
    entity.prevPos = point;
    entity.origin = point;
    entity.vel = {};
    entity.traveled = 0.0f;
    entity.maxDistance = 0.0f;
    entity.angularVel = 0.0f;
    entity.angle = 0.0f;
    entity.prevAngle = 0.0f;
}

// 毒液滩 / 毒物气团：同一连续接触每个目标只结算一次伤害；离开范围后清除掩码位，
// 再次进入范围可再次造成伤害。
void UpdatePoisonZone(World& world, SkillEntity& entity, StickBodyCache* actorBodies = nullptr) {
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        const StickBody* cachedBody = nullptr;
        if (actorBodies != nullptr) {
            StickBodyCache& cache = actorBodies[ti];
            RefreshStickBodyCacheCurrentPose(world, target, cache);
            if (entity.pos.x + entity.radius < cache.minX ||
                entity.pos.x - entity.radius > cache.maxX ||
                entity.pos.y + entity.radius < cache.minY ||
                entity.pos.y - entity.radius > cache.maxY) {
                entity.hitMask = static_cast<uint8_t>(
                    entity.hitMask & ~static_cast<uint8_t>(1u << ti));
                continue;
            }
            cachedBody = &cache.body;
        }
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        Vec2 point{};
        Vec2 normal{};
        if (!FindPoisonCircleBodyOverlap(world, target, entity.pos, entity.radius, point,
                                         normal, cachedBody)) {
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
        // 保底残留毒素：区域命中后刷新离场跳伤（不叠加，只取更强的一跳）。
        target.poisonLingerDamage = std::max(
            target.poisonLingerDamage, std::max(1, entity.damage / kPoisonLingerDamageDivisor));
        target.poisonLingerTicks = kPoisonLingerDurationTicks;
        target.poisonLingerOwner = entity.ownerIndex;
        target.poisonLingerUltimate = entity.isUltimate;
        if (target.poisonLingerTickTimer <= 0) {
            target.poisonLingerTickTimer = kPoisonLingerIntervalTicks;
        }
    }
    if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
        entity.active = 0;
    }
}

void UpdatePoisonProjectile(World& world, SkillEntity& entity, StickBodyCache* actorBodies = nullptr) {
    const bool drop = entity.kind == SKILL_ENTITY_POISON_DROP;
    const bool ray = entity.kind == SKILL_ENTITY_POISON_RAY;
    const bool jar = entity.kind == SKILL_ENTITY_POISON_JAR;
    if (drop) {
        entity.vel.y -= kPoisonDropGravity * DT;
    } else if (jar) {
        entity.vel.y -= kPoisonJarGravity * DT;
    }

    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;
    const PoisonCollision collision = TracePoisonCollision(world, entity, start, end, actorBodies);
    if (collision.kind != POISON_COLLISION_NONE) {
        entity.pos = start + (end - start) * collision.fraction;
        if (ray) {
            // 射线毒液碰到任何实体（角色/手持武器/地形）都在接触点原地化作毒液滩；
            // 命中角色仍先结算直接伤害与冲击，命中武器仍给武器反作用。
            if (collision.kind == POISON_COLLISION_ACTOR) {
                ApplyPoisonDirectDamage(world, entity, collision.actorIndex, collision.point,
                                        collision.normal);
            } else if (collision.kind == POISON_COLLISION_WEAPON &&
                       collision.actorIndex >= 0 && collision.actorIndex < MAX_ACTORS) {
                Vec2 posCopy = entity.pos;
                Vec2 velCopy = entity.vel;
                (void)ResolveWeaponVsCircleEntity(world, collision.actorIndex, posCopy,
                                                  entity.radius, velCopy, kPoisonProjectileMass);
            }
            ConvertRayToPuddle(entity, collision.point);
            return;
        }
        if (jar) {
            if (collision.kind == POISON_COLLISION_ACTOR && entity.knockback > 0.0f &&
                collision.actorIndex >= 0 && collision.actorIndex < MAX_ACTORS) {
                const Vec2 knockDir =
                    PoisonNormalizeOr(entity.vel, PoisonNormalizeOr(entity.dir, collision.normal));
                ApplyActorBodyImpulse(world, collision.actorIndex,
                                      knockDir * (entity.knockback * entity.knockbackScale),
                                      collision.point, BODY_TORSO, LIMB_NONE, 0, 0.5f, knockDir);
            }
            ConvertJarToCloud(entity, collision.point); // 毒气罐撞到障碍立刻炸成毒物气团
            return;
        }
        if (collision.kind == POISON_COLLISION_ACTOR) {
            ApplyPoisonDirectDamage(world, entity, collision.actorIndex, collision.point,
                                    collision.normal);
        } else if (collision.kind == POISON_COLLISION_WEAPON && collision.actorIndex >= 0 &&
                   collision.actorIndex < MAX_ACTORS) {
            Vec2 posCopy = entity.pos;
            Vec2 velCopy = entity.vel;
            (void)ResolveWeaponVsCircleEntity(world, collision.actorIndex, posCopy, entity.radius,
                                              velCopy, kPoisonProjectileMass);
        }
        entity.active = 0;
        return;
    }

    entity.pos = end;
    entity.traveled += Length(end - start);
    if (jar) {
        entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);
        if (entity.traveled >= entity.maxDistance) {
            ConvertJarToCloud(entity, entity.pos); // 飞满有限射程后原地炸开
        }
        return;
    }
    if (drop) {
        if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
            entity.active = 0;
        }
        return;
    }
    if (ray) {
        // 无限射程：不设距离/时间上限，仅在从地图顶部飞出足够远后回收，避免永久占槽。
        const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
        const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
        if (entity.pos.x < -kPoisonOutOfBoundsMargin ||
            entity.pos.x > worldW + kPoisonOutOfBoundsMargin ||
            entity.pos.y < -kPoisonOutOfBoundsMargin ||
            entity.pos.y > worldH + kPoisonOutOfBoundsMargin) {
            entity.active = 0;
        }
    }
}

} // namespace

namespace skill {

bool ActivatePoisonJarSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = PoisonJarMuzzle(actor, skeleton, direction);
    const float roll = static_cast<float>(NextRandom(world.rngState) % 100u); // 确定性 0..99
    if (roll < PoisonDropProbability(actor)) {
        // 70%：抛物线毒液滴，直接命中造成一次伤害。
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            return false;
        }
        InitializePoisonProjectile(*entity, actorIndex, SKILL_ENTITY_POISON_DROP, origin,
                                   direction, kPoisonDropSpeed, kPoisonDropRadius,
                                   PoisonDropDamage(actor), kPoisonDropKnockback,
                                   kPoisonDropLifeTicks, 0.0f);
        return true;
    }

    // 30%：射线毒液，无限射程；碰到墙壁/地形后化作毒液滩。
    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    InitializePoisonProjectile(*entity, actorIndex, SKILL_ENTITY_POISON_RAY, origin, direction,
                               kPoisonRaySpeed, kPoisonRayRadius, PoisonRayDamage(actor),
                               kPoisonRayKnockback, 0, 0.0f);
    return true;
}

bool ActivatePoisonJarUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = PoisonJarMuzzle(actor, skeleton, direction);
    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    InitializePoisonProjectile(*entity, actorIndex, SKILL_ENTITY_POISON_JAR, origin, direction,
                               kPoisonJarSpeed, kPoisonJarRadius, PoisonUltDamage(actor),
                               kPoisonJarKnockback, 0, kPoisonJarMaxDistance);
    entity->isUltimate = 1; // 毒气罐大招：罐体/气团/残留毒素致命击杀都会断头
    entity->angularVel = kPoisonJarSpinSpeed; // 飞行中的玻璃罐轻微翻滚
    return true;
}

void UpdatePoisonJarSkillEntity(World& world, int entityIndex, StickBodyCache* actorBodies) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    if (entity.kind == SKILL_ENTITY_POISON_PUDDLE || entity.kind == SKILL_ENTITY_POISON_CLOUD) {
        UpdatePoisonZone(world, entity, actorBodies);
        return;
    }
    if (entity.kind == SKILL_ENTITY_POISON_DROP || entity.kind == SKILL_ENTITY_POISON_RAY ||
        entity.kind == SKILL_ENTITY_POISON_JAR) {
        UpdatePoisonProjectile(world, entity, actorBodies);
    }
}

void UpdatePoisonLinger(World& world, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        actor.poisonLingerTicks = 0;
        actor.poisonLingerDamage = 0;
        actor.poisonLingerOwner = 0xFF;
        actor.poisonLingerUltimate = 0;
        return;
    }
    if (actor.poisonLingerTicks <= 0) {
        return;
    }
    // 先走跳伤计时，再递减总时长：最后一跳与持续时间结束在同一 tick 结算。
    if (actor.poisonLingerTickTimer > 0) {
        --actor.poisonLingerTickTimer;
    }
    if (actor.poisonLingerTickTimer == 0) {
        actor.poisonLingerTickTimer = kPoisonLingerIntervalTicks;
        if (actor.poisonLingerOwner < MAX_ACTORS && actor.poisonLingerDamage > 0) {
            ApplySkillDamage(world, actor.poisonLingerOwner, actorIndex,
                             actor.poisonLingerDamage, actor.pos, Vec2{0.0f, 1.0f},
                             static_cast<uint8_t>(WeaponKind::PoisonJar), false,
                             actor.poisonLingerUltimate != 0);
        }
    }
    --actor.poisonLingerTicks;
    if (actor.poisonLingerTicks <= 0) {
        actor.poisonLingerDamage = 0;
        actor.poisonLingerOwner = 0xFF;
        actor.poisonLingerUltimate = 0;
    }
}

} // namespace skill

} // namespace sf
