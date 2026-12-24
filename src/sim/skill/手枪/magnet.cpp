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

// U型磁铁技能参数（世界单位、tick、rad）。
// 通用：
constexpr float kMagnetMuzzleOffset = 2.0f;    // 发射点越过武器前端长度的距离
constexpr float kMagnetWeaponLengthMin = 4.0f; // 武器长度下限
constexpr uint32_t kMagnetRollRange = 100u;    // 概率随机数取模范围（0..99）
constexpr uint16_t kMagnetAllSkillLayers = 0xFFFFu; // 反弹光球与“所有实体”碰撞时查询的全部层
constexpr int kMagnetWeaponClashSamples = 6;   // 手持武器格挡检测采样点数

// 数值回退（JSON 未配置时使用）：
constexpr float kMagnetOrbProbabilityFallback = 60.0f; // 双光球分支概率（%）
constexpr int kMagnetBounceDamageFallback = 13;        // 第一颗反弹光球伤害
constexpr int kMagnetHomingDamageFallback = 11;        // 第二颗追踪光球伤害
constexpr int kMagnetFieldDamageFallback = 16;         // 磁感线流伤害
constexpr int kMagnetUltDamageFallback = 15;           // 大招追踪光球单颗伤害

// 小技能1（60%）：两颗小光球，都有击退：
// 第一颗：持有者颜色，极小抛物线，考虑地形与实体碰撞反弹，有限射程。
constexpr float kMagnetBounceSpeed = 620.0f;            // 反弹光球初速度
constexpr float kMagnetBounceGravity = 170.0f;          // 极小抛物线重力加速度
constexpr float kMagnetBounceRadius = 7.0f;             // 反弹光球碰撞/视觉半径
constexpr float kMagnetBounceMaxDistance = 420.0f;      // 有限射程
constexpr float kMagnetBounceRestitution = 0.72f;       // 地形/角色/实体反弹恢复系数
constexpr int kMagnetBounceMaxLifeTicks = 600;          // 安全存活上限（10 秒）
constexpr float kMagnetBounceKnockback = 420.0f;        // 命中击退冲量
constexpr float kMagnetBounceMass = 0.5f;               // 撞手持武器时的等效质量
constexpr float kMagnetBounceSkin = 0.35f;              // 反弹分离额外间隙
constexpr float kMagnetTerrainSweepStep = 2.0f;         // 地形扫掠采样间距
constexpr float kMagnetWeaponPushSkin = 1.0f;           // 被武器格挡时压入深度

// 小技能1第二颗 / 大招：持有者（反）颜色追踪光球，无视地形与实体。
constexpr float kMagnetHomingSpeed = 560.0f;             // 追踪光球飞行速度
constexpr float kMagnetHomingRadius = 6.5f;              // 追踪光球碰撞/视觉半径
constexpr float kMagnetHomingMaxDistance = 1200.0f;      // 较长射程（超出地图或射程后消散）
constexpr float kMagnetHomingTurnRate = 1.2f;            // 一定程度上追踪：最大转向角速度（rad/s）
constexpr float kMagnetHomingKnockback = 460.0f;         // 小技能第二颗命中击退冲量
constexpr int kMagnetHomingMaxLifeTicks = 360;           // 安全存活上限（6 秒）
constexpr float kMagnetHomingOutOfBoundsMargin = 96.0f;  // 飞出地图后回收边距
constexpr int kMagnetSecondOrbDelayTicks = 8;            // 第二颗光球与第一颗的出膛间隔（约 0.13 秒）
constexpr int kMagnetUltOrbCount = 5;                    // 大招光球数量
constexpr float kMagnetUltOrbSpacing = 7.0f;             // 大招光球初始横向展开间距
constexpr float kMagnetUltOrbAngleStep = 0.08f;          // 大招光球初始角度展开步长（rad）

// 小技能2（40%）：磁感线流，无限射程直线，无视地形。
constexpr float kMagnetFieldRadius = 4.5f;    // 磁感线流命中判定半径
constexpr int kMagnetFieldLifeTicks = 16;     // 磁感线流持续/特效 tick（约 0.27 秒）
constexpr float kMagnetFieldKnockback = 650.0f; // 磁感线流命中击退冲量

Vec2 MagnetNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

float MagnetOrbProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return kMagnetOrbProbabilityFallback;
}

int MagnetBounceDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kMagnetBounceDamageFallback;
}

int MagnetHomingDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].altDamage > 0) {
        return actor.weaponSkills.small[0].altDamage;
    }
    return kMagnetHomingDamageFallback;
}

int MagnetFieldDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kMagnetFieldDamageFallback;
}

int MagnetUltDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                : kMagnetUltDamageFallback;
}

// 发射点：手心沿磁铁（枪身）方向越过武器长度一点，方向取武器二级摆角度。
Vec2 MagnetMuzzle(const Actor& actor, const StickSkeleton& skeleton, Vec2& outDirection) {
    Vec2 hand{};
    Vec2 handDir{};
    skill::SolveWeaponHandAim(actor, skeleton, hand, handDir);
    const Vec2 rawDirection{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    outDirection = MagnetNormalizeOr(rawDirection,
                                     {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    const float muzzleLength =
        std::max(kMagnetWeaponLengthMin, actor.weaponTuning.length) + kMagnetMuzzleOffset;
    return hand + outDirection * muzzleLength;
}

// 无限射程追踪上限：覆盖整张地图及其外侧。
float MagnetInfiniteTraceRange(const World& world) {
    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    return std::max(512.0f, std::sqrt(worldW * worldW + worldH * worldH) * 2.0f);
}

// 扫掠圆 vs 静态圆：返回最早接触进度、从静态圆指向弹道圆心的法向与接触时圆心位置。
bool MagnetSweptCircleVsCircle(Vec2 start, Vec2 end, float radius, Vec2 center,
                               float centerRadius, float& outFraction, Vec2& outNormal,
                               Vec2& outHitCenter) {
    const float sumRadius = radius + centerRadius;
    const Vec2 motion = end - start;
    const Vec2 offset = start - center;
    const float a = LengthSq(motion);
    const float c = LengthSq(offset) - sumRadius * sumRadius;
    if (c <= 0.0f) {
        outFraction = 0.0f;
        if (LengthSq(offset) > 1e-8f) {
            outNormal = Normalize(offset);
        } else if (a > 1e-10f) {
            outNormal = -motion / std::sqrt(a);
        } else {
            outNormal = {1.0f, 0.0f};
        }
        outHitCenter = start;
        return true;
    }
    if (a <= 1e-10f) {
        return false;
    }
    const float b = Dot(offset, motion);
    if (b >= 0.0f) {
        return false; // 正在远离
    }
    const float disc = b * b - a * c;
    if (disc < 0.0f) {
        return false;
    }
    const float t = (-b - std::sqrt(disc)) / a;
    if (t < 0.0f || t > 1.0f) {
        return false;
    }
    outHitCenter = start + motion * t;
    const Vec2 delta = outHitCenter - center;
    const float dist = Length(delta);
    outFraction = t;
    outNormal = (dist > 1e-4f) ? (delta / dist) : (-motion / std::sqrt(a));
    return true;
}

// 扫掠圆 vs 角色身体节点：输出最早接触进度、体表接触点、从身体指向弹道的反射法向。
bool FindMagnetActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end,
                        float radius, float& outFraction, Vec2& outPoint, Vec2& outNormal,
                        Vec2& outHitCenter) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    bool found = false;
    float bestFraction = 1.0f;
    Vec2 bestPoint{};
    Vec2 bestNormal{};
    Vec2 bestHitCenter{};
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        float fraction = 1.0f;
        Vec2 surfaceNormal{};
        Vec2 hitCenter{};
        if (!MagnetSweptCircleVsCircle(start, end, radius, node.center, node.radius, fraction,
                                       surfaceNormal, hitCenter)) {
            continue;
        }
        if (found && fraction >= bestFraction) {
            continue;
        }
        found = true;
        bestFraction = fraction;
        bestNormal = surfaceNormal; // 从身体节点指向弹道
        bestPoint = node.center + surfaceNormal * node.radius; // 身体朝向弹道的表面点
        bestHitCenter = hitCenter;
    }
    if (!found) {
        return false;
    }
    outFraction = bestFraction;
    outPoint = bestPoint;
    outNormal = bestNormal;
    outHitCenter = bestHitCenter;
    return true;
}

