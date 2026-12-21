#include <algorithm>
#include <cmath>

#include "sim/ragdoll.h"
#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/world.h"

namespace sf {

namespace {

// 小技能 1（70%）：远距离掷出流星锤（白线连着），撞地形/角色/武器/技能实体反弹后飞回，伤害 13。
constexpr float kMeteorThrowSpeedFar = 740.0f;             // 远掷初速度（世界单位/秒）
constexpr float kMeteorThrowGravityFar = 320.0f;           // 远掷飞行重力加速度（世界单位/秒²）
constexpr float kMeteorThrowMaxDistanceFar = 620.0f;       // 远掷去程最大路程（世界单位）
constexpr int kMeteorThrowOutboundTicksFar = 110;          // 远掷去程最长 tick（约 1.83 秒）
constexpr float kMeteorThrowRestitutionFar = 0.56f;        // 远掷撞墙/角色/武器后的反弹恢复系数
constexpr int kMeteorThrowDamageFallbackFar = 13;          // JSON 未配置时的远掷伤害

// 小技能 2（30%）：近距离掷出流星锤（白线连着），到达近处或碰到实体后定在原处 1 秒，伤害 7。
constexpr float kMeteorAnchorThrowSpeed = 620.0f;          // 近掷初速度（世界单位/秒）
constexpr float kMeteorAnchorGravity = 260.0f;             // 近掷飞行重力加速度（世界单位/秒²）
constexpr float kMeteorAnchorMaxDistance = 210.0f;         // 近掷最大飞行路程（世界单位）
constexpr int kMeteorAnchorFlightMaxTicks = 90;            // 近掷未到距离时的最长飞行 tick（约 1.5 秒）
constexpr int kMeteorAnchorDurationTicks = 60;             // 定在原处的持续时间 tick（1 秒）
constexpr float kMeteorAnchorRestitution = 0.35f;          // 撞到实体时的恢复系数记录值
constexpr int kMeteorAnchorDamageFallback = 7;             // JSON 未配置时的近掷伤害

// 两种小技能共用的投掷物理与外观参数。
constexpr float kMeteorReturnSpeed = 780.0f;               // 飞回追手速度（世界单位/秒）
constexpr float kMeteorReturnSteerAccel = 3600.0f;         // 飞回追手转向加速度（世界单位/秒²）
constexpr float kMeteorCatchRadius = 22.0f;                // 回到手心的捕获半径（世界单位）
constexpr int kMeteorThrowLifeTicks = 480;                 // 投掷安全存活上限（8 秒）
constexpr float kMeteorRadiusMin = 8.0f;                   // 锤头碰撞半径下限（世界单位）
constexpr float kMeteorRadiusScale = 0.24f;                // 锤头碰撞半径 = 武器长度 * 该比例
constexpr float kMeteorLockRadiusMin = 4.0f;               // 武器长度下限（世界单位）
constexpr float kMeteorThrowMass = 2.8f;                   // 流星锤等价质量（角色总质量记为 1）
constexpr float kMeteorAngularInherit = 1.0f;              // 出手角速度继承倍率
constexpr float kMeteorSpinBias = 9.0f;                    // 飞行基础自旋角速度（rad/s）
constexpr float kMeteorAngularDamping = 0.25f;             // 飞行自旋阻尼（1/s）
constexpr float kMeteorAngularSpeedLimit = 24.0f;          // 飞行自旋角速度上限（rad/s）
constexpr float kMeteorAnchorSpin = 12.0f;                 // 定住时的持续自旋角速度（rad/s，仅视觉）
constexpr int kMeteorTerrainSubSteps = 4;                  // 撞地形检测子步数（防高速穿墙）

// 大招：三枚纯拟色流星锤按 15° 间隔扇形掷出（Space），每个命中伤害 18。
constexpr int kMeteorUltCount = 3;                         // 流星锤数量
constexpr float kMeteorUltAngleStep = kPi / 12.0f;         // 相邻夹角 15°（π/12）
constexpr float kMeteorUltSpeed = 680.0f;                  // 大招流星锤飞行速度（世界单位/秒）
constexpr float kMeteorUltMaxDistance = 560.0f;            // 大招最大飞行距离（世界单位）
constexpr int kMeteorUltLifeTicks = 240;                   // 大招安全存活上限（4 秒）
constexpr int kMeteorUltDamageFallback = 18;               // JSON 未配置 ultimate_dmg 时的单枚伤害

Vec2 MeteorNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

Vec2 MeteorMoveTowardVec(Vec2 current, Vec2 target, float maxDelta) {
    const Vec2 delta = target - current;
    const float len = Length(delta);
    if (len <= maxDelta || len <= 1e-6f) {
        return target;
    }
    return current + delta * (maxDelta / len);
}

void SolveActorSkeletonForMeteor(const World& world, const Actor& actor, StickSkeleton& out) {
    if (actor.dead != 0) {
        SolveRagdollSkeleton(actor.ragdoll, 1.0f, out);
        return;
    }
    SolveStickSkeleton(world.tune, actor.pose, out);
}

int ResolveMeteorFarDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kMeteorThrowDamageFallbackFar;
}

int ResolveMeteorAnchorDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kMeteorAnchorDamageFallback;
}

int ResolveMeteorUltDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kMeteorUltDamageFallback;
}

// 第一个小技能（远掷）的触发概率；第二个（近掷定身）为其补集。
float MeteorFarProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return 70.0f;
}

// 圆形流星锤 vs 一个角色的身体节点：返回重叠最深节点与从节点指向锤头的法向。
bool FindMeteorBodyOverlap(const World& world, const Actor& actor, Vec2 center, float radius,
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

// 圆形流星锤 vs 地形格子：返回圆心与实心块/平台的重叠法向（从块指向圆心）与穿透深度。
bool MeteorCircleTileContact(Vec2 center, float radius, int tx, int ty, Vec2& outNormal,
                             float& outDepth) {
    const float minX = static_cast<float>(tx * TILE_SIZE);
    const float maxX = static_cast<float>((tx + 1) * TILE_SIZE);
    const float minY = static_cast<float>(ty * TILE_SIZE);
    const float maxY = static_cast<float>((ty + 1) * TILE_SIZE);
    const float qx = Clamp(center.x, minX, maxX);
    const float qy = Clamp(center.y, minY, maxY);
    const Vec2 delta{center.x - qx, center.y - qy};
    const float distSq = LengthSq(delta);
    if (distSq >= radius * radius) {
        return false;
    }
    if (distSq > 1e-10f) {
        const float dist = std::sqrt(distSq);
        outNormal = delta / dist;
        outDepth = radius - dist;
        return true;
    }
    const float dl = center.x - minX;
    const float dr = maxX - center.x;
    const float db = center.y - minY;
    const float dt = maxY - center.y;
    const float m = std::min(std::min(dl, dr), std::min(db, dt));
    if (m == dt) {
        outNormal = {0.0f, 1.0f};
        outDepth = radius + dt;
    } else if (m == db) {
        outNormal = {0.0f, -1.0f};
        outDepth = radius + db;
    } else if (m == dl) {
        outNormal = {-1.0f, 0.0f};
        outDepth = radius + dl;
    } else {
        outNormal = {1.0f, 0.0f};
        outDepth = radius + dr;
    }
    return true;
}

// 流星锤撞地形（墙/实心块/单向平台/地图边界）：平台按完整实体处理，四面均可撞；
// 命中后把位置推出并按法向反射速度。
bool ResolveMeteorTerrainBounce(const World& world, SkillEntity& entity, float radius) {
    bool found = false;
    float bestDepth = 0.0f;
    Vec2 bestNormal{};
    auto consider = [&](Vec2 normal, float depth) {
        if (depth <= 0.0f) {
            return;
        }
        if (!found || depth > bestDepth) {
            found = true;
            bestDepth = depth;
            bestNormal = normal;
        }
    };

    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    if (entity.pos.x - radius < 0.0f) {
        consider({1.0f, 0.0f}, radius - entity.pos.x);
    }
    if (entity.pos.x + radius > worldW) {
        consider({-1.0f, 0.0f}, entity.pos.x + radius - worldW);
    }
    if (entity.pos.y - radius < 0.0f) {
        consider({0.0f, 1.0f}, radius - entity.pos.y);
    }
    if (entity.pos.y + radius > worldH) {
        consider({0.0f, -1.0f}, entity.pos.y + radius - worldH);
    }

    const int tx0 = std::max(0, static_cast<int>(std::floor((entity.pos.x - radius) / TILE_SIZE)));
    const int tx1 = std::min(
        world.map.width - 1, static_cast<int>(std::floor((entity.pos.x + radius) / TILE_SIZE)));
    const int ty0 = std::max(0, static_cast<int>(std::floor((entity.pos.y - radius) / TILE_SIZE)));
    const int ty1 = std::min(
        world.map.height - 1, static_cast<int>(std::floor((entity.pos.y + radius) / TILE_SIZE)));
    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            if (world.map.solid[ty][tx] == 0 && world.map.oneWay[ty][tx] == 0) {
                continue;
            }
            Vec2 normal{};
            float depth = 0.0f;
            if (MeteorCircleTileContact(entity.pos, radius, tx, ty, normal, depth)) {
                consider(normal, depth);
            }
        }
    }
    // 旋转板对武器技能按单向平台处理：正面反弹，背面穿过。
    Vec2 boardNormal{};
    float boardDepth = 0.0f;
    int boardIndex = -1;
    if (CircleRotatingBoardContact(world, entity.pos, radius, entity.vel * DT, true, boardNormal,
                                   boardDepth, boardIndex)) {
        consider(boardNormal, boardDepth);
    }

    if (!found) {
        return false;
    }
    entity.pos += bestNormal * (bestDepth + 0.15f);
    const float vn = Dot(entity.vel, bestNormal);
    if (vn < 0.0f) {
        const float rest = Clamp(entity.restitution, 0.0f, 0.98f);
        entity.vel -= bestNormal * ((1.0f + rest) * vn);
        ++entity.bounceCount;
    }
    return true;
}

