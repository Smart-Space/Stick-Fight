#include <algorithm>
#include <cmath>

#include "sim/ragdoll.h"
#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_combat.h"
#include "sim/world.h"

namespace sf {

namespace {

// 盾牌小技能 1：投掷盾牌（M，50%）。
constexpr int kShieldThrowDamageFallback = 13;        // JSON 未配置时的飞盾投掷伤害
constexpr float kShieldThrowSpeed = 640.0f;           // 飞盾初速度（世界单位/秒）
constexpr float kShieldThrowGravity = 360.0f;         // 飞盾飞行重力加速度（世界单位/秒²）
constexpr float kShieldThrowOutboundDistance = 520.0f; // 飞出阶段最大路程（超过后进入返程）
constexpr int kShieldThrowOutboundTicks = 110;        // 飞出阶段最长 tick（约 1.83 秒）
constexpr float kShieldThrowReturnSpeed = 680.0f;     // 返程追手速度（世界单位/秒）
constexpr float kShieldThrowReturnSteerAccel = 3200.0f; // 返程追手转向加速度（世界单位/秒²）
constexpr float kShieldThrowCatchRadius = 18.0f;      // 回到手心的捕获半径（世界单位）
constexpr int kShieldThrowLifeTicks = 480;            // 飞盾安全存活上限（8 秒）
constexpr float kShieldThrowRadiusMin = 7.0f;         // 飞盾碰撞半径下限（世界单位）
constexpr float kShieldThrowRadiusScale = 0.72f;      // 盾面碰撞半径 = 长度 * 该比例
constexpr float kShieldThrowMass = 2.4f;              // 飞盾等价质量（角色总质量记为 1）
constexpr float kShieldThrowRestitution = 0.72f;      // 飞盾撞到墙/平台/角色/武器后的反弹恢复系数
constexpr float kShieldThrowAngularInherit = 1.0f;    // 出手角速度继承倍率
constexpr float kShieldThrowSpinBias = 7.0f;          // 飞行时的基础自旋角速度（rad/s，仅视觉）
constexpr float kShieldThrowAngularDamping = 0.35f;   // 飞行自旋阻尼（1/s）
constexpr float kShieldThrowAngularSpeedLimit = 22.0f; // 飞行自旋角速度上限（rad/s）
constexpr int kShieldThrowTerrainSubSteps = 4;        // 飞盾撞地形检测子步数（防高速穿墙）

// 盾牌小技能 2：慢速新月冲击波（M，50%）。
constexpr int kShieldWaveDamageFallback = 9;         // JSON 未配置时的慢速新月伤害
constexpr float kShieldWaveSpeed = 175.0f;           // 比刀剑大招更慢的新月速度（世界单位/秒）
constexpr float kShieldWaveRadius = 36.0f;           // 新月碰撞半径（世界单位）

// 盾牌大招：以盾为起点的隔离光圈（Space）。
constexpr int kShieldRingDamageFallback = 7;         // JSON 未配置 ultimate_dmg 时的固定 7 点伤害
constexpr int kShieldRingLifeTicks = 52;             // 光圈从最小扩张到最大并消散的 tick（约 0.87 秒）
constexpr float kShieldRingStartRadius = 10.0f;      // 光圈起始半径（世界单位）
constexpr float kShieldRingMaxRadius = 240.0f;       // 光圈最大半径（世界单位）
constexpr float kShieldRingKnockback = 720.0f;       // 光圈弹飞敌人施加的冲量
constexpr float kShieldRingHitPad = 12.0f;           // 判定敌人被光圈扫到时附加的身体半径

float ShieldCross2(Vec2 a, Vec2 b) {
    return a.x * b.y - a.y * b.x;
}

Vec2 ShieldMoveTowardVec(Vec2 current, Vec2 target, float maxDelta) {
    const Vec2 delta = target - current;
    const float len = Length(delta);
    if (len <= maxDelta || len <= 1e-5f) {
        return target;
    }
    return current + delta * (maxDelta / len);
}

int ResolveShieldThrowDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kShieldThrowDamageFallback;
}

int ResolveShieldWaveDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kShieldWaveDamageFallback;
}

int ResolveShieldUltimateDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kShieldRingDamageFallback;
}

float ShieldThrowProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return 50.0f;
}

void SolveActorSkeletonForShield(const World& world, const Actor& actor, StickSkeleton& out) {
    if (actor.dead != 0) {
        SolveRagdollSkeleton(actor.ragdoll, 1.0f, out);
        return;
    }
    SolveStickSkeleton(world.tune, actor.pose, out);
}

// 取“盾牌自身”的空间位置：已掷出时取飞行中盾牌实体位置；在手时取持盾手位置
// （盾面中心与握点/手心重合）。
Vec2 FindShieldCenter(const World& world, int actorIndex, const StickSkeleton& skeleton) {
    const Actor& actor = world.actors[actorIndex];
    if (actor.weaponThrown != 0) {
        for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
            const SkillEntity& entity = world.skillEntities[i];
            if (entity.active != 0 && entity.kind == SKILL_ENTITY_SHIELD_THROWN &&
                entity.ownerIndex == static_cast<uint8_t>(actorIndex)) {
                return entity.pos;
            }
        }
    }
    return (actor.weaponHand != 0) ? skeleton.handR : skeleton.handL;
}

// 圆形飞盾 vs 一个角色的身体节点：返回最深重叠节点与从节点指向飞盾的法向。
bool FindShieldBodyOverlap(const World& world, const Actor& actor, Vec2 center, float radius,
                           Vec2& outPoint, Vec2& outNormal, BodyNode& outNode, float& outDepth) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    bool found = false;
    float bestDepth = 0.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        const Vec2 delta = center - node.center;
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
            outPoint = node.center + normal * node.radius;
            outNode = node;
        }
    }
    outDepth = bestDepth;
    return found;
}

// 飞盾撞角色：等大反向动量冲量反弹飞盾并推开目标；每个目标在一次接触中只结算一次伤害。
void ResolveShieldActors(World& world, SkillEntity& entity, float radius) {
    const Tuning& t = world.tune;
    const float shieldMass = std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass : kShieldThrowMass);
    const float rest = Clamp(entity.restitution, 0.0f, 0.95f);
    const float torsoMassRatio = Clamp(t.torsoMassRatio, 0.05f, 0.8f);
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0) {
            continue;
        }
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        Vec2 point{};
        Vec2 normal{};
        BodyNode node{};
        float depth = 0.0f;
        if (!FindShieldBodyOverlap(world, target, entity.pos, radius, point, normal, node, depth)) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit); // 接触断开，重新允许命中
            continue;
        }
        entity.pos += normal * (depth + 0.15f);
        const Vec2 actorVel =
            (target.dead != 0)
                ? RagdollBodyPointVelocity(target, node.part, node.limb, node.side, node.along, point)
                : (target.vel + target.pose.hipVel * torsoMassRatio);
        const float vn = Dot(entity.vel - actorVel, normal);
        if (vn < 0.0f) {
            // 盾牌必须从角色身上弹开（法向相对速度反射）；同时把约化质量动量传给角色。
            entity.vel -= normal * ((1.0f + rest) * vn);
            const float impulse = -(1.0f + rest) * vn / (1.0f / shieldMass + 1.0f);
            ApplyActorBodyImpulse(world, ti, normal * (-impulse), point, node.part, node.limb,
                                  node.side, node.along, normal);
        }
        if (target.dead == 0 && (entity.hitMask & bit) == 0) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
            skill::ApplySkillDamage(world, entity.ownerIndex, ti, entity.damage, point,
                                    normal * (-1.0f), entity.weaponKind,
                                    entity.spawnHitEffect != 0, entity.isUltimate != 0);
        }
    }
}