// 圆形 vs 角色身体当前重叠（用于清理连续接触命中去重位）。
bool MagnetCircleTouchesActor(const World& world, const Actor& actor, Vec2 center, float radius) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        const float rSum = radius + node.radius;
        if (LengthSq(node.center - center) < rSum * rSum) {
            return true;
        }
    }
    return false;
}

// 角色身体节点 vs 线段（磁感线流）：返回最早命中点与从光束指向身体的法向。
bool FindMagnetLineActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end,
                            float radius, Vec2& outPoint, Vec2& outNormal) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    const Vec2 segment = end - start;
    const float lenSq = LengthSq(segment);
    bool found = false;
    float bestFraction = 1.0f;
    Vec2 bestPoint{};
    Vec2 bestNormal{};
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        const float fraction =
            (lenSq > 1e-10f) ? Clamp(Dot(node.center - start, segment) / lenSq, 0.0f, 1.0f)
                             : 0.0f;
        const Vec2 closest = start + segment * fraction;
        const Vec2 delta = closest - node.center;
        const float rSum = radius + node.radius;
        if (LengthSq(delta) >= rSum * rSum) {
            continue;
        }
        if (found && fraction >= bestFraction) {
            continue;
        }
        found = true;
        bestFraction = fraction;
        const float dist = Length(delta);
        const Vec2 surfaceNormal = (dist > 1e-4f) ? (delta / dist) : Vec2{0.0f, 1.0f};
        outNormal = -surfaceNormal; // 从光束指向身体
        outPoint = node.center + surfaceNormal * node.radius;
        bestNormal = outNormal;
        bestPoint = outPoint;
    }
    if (!found) {
        return false;
    }
    outPoint = bestPoint;
    outNormal = bestNormal;
    return true;
}

// 反弹光球碰撞类型。
enum MagnetBounceCollisionKind : uint8_t {
    MAGNET_BOUNCE_NONE = 0,
    MAGNET_BOUNCE_ACTOR = 1,
    MAGNET_BOUNCE_WEAPON = 2,
    MAGNET_BOUNCE_SKILL_ENTITY = 3,
    MAGNET_BOUNCE_TERRAIN = 4,
};

struct MagnetBounceCollision {
    uint8_t kind = MAGNET_BOUNCE_NONE;
    int index = -1;
    float fraction = 1.0f;
    Vec2 point{};       // 碰撞表面点（角色/武器为接触点，地形/实体为该时刻圆心）
    Vec2 hitCenter{};   // 碰撞时弹体圆心
    Vec2 normal{0.0f, 1.0f}; // 从被撞表面指向弹体（反射用）
    float depth = 0.0f;
};

// 扫掠反弹光球 vs 其他角色的手持武器。
bool FindMagnetHeldWeaponHit(const World& world, const SkillEntity& entity, Vec2 start,
                             Vec2 end, MagnetBounceCollision& result) {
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
        Vec2 heldPoints[kMagnetWeaponClashSamples];
        float heldRadii[kMagnetWeaponClashSamples];
        const int heldCount = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, heldStart, heldEnd,
            kMagnetWeaponClashSamples, heldPoints, heldRadii, nullptr);
        for (int sample = 0; sample < heldCount; ++sample) {
            float fraction = 1.0f;
            Vec2 normal{};
            Vec2 hitCenter{};
            if (!MagnetSweptCircleVsCircle(start, end, entity.radius, heldPoints[sample],
                                           heldRadii[sample], fraction, normal, hitCenter)) {
                continue;
            }
            if (found && fraction >= result.fraction) {
                continue;
            }
            found = true;
            result.kind = MAGNET_BOUNCE_WEAPON;
            result.index = ownerIndex;
            result.fraction = fraction;
            result.point = hitCenter;
            result.hitCenter = hitCenter;
            result.normal = normal; // 从武器指向弹体
            result.depth = 0.0f;
        }
    }
    return found;
}

