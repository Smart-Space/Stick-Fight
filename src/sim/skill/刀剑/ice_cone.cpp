#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/world.h"

namespace sf {

namespace {

// 冰锥小技能 1（60%）：若干细小冰刺带沿指向方向冲刺，无限射程但不可穿墙，
// 可被其他手持武器/武器类技能实体格挡；每条冰刺带碰触敌人造成一次伤害；
// 部分冰刺带带有持有者颜色（phase=1）。
constexpr float kIceConeShardProbabilityFallback = 60.0f; // JSON 未配置时冰刺带分支概率（%）
constexpr int kIceConeShardDamageFallback = 5;            // JSON 未配置时每条冰刺带伤害
constexpr int kIceConeShardCount = 5;                     // 一次生成的细小冰刺带数量
constexpr float kIceConeShardSpacing = 10.0f;             // 相邻冰刺带的横向间距（世界单位）
constexpr float kIceConeShardSpeed = 1250.0f;             // 冰刺带冲刺速度（世界单位/秒）
constexpr float kIceConeShardRadius = 5.0f;               // 冰刺带碰撞半径（世界单位）
constexpr float kIceConeShardMass = 0.8f;                 // 冰刺带物理碰撞等效质量
constexpr float kIceConeShardRestitution = 0.35f;         // 冰刺带被物理碰撞弹开时的恢复系数
constexpr float kIceConeShardKnockback = 180.0f;          // 每条冰刺带命中时沿飞行方向施加的撞击冲量
constexpr float kIceConeShardHalfLength = 12.0f;          // 冰刺带作为碰撞胶囊的半长（世界单位）
constexpr int kIceConeShardCapsuleSamples = 4;            // 冰刺带碰撞胶囊采样点数量
constexpr int kIceConeShardWeaponClashSamples = 6;        // 手持武器格挡采样点数量
constexpr float kIceConeShardTerrainStep = 2.0f;          // 冰刺带地形扫掠采样间距（世界单位）

// 冰锥小技能 2（40%）：一个大冰锥砸向指向方向，无视地形、有限射程，
// 每个目标造成一次伤害；会与其他角色的技能实体发生物理碰撞。
constexpr int kIceConeBigDamageFallback = 14;             // JSON 未配置时大冰锥伤害
constexpr float kIceConeBigSpeed = 760.0f;                // 大冰锥飞行速度（世界单位/秒）
constexpr float kIceConeBigRadius = 15.0f;                // 大冰锥碰撞半径（世界单位）
constexpr float kIceConeBigMaxDistance = 460.0f;          // 大冰锥有限射程（世界单位）
constexpr int kIceConeBigLifeTicks = 600;                 // 大冰锥安全存活上限（tick，防止长期滞留）
constexpr float kIceConeBigMass = 3.2f;                   // 大冰锥物理碰撞等效质量（比细小冰刺更重）
constexpr float kIceConeBigRestitution = 0.55f;           // 大冰锥与技能实体物理碰撞的恢复系数
constexpr float kIceConeBigKnockback = 720.0f;            // 大冰锥命中时沿飞行方向施加的撞击冲量
constexpr float kIceConeBigCollisionSkin = 0.20f;         // 物理碰撞分离后的额外间隙（世界单位）

// 共用参数。
constexpr float kIceConeOutOfBoundsMargin = 160.0f;       // 飞出地图该距离后回收无限射程实体（世界单位）
constexpr float kIceConeWeaponLengthMin = 4.0f;           // 冰锥武器长度下限（世界单位）

// 冰锥大招（Space）：刀剑类通用三道新月冲击波，冷却与伤害由当前武器数据决定。
constexpr int kIceConeUltDamageFallback = 20;             // JSON 未配置时大招伤害

Vec2 IceConeNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

float IceConeShardProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return kIceConeShardProbabilityFallback;
}

int IceConeShardDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kIceConeShardDamageFallback;
}

int IceConeBigDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kIceConeBigDamageFallback;
}

int IceConeUltDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kIceConeUltDamageFallback;
}

