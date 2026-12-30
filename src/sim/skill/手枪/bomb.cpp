#include <algorithm>
#include <cmath>
#include <cstdint>

#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/world.h"

namespace sf {

namespace {

// 炸弹技能参数（世界单位、tick、rad）。
constexpr uint32_t kBombRollRange = 100u;           // 概率随机数取模范围（0..99）
constexpr float kBombWeaponLengthMin = 4.0f;         // 武器长度下限（世界单位）
constexpr float kBombMuzzleOffsetRatio = 0.55f;      // 出手点沿瞄准方向越过武器长度的比例
constexpr float kBombSweepStep = 2.0f;               // 炸弹地形扫掠采样间距（世界单位）
constexpr float kBombCollisionSkin = 0.2f;           // 碰撞分离额外间隙（世界单位）
constexpr int kBombWeaponClashSamples = 6;           // 手持武器格挡检测采样点数
constexpr float kBombGroundFriction = 0.14f;         // 炸弹撞地/反弹后的切向速度衰减比例

// 小技能概率与数值回退（JSON 未配置时使用）。
constexpr float kBombThrowProbabilityFallback = 50.0f; // 小技能炸弹分支概率（百分比）
constexpr int kBombThrowDamageFallback = 20;           // 小技能炸弹伤害
constexpr int kBombSparkDamageFallback = 17;           // 小技能火花爆炸伤害
constexpr int kBombUltDamageFallback = 20;             // 大招每颗炸弹伤害

// 小技能 1 / 大招：可碰撞的实体炸弹。
constexpr float kBombThrowSpeed = 520.0f;             // 炸弹抛出初速度（世界单位/秒）
constexpr float kBombThrowGravity = 520.0f;           // 炸弹抛物重力加速度（世界单位/秒²）
constexpr float kBombThrowRadius = 9.0f;              // 炸弹碰撞/视觉半径（世界单位）
constexpr int kBombFuseTicks = 3 * TICK_RATE;         // 引线时长 3 秒（180 tick）
constexpr float kBombThrowRestitution = 0.42f;        // 炸弹撞地形/实体反弹恢复系数（0..1）
constexpr float kBombThrowSpinSpeed = 7.0f;           // 炸弹飞行自旋角速度（rad/s）
constexpr float kBombThrowKnockback = 1120.0f;        // 小技能炸弹爆炸击退冲量
constexpr float kBombThrowMass = 1.4f;                // 被手持武器格挡时的等效质量
constexpr float kBombExplosionRadius = 48.0f;         // 炸弹爆炸伤害半径（世界单位）
constexpr int kBombExplosionLifeTicks = 18;           // 爆炸视觉效果持续 tick（约 0.30 秒）

// 小技能 2：飞行一段距离后爆炸的火花（无视地形）。
constexpr float kBombSparkSpeed = 760.0f;             // 火花飞行速度（世界单位/秒）
constexpr float kBombSparkRadius = 4.5f;              // 火花碰撞/视觉半径（世界单位）
constexpr float kBombSparkDistance = 260.0f;          // 火花飞行距离（世界单位）
constexpr int kBombSparkSafetyTicks = 240;            // 火花安全存活上限（tick）
constexpr float kBombSparkKnockback = 920.0f;         // 火花撞击/爆炸击退冲量
constexpr float kBombSparkMass = 0.5f;                // 火花等效质量
constexpr float kBombSparkExplosionRadius = 46.0f;    // 火花爆炸伤害半径（世界单位）

// 大招：一次抛出三颗炸弹，略微扇形展开并沿横向错开。
constexpr int kBombUltCount = 3;                      // 大招炸弹数量
constexpr float kBombUltSpreadAngle = 0.20f;          // 相邻炸弹方向夹角（rad，约 11.5°）
constexpr float kBombUltLaneSpacing = 10.0f;          // 三条轨道的横向初始间距（世界单位）
constexpr float kBombUltKnockback = 1420.0f;          // 大招每颗炸弹爆炸击退冲量

enum BombCollisionKind : uint8_t {
    BOMB_COLLISION_NONE = 0,
    BOMB_COLLISION_ACTOR = 1,
    BOMB_COLLISION_TERRAIN = 2,
    BOMB_COLLISION_WEAPON = 3,
    BOMB_COLLISION_SKILL_ENTITY = 4,
};

struct BombCollision {
    uint8_t kind = BOMB_COLLISION_NONE;
    int index = -1;
    float fraction = 1.0f;
    Vec2 point{};   // 炸弹圆心接触位置（地形/技能实体为分离前圆心）
    Vec2 normal{};  // 从被撞目标指向炸弹（反射用）
    float depth = 0.0f;
};

float BombThrowProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return kBombThrowProbabilityFallback;
}

int BombThrowDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kBombThrowDamageFallback;
}

int BombSparkDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kBombSparkDamageFallback;
}

int BombUltDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                : kBombUltDamageFallback;
}

Vec2 BombNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

// 出手点：持武器手手心沿枪身方向越过武器长度一点；方向取武器二级摆角度，
// 与手枪 / 毒药罐等手枪类武器一致。
Vec2 BombMuzzle(const Actor& actor, const StickSkeleton& skeleton, Vec2& outDirection) {
    Vec2 hand{};
    Vec2 handDir{};
    skill::SolveWeaponHandAim(actor, skeleton, hand, handDir);
    const Vec2 rawDirection{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    outDirection = BombNormalizeOr(rawDirection,
                                   {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    const float length = std::max(kBombWeaponLengthMin, actor.weaponTuning.length);
    return hand + outDirection * (length * kBombMuzzleOffsetRatio);
}

// 扫掠圆 vs 静态圆：返回首次接触的进度、从静态圆指向弹体圆心的法向与穿透深度。
bool BombSweptCircleVsCircle(Vec2 start, Vec2 end, float radius, Vec2 center,
                             float centerRadius, float& outFraction, Vec2& outNormal,
                             float& outDepth, Vec2& outHitCenter) {
    const Vec2 motion = end - start;
    const Vec2 offset = start - center;
    const float sumRadius = radius + centerRadius;
    const float a = LengthSq(motion);
    const float c = LengthSq(offset) - sumRadius * sumRadius;
    if (c <= 0.0f) {
        outFraction = 0.0f;
        outDepth = sumRadius - Length(offset);
        outHitCenter = start;
        outNormal = (LengthSq(offset) > 1e-8f) ? Normalize(offset)
                                                : Vec2{0.0f, 1.0f};
        return true;
    }
    if (a <= 1e-10f) {
        return false;
    }
    const float b = Dot(offset, motion);
    if (b >= 0.0f) {
        return false; // 正在远离静态圆
    }
    const float disc = b * b - a * c;
    if (disc < 0.0f) {
        return false;
    }
    const float t = (-b - std::sqrt(disc)) / a;
    if (t < 0.0f || t > 1.0f) {
        return false;
    }
    const Vec2 hit = start + motion * t;
    const Vec2 delta = hit - center;
    const float dist = Length(delta);
    outFraction = t;
    outNormal = (dist > 1e-4f) ? (delta / dist) : (-motion / std::sqrt(a));
    outDepth = sumRadius - dist;
    outHitCenter = hit;
    return true;
}

// 扫掠炸弹 vs 一个角色身体节点：返回首次接触、炸弹圆心接触位置与从身体指向炸弹的法向。
bool FindBombActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end, float radius,
                      const StickBody* cachedBody, float& outFraction, Vec2& outPoint,
                      Vec2& outNormal) {
    StickBody localBody{};
    if (cachedBody == nullptr) {
        BuildStickBody(world, actor, {0.0f, 0.0f}, localBody);
    }
    const StickBody& body = (cachedBody != nullptr) ? *cachedBody : localBody;
    bool found = false;
    float bestFraction = 1.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        float fraction = 1.0f;
        Vec2 normal{};
        float depth = 0.0f;
        Vec2 hitCenter{};
        if (!BombSweptCircleVsCircle(start, end, radius, node.center, node.radius, fraction,
                                     normal, depth, hitCenter)) {
            continue;
        }
        if (found && fraction >= bestFraction) {
            continue;
        }
        found = true;
        bestFraction = fraction;
        outFraction = fraction;
        outPoint = hitCenter;
        outNormal = normal;
    }
    return found;
}

// 扫掠炸弹 vs 其他角色手持武器：返回最早接触。
bool FindBombHeldWeaponHit(const World& world, const SkillEntity& entity, Vec2 start, Vec2 end,
                           BombCollision& result) {
    bool found = false;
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
        Vec2 heldPoints[kBombWeaponClashSamples];
        float heldRadii[kBombWeaponClashSamples];
        const int heldCount = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, heldStart, heldEnd,
            kBombWeaponClashSamples, heldPoints, heldRadii, nullptr);
        for (int sample = 0; sample < heldCount; ++sample) {
            float fraction = 1.0f;
            Vec2 normal{};
            float depth = 0.0f;
            Vec2 hitCenter{};
            if (!BombSweptCircleVsCircle(start, end, entity.radius, heldPoints[sample],
                                         heldRadii[sample], fraction, normal, depth,
                                         hitCenter)) {
                continue;
            }
            if (found && fraction >= result.fraction) {
                continue;
            }
            found = true;
            result.kind = BOMB_COLLISION_WEAPON;
            result.index = ownerIndex;
            result.fraction = fraction;
            result.point = hitCenter;
            result.normal = normal;
            result.depth = depth;
        }
    }
    return found;
}