// 反弹光球综合碰撞：角色、手持武器、技能实体、地形（考虑地形与实体碰撞反弹）。
void TraceMagnetBounceCollision(const World& world, const SkillEntity& entity, int selfIndex,
                                Vec2 start, Vec2 end, MagnetBounceCollision& result) {
    result = MagnetBounceCollision{};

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
        Vec2 hitCenter{};
        if (!FindMagnetActorHit(world, target, start, end, entity.radius, fraction, point,
                                normal, hitCenter)) {
            continue;
        }
        if (result.kind != MAGNET_BOUNCE_NONE && fraction >= result.fraction) {
            continue;
        }
        result.kind = MAGNET_BOUNCE_ACTOR;
        result.index = actorIndex;
        result.fraction = fraction;
        result.point = point;
        result.hitCenter = hitCenter;
        result.normal = normal;
        result.depth = 0.0f;
    }

    MagnetBounceCollision candidate{};
    if (FindMagnetHeldWeaponHit(world, entity, start, end, candidate) &&
        (result.kind == MAGNET_BOUNCE_NONE || candidate.fraction < result.fraction)) {
        result = candidate;
    }

    // 与所有技能实体碰撞反弹；盾牌光圈仍可消除本实体。
    SkillEntityHit skillHit{};
    if (QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, entity.radius,
                            kMagnetAllSkillLayers, SSQ_CIRCLE_OR_SPIN, false, skillHit) &&
        (result.kind == MAGNET_BOUNCE_NONE || skillHit.fraction < result.fraction)) {
        result.kind = MAGNET_BOUNCE_SKILL_ENTITY;
        result.index = skillHit.entityIndex;
        result.fraction = skillHit.fraction;
        result.point = skillHit.point;
        result.hitCenter = start + (end - start) * skillHit.fraction;
        result.normal = skillHit.normal; // 从被撞实体指向弹体
        result.depth = skillHit.depth;
    }

    float terrainFraction = 1.0f;
    Vec2 terrainPoint{};
    Vec2 terrainNormal{};
    float terrainDepth = 0.0f;
    if (FindSweptTerrainHit(world, start, end, entity.radius, TCOL_MASK_WEAPON_BOUNCE_ALL,
                            kMagnetTerrainSweepStep, false, terrainFraction, terrainPoint,
                            terrainNormal, terrainDepth) &&
        (result.kind == MAGNET_BOUNCE_NONE || terrainFraction < result.fraction)) {
        result.kind = MAGNET_BOUNCE_TERRAIN;
        result.index = -1;
        result.fraction = terrainFraction;
        result.point = terrainPoint;
        result.hitCenter = terrainPoint;
        result.normal = terrainNormal;
        result.depth = terrainDepth;
    }
}

// 反弹光球命中角色：结算伤害并沿入射方向施加击退。
void ApplyMagnetOrbHitDamage(World& world, SkillEntity& entity, int targetIndex, Vec2 point,
                             Vec2 normalFromBodyToProjectile) {
    const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
    entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
    const Vec2 damageNormal = -normalFromBodyToProjectile; // 从弹体指向身体
    skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, point,
                            damageNormal, entity.weaponKind, entity.spawnHitEffect != 0,
                            entity.isUltimate != 0);
    if (entity.knockback > 0.0f) {
        const Vec2 dir = MagnetNormalizeOr(entity.vel, damageNormal);
        ApplyActorBodyImpulse(world, targetIndex, dir * (entity.knockback * entity.knockbackScale),
                              point, BODY_TORSO, LIMB_NONE, 0, 0.5f, dir);
    }
}