// 扫掠圆 vs 一个角色的身体节点：返回最早接触的进度、体表接触点与从弹道指向身体的法向。
bool FindIceConeActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end, float radius,
                         float& outFraction, Vec2& outPoint, Vec2& outNormal) {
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
        const Vec2 center = start + segment * fraction;
        const Vec2 delta = node.center - center;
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
void ApplyIceConeSweptDamage(World& world, SkillEntity& entity, Vec2 start, Vec2 end) {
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
        float fraction = 1.0f;
        if (!FindIceConeActorHit(world, target, start, end, entity.radius, fraction, point,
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
        // 撞击冲量：两个小技能沿当前飞行/撞击方向对目标施加冲量。
        if (entity.knockback > 0.0f) {
            const Vec2 knockDir = IceConeNormalizeOr(entity.vel, IceConeNormalizeOr(entity.dir, normal));
            ApplyActorBodyImpulse(world, ti, knockDir * (entity.knockback * entity.knockbackScale),
                                  point, BODY_TORSO, LIMB_NONE, 0, 0.5f, knockDir);
        }
    }
}

// 碰撞后同步对方技能实体的朝向（只改速度方向；投掷武器/回旋镖等自旋角度保持不变）。
void SyncIceConeOtherDirection(SkillEntity& other) {
    const float speed = Length(other.vel);
    if (speed <= 1e-4f) {
        return;
    }
    other.dir = other.vel / speed;
    if ((other.collisionFlags & SCF_SYNC_ANGLE_ON_PUSH) != 0) {
        other.angle = std::atan2(other.dir.y, other.dir.x);
    }
}

// 大冰锥与其他技能实体的物理碰撞：位置分离 + 动量交换。
// 刀剑类新月冲击波带 SCF_IMMOVABLE（无限质量），只把大冰锥弹开。
void ResolveIceConeSkillCollision(World& world, SkillEntity& cone,
                                  const SkillEntityHit& collision) {
    if (collision.entityIndex < 0 || collision.entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& other = world.skillEntities[collision.entityIndex];
    if (other.active == 0) {
        return;
    }
    const bool immovable = (other.collisionFlags & SCF_IMMOVABLE) != 0;
    const float coneMass = cone.knockMass > 0.01f ? cone.knockMass : kIceConeBigMass;
    const float invCone = 1.0f / std::max(0.05f, coneMass);
    const float invOther = immovable ? 0.0f : 1.0f / std::max(0.05f, SkillEntityMass(other));
    const float invSum = invCone + invOther;
    if (invSum <= 1e-8f) {
        return;
    }
    Vec2 normal = collision.normal;
    if (LengthSq(normal) < 1e-8f) {
        const Vec2 fallbackDir = Normalize(cone.vel);
        normal = (LengthSq(fallbackDir) > 1e-8f) ? (-fallbackDir) : Vec2{0.0f, 1.0f};
    } else {
        normal = Normalize(normal);
    }

    // 位置分离：按质量反比推开，冲击波只推开大冰锥。
    cone.pos += normal * (collision.depth * (invCone / invSum) + kIceConeBigCollisionSkin);
    if (invOther > 0.0f) {
        other.pos -= normal * (collision.depth * (invOther / invSum));
    }

    // 速度冲量：只有相互接近时交换动量，避免重叠时反复抖动。
    const Vec2 relativeVel = cone.vel - other.vel;
    const float vn = Dot(relativeVel, normal);
    if (vn < 0.0f) {
        const float restitution = Clamp(cone.restitution, 0.0f, 1.0f);
        const float impulse = -(1.0f + restitution) * vn / invSum;
        cone.vel += normal * (impulse * invCone);
        if (invOther > 0.0f) {
            other.vel -= normal * (impulse * invOther);
            SyncIceConeOtherDirection(other);
        }
    }

    const float coneSpeed = Length(cone.vel);
    if (coneSpeed > 1e-4f) {
        cone.dir = cone.vel / coneSpeed;
        cone.angle = std::atan2(cone.dir.y, cone.dir.x);
    }
}

// 扫掠圆 vs 静态圆：返回最早接触的进度与接触法向（从静态圆指向弹道圆心）。
bool IceConeSweptCircleVsCircle(Vec2 start, Vec2 end, float radius, Vec2 center,
                                float centerRadius, float& outFraction, Vec2& outNormal) {
    const float sumRadius = radius + centerRadius;
    const Vec2 motion = end - start;
    const Vec2 offset = start - center;
    const float a = LengthSq(motion);
    const float c = LengthSq(offset) - sumRadius * sumRadius;
    if (c <= 0.0f) {
        outFraction = 0.0f;
        if (a > 1e-10f) {
            outNormal = -motion / std::sqrt(a);
        } else if (LengthSq(offset) > 1e-8f) {
            outNormal = Normalize(offset);
        } else {
            outNormal = {1.0f, 0.0f};
        }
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
    const Vec2 hit = start + motion * t;
    const Vec2 delta = hit - center;
    const float dist = Length(delta);
    outFraction = t;
    outNormal = (dist > 1e-4f) ? (delta / dist) : (-motion / std::sqrt(a));
    return true;
}

// 细小冰刺带 vs 其他角色手持武器：按胶囊采样，可被任意手持武器格挡。
bool FindIceConeShardHeldWeaponHit(const World& world, const SkillEntity& entity, Vec2 start,
                                   Vec2 end, float& outFraction, int& outOwner,
                                   Vec2& outNormal, Vec2& outContact) {
    const Vec2 shardDir =
        IceConeNormalizeOr(entity.dir, IceConeNormalizeOr(entity.vel, {1.0f, 0.0f}));
    const float halfLen = std::max(0.0f, entity.length) * 0.5f;
    bool found = false;
    float bestFraction = 1.0f;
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
        Vec2 heldPoints[kIceConeShardWeaponClashSamples];
        float heldRadii[kIceConeShardWeaponClashSamples];
        const int heldCount = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, heldStart, heldEnd,
            kIceConeShardWeaponClashSamples, heldPoints, heldRadii, nullptr);
        for (int ownerSample = 0; ownerSample < heldCount; ++ownerSample) {
            for (int si = 0; si < kIceConeShardCapsuleSamples; ++si) {
                const float u = static_cast<float>(si) /
                                static_cast<float>(kIceConeShardCapsuleSamples - 1);
                const float offset = (-1.0f + 2.0f * u) * halfLen;
                const Vec2 sampleStart = start + shardDir * offset;
                const Vec2 sampleEnd = end + shardDir * offset;
                float fraction = 1.0f;
                Vec2 normal{};
                if (!IceConeSweptCircleVsCircle(sampleStart, sampleEnd, entity.radius,
                                                heldPoints[ownerSample], heldRadii[ownerSample],
                                                fraction, normal)) {
                    continue;
                }
                if (found && fraction >= bestFraction) {
                    continue;
                }
                found = true;
                bestFraction = fraction;
                outOwner = ownerIndex;
                outNormal = normal;
                outContact = sampleStart + (sampleEnd - sampleStart) * fraction;
            }
        }
    }
    outFraction = bestFraction;
    return found;
}

void DeactivateIceConeIfOutOfBounds(const World& world, SkillEntity& entity) {
    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    if (entity.pos.x < -kIceConeOutOfBoundsMargin ||
        entity.pos.x > worldW + kIceConeOutOfBoundsMargin ||
        entity.pos.y < -kIceConeOutOfBoundsMargin ||
        entity.pos.y > worldH + kIceConeOutOfBoundsMargin) {
        entity.active = 0;
    }
}

int FreeIceConeSkillSlots(const World& world) {
    int freeCount = 0;
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        freeCount += world.skillEntities[i].active == 0 ? 1 : 0;
    }
    return freeCount;
}

void UpdateIceConeShard(World& world, int selfIndex, SkillEntity& entity) {
    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;
    const Vec2 shardDir =
        IceConeNormalizeOr(entity.dir, IceConeNormalizeOr(entity.vel, {1.0f, 0.0f}));
    const float halfLen = std::max(0.0f, entity.length) * 0.5f;

    // 找最早的阻挡（地形/手持武器/武器类技能实体）；角色不阻挡冰刺带，仍按命中结算。
    bool blocked = false;
    uint8_t blockKind = 0; // 1=地形 2=手持武器 3=武器类技能实体
    int blockerIndex = -1;
    float blockFraction = 1.0f;

    // 地形：用冰刺前端（胶囊前缘）做圆形扫掠，保证整条冰刺撞墙即停、不可穿墙。
    {
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        float depth = 0.0f;
        if (FindSweptTerrainHit(world, start + shardDir * halfLen, end + shardDir * halfLen,
                                entity.radius, TCOL_MASK_WEAPON_BOUNCE_ALL,
                                kIceConeShardTerrainStep, true, fraction, point, normal, depth) &&
            (!blocked || fraction < blockFraction)) {
            blocked = true;
            blockKind = 1;
            blockFraction = fraction;
        }
    }
    // 手持武器格挡。
    Vec2 weaponContact{};
    {
        float fraction = 1.0f;
        int ownerIndex = -1;
        Vec2 normal{};
        Vec2 contact{};
        if (FindIceConeShardHeldWeaponHit(world, entity, start, end, fraction, ownerIndex,
                                          normal, contact) &&
            (!blocked || fraction < blockFraction)) {
            blocked = true;
            blockKind = 2;
            blockerIndex = ownerIndex;
            blockFraction = fraction;
            weaponContact = contact;
        }
    }
    // 他方武器类技能实体（投掷武器/飞盾/流星锤等）格挡。
    {
        SkillEntityHit hit{};
        if (QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, entity.radius,
                                SCOL_WEAPON_BODY, SSQ_CIRCLE_OR_SPIN, false, hit) &&
            (!blocked || hit.fraction < blockFraction)) {
            blocked = true;
            blockKind = 3;
            blockerIndex = hit.entityIndex;
            blockFraction = hit.fraction;
        }
    }

    if (blocked) {
        const Vec2 hitPos = start + (end - start) * blockFraction;
        // 只结算到达阻挡点之前的角色伤害；阻挡点之后的角色不会被穿过墙体的冰刺命中。
        ApplyIceConeSweptDamage(world, entity, start, hitPos);
        if (blockKind == 2 && blockerIndex >= 0 && blockerIndex < MAX_ACTORS) {
            // 用命中的胶囊采样点并沿冲刺方向略微压入武器，确保武器获得真实反作用。
            Vec2 posCopy = weaponContact + shardDir * 1.0f;
            Vec2 velCopy = entity.vel;
            (void)ResolveWeaponVsCircleEntity(world, blockerIndex, posCopy, entity.radius,
                                              velCopy, kIceConeShardMass);
        }
        entity.pos = hitPos;
        entity.traveled += Length(hitPos - start);
        entity.active = 0;
        return;
    }

    ApplyIceConeSweptDamage(world, entity, start, end);
    entity.pos = end;
    entity.traveled += Length(end - start);

    const float speed = Length(entity.vel);
    if (speed > 1e-4f) {
        entity.dir = entity.vel / speed;
    }
    DeactivateIceConeIfOutOfBounds(world, entity);
}