// 飞盾撞其他角色手中的武器：交给通用武器-圆形实体碰撞（受力道/恢复系数影响）。
void ResolveShieldHeldWeapons(World& world, SkillEntity& entity, float radius) {
    const float shieldMass = std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass : kShieldThrowMass);
    for (int ownerIndex = 0; ownerIndex < MAX_ACTORS; ++ownerIndex) {
        if (ownerIndex == entity.ownerIndex) {
            continue;
        }
        Actor& owner = world.actors[ownerIndex];
        if (owner.active == 0 || owner.dead != 0 || owner.weaponThrown != 0) {
            continue;
        }
        const WeaponPose& wp = owner.weaponPose;
        const WeaponTuning heldTuning = EffectiveWeaponTuning(owner);
        const WeaponStrikeProfile heldStrike = ResolveWeaponStrike(owner.weaponKind, heldTuning);
        Vec2 heldPoints[6];
        float heldRadii[6];
        const int heldSamples = SampleHeldWeaponBody(heldTuning, wp, heldStrike, 0.0f,
                                                     1.0f, 6, heldPoints, heldRadii, nullptr);
        bool touch = false;
        for (int si = 0; si < heldSamples; ++si) {
            const float rSum = radius + heldRadii[si];
            if (LengthSq(heldPoints[si] - entity.pos) < rSum * rSum) {
                touch = true;
                break;
            }
        }
        if (!touch) {
            continue;
        }
        Vec2 posCopy = entity.pos;
        Vec2 velCopy = entity.vel;
        if (ResolveWeaponVsCircleEntity(world, ownerIndex, posCopy, radius, velCopy, shieldMass)) {
            entity.pos = posCopy;
            entity.vel = velCopy;
            ++entity.bounceCount;
        }
    }
}

// 飞盾撞其他飞行中的物理技能实体（投掷武器/飞盾/榴弹）：按圆形近似反弹双方。
void ResolveShieldVsThrownEntities(World& world, SkillEntity& entity, int selfIndex, float radius) {
    const float mass = std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass : kShieldThrowMass);
    const float rest = Clamp(entity.restitution, 0.0f, 0.95f);
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        if (i == selfIndex) {
            continue;
        }
        SkillEntity& other = world.skillEntities[i];
        if (other.active == 0 || other.ownerIndex == entity.ownerIndex ||
            (entity.collisionMask & other.collisionLayer) == 0) {
            continue;
        }
        const float otherRadius = SkillApproxRadius(other, 3.0f, 0.22f);
        const Vec2 delta = entity.pos - other.pos;
        const float rSum = radius + otherRadius;
        const float distSq = LengthSq(delta);
        if (distSq >= rSum * rSum) {
            continue;
        }
        const float dist = std::sqrt(distSq);
        const Vec2 normal = (dist > 1e-4f) ? (delta / dist) : Vec2{1.0f, 0.0f};
        entity.pos += normal * (rSum - dist + 0.15f);
        const float vn = Dot(entity.vel - other.vel, normal);
        if (vn < 0.0f) {
            const float otherMass = 1.0f;
            const float impulse = -(1.0f + rest) * vn / (1.0f / mass + 1.0f / otherMass);
            entity.vel += normal * (impulse / mass);
            other.vel -= normal * (impulse / otherMass);
            ++entity.bounceCount;
        }
    }
}

void FinishShieldThrow(World& world, SkillEntity& entity, bool caught) {
    if (entity.ownerIndex < MAX_ACTORS) {
        Actor& owner = world.actors[entity.ownerIndex];
        if (owner.weaponThrown != 0) {
            owner.weaponThrown = 0;
            if (caught) {
                StickSkeleton skel{};
                SolveActorSkeletonForShield(world, owner, skel);
                const Vec2 handPos = (owner.weaponHand != 0) ? skel.handR : skel.handL;
                owner.weaponPose.grip = handPos;
                owner.weaponPose.prevGrip = handPos;
                owner.weaponPose.gripVel = {};
                owner.weaponPose.angle = WrapAngle(entity.angle);
                owner.weaponPose.prevAngle = owner.weaponPose.angle;
                owner.weaponPose.angularVel = entity.angularVel;
            }
        }
    }
    entity.active = 0;
}

void EmitShieldSmoke(World& world, const SkillEntity& ring, const SkillEntity& target) {
    const uint32_t serial = world.hitSerial + 1u;
    world.hitSerial = serial;
    HitEvent& event = world.hitEvents[world.hitEventHead];
    event = HitEvent{};
    event.serial = serial;
    event.weaponKind = ring.weaponKind;
    event.attackerIndex = ring.ownerIndex;
    event.targetIndex = target.ownerIndex;
    event.point = target.pos;
    event.valid = 1;
    event.effectKind = HIT_EVENT_GENERIC_SMOKE;
    world.hitEventHead = (world.hitEventHead + 1u) % static_cast<uint32_t>(MAX_HIT_EVENTS);
}

} // namespace

