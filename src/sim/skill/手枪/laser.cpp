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

// 激光枪小技能 / 大招参数（世界单位、tick、rad）。
constexpr float kLaserMuzzleOffset = 2.0f; // 枪口越过武器长度的距离（世界单位）

// 小技能 1：闪电（50%）—— 短距离、无视地形与一切阻挡、贯穿沿途所有敌方角色。
constexpr float kLaserLightningRange = 300.0f; // 闪电最大射程（世界单位，短距离）
constexpr float kLaserLightningRadius = 5.0f;  // 闪电命中判定半径（世界单位）
constexpr int kLaserLightningLifeTicks = 12;   // 闪电特效存活 tick
constexpr int kLaserLightningDamageFallback = 16; // JSON 未配置时闪电伤害
constexpr float kLaserLightningKnockback = 180.0f; // 闪电命中沿弹道方向施加的冲量

// 小技能 2：细小激光（50%）—— 持续激光线，有限总射程，碰到地形 / 武器 / 其他技能实体会反射。
constexpr float kLaserThinRadius = 2.2f;            // 细小激光碰撞半径（世界单位）
constexpr float kLaserThinMaxDistance = 960.0f;     // 持续激光总射程上限（含反射，原 480 翻倍）
constexpr float kLaserThinRestitution = 1.0f;       // 反射速度保持系数（完全弹性）
constexpr int kLaserThinDamageFallback = 20;        // JSON 未配置时细小激光伤害
constexpr float kLaserThinKnockback = 150.0f;       // 细小激光命中沿弹道方向施加的冲量
constexpr int kLaserThinDurationTicks = 30;         // 激光线持续 tick（约 0.5 秒，连续接触每目标只命中一次，断开后可再次命中）
constexpr int kLaserThinMaxBounces = MAX_SKILL_ENTITY_PATH_POINTS - 1; // 最大反射次数（受路径点上限约束）
constexpr float kLaserCollisionSkin = 0.75f;        // 反射后离开表面的额外偏移（世界单位）
constexpr float kLaserTerrainSweepStep = 1.5f;      // 细小激光地形扫掠采样间距（世界单位）
constexpr int kLaserWeaponClashSamples = 6;         // 手持武器碰撞采样点数量

// 大招：粗激光（Space）—— 先显示标准三箭头 >>> 预警，随后沿瞄准方向发射粗光束。
// 射程在无障碍时无限（覆盖整张地图及其外侧），遇到地形仍会截断。
constexpr float kLaserUltRadius = 8.0f;       // 粗激光半宽 / 碰撞半径（世界单位）
constexpr int kLaserUltWarningTicks = 24;     // 三箭头预警持续 tick（约 0.4 秒）
constexpr int kLaserUltBeamTicks = 14;        // 粗激光发射后的特效持续 tick
constexpr int kLaserUltDamageFallback = 38;   // JSON 未配置时大招伤害
constexpr float kLaserUltKnockback = 420.0f;  // 粗激光命中击退冲量
constexpr float kLaserUltTraceStep = 2.0f;    // 粗激光寻找地形阻挡的采样间距（世界单位）
constexpr float kLaserUltMinKnockbackLengthSq = 1e-6f;

enum LaserCollisionKind : uint8_t {
    LASER_COLLISION_NONE = 0,
    LASER_COLLISION_ACTOR = 1,
    LASER_COLLISION_TERRAIN = 2,
    LASER_COLLISION_WEAPON = 3,
    LASER_COLLISION_SKILL_ENTITY = 4,
};

struct LaserCollision {
    uint8_t kind = LASER_COLLISION_NONE;
    int index = -1;
    float fraction = 1.0f;
    Vec2 point{};   // 角色命中为体表接触点；其余为碰撞时的圆心位置
    Vec2 normal{};  // 角色为从弹道指向身体；其他为从表面指向弹道（反射用）
    float depth = 0.0f;
};

float LaserSkillProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return 50.0f;
}

int LaserLightningDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kLaserLightningDamageFallback;
}

int LaserThinDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kLaserThinDamageFallback;
}

int LaserUltDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                : kLaserUltDamageFallback;
}