// 远掷流星锤撞角色：等大反向动量冲量弹开锤头并推开目标；每个连续接触目标只结算一次伤害。
void ResolveMeteorFarActors(World& world, SkillEntity& entity, float radius) {
    const Tuning& t = world.tune;
    const float mass =
        std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass : kMeteorThrowMass);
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
        if (!FindMeteorBodyOverlap(world, target, entity.pos, radius, point, normal, node, depth)) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit); // 接触断开后可再次命中
            continue;
        }
        entity.pos += normal * (depth + 0.15f);
        const Vec2 actorVel =
            (target.dead != 0)
                ? RagdollBodyPointVelocity(target, node.part, node.limb, node.side, node.along,
                                           point)
                : (target.vel + target.pose.hipVel * torsoMassRatio);
        const float vn = Dot(entity.vel - actorVel, normal);
        if (vn < 0.0f) {
            entity.vel -= normal * ((1.0f + rest) * vn);
            const float impulse = -(1.0f + rest) * vn / (1.0f / mass + 1.0f);
            ApplyActorBodyImpulse(world, ti, normal * (-impulse), point, node.part, node.limb,
                                  node.side, node.along, normal);
            ++entity.bounceCount;
        }
        if (target.dead == 0 && (entity.hitMask & bit) == 0) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
            skill::ApplySkillDamage(world, entity.ownerIndex, ti, entity.damage, point,
                                    normal * (-1.0f), entity.weaponKind,
                                    entity.spawnHitEffect != 0);
        }
    }
}

// 流星锤撞其他角色手中的武器：借通用武器-圆形实体碰撞反弹锤头并给武器反作用。
void ResolveMeteorHeldWeapons(World& world, SkillEntity& entity, float radius) {
    const float mass =
        std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass : kMeteorThrowMass);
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
        Vec2 heldPoints[6];
        float heldRadii[6];
        const int heldSamples = SampleHeldWeaponBody(heldTuning, owner.weaponPose, heldStrike, 0.0f,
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
        if (ResolveWeaponVsCircleEntity(world, ownerIndex, posCopy, radius, velCopy, mass)) {
            entity.pos = posCopy;
            entity.vel = velCopy;
            ++entity.bounceCount;
        }
    }
}