// 炸弹综合碰撞：取角色 / 地形 / 手持武器 / 技能实体中最早发生的接触。
BombCollision TraceBombCollision(const World& world, const SkillEntity& entity, int selfIndex,
                                 Vec2 start, Vec2 end, StickBodyCache* actorBodies = nullptr) {
    BombCollision collision{};

    // 1) 角色（存活敌人）：碰到即由调用方引爆。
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
            cachedBody = &cache.body;
        }
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        if (FindBombActorHit(world, target, start, end, entity.radius, cachedBody, fraction,
                             point, normal) &&
            (collision.kind == BOMB_COLLISION_NONE || fraction < collision.fraction)) {
            collision.kind = BOMB_COLLISION_ACTOR;
            collision.index = actorIndex;
            collision.fraction = fraction;
            collision.point = point;
            collision.normal = normal;
        }
    }

    // 2) 地形：炸弹碰到地面/墙体会反弹，不会因撞地形而消失。
    float terrainFraction = 1.0f;
    Vec2 terrainPoint{};
    Vec2 terrainNormal{};
    float terrainDepth = 0.0f;
    if (FindSweptTerrainHit(world, start, end, entity.radius, TCOL_MASK_WEAPON_BOUNCE_ALL,
                            kBombSweepStep, true, terrainFraction, terrainPoint, terrainNormal,
                            terrainDepth) &&
        (collision.kind == BOMB_COLLISION_NONE || terrainFraction < collision.fraction)) {
        collision.kind = BOMB_COLLISION_TERRAIN;
        collision.index = -1;
        collision.fraction = terrainFraction;
        collision.point = terrainPoint;
        collision.normal = terrainNormal;
        collision.depth = terrainDepth;
    }

    // 3) 其他角色手持武器。
    BombCollision candidate{};
    if (FindBombHeldWeaponHit(world, entity, start, end, candidate) &&
        (collision.kind == BOMB_COLLISION_NONE || candidate.fraction < collision.fraction)) {
        collision = candidate;
    }

    // 4) 其他技能实体：查询全部碰撞层，按圆形近似反弹；盾牌光圈通过 SCF_RING_BOUNCE 弹开炸弹。
    SkillEntityHit skillHit{};
    const uint16_t queryMask = (entity.collisionMask != 0) ? entity.collisionMask : 0xFFFFu;
    if (QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, entity.radius,
                            queryMask, SSQ_CIRCLE_OR_SPIN, false, skillHit) &&
        (collision.kind == BOMB_COLLISION_NONE || skillHit.fraction < collision.fraction)) {
        collision.kind = BOMB_COLLISION_SKILL_ENTITY;
        collision.index = skillHit.entityIndex;
        collision.fraction = skillHit.fraction;
        collision.point = start + (end - start) * skillHit.fraction;
        collision.normal = skillHit.normal;
        collision.depth = skillHit.depth;
    }
    return collision;
}