namespace skill {

bool ActivateShieldSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (actor.weaponThrown != 0) {
        return false; // 盾牌离手飞行期间不能再次施放小技能
    }

    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);

    // 50% 投出盾牌，50% 放出慢速新月冲击波（概率取 JSON 第一个技能配置）。
    const uint32_t roll = NextRandom(world.rngState) % 100u;
    const bool throwShield = static_cast<float>(roll) < ShieldThrowProbability(actor);

    if (throwShield) {
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            return false;
        }
        const float length = std::max(4.0f, actor.weaponTuning.length);
        const float radius = std::max(kShieldThrowRadiusMin, length * kShieldThrowRadiusScale);
        const float releaseAngle = WrapAngle(actor.weaponPose.angle);
        entity->kind = SKILL_ENTITY_SHIELD_THROWN;
        ConfigureSkillCollision(*entity);
        entity->ownerIndex = static_cast<uint8_t>(actorIndex);
        entity->weaponKind = static_cast<uint8_t>(WeaponKind::Shield);
        entity->phase = 0; // 0 = 飞出弹射，1 = 飞回持有者
        entity->hitMask = 0;
        entity->weaponHitMask = 0;
        entity->spawnHitEffect = 1;
        entity->damage = ResolveShieldThrowDamage(actor);
        entity->ageTicks = 0;
        entity->lifeTicks = kShieldThrowLifeTicks;
        entity->pos = handPos; // 盾面中心与握点/手心重合
        entity->prevPos = handPos;
        entity->origin = handPos;
        entity->dir = handDir;
        entity->vel = handDir * kShieldThrowSpeed;
        entity->angle = releaseAngle;
        entity->prevAngle = releaseAngle;
        entity->angularVel = Clamp(actor.weaponPose.angularVel * kShieldThrowAngularInherit +
                                       kShieldThrowSpinBias,
                                   -kShieldThrowAngularSpeedLimit, kShieldThrowAngularSpeedLimit);
        entity->angularDamping = kShieldThrowAngularDamping;
        entity->angularSpeedLimit = kShieldThrowAngularSpeedLimit;
        entity->radius = radius;
        entity->length = length;
        entity->bladeRadius = radius;
        entity->traveled = 0.0f;
        entity->maxDistance = kShieldThrowOutboundDistance;
        entity->returnSpeed = kShieldThrowReturnSpeed;
        entity->catchRadius = kShieldThrowCatchRadius;
        entity->returnSteerAccel = kShieldThrowReturnSteerAccel;
        entity->restitution = kShieldThrowRestitution;
        entity->knockMass = kShieldThrowMass;
        actor.weaponThrown = 1; // 离手期间隐藏手持盾牌
        return true;
    }

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->kind = SKILL_ENTITY_CRESCENT_WAVE;
    ConfigureSkillCollision(*entity);
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Shield);
    entity->phase = 0;
    entity->hitMask = 0;
    entity->weaponHitMask = 0;
    entity->spawnTick = world.tick;
    entity->spawnHitEffect = 1;
    entity->damage = ResolveShieldWaveDamage(actor);
    entity->ageTicks = 0;
    entity->lifeTicks = 0;
    entity->pos = handPos;
    entity->prevPos = handPos;
    entity->origin = handPos;
    entity->dir = handDir;
    entity->vel = handDir * kShieldWaveSpeed;
    entity->angle = std::atan2(handDir.y, handDir.x);
    entity->prevAngle = entity->angle;
    entity->radius = kShieldWaveRadius;
    entity->traveled = 0.0f;
    entity->maxDistance = 0.0f;
    return true;
}