bool MeteorTouchesHeldWeapon(const World& world, const SkillEntity& entity, float radius) {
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
        Vec2 heldPoints[6];
        float heldRadii[6];
        const int heldSamples = SampleHeldWeaponBody(heldTuning, owner.weaponPose, heldStrike, 0.0f,
                                                     1.0f, 6, heldPoints, heldRadii, nullptr);
        for (int si = 0; si < heldSamples; ++si) {
            const float rSum = radius + heldRadii[si];
            if (LengthSq(heldPoints[si] - entity.pos) < rSum * rSum) {
                return true;
            }
        }
    }
    return false;
}

// 流星锤 vs 其他飞行中的物理技能实体：按圆形近似反弹双方。
void ResolveMeteorVsThrownEntities(World& world, SkillEntity& entity, int selfIndex,
                                   float radius) {
    const float mass =
        std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass : kMeteorThrowMass);
    const float rest = Clamp(entity.restitution, 0.0f, 0.95f);
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        if (i == selfIndex) {
            continue;
        }
        SkillEntity& other = world.skillEntities[i];
        if (other.active == 0 || other.ownerIndex == entity.ownerIndex) {
            continue;
        }
        if (other.kind != SKILL_ENTITY_THROWN_WEAPON && other.kind != SKILL_ENTITY_SHIELD_THROWN &&
            other.kind != SKILL_ENTITY_PISTOL_GRENADE &&
            other.kind != SKILL_ENTITY_BOOMERANG_THROWN &&
            other.kind != SKILL_ENTITY_BOOMERANG_WAVE &&
            other.kind != SKILL_ENTITY_METEOR_HAMMER_FAR &&
            other.kind != SKILL_ENTITY_METEOR_HAMMER_ANCHOR &&
            other.kind != SKILL_ENTITY_METEOR_HAMMER_FAN) {
            continue;
        }
        float otherRadius = std::max(3.0f, other.radius);
        if (other.kind == SKILL_ENTITY_THROWN_WEAPON) {
            otherRadius = std::max(3.0f, std::max(other.bladeRadius, other.length * 0.22f));
        }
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

bool MeteorTouchesOtherSkillEntity(const World& world, const SkillEntity& entity, int selfIndex,
                                   float radius) {
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        if (i == selfIndex) {
            continue;
        }
        const SkillEntity& other = world.skillEntities[i];
        if (other.active == 0 || other.ownerIndex == entity.ownerIndex) {
            continue;
        }
        if (other.kind != SKILL_ENTITY_THROWN_WEAPON && other.kind != SKILL_ENTITY_SHIELD_THROWN &&
            other.kind != SKILL_ENTITY_PISTOL_GRENADE &&
            other.kind != SKILL_ENTITY_BOOMERANG_THROWN &&
            other.kind != SKILL_ENTITY_BOOMERANG_WAVE &&
            other.kind != SKILL_ENTITY_METEOR_HAMMER_FAR &&
            other.kind != SKILL_ENTITY_METEOR_HAMMER_ANCHOR &&
            other.kind != SKILL_ENTITY_METEOR_HAMMER_FAN) {
            continue;
        }
        float otherRadius = std::max(3.0f, other.radius);
        if (other.kind == SKILL_ENTITY_THROWN_WEAPON) {
            otherRadius = std::max(3.0f, std::max(other.bladeRadius, other.length * 0.22f));
        }
        const float rSum = radius + otherRadius;
        if (LengthSq(other.pos - entity.pos) < rSum * rSum) {
            return true;
        }
    }
    return false;
}

void UpdateMeteorSpin(SkillEntity& entity) {
    entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);
    if (entity.angularDamping > 0.0f) {
        entity.angularVel *= std::max(0.0f, 1.0f - entity.angularDamping * DT);
    }
    entity.angularVel = Clamp(entity.angularVel, -kMeteorAngularSpeedLimit,
                              kMeteorAngularSpeedLimit);
}