// 圆形爆炸范围 vs 角色身体节点：返回重叠最深的体表接触点与从爆炸中心指向身体的法向。
bool FindBombExplosionOverlap(const World& world, const Actor& actor, Vec2 center, float radius,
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

// 爆炸结算：对范围内所有存活敌人造成伤害与击退，随后把当前槽位转为带颜色的短暂爆炸视觉实体。
void DetonateBomb(World& world, SkillEntity& entity, Vec2 center, StickBodyCache* actorBodies) {
    const float blastRadius =
        std::max(12.0f, entity.bladeRadius > 0.0f ? entity.bladeRadius : kBombExplosionRadius);
    for (int targetIndex = 0; targetIndex < MAX_ACTORS; ++targetIndex) {
        if (targetIndex == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[targetIndex];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        const StickBody* cachedBody = nullptr;
        if (actorBodies != nullptr) {
            RefreshStickBodyCacheCurrentPose(world, target, actorBodies[targetIndex]);
            cachedBody = &actorBodies[targetIndex].body;
        }
        Vec2 point{};
        Vec2 normal{};
        if (!FindBombExplosionOverlap(world, target, center, blastRadius, point, normal,
                                      cachedBody)) {
            continue;
        }
        skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, point,
                                normal, entity.weaponKind, entity.spawnHitEffect != 0,
                                entity.isUltimate != 0);
        if (entity.knockback > 0.0f) {
            ApplyActorBodyImpulse(world, targetIndex,
                                  normal * (entity.knockback * entity.knockbackScale), point,
                                  BODY_TORSO, LIMB_NONE, 0, 0.5f, normal);
        }
    }

    // 复用当前槽位转换为爆炸视觉实体，不额外占用技能实体池；大招保留 isUltimate 供渲染取持有者颜色。
    const uint8_t ownerIndex = entity.ownerIndex;
    const uint8_t weaponKind = entity.weaponKind;
    const uint8_t ultimate = entity.isUltimate;
    entity = SkillEntity{};
    entity.active = 1;
    entity.kind = SKILL_ENTITY_BOMB_EXPLOSION;
    ConfigureSkillCollision(entity);
    entity.ownerIndex = ownerIndex;
    entity.weaponKind = weaponKind;
    entity.isUltimate = ultimate;
    entity.lifeTicks = kBombExplosionLifeTicks;
    entity.pos = center;
    entity.prevPos = center;
    entity.origin = center;
    entity.dir = {1.0f, 0.0f};
    entity.radius = blastRadius;
    entity.bladeRadius = blastRadius;
    entity.spawnTick = world.tick;
}

// 初始化一颗可碰撞的炸弹实体（小技能与大招共用）。
void InitializeBombEntity(const World& world, SkillEntity& entity, int actorIndex, Vec2 origin,
                          Vec2 dir, int damage, float knockback, bool ultimate) {
    entity.kind = SKILL_ENTITY_BOMB;
    ConfigureSkillCollision(entity);
    entity.ownerIndex = static_cast<uint8_t>(actorIndex);
    entity.weaponKind = static_cast<uint8_t>(WeaponKind::Bomb);
    entity.isUltimate = ultimate ? 1 : 0;
    entity.spawnHitEffect = 1; // 命中写入 HitEvent，渲染层播放复用血丝特效
    entity.hitMask = 0;
    entity.damage = damage;
    entity.knockback = knockback;
    entity.knockbackScale = 1.0f;
    entity.knockMass = kBombThrowMass;
    entity.restitution = kBombThrowRestitution;
    entity.lifeTicks = kBombFuseTicks;
    entity.pos = origin;
    entity.prevPos = origin;
    entity.origin = origin;
    entity.dir = dir;
    entity.vel = dir * kBombThrowSpeed;
    entity.angle = std::atan2(dir.y, dir.x);
    entity.prevAngle = entity.angle;
    entity.angularVel = kBombThrowSpinSpeed;
    entity.radius = kBombThrowRadius;
    entity.bladeRadius = kBombExplosionRadius;
    entity.traveled = 0.0f;
    entity.maxDistance = 0.0f;
    entity.spawnTick = world.tick;
}

// 初始化一枚飞行一段距离后爆炸的火花实体（小技能 2）。
void InitializeBombSpark(const World& world, SkillEntity& entity, int actorIndex, Vec2 origin,
                         Vec2 dir, int damage) {
    entity.kind = SKILL_ENTITY_BOMB_SPARK;
    ConfigureSkillCollision(entity);
    entity.ownerIndex = static_cast<uint8_t>(actorIndex);
    entity.weaponKind = static_cast<uint8_t>(WeaponKind::Bomb);
    entity.isUltimate = 0;
    entity.spawnHitEffect = 1; // 命中写入 HitEvent，渲染层播放复用血丝特效
    entity.hitMask = 0;
    entity.damage = damage;
    entity.knockback = kBombSparkKnockback;
    entity.knockbackScale = 1.0f;
    entity.knockMass = kBombSparkMass;
    entity.restitution = 0.0f;
    entity.lifeTicks = kBombSparkSafetyTicks;
    entity.pos = origin;
    entity.prevPos = origin;
    entity.origin = origin;
    entity.dir = dir;
    entity.vel = dir * kBombSparkSpeed;
    entity.angle = std::atan2(dir.y, dir.x);
    entity.prevAngle = entity.angle;
    entity.angularVel = 0.0f;
    entity.radius = kBombSparkRadius;
    entity.bladeRadius = kBombSparkExplosionRadius;
    entity.traveled = 0.0f;
    entity.maxDistance = kBombSparkDistance;
    entity.spawnTick = world.tick;
}

void UpdateBombProjectile(World& world, SkillEntity& entity, int selfIndex,
                          StickBodyCache* actorBodies) {
    const float radius = std::max(4.0f, entity.radius);
    entity.vel.y -= kBombThrowGravity * DT;
    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;
    const BombCollision collision = TraceBombCollision(world, entity, selfIndex, start, end,
                                                       actorBodies);
    if (collision.kind == BOMB_COLLISION_ACTOR) {
        // 碰到人：在首次接触位置立刻爆炸并结算范围伤害。
        const Vec2 center = start + (end - start) * collision.fraction;
        DetonateBomb(world, entity, center, actorBodies);
        return;
    }

    const float rest = Clamp(entity.restitution, 0.0f, 0.95f);
    if (collision.kind == BOMB_COLLISION_TERRAIN) {
        const Vec2 normal = BombNormalizeOr(collision.normal, Vec2{0.0f, 1.0f});
        entity.pos = collision.point + normal * (collision.depth + kBombCollisionSkin);
        const float vn = Dot(entity.vel, normal);
        if (vn < 0.0f) {
            if (-vn < 28.0f) {
                entity.vel -= normal * vn; // 低速落地时直接消除法向速度，避免贴地抖动
            } else {
                entity.vel -= normal * ((1.0f + rest) * vn);
            }
            const Vec2 tangent = entity.vel - normal * Dot(entity.vel, normal);
            entity.vel -= tangent * kBombGroundFriction;
            entity.angularVel *= 0.85f;
            ++entity.bounceCount;
        }
    } else if (collision.kind == BOMB_COLLISION_WEAPON &&
               collision.index >= 0 && collision.index < MAX_ACTORS) {
        // 手持武器格挡：交给通用武器-圆形实体碰撞，炸弹获得反弹、武器获得反作用。
        const Vec2 motion = end - start;
        Vec2 posCopy = collision.point + motion * 0.02f;
        Vec2 velCopy = entity.vel;
        if (ResolveWeaponVsCircleEntity(world, collision.index, posCopy, radius, velCopy,
                                        kBombThrowMass)) {
            entity.pos = posCopy;
            entity.vel = velCopy;
            ++entity.bounceCount;
        } else {
            const Vec2 normal = BombNormalizeOr(collision.normal, Vec2{0.0f, 1.0f});
            entity.pos = collision.point + normal * kBombCollisionSkin;
            const float vn = Dot(entity.vel, normal);
            if (vn < 0.0f) {
                entity.vel -= normal * ((1.0f + rest) * vn);
                ++entity.bounceCount;
            }
        }
    } else if (collision.kind == BOMB_COLLISION_SKILL_ENTITY) {
        // 与其他技能实体碰撞反弹；不改变目标实体状态。
        const Vec2 normal = BombNormalizeOr(collision.normal, Vec2{0.0f, 1.0f});
        entity.pos = collision.point + normal * (collision.depth + kBombCollisionSkin);
        const float vn = Dot(entity.vel, normal);
        if (vn < 0.0f) {
            entity.vel -= normal * ((1.0f + rest) * vn);
            ++entity.bounceCount;
        }
    } else {
        entity.pos = end;
    }

    entity.traveled += Length(entity.pos - start);
    entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);

    // 引线烧完（3 秒）后在当前位置爆炸。
    if (entity.ageTicks >= entity.lifeTicks) {
        DetonateBomb(world, entity, entity.pos, actorBodies);
    }
}