bool ActivateShieldUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    const Vec2 origin = FindShieldCenter(world, actorIndex, skeleton);
    Vec2 baseDir{};
    Vec2 handPos{};
    SolveWeaponHandAim(actor, skeleton, handPos, baseDir);
    if (LengthSq(baseDir) < 1e-6f) {
        baseDir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f};
    }
    baseDir = Normalize(baseDir);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->kind = SKILL_ENTITY_SHIELD_RING;
    ConfigureSkillCollision(*entity);
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Shield);
    entity->isUltimate = 1; // 盾牌大招隔离光圈：致命击杀会断头
    entity->phase = 0;
    entity->hitMask = 0;
    entity->spawnHitEffect = 1;
    entity->damage = ResolveShieldUltimateDamage(actor);
    entity->knockback = kShieldRingKnockback;
    entity->ageTicks = 0;
    entity->lifeTicks = kShieldRingLifeTicks;
    entity->pos = origin;
    entity->prevPos = origin;
    entity->origin = origin;
    entity->dir = baseDir;
    entity->angle = std::atan2(baseDir.y, baseDir.x);
    entity->prevAngle = entity->angle;
    entity->radius = kShieldRingStartRadius;
    entity->bladeRadius = kShieldRingStartRadius; // 起始半径
    entity->maxDistance = kShieldRingMaxRadius;   // 最大半径
    return true;
}

void UpdateShieldThrown(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    const float radius = std::max(4.0f, entity.radius);

    if (entity.phase == 0) {
        // 去程：重力抛物线 + 子步扫掠撞地形（墙/实心块/单向平台）反弹。
        entity.vel.y -= kShieldThrowGravity * DT;
        const float subDt = DT / static_cast<float>(kShieldThrowTerrainSubSteps);
        for (int sub = 0; sub < kShieldThrowTerrainSubSteps; ++sub) {
            entity.pos += entity.vel * subDt;
            entity.traveled += Length(entity.vel) * subDt;
            ResolveCircleTerrainBounce(world, entity, radius, TCOL_MASK_WEAPON_BOUNCE_ALL);
        }
        ResolveShieldActors(world, entity, radius);
        ResolveShieldHeldWeapons(world, entity, radius);
        ResolveShieldVsThrownEntities(world, entity, entityIndex, radius);

        entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);
        if (entity.angularDamping > 0.0f) {
            entity.angularVel *= std::max(0.0f, 1.0f - entity.angularDamping * DT);
        }
        entity.angularVel = Clamp(entity.angularVel, -kShieldThrowAngularSpeedLimit,
                                  kShieldThrowAngularSpeedLimit);

        if (entity.traveled >= entity.maxDistance || entity.ageTicks >= kShieldThrowOutboundTicks) {
            entity.phase = 1; // 达到路程/时间上限，进入返程
        }
    } else {
        // 返程：用有限转向加速度追向持有者当前持盾手，回到手心即恢复手持状态。
        Vec2 targetHand = entity.origin;
        bool hasOwner = false;
        if (entity.ownerIndex < MAX_ACTORS) {
            const Actor& owner = world.actors[entity.ownerIndex];
            if (owner.active != 0) {
                StickSkeleton skel{};
                SolveActorSkeletonForShield(world, owner, skel);
                targetHand = (owner.weaponHand != 0) ? skel.handR : skel.handL;
                hasOwner = true;
            }
        }
        const Vec2 toOwner = targetHand - entity.pos;
        const float dist = Length(toOwner);
        if (hasOwner && dist <= entity.catchRadius) {
            FinishShieldThrow(world, entity, true);
            return;
        }
        const Vec2 dir = (dist > 1e-5f) ? (toOwner / dist) : entity.dir;
        entity.dir = dir;
        const Vec2 desiredVel = dir * entity.returnSpeed;
        if (entity.returnSteerAccel > 0.0f) {
            entity.vel = ShieldMoveTowardVec(entity.vel, desiredVel, entity.returnSteerAccel * DT);
        } else {
            entity.vel = desiredVel;
        }
        entity.pos += entity.vel * DT;
        // 返程同样保持打击：与去程相同地结算角色碰撞与伤害（盾牌/锤子共用）。
        ResolveShieldActors(world, entity, radius);
        entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);
        if (entity.angularDamping > 0.0f) {
            entity.angularVel *= std::max(0.0f, 1.0f - entity.angularDamping * DT);
        }
        entity.angularVel = Clamp(entity.angularVel, -kShieldThrowAngularSpeedLimit,
                                  kShieldThrowAngularSpeedLimit);
    }

    if (entity.ageTicks >= entity.lifeTicks) {
        FinishShieldThrow(world, entity, false);
    }
}