void FinishMeteorHammerThrow(World& world, SkillEntity& entity, bool caught) {
    if (entity.ownerIndex < MAX_ACTORS) {
        Actor& owner = world.actors[entity.ownerIndex];
        if (owner.weaponThrown != 0) {
            owner.weaponThrown = 0;
            if (caught) {
                StickSkeleton skel{};
                SolveActorSkeletonForMeteor(world, owner, skel);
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

void BeginMeteorAnchor(SkillEntity& entity) {
    entity.phase = 1; // 1 = 定在原处
    entity.ageTicks = 0;
    entity.lifeTicks = kMeteorAnchorDurationTicks;
    entity.vel = {};
    entity.prevPos = entity.pos;
    entity.angularDamping = 0.0f;
    if (std::fabs(entity.angularVel) < 6.0f) {
        entity.angularVel = (entity.angularVel >= 0.0f) ? kMeteorAnchorSpin : -kMeteorAnchorSpin;
    }
    entity.angularVel = Clamp(entity.angularVel, -kMeteorAngularSpeedLimit,
                              kMeteorAngularSpeedLimit);
}

void UpdateMeteorFar(World& world, SkillEntity& entity, int selfIndex, float radius) {
    if (entity.phase == 0) {
        // 去程：重力抛物线 + 子步扫掠撞地形反弹；途中撞角色/武器/技能实体。
        entity.vel.y -= kMeteorThrowGravityFar * DT;
        const float subDt = DT / static_cast<float>(kMeteorTerrainSubSteps);
        for (int sub = 0; sub < kMeteorTerrainSubSteps; ++sub) {
            entity.pos += entity.vel * subDt;
            entity.traveled += Length(entity.vel) * subDt;
            ResolveMeteorTerrainBounce(world, entity, radius);
        }
        ResolveMeteorFarActors(world, entity, radius);
        ResolveMeteorHeldWeapons(world, entity, radius);
        ResolveMeteorVsThrownEntities(world, entity, selfIndex, radius);
        UpdateMeteorSpin(entity);
        if (entity.traveled >= entity.maxDistance ||
            entity.ageTicks >= kMeteorThrowOutboundTicksFar) {
            entity.phase = 1; // 达到路程/时间上限后飞回持有者
        }
    } else {
        // 返程：有限转向加速度追向持有者当前持武器手，回到手心即恢复手持状态。
        Vec2 targetHand = entity.origin;
        bool hasOwner = false;
        if (entity.ownerIndex < MAX_ACTORS) {
            const Actor& owner = world.actors[entity.ownerIndex];
            if (owner.active != 0) {
                StickSkeleton skel{};
                SolveActorSkeletonForMeteor(world, owner, skel);
                targetHand = (owner.weaponHand != 0) ? skel.handR : skel.handL;
                hasOwner = true;
            }
        }
        const Vec2 toOwner = targetHand - entity.pos;
        const float dist = Length(toOwner);
        if (hasOwner && dist <= entity.catchRadius) {
            FinishMeteorHammerThrow(world, entity, true);
            return;
        }
        const Vec2 dir = (dist > 1e-5f) ? (toOwner / dist) : entity.dir;
        entity.dir = dir;
        const Vec2 desiredVel = dir * entity.returnSpeed;
        if (entity.returnSteerAccel > 0.0f) {
            entity.vel = MeteorMoveTowardVec(entity.vel, desiredVel, entity.returnSteerAccel * DT);
        } else {
            entity.vel = desiredVel;
        }
        entity.pos += entity.vel * DT;
        entity.traveled += Length(entity.vel) * DT;
        ResolveMeteorFarActors(world, entity, radius);
        UpdateMeteorSpin(entity);
    }

    if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
        FinishMeteorHammerThrow(world, entity, false); // 超时保护：恢复手持并回收实体
    }
}

void UpdateMeteorAnchor(World& world, SkillEntity& entity, int selfIndex, float radius) {
    if (entity.phase == 0) {
        // 近掷飞行：到达近处距离、碰到实体或地形后立刻定住。
        entity.vel.y -= kMeteorAnchorGravity * DT;
        bool anchored = false;
        const float subDt = DT / static_cast<float>(kMeteorTerrainSubSteps);
        for (int sub = 0; sub < kMeteorTerrainSubSteps; ++sub) {
            entity.pos += entity.vel * subDt;
            entity.traveled += Length(entity.vel) * subDt;
            if (ResolveMeteorTerrainBounce(world, entity, radius)) {
                anchored = true;
                break;
            }
        }
        if (!anchored) {
            for (int ti = 0; ti < MAX_ACTORS; ++ti) {
                if (ti == entity.ownerIndex) {
                    continue;
                }
                Actor& target = world.actors[ti];
                if (target.active == 0) {
                    continue;
                }
                Vec2 point{};
                Vec2 normal{};
                BodyNode node{};
                float depth = 0.0f;
                if (!FindMeteorBodyOverlap(world, target, entity.pos, radius, point, normal, node,
                                           depth)) {
                    continue;
                }
                const uint8_t bit = static_cast<uint8_t>(1u << ti);
                if (target.dead == 0 && (entity.hitMask & bit) == 0) {
                    entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
                    skill::ApplySkillDamage(world, entity.ownerIndex, ti, entity.damage, point,
                                            normal * (-1.0f), entity.weaponKind,
                                            entity.spawnHitEffect != 0);
                }
                entity.pos += normal * (depth + 0.15f);
                anchored = true;
                break;
            }
        }
        if (!anchored &&
            (MeteorTouchesHeldWeapon(world, entity, radius) ||
             MeteorTouchesOtherSkillEntity(world, entity, selfIndex, radius))) {
            anchored = true;
        }
        UpdateMeteorSpin(entity);
        if (anchored || entity.traveled >= entity.maxDistance ||
            entity.ageTicks >= kMeteorAnchorFlightMaxTicks) {
            BeginMeteorAnchor(entity);
        }
        return;
    }

    // 定在原处：位置不再变化，持续 1 秒；同一连续接触只结算一次伤害，
    // 目标离开范围后清除掩码位，再次进入范围可再次造成伤害。
    entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);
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
        BodyNode node{};
        float depth = 0.0f;
        if (!FindMeteorBodyOverlap(world, target, entity.pos, radius, point, normal, node, depth)) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            continue;
        }
        if ((entity.hitMask & bit) != 0) {
            continue;
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        skill::ApplySkillDamage(world, entity.ownerIndex, ti, entity.damage, point,
                                normal * (-1.0f), entity.weaponKind,
                                entity.spawnHitEffect != 0);
    }

    if (entity.ageTicks >= entity.lifeTicks) {
        FinishMeteorHammerThrow(world, entity, true);
    }
}

} // namespace