void UpdateBombSpark(World& world, SkillEntity& entity) {
    // 火花直线飞行，无视地形与阻挡；飞满固定距离或到达安全时限后爆炸。
    const Vec2 start = entity.pos;
    const Vec2 step = entity.vel * DT;
    const Vec2 end = start + step;
    entity.pos = end;
    entity.traveled += Length(step);
    entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);

    // 飞行途中被火花直接撞到的角色也会受伤并受到击退；每个目标每颗火花只结算一次，
    // 之后火花继续向前飞行并照常在终点爆炸。
    const float radius = std::max(2.0f, entity.radius);
    for (int targetIndex = 0; targetIndex < MAX_ACTORS; ++targetIndex) {
        if (targetIndex == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[targetIndex];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
        if ((entity.hitMask & bit) != 0) {
            continue;
        }
        float fraction = 1.0f;
        Vec2 hitCenter{};
        Vec2 normalFromBody{};
        if (!FindBombActorHit(world, target, start, end, radius, nullptr, fraction, hitCenter,
                              normalFromBody)) {
            continue;
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        const Vec2 hitNormal = BombNormalizeOr(-normalFromBody, entity.dir); // 从火花指向身体
        const Vec2 hitPoint = hitCenter - normalFromBody * radius;           // 身体表面接触点
        skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, hitPoint,
                                hitNormal, entity.weaponKind, entity.spawnHitEffect != 0,
                                entity.isUltimate != 0);
        if (entity.knockback > 0.0f) {
            ApplyActorBodyImpulse(world, targetIndex,
                                  hitNormal * (entity.knockback * entity.knockbackScale),
                                  hitPoint, BODY_TORSO, LIMB_NONE, 0, 0.5f, hitNormal);
        }
    }

    if (entity.traveled >= entity.maxDistance ||
        (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks)) {
        DetonateBomb(world, entity, entity.pos, nullptr);
    }
}

} // namespace