// 枪口位置：手心沿枪管方向越过武器长度一点。方向取枪身二级摆角度，与手枪/AK47 一致。
Vec2 LaserMuzzle(const Actor& actor, const StickSkeleton& skeleton, Vec2& outDirection) {
    Vec2 hand{};
    Vec2 handDir{};
    skill::SolveWeaponHandAim(actor, skeleton, hand, handDir);
    outDirection = {std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    const float barrelLength = std::max(4.0f, actor.weaponTuning.length) + kLaserMuzzleOffset;
    return hand + outDirection * barrelLength;
}

Vec2 NormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

// 扫掠圆 vs 静态圆：返回最早接触的进度、法向（从圆指向弹道圆心）和穿透深度。
bool SweptCircleVsCircle(Vec2 start, Vec2 end, float radius, Vec2 center, float centerRadius,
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

// 扫掠圆 vs 一个角色的身体节点：返回最早接触，法向从弹道指向身体（便于结算击退）。
bool FindLaserActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end, float radius,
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
        if (!SweptCircleVsCircle(start, end, radius, node.center, node.radius, fraction,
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
        // SweptCircleVsCircle 的法向指向弹道；角色命中需要反向的身体法向。
        outNormal = -surfaceNormal;
        outPoint = node.center + surfaceNormal * node.radius;
    }
    if (!found) {
        return false;
    }
    outFraction = bestFraction;
    return true;
}

// 扫掠圆 vs 地形：沿线段分步采样，返回首次接触的进度、接触法向与穿透深度。
bool FindLaserTerrainHit(const World& world, Vec2 start, Vec2 end, float radius,
                         LaserCollision& result) {
    float fraction = 1.0f;
    Vec2 point{};
    Vec2 normal{};
    float depth = 0.0f;
    if (!FindSweptTerrainHit(world, start, end, radius, TCOL_MASK_WEAPON_BOUNCE,
                             kLaserTerrainSweepStep, false, fraction, point, normal, depth)) {
        return false;
    }
    result.kind = LASER_COLLISION_TERRAIN;
    result.fraction = fraction;
    result.point = point;
    result.normal = normal;
    result.depth = depth;
    return true;
}

// 扫掠圆 vs 其他角色手持武器：只考虑存活且武器在手的目标；返回最早接触。
bool FindLaserWeaponHit(const World& world, const SkillEntity& entity, Vec2 start, Vec2 end,
                        LaserCollision& result) {
    bool found = false;
    Vec2 heldPoints[MAX_ACTORS][kLaserWeaponClashSamples];
    float heldRadii[MAX_ACTORS][kLaserWeaponClashSamples];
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
        heldCounts[ownerIndex] = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, 0.25f, 1.0f, kLaserWeaponClashSamples,
            heldPoints[ownerIndex], heldRadii[ownerIndex], nullptr);
    }

    for (int ownerIndex = 0; ownerIndex < MAX_ACTORS; ++ownerIndex) {
        for (int sample = 0; sample < heldCounts[ownerIndex]; ++sample) {
            float fraction = 1.0f;
            Vec2 normal{};
            float depth = 0.0f;
            Vec2 hitPos{};
            if (!SweptCircleVsCircle(start, end, entity.radius, heldPoints[ownerIndex][sample],
                                     heldRadii[ownerIndex][sample], fraction, normal, depth,
                                     hitPos)) {
                continue;
            }
            if (found && (fraction > result.fraction ||
                          (fraction == result.fraction && depth <= result.depth))) {
                continue;
            }
            found = true;
            result.kind = LASER_COLLISION_WEAPON;
            result.index = ownerIndex;
            result.fraction = fraction;
            result.point = hitPos;
            result.normal = normal;
            result.depth = depth;
        }
    }
    return found;
}

// 扫掠圆 vs 其他可反射技能实体：通过公共查询按 SCOL_LASER_REFLECT 过滤，
// 并按各自形状采样（持续激光折线/粗激光/闪电/投掷武器刃部/圆形）。
bool FindLaserSkillEntityHit(const World& world, const SkillEntity& entity, int selfIndex,
                             Vec2 start, Vec2 end, LaserCollision& result) {
    SkillEntityHit hit{};
    if (!QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, entity.radius,
                             SCOL_LASER_REFLECT, SSQ_EXTENDED, true, hit)) {
        return false;
    }
    result.kind = LASER_COLLISION_SKILL_ENTITY;
    result.index = hit.entityIndex;
    result.fraction = hit.fraction;
    result.point = hit.point;
    result.normal = hit.normal;
    result.depth = hit.depth;
    return true;
}