namespace skill {

bool ActivateMeteorHammerSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (actor.weaponThrown != 0) {
        return false; // 流星锤离手期间不能再次施放，等飞回/结束后再按 M
    }

    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);
    const Vec2 dir = MeteorNormalizeOr(
        handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});

    // 70% 远掷（伤害 13），30% 近掷并定在原处 1 秒（伤害 7）。
    const uint32_t roll = NextRandom(world.rngState) % 100u;
    const bool farThrow = static_cast<float>(roll) < MeteorFarProbability(actor);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }

    const float length = std::max(kMeteorLockRadiusMin, actor.weaponTuning.length);
    const float radius = std::max(kMeteorRadiusMin, length * kMeteorRadiusScale);
    const float releaseAngle = WrapAngle(actor.weaponPose.angle);
    entity->kind = farThrow ? SKILL_ENTITY_METEOR_HAMMER_FAR : SKILL_ENTITY_METEOR_HAMMER_ANCHOR;
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::MeteorHammer);
    entity->phase = 0; // 0 = 飞出（近掷到点后切 1 = 定在原处）
    entity->hitMask = 0;
    entity->weaponHitMask = 0;
    entity->spawnHitEffect = 1; // 命中播放流星锤血丝特效
    entity->damage = farThrow ? ResolveMeteorFarDamage(actor) : ResolveMeteorAnchorDamage(actor);
    entity->ageTicks = 0;
    entity->lifeTicks = kMeteorThrowLifeTicks;
    entity->pos = handPos;
    entity->prevPos = handPos;
    entity->origin = handPos;
    entity->dir = dir;
    entity->vel = dir * (farThrow ? kMeteorThrowSpeedFar : kMeteorAnchorThrowSpeed);
    entity->angle = releaseAngle;
    entity->prevAngle = releaseAngle;
    entity->angularVel =
        Clamp(actor.weaponPose.angularVel * kMeteorAngularInherit + kMeteorSpinBias,
              -kMeteorAngularSpeedLimit, kMeteorAngularSpeedLimit);
    entity->angularDamping = kMeteorAngularDamping;
    entity->angularSpeedLimit = kMeteorAngularSpeedLimit;
    entity->radius = radius;
    entity->length = length;
    entity->bladeRadius = radius;
    entity->traveled = 0.0f;
    entity->maxDistance = farThrow ? kMeteorThrowMaxDistanceFar : kMeteorAnchorMaxDistance;
    entity->returnSpeed = kMeteorReturnSpeed;
    entity->catchRadius = kMeteorCatchRadius;
    entity->returnSteerAccel = kMeteorReturnSteerAccel;
    entity->restitution = farThrow ? kMeteorThrowRestitutionFar : kMeteorAnchorRestitution;
    entity->knockMass = kMeteorThrowMass;
    actor.weaponThrown = 1; // 离手期间隐藏手持流星锤并禁用普通接触
    return true;
}