void UpdateMagnetBounceOrb(World& world, SkillEntity& entity, int selfIndex) {
    // 连续接触去重：只有仍与弹体当前圆重叠的角色保留命中位。
    uint8_t contactMask = 0;
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        if (MagnetCircleTouchesActor(world, target, entity.pos, entity.radius)) {
            contactMask = static_cast<uint8_t>(contactMask | (1u << ti));
        }
    }
    entity.hitMask = static_cast<uint8_t>(entity.hitMask & contactMask);

    entity.vel.y -= kMagnetBounceGravity * DT; // 极小抛物线
    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;

    MagnetBounceCollision collision{};
    TraceMagnetBounceCollision(world, entity, selfIndex, start, end, collision);
    if (collision.kind != MAGNET_BOUNCE_NONE) {
        entity.pos =
            collision.hitCenter + collision.normal * (collision.depth + kMagnetBounceSkin);
        if (collision.kind == MAGNET_BOUNCE_ACTOR && collision.index >= 0 &&
            collision.index < MAX_ACTORS) {
            const uint8_t bit = static_cast<uint8_t>(1u << collision.index);
            if ((entity.hitMask & bit) == 0 && world.actors[collision.index].dead == 0) {
                ApplyMagnetOrbHitDamage(world, entity, collision.index, collision.point,
                                        collision.normal);
            }
        } else if (collision.kind == MAGNET_BOUNCE_WEAPON && collision.index >= 0 &&
                   collision.index < MAX_ACTORS) {
            Vec2 posCopy = collision.point - collision.normal * kMagnetWeaponPushSkin;
            Vec2 velCopy = entity.vel;
            (void)ResolveWeaponVsCircleEntity(world, collision.index, posCopy, entity.radius,
                                              velCopy, kMagnetBounceMass);
        }
        const float vn = Dot(entity.vel, collision.normal);
        if (vn < 0.0f) {
            entity.vel -= collision.normal * ((1.0f + kMagnetBounceRestitution) * vn);
            ++entity.bounceCount;
        }
        entity.traveled += Length(entity.pos - start);
    } else {
        entity.pos = end;
        entity.traveled += Length(end - start);
    }

    entity.angle = std::atan2(entity.vel.y, entity.vel.x);
    if (entity.traveled >= entity.maxDistance ||
        (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks)) {
        entity.active = 0;
    }
}

// 每个追踪光球独立寻找离自己最近的存活敌人（同队不算敌人）；没有目标则保持直线。
int FindMagnetNearestEnemy(const World& world, uint8_t ownerIndex, Vec2 from) {
    if (ownerIndex >= MAX_ACTORS) {
        return -1;
    }
    const uint8_t selfTeam = world.match.actorTeam[ownerIndex];
    int bestIndex = -1;
    float bestDistSq = 1.0e30f;
    for (int i = 0; i < MAX_ACTORS; ++i) {
        if (static_cast<uint8_t>(i) == ownerIndex) {
            continue;
        }
        const Actor& target = world.actors[i];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        if (world.match.actorTeam[i] == selfTeam) {
            continue;
        }
        const float distSq = LengthSq(target.pos - from);
        if (distSq < bestDistSq) {
            bestDistSq = distSq;
            bestIndex = i;
        }
    }
    return bestIndex;
}

void UpdateMagnetHomingOrb(World& world, SkillEntity& entity) {
    Vec2 dir = MagnetNormalizeOr(entity.dir, MagnetNormalizeOr(entity.vel, {1.0f, 0.0f}));
    const int targetIndex = FindMagnetNearestEnemy(world, entity.ownerIndex, entity.pos);
    if (targetIndex >= 0) {
        const Vec2 toTarget = world.actors[targetIndex].pos - entity.pos;
        if (LengthSq(toTarget) > 1e-6f) {
            const Vec2 desired = Normalize(toTarget);
            const float currentAngle = std::atan2(dir.y, dir.x);
            const float desiredAngle = std::atan2(desired.y, desired.x);
            const float maxTurn = kMagnetHomingTurnRate * DT;
            const float turn = Clamp(WrapAngle(desiredAngle - currentAngle), -maxTurn, maxTurn);
            const float newAngle = currentAngle + turn;
            dir = {std::cos(newAngle), std::sin(newAngle)};
        }
    }
    entity.dir = dir;
    entity.vel = dir * kMagnetHomingSpeed;

    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;
    entity.pos = end;
    entity.traveled += Length(end - start);
    entity.angle = std::atan2(dir.y, dir.x);

    // 无视地形与实体，只伤害角色；同一连续接触每目标只结算一次，离开后清除命中位。
    uint8_t nextMask = 0;
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        Vec2 hitCenter{};
        if (!FindMagnetActorHit(world, target, start, end, entity.radius, fraction, point,
                                normal, hitCenter)) {
            continue;
        }
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        nextMask = static_cast<uint8_t>(nextMask | bit);
        if ((entity.hitMask & bit) != 0) {
            continue;
        }
        ApplyMagnetOrbHitDamage(world, entity, ti, point, normal);
    }
    entity.hitMask = nextMask;

    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    const bool outOfBounds =
        entity.pos.x < -kMagnetHomingOutOfBoundsMargin ||
        entity.pos.x > worldW + kMagnetHomingOutOfBoundsMargin ||
        entity.pos.y < -kMagnetHomingOutOfBoundsMargin ||
        entity.pos.y > worldH + kMagnetHomingOutOfBoundsMargin;
    if (outOfBounds || entity.traveled >= entity.maxDistance ||
        (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks)) {
        entity.active = 0;
    }
}