// 两种小技能与大招共用的伤害结算（带击退时额外施加身体冲量）。
void ApplyLaserDamage(World& world, const SkillEntity& entity, int targetIndex, Vec2 point,
                      Vec2 normal) {
    skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, point, normal,
                            entity.weaponKind, entity.spawnHitEffect != 0);
    if (entity.knockback > 0.0f) {
        // 小技能命中沿光束/弹道方向施加冲量，避免按碰撞体法向产生侧向偏差。
        const Vec2 knockDir = NormalizeOr(entity.dir, normal);
        if (LengthSq(knockDir) > 1e-8f) {
            ApplyActorBodyImpulse(world, targetIndex,
                                  knockDir * (entity.knockback * entity.knockbackScale), point,
                                  BODY_TORSO, LIMB_NONE, 0, 0.5f, knockDir);
        }
    }
}

// 闪电伤害：沿起点到终点线段贯穿所有存活敌人，每个目标只结算一次；无视地形与阻挡。
void ApplyLaserLightningDamage(World& world, int ownerIndex, SkillEntity& entity, Vec2 end) {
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
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        if (!FindLaserActorHit(world, target, entity.origin, end, entity.radius, fraction, point,
                                normal)) {
            continue;
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        ApplyLaserDamage(world, entity, ti, point, normal);
    }
}

// 大招无障碍时的无限射程追踪上限：覆盖整张地图及其外侧。
float LaserInfiniteTraceRange(const World& world) {
    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    return std::max(512.0f, std::sqrt(worldW * worldW + worldH * worldH) * 2.0f);
}

// 粗激光遇到地形时截断射程：按圆半径扫掠，返回光束中心能到达的最大距离。
float TraceLaserUltReach(const World& world, Vec2 origin, Vec2 dir, float maxRange, float radius) {
    const int steps = std::max(1, static_cast<int>(std::ceil(maxRange / kLaserUltTraceStep)));
    float lastFree = 0.0f;
    for (int i = 0; i <= steps; ++i) {
        const float dist = std::min(maxRange, static_cast<float>(i) * kLaserUltTraceStep);
        const Vec2 pos = origin + dir * dist;
        Vec2 normal{};
        float depth = 0.0f;
        if (TerrainPointContact(world, pos, radius, dir * kLaserUltTraceStep,
                                TCOL_MASK_WEAPON_BOUNCE, normal, depth)) {
            return lastFree;
        }
        lastFree = dist;
    }
    return lastFree;
}

// 粗激光伤害：贯穿光束路径上的所有存活敌人，同一连续接触每个目标只结算一次伤害并沿光束
// 方向击退；目标离开光束范围后清除掩码位，再次进入光束可再次造成伤害。
void ApplyLaserUltDamage(World& world, SkillEntity& entity, Vec2 end) {
    const Vec2 dir = NormalizeOr(entity.dir, {1.0f, 0.0f});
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
        if (!FindLaserActorHit(world, target, entity.origin, end, entity.radius, fraction, point,
                                normal)) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            continue;
        }
        if ((entity.hitMask & bit) != 0) {
            continue;
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        skill::ApplySkillDamage(world, entity.ownerIndex, ti, entity.damage, point, normal,
                                entity.weaponKind,
                                entity.spawnHitEffect != 0);
        if (entity.knockback > 0.0f && LengthSq(dir) > kLaserUltMinKnockbackLengthSq) {
            ApplyActorBodyImpulse(world, ti,
                                  dir * (entity.knockback * entity.knockbackScale), point,
                                  BODY_TORSO, LIMB_NONE, 0, 0.5f, dir);
        }
    }
}