void UpdateShieldRing(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    const float startRadius = std::max(1.0f, entity.bladeRadius);
    const float maxRadius = std::max(startRadius + 1.0f, entity.maxDistance);
    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float u = Clamp(static_cast<float>(entity.ageTicks) / life, 0.0f, 1.0f);
    const float eased = 1.0f - (1.0f - u) * (1.0f - u); // 先快后慢地扩张
    entity.radius = startRadius + (maxRadius - startRadius) * eased;
    entity.pos = entity.origin;

    // 1) 弹飞并伤害光圈扫到的所有敌人：同一连续接触每个目标只结算一次，
    //    离开光圈范围后清除掩码位，再次被扩散的光圈扫到可再次造成伤害。
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0) {
            continue;
        }
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        const Vec2 delta = target.pos - entity.origin;
        const float dist = Length(delta);
        if (dist > entity.radius + kShieldRingHitPad) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            continue;
        }
        if ((entity.hitMask & bit) != 0) {
            continue;
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        Vec2 away = (dist > 1e-4f) ? (delta / dist) : entity.dir;
        if (LengthSq(away) < 1e-6f) {
            away = {static_cast<float>(world.actors[entity.ownerIndex].facing >= 0 ? 1 : -1), 0.0f};
        }
        const Vec2 point = target.pos - away * 12.0f;
        if (target.dead == 0) {
            skill::ApplySkillDamage(world, entity.ownerIndex, ti, entity.damage, point, away,
                                    entity.weaponKind,
                                    entity.spawnHitEffect != 0, entity.isUltimate != 0);
        }
        if (entity.knockback > 0.0f) {
            ApplyActorBodyImpulse(world, ti, away * entity.knockback, point, BODY_TORSO, LIMB_NONE,
                                  0, 0.5f, away);
        }
    }

    // 2) 隔离武器技能：实体弹射物被弹开，能量/区域类技能被消除。
    // （当前 World 尚无独立“可动地图实体”池；未来接入时在此对光圈扫到的实体施加径向推力。）
    for (int ei = 0; ei < MAX_SKILL_ENTITIES; ++ei) {
        if (ei == entityIndex) {
            continue;
        }
        SkillEntity& other = world.skillEntities[ei];
        if (other.active == 0 || other.ownerIndex == entity.ownerIndex) {
            continue;
        }
        const bool lo = (ei < 64);
        const uint64_t bit = lo ? (1ull << ei) : (1ull << (ei - 64));
        if (((lo ? entity.effectHitLo : entity.effectHitHi) & bit) != 0) {
            continue;
        }
        const float otherRadius = SkillApproxRadius(other, 4.0f, 0.25f);
        const Vec2 delta = other.pos - entity.origin;
        const float dist = Length(delta);
        if (dist > entity.radius + otherRadius) {
            continue;
        }
        if (lo) {
            entity.effectHitLo |= bit;
        } else {
            entity.effectHitHi |= bit;
        }
        if ((other.collisionFlags & SCF_RING_BOUNCE) != 0) {
            Vec2 away = (dist > 1e-4f) ? (delta / dist) : entity.dir;
            if (LengthSq(away) < 1e-6f) {
                away = {1.0f, 0.0f};
            }
            Vec2 vel = other.vel;
            const float vn = Dot(vel, away);
            if (vn < 0.0f) {
                vel -= away * (2.0f * vn); // 径向反弹
            }
            const float speed = Length(vel);
            if (speed < 220.0f) {
                vel = away * 220.0f;
            } else {
                vel += away * 90.0f;
            }
            other.vel = vel;
            other.pos = entity.origin + away * (entity.radius + otherRadius + 2.0f);
            other.prevPos = other.pos;
            other.dir = Normalize(other.vel);
            other.angle = std::atan2(other.dir.y, other.dir.x);
            other.angularVel += (ShieldCross2(away, other.dir) >= 0.0f ? 1.0f : -1.0f) * 5.0f;
        } else {
            EmitShieldSmoke(world, entity, other);
            other.active = 0; // 能量/区域类武器技能直接消失
        }
    }

    if (entity.ageTicks >= entity.lifeTicks) {
        entity.active = 0;
    }
}

} // namespace skill

} // namespace sf