// 磁感线流：贯穿整条直线的所有存活敌人，同一连续接触每目标一次，沿光束方向击退。
void ApplyMagnetFieldDamage(World& world, SkillEntity& entity) {
    const Vec2 dir = MagnetNormalizeOr(entity.dir, {1.0f, 0.0f});
    const Vec2 start = entity.origin;
    const Vec2 end = start + dir * std::max(1.0f, entity.length);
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
        if (!FindMagnetLineActorHit(world, target, start, end, entity.radius, point, normal)) {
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
            ApplyActorBodyImpulse(world, ti, dir * (entity.knockback * entity.knockbackScale),
                                  point, BODY_TORSO, LIMB_NONE, 0, 0.5f, dir);
        }
    }
}

void InitMagnetHomingOrb(SkillEntity& entity, int actorIndex, Vec2 origin, Vec2 dir, int damage,
                         float knockback, uint8_t phase, bool ultimate) {
    entity.kind = SKILL_ENTITY_MAGNET_ORB_HOMING;
    ConfigureSkillCollision(entity);
    entity.ownerIndex = static_cast<uint8_t>(actorIndex);
    entity.weaponKind = static_cast<uint8_t>(WeaponKind::Magnet);
    entity.isUltimate = ultimate ? 1 : 0;
    entity.phase = phase; // 1 = 小技能第二颗（持有者反色），0 = 大招持有者颜色
    entity.spawnHitEffect = 1; // 命中写入 HitEvent，渲染层播放复用血丝特效
    entity.hitMask = 0;
    entity.damage = damage;
    entity.knockback = knockback;
    entity.knockbackScale = 1.0f;
    entity.lifeTicks = kMagnetHomingMaxLifeTicks;
    entity.pos = origin;
    entity.prevPos = origin;
    entity.origin = origin;
    entity.dir = dir;
    entity.vel = dir * kMagnetHomingSpeed;
    entity.angle = std::atan2(dir.y, dir.x);
    entity.prevAngle = entity.angle;
    entity.radius = kMagnetHomingRadius;
    entity.traveled = 0.0f;
    entity.maxDistance = kMagnetHomingMaxDistance;
}

int CountFreeSkillSlots(const World& world) {
    int freeCount = 0;
    for (const SkillEntity& entity : world.skillEntities) {
        freeCount += entity.active == 0 ? 1 : 0;
    }
    return freeCount;
}

} // namespace