// 细小激光：沿枪口方向生成持续激光线，在总射程内遇到地形/武器/技能实体反射；
// 同一连续接触每个角色只结算一次伤害，离开光束后清除掩码位、再次进入可再次命中。
void RefreshLaserThinPath(World& world, SkillEntity& entity, int selfIndex) {
    int pointCount = 1;
    entity.pathPoints[0] = entity.origin;
    Vec2 traceDir = NormalizeOr(entity.dir, {1.0f, 0.0f});
    Vec2 traceStart = entity.origin;
    float remaining = entity.maxDistance > 0.0f ? entity.maxDistance : kLaserThinMaxDistance;
    int bounces = 0;

    while (remaining > 1e-4f && pointCount < MAX_SKILL_ENTITY_PATH_POINTS &&
           bounces <= kLaserThinMaxBounces) {
        const Vec2 traceEnd = traceStart + traceDir * remaining;
        LaserCollision best{};
        bool found = false;
        auto consider = [&](const LaserCollision& candidate) {
            if (candidate.kind == LASER_COLLISION_NONE) {
                return;
            }
            if (found && candidate.fraction >= best.fraction) {
                return;
            }
            found = true;
            best = candidate;
        };

        LaserCollision candidate{};
        if (FindLaserTerrainHit(world, traceStart, traceEnd, entity.radius, candidate)) {
            consider(candidate);
        }
        candidate = LaserCollision{};
        if (FindLaserWeaponHit(world, entity, traceStart, traceEnd, candidate)) {
            consider(candidate);
        }
        candidate = LaserCollision{};
        if (FindLaserSkillEntityHit(world, entity, selfIndex, traceStart, traceEnd, candidate)) {
            consider(candidate);
        }

        if (!found) {
            entity.pathPoints[pointCount++] = traceEnd;
            break;
        }

        const float fraction = Clamp(best.fraction, 0.0f, 1.0f);
        const Vec2 hitCenter = traceStart + (traceEnd - traceStart) * fraction;
        entity.pathPoints[pointCount++] = hitCenter;
        remaining = std::max(0.0f, remaining - Length(hitCenter - traceStart));
        if (remaining <= 1e-4f || pointCount >= MAX_SKILL_ENTITY_PATH_POINTS) {
            break;
        }

        const Vec2 normal = NormalizeOr(best.normal, -traceDir);
        const float vn = Dot(traceDir, normal);
        if (vn < 0.0f) {
            const float restitution = Clamp(entity.restitution, 0.0f, 1.0f);
            traceDir = NormalizeOr(traceDir - normal * ((1.0f + restitution) * vn), -traceDir);
        } else {
            // 起点贴面且方向没有指向表面时，轻轻偏转避免原地重复命中同一反射点。
            traceDir = NormalizeOr(traceDir + normal * 0.01f, traceDir);
        }
        ++bounces;
        // 下一段从表面外侧略作偏移继续追踪，避免再次立刻击中同一表面。
        traceStart = hitCenter + normal * (std::max(0.0f, best.depth) + kLaserCollisionSkin);
    }

    entity.pathPointCount = static_cast<uint8_t>(pointCount);
    entity.bounceCount = bounces;
    entity.traveled = entity.maxDistance - remaining;
    entity.pos = entity.pathPoints[pointCount - 1];
    entity.prevPos = entity.pos;
}

void ApplyLaserThinDamage(World& world, SkillEntity& entity) {
    const int pointCount = ClampInt(static_cast<int>(entity.pathPointCount), 0,
                                    MAX_SKILL_ENTITY_PATH_POINTS);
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
        for (int pi = 0; pi + 1 < pointCount; ++pi) {
            const Vec2 a = entity.pathPoints[pi];
            const Vec2 b = entity.pathPoints[pi + 1];
            if (LengthSq(b - a) < 1e-8f) {
                continue;
            }
            float fraction = 1.0f;
            Vec2 point{};
            Vec2 normal{};
            if (FindLaserActorHit(world, target, a, b, entity.radius, fraction, point, normal)) {
                hit = true;
                hitPoint = point;
                hitNormal = normal;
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
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        ApplyLaserDamage(world, entity, ti, hitPoint, hitNormal);
    }
}

void UpdateLaserThin(World& world, SkillEntity& entity, int selfIndex) {
    // 沿固定枪口方向持续刷新整条激光线，使移动中的武器/技能实体也能参与反射。
    RefreshLaserThinPath(world, entity, selfIndex);
    ApplyLaserThinDamage(world, entity);
}

// 激光枪专属技能实体推进：闪电只做淡出计时；细小激光反射飞行；粗激光先预警再发射。
void UpdateLaserEntity(World& world, SkillEntity& entity, int selfIndex) {
    if (entity.kind == SKILL_ENTITY_LASER_LIGHTNING) {
        if (entity.ageTicks >= entity.lifeTicks) {
            entity.active = 0;
        }
        return;
    }
    if (entity.kind == SKILL_ENTITY_LASER_THIN) {
        if (entity.ageTicks >= entity.lifeTicks) {
            entity.active = 0;
            return;
        }
        UpdateLaserThin(world, entity, selfIndex);
        return;
    }
    if (entity.kind == SKILL_ENTITY_LASER_ULT) {
        if (entity.phase == 0) {
            if (entity.ageTicks < entity.lifeTicks) {
                return; // 三箭头预警中（lifeTicks 此时表示预警时长）
            }
            // 预警结束：切换为发射阶段并沿用同一实体绘制粗光束。
            entity.phase = 1;
            entity.collisionLayer = static_cast<uint16_t>(entity.collisionLayer | SCOL_LASER_REFLECT);
            entity.ageTicks = 0;
            entity.lifeTicks = kLaserUltBeamTicks;
            const Vec2 dir = NormalizeOr(entity.dir, {1.0f, 0.0f});
            entity.dir = dir;
            entity.angle = std::atan2(dir.y, dir.x);
            entity.prevAngle = entity.angle;
            const float radius = std::max(1.0f, entity.radius);
            const float maxRange =
                entity.maxDistance > 0.0f ? entity.maxDistance : LaserInfiniteTraceRange(world);
            const float reach = TraceLaserUltReach(world, entity.origin, dir, maxRange, radius);
            const Vec2 end = entity.origin + dir * reach;
            entity.pos = end;
            entity.length = reach;
            ApplyLaserUltDamage(world, entity, end);
            return;
        }
        if (entity.ageTicks >= entity.lifeTicks) {
            entity.active = 0;
            return;
        }
        // 光束持续期间每 tick 检查：连续接触不重复扣血，离开后再次进入可再次命中。
        ApplyLaserUltDamage(world, entity, entity.pos);
        return;
    }
}

} // namespace