void UpdateIceConeBig(World& world, int selfIndex, SkillEntity& entity) {
    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;
    Vec2 pathEnd = end;

    SkillEntityHit collision{};
    if (QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, entity.radius,
                            entity.collisionMask, SSQ_PHYSICAL, true, collision)) {
        const Vec2 segment = end - start;
        pathEnd = start + segment * collision.fraction;
        entity.pos = pathEnd;
        ResolveIceConeSkillCollision(world, entity, collision);
    } else {
        entity.pos = end;
    }

    // 角色伤害沿本 tick 实际到达碰撞点前的扫掠路径结算（物理碰撞只改变后续飞行方向）。
    ApplyIceConeSweptDamage(world, entity, start, pathEnd);
    entity.traveled += Length(pathEnd - start);

    if (entity.maxDistance > 0.0f && entity.traveled >= entity.maxDistance) {
        entity.active = 0;
        return;
    }
    if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
        entity.active = 0;
        return;
    }
    DeactivateIceConeIfOutOfBounds(world, entity);
}

} // namespace

namespace skill {

bool ActivateIceConeSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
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
        IceConeNormalizeOr(handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});

    // 发射起点取冰锥尖端（手心沿当前武器指向延伸一个武器长度），飞行方向取小臂指向。
    const float weaponLength = std::max(kIceConeWeaponLengthMin, actor.weaponTuning.length);
    const Vec2 weaponDir = IceConeNormalizeOr(
        {std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)}, dir);
    const Vec2 tip = handPos + weaponDir * weaponLength;

    // 概率抽取：60% 细小冰刺带；其余进入 40% 大冰锥分支。
    const uint32_t roll = NextRandom(world.rngState) % 100u;
    const bool spawnShards = static_cast<float>(roll) < IceConeShardProbability(actor);

    if (spawnShards) {
        if (FreeIceConeSkillSlots(world) < kIceConeShardCount) {
            return false;
        }
        const Vec2 side{-dir.y, dir.x};
        const int damage = IceConeShardDamage(actor);
        for (int i = 0; i < kIceConeShardCount; ++i) {
            SkillEntity* entity = SpawnSkillEntity(world);
            if (entity == nullptr) {
                return true; // 已生成的部分保留，避免抽空槽位
            }
            const float offset =
                (static_cast<float>(i) - static_cast<float>(kIceConeShardCount - 1) * 0.5f) *
                kIceConeShardSpacing;
            const Vec2 origin = tip + side * offset;
            entity->kind = SKILL_ENTITY_ICE_CONE_SHARD;
            ConfigureSkillCollision(*entity);
            entity->ownerIndex = static_cast<uint8_t>(actorIndex);
            entity->weaponKind = static_cast<uint8_t>(WeaponKind::IceCone);
            entity->phase = ((i & 1) != 0) ? 1 : 0; // 部分冰刺带带持有者颜色
            entity->hitMask = 0;
            entity->spawnHitEffect = 1; // 命中沿用冰锥（打刀血丝）特效
            entity->damage = damage;
            entity->knockback = kIceConeShardKnockback; // 冰刺带撞击冲量
            entity->knockbackScale = 1.0f;
            entity->knockMass = kIceConeShardMass;
            entity->restitution = kIceConeShardRestitution;
            entity->ageTicks = 0;
            entity->spawnTick = world.tick;
            entity->lifeTicks = 0; // 无限射程：不按时间过期，飞出地图后回收
            entity->pos = origin;
            entity->prevPos = origin;
            entity->origin = origin;
            entity->dir = dir;
            entity->vel = dir * kIceConeShardSpeed;
            entity->angle = std::atan2(dir.y, dir.x);
            entity->prevAngle = entity->angle;
            entity->radius = kIceConeShardRadius;
            entity->length = kIceConeShardHalfLength * 2.0f; // 物理碰撞胶囊总长
            entity->maxDistance = 0.0f;
            entity->traveled = 0.0f;
        }
        return true;
    }

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->kind = SKILL_ENTITY_ICE_CONE_BIG;
    ConfigureSkillCollision(*entity);
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::IceCone);
    entity->phase = 0;
    entity->hitMask = 0;
    entity->spawnHitEffect = 1; // 命中沿用冰锥（打刀血丝）特效
    entity->damage = IceConeBigDamage(actor);
    entity->knockback = kIceConeBigKnockback; // 大冰锥撞击冲量
    entity->knockbackScale = 1.0f;
    entity->knockMass = kIceConeBigMass;
    entity->restitution = kIceConeBigRestitution;
    entity->ageTicks = 0;
    entity->spawnTick = world.tick;
    entity->lifeTicks = kIceConeBigLifeTicks;
    entity->pos = tip;
    entity->prevPos = tip;
    entity->origin = tip;
    entity->dir = dir;
    entity->vel = dir * kIceConeBigSpeed;
    entity->angle = std::atan2(dir.y, dir.x);
    entity->prevAngle = entity->angle;
    entity->radius = kIceConeBigRadius;
    entity->maxDistance = kIceConeBigMaxDistance;
    entity->traveled = 0.0f;
    return true;
}

bool ActivateIceConeUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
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
        IceConeNormalizeOr(handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    return SpawnCrescentUltimate(world, actorIndex, handPos, dir, IceConeUltDamage(actor),
                                 static_cast<uint8_t>(WeaponKind::IceCone));
}

void UpdateIceConeSkillEntity(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    if (entity.kind == SKILL_ENTITY_ICE_CONE_SHARD) {
        UpdateIceConeShard(world, entityIndex, entity);
    } else if (entity.kind == SKILL_ENTITY_ICE_CONE_BIG) {
        UpdateIceConeBig(world, entityIndex, entity);
    }
}

} // namespace skill

} // namespace sf