namespace skill {

bool ActivateBombSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = BombMuzzle(actor, skeleton, direction);
    const float roll = static_cast<float>(NextRandom(world.rngState) % kBombRollRange);
    const bool throwBomb = roll < BombThrowProbability(actor);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    if (throwBomb) {
        // 50%：丢出一颗独立炸弹（不扔出手持炸弹），碰到人或 3 秒后爆炸，伤害 15。
        InitializeBombEntity(world, *entity, actorIndex, origin, direction,
                             BombThrowDamage(actor), kBombThrowKnockback, false);
    } else {
        // 50%：丢出一颗火花，无视地形飞行一段距离后爆炸，伤害 13。
        InitializeBombSpark(world, *entity, actorIndex, origin, direction,
                            BombSparkDamage(actor));
    }
    return true;
}

bool ActivateBombUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 base{};
    const Vec2 origin = BombMuzzle(actor, skeleton, base);
    const Vec2 side{-base.y, base.x};
    const int damage = BombUltDamage(actor);
    const float baseAngle = std::atan2(base.y, base.x);

    SkillEntity* spawned[kBombUltCount] = {};
    for (int i = 0; i < kBombUltCount; ++i) {
        spawned[i] = SpawnSkillEntity(world);
        if (spawned[i] == nullptr) {
            for (int j = 0; j < i; ++j) {
                spawned[j]->active = 0;
            }
            return false;
        }
    }
    for (int i = 0; i < kBombUltCount; ++i) {
        // 三颗炸弹略微扇形展开并横向错开，各自独立碰撞/引信；手持炸弹仍留在手中。
        const float lane = static_cast<float>(i - 1);
        const float angle = baseAngle + lane * kBombUltSpreadAngle;
        const Vec2 dir{std::cos(angle), std::sin(angle)};
        const Vec2 spawnPos = origin + side * (lane * kBombUltLaneSpacing);
        InitializeBombEntity(world, *spawned[i], actorIndex, spawnPos, dir, damage,
                             kBombUltKnockback, true);
    }
    return true;
}

void UpdateBombSkillEntity(World& world, int entityIndex, StickBodyCache* actorBodies) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    if (entity.kind == SKILL_ENTITY_BOMB) {
        UpdateBombProjectile(world, entity, entityIndex, actorBodies);
    } else if (entity.kind == SKILL_ENTITY_BOMB_SPARK) {
        UpdateBombSpark(world, entity);
    } else if (entity.kind == SKILL_ENTITY_BOMB_EXPLOSION) {
        if (entity.ageTicks >= entity.lifeTicks) {
            entity.active = 0;
        }
    }
}

} // namespace skill

} // namespace sf