namespace skill {

bool ActivateLaserSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = LaserMuzzle(actor, skeleton, direction);
    const Vec2 dir = NormalizeOr(direction, {actor.facing >= 0 ? 1.0f : -1.0f, 0.0f});
    const float roll = static_cast<float>(NextRandom(world.rngState) % 100u); // 确定性 0..99
    const bool lightning = roll < LaserSkillProbability(actor);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->kind = lightning ? SKILL_ENTITY_LASER_LIGHTNING : SKILL_ENTITY_LASER_THIN;
    ConfigureSkillCollision(*entity);
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Laser);
    entity->spawnHitEffect = 1; // 命中写入 HitEvent，渲染层播放激光枪打击特效
    entity->knockback = 0.0f;   // 下面按分支写入对应撞击冲量
    entity->knockbackScale = 1.0f;
    entity->origin = origin;
    entity->dir = dir;
    entity->angle = std::atan2(dir.y, dir.x);
    entity->prevAngle = entity->angle;
    entity->spawnTick = world.tick;

    if (lightning) {
        const float range = kLaserLightningRange;
        const Vec2 end = origin + dir * range;
        entity->damage = LaserLightningDamage(actor);
        entity->knockback = kLaserLightningKnockback; // 闪电命中冲量
        entity->radius = kLaserLightningRadius;
        entity->lifeTicks = kLaserLightningLifeTicks;
        entity->maxDistance = range;
        entity->pos = end;
        entity->prevPos = end;
        entity->traveled = range;
        ApplyLaserLightningDamage(world, actorIndex, *entity, end);
        return true;
    }

    entity->damage = LaserThinDamage(actor);
    entity->knockback = kLaserThinKnockback; // 细小激光命中冲量
    entity->radius = kLaserThinRadius;
    entity->lifeTicks = kLaserThinDurationTicks;
    entity->maxDistance = kLaserThinMaxDistance;
    entity->pos = origin;
    entity->prevPos = origin;
    entity->traveled = 0.0f;
    entity->restitution = kLaserThinRestitution;
    entity->bounceCount = 0;
    entity->hitMask = 0;
    entity->pathPointCount = 1;
    entity->pathPoints[0] = origin;
    return true;
}

bool ActivateLaserUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = LaserMuzzle(actor, skeleton, direction);
    const Vec2 dir = NormalizeOr(direction, {actor.facing >= 0 ? 1.0f : -1.0f, 0.0f});
    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->kind = SKILL_ENTITY_LASER_ULT;
    ConfigureSkillCollision(*entity);
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Laser);
    entity->spawnHitEffect = 1;
    entity->damage = LaserUltDamage(actor);
    entity->knockback = kLaserUltKnockback;
    entity->phase = 0; // 0 = 三箭头预警，1 = 粗光束发射
    entity->origin = origin;
    entity->pos = origin;
    entity->prevPos = origin;
    entity->dir = dir;
    entity->angle = std::atan2(dir.y, dir.x);
    entity->prevAngle = entity->angle;
    entity->radius = kLaserUltRadius;
    entity->maxDistance = 0.0f; // 无障碍时无限射程；遇到地形仍由 TraceLaserUltReach 截断
    entity->lifeTicks = kLaserUltWarningTicks; // 预警阶段用 lifeTicks 记录预警时长
    entity->ageTicks = 0;
    entity->spawnTick = world.tick;
    return true;
}

void UpdateLaserSkillEntity(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    UpdateLaserEntity(world, entity, entityIndex);
}

} // namespace skill

} // namespace sf