namespace skill {

bool ActivateMagnetSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = MagnetMuzzle(actor, skeleton, direction);
    const Vec2 dir =
        MagnetNormalizeOr(direction, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    const uint32_t roll = NextRandom(world.rngState) % kMagnetRollRange;
    const bool spawnOrbs = static_cast<float>(roll) < MagnetOrbProbability(actor);

    if (spawnOrbs) {
        // 60%：两颗小光球（第一颗反弹，第二颗追踪，均有击退）。
        if (CountFreeSkillSlots(world) < 2) {
            return false;
        }
        SkillEntity* bounce = SpawnSkillEntity(world);
        if (bounce == nullptr) {
            return false;
        }
        bounce->kind = SKILL_ENTITY_MAGNET_ORB_BOUNCE;
        ConfigureSkillCollision(*bounce);
        bounce->ownerIndex = static_cast<uint8_t>(actorIndex);
        bounce->weaponKind = static_cast<uint8_t>(WeaponKind::Magnet);
        bounce->spawnHitEffect = 1;
        bounce->damage = MagnetBounceDamage(actor);
        bounce->knockback = kMagnetBounceKnockback;
        bounce->knockbackScale = 1.0f;
        bounce->knockMass = kMagnetBounceMass;
        bounce->restitution = kMagnetBounceRestitution;
        bounce->lifeTicks = kMagnetBounceMaxLifeTicks;
        bounce->pos = origin;
        bounce->prevPos = origin;
        bounce->origin = origin;
        bounce->dir = dir;
        bounce->vel = dir * kMagnetBounceSpeed;
        bounce->angle = std::atan2(dir.y, dir.x);
        bounce->prevAngle = bounce->angle;
        bounce->radius = kMagnetBounceRadius;
        bounce->traveled = 0.0f;
        bounce->maxDistance = kMagnetBounceMaxDistance;
        bounce->spawnTick = world.tick;

        SkillEntity* homing = SpawnSkillEntity(world);
        if (homing == nullptr) {
            bounce->active = 0;
            return false;
        }
        InitMagnetHomingOrb(*homing, actorIndex, origin, dir, MagnetHomingDamage(actor),
                            kMagnetHomingKnockback, 1, false);
        homing->spawnTick = world.tick;
        homing->spawnDelayTicks = kMagnetSecondOrbDelayTicks;
        return true;
    }

    // 40%：磁感线流，直线、无限射程、无视地形，贯穿沿途所有敌人。
    SkillEntity* field = SpawnSkillEntity(world);
    if (field == nullptr) {
        return false;
    }
    const float reach = MagnetInfiniteTraceRange(world);
    field->kind = SKILL_ENTITY_MAGNET_FIELD;
    ConfigureSkillCollision(*field);
    field->ownerIndex = static_cast<uint8_t>(actorIndex);
    field->weaponKind = static_cast<uint8_t>(WeaponKind::Magnet);
    field->spawnHitEffect = 1;
    field->hitMask = 0;
    field->damage = MagnetFieldDamage(actor);
    field->knockback = kMagnetFieldKnockback;
    field->knockbackScale = 1.0f;
    field->lifeTicks = kMagnetFieldLifeTicks;
    field->origin = origin;
    field->pos = origin;
    field->prevPos = origin;
    field->dir = dir;
    field->angle = std::atan2(dir.y, dir.x);
    field->prevAngle = field->angle;
    field->radius = kMagnetFieldRadius;
    field->length = reach;       // 光束实际覆盖长度（覆盖整张地图及外侧）
    field->maxDistance = 0.0f;   // 无限射程标记
    field->spawnTick = world.tick;
    ApplyMagnetFieldDamage(world, *field);
    return true;
}

bool ActivateMagnetUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (CountFreeSkillSlots(world) < kMagnetUltOrbCount) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = MagnetMuzzle(actor, skeleton, direction);
    const Vec2 base = MagnetNormalizeOr(direction,
                                        {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    const Vec2 side{-base.y, base.x};
    const int damage = MagnetUltDamage(actor);

    SkillEntity* spawned[kMagnetUltOrbCount] = {};
    for (int i = 0; i < kMagnetUltOrbCount; ++i) {
        spawned[i] = SpawnSkillEntity(world);
        if (spawned[i] == nullptr) {
            for (int j = 0; j < i; ++j) {
                spawned[j]->active = 0;
            }
            return false;
        }
    }
    for (int i = 0; i < kMagnetUltOrbCount; ++i) {
        // 五颗持有者颜色小光球，各自独立追踪最近的敌人（不强制锁定同一个目标）。
        const float offset = static_cast<float>(i) - 2.0f;
        const float angleOffset = offset * kMagnetUltOrbAngleStep;
        const float c = std::cos(angleOffset);
        const float s = std::sin(angleOffset);
        const Vec2 dir{base.x * c - base.y * s, base.x * s + base.y * c};
        const Vec2 spawnPos = origin + side * (offset * kMagnetUltOrbSpacing);
        InitMagnetHomingOrb(*spawned[i], actorIndex, spawnPos, dir, damage, 0.0f, 0, true);
        spawned[i]->spawnTick = world.tick;
    }
    return true;
}

void UpdateMagnetSkillEntity(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    if (entity.kind == SKILL_ENTITY_MAGNET_ORB_BOUNCE) {
        UpdateMagnetBounceOrb(world, entity, entityIndex);
    } else if (entity.kind == SKILL_ENTITY_MAGNET_ORB_HOMING) {
        if (entity.spawnDelayTicks > 0 && entity.ageTicks <= entity.spawnDelayTicks) {
            return; // 等待与第一颗光球的发射间隔
        }
        UpdateMagnetHomingOrb(world, entity);
    } else if (entity.kind == SKILL_ENTITY_MAGNET_FIELD) {
        if (entity.ageTicks >= entity.lifeTicks) {
            entity.active = 0;
            return;
        }
        ApplyMagnetFieldDamage(world, entity);
    }
}

} // namespace skill

} // namespace sf