bool ActivateMeteorHammerUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    const int damage = ResolveMeteorUltDamage(actor);

    Vec2 handPos{};
    Vec2 baseDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, baseDir);
    if (LengthSq(baseDir) < 1e-6f) {
        baseDir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f}; // 退化兜底：朝向前方
    }
    baseDir = Normalize(baseDir);

    const float length = std::max(kMeteorLockRadiusMin, actor.weaponTuning.length);
    const float radius = std::max(kMeteorRadiusMin, length * kMeteorRadiusScale);
    const Vec2 origin = handPos + baseDir * (length * 0.5f); // 起点：锤身前方中点

    int spawned = 0; // 本次大招实际生成的流星锤数量
    for (int i = 0; i < kMeteorUltCount; ++i) {
        // 以基准方向为中心对称展开：-15°、0°、+15°。
        const float offset =
            (static_cast<float>(i) - static_cast<float>(kMeteorUltCount - 1) * 0.5f) *
            kMeteorUltAngleStep;
        const float c = std::cos(offset);
        const float s = std::sin(offset);
        const Vec2 dir = {baseDir.x * c - baseDir.y * s, baseDir.x * s + baseDir.y * c};
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            break;
        }
        entity->kind = SKILL_ENTITY_METEOR_HAMMER_FAN;
        entity->ownerIndex = static_cast<uint8_t>(actorIndex);
        entity->weaponKind = static_cast<uint8_t>(WeaponKind::MeteorHammer);
        entity->phase = 0;
        entity->hitMask = 0;
        entity->weaponHitMask = 0;
        entity->spawnHitEffect = 1;
        entity->damage = damage;
        entity->ageTicks = 0;
        entity->lifeTicks = kMeteorUltLifeTicks;
        entity->spawnTick = world.tick;
        entity->pos = origin;
        entity->prevPos = origin;
        entity->origin = origin;
        entity->dir = dir;
        entity->vel = dir * kMeteorUltSpeed;
        entity->angle = std::atan2(dir.y, dir.x);
        entity->prevAngle = entity->angle;
        entity->angularVel = 0.0f;
        entity->radius = radius;
        entity->length = length;
        entity->bladeRadius = radius;
        entity->traveled = 0.0f;
        entity->maxDistance = kMeteorUltMaxDistance;
        entity->restitution = 0.35f;
        ++spawned;
    }
    return spawned > 0;
}

void UpdateMeteorHammerThrown(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    const float radius = std::max(kMeteorRadiusMin, entity.radius);
    if (entity.kind == SKILL_ENTITY_METEOR_HAMMER_FAR) {
        UpdateMeteorFar(world, entity, entityIndex, radius);
    } else if (entity.kind == SKILL_ENTITY_METEOR_HAMMER_ANCHOR) {
        UpdateMeteorAnchor(world, entity, entityIndex, radius);
    }
}

} // namespace skill

} // namespace sf
