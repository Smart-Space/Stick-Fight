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

// 回旋镖小技能 1（60%）：抛掷，无视地形，撞角色/武器反弹，射程比飞刀更远。
constexpr float kBoomerangThrowSpeedFar = 600.0f;        // 远抛初速度（世界单位/秒）
constexpr float kBoomerangThrowMaxDistanceFar = 700.0f;  // 远抛最大路程（飞刀为 460，明显更远）
constexpr float kBoomerangThrowRestitutionFar = 0.65f;  // 远抛反弹恢复系数
constexpr int kBoomerangThrowDamageFallbackFar = 10;    // JSON 未配置时的远抛伤害

// 回旋镖小技能 2（40%）：抛掷，双轮光波特效，含地形在内所有碰撞都反弹。
constexpr float kBoomerangThrowSpeedWave = 520.0f;        // 光波抛掷初速度（世界单位/秒）
constexpr float kBoomerangThrowMaxDistanceWave = 560.0f;  // 光波抛掷最大路程（世界单位）
constexpr float kBoomerangThrowRestitutionWave = 0.80f;  // 光波抛掷反弹恢复系数
constexpr int kBoomerangThrowDamageFallbackWave = 15;    // JSON 未配置时的光波抛掷伤害

// 两种抛掷共用的物理参数。
constexpr int kBoomerangOutboundTicks = 130;             // 去程最长 tick（约 2.17 秒）
constexpr float kBoomerangReturnSpeed = 660.0f;          // 返程追手速度（世界单位/秒）
constexpr float kBoomerangReturnSteerAccel = 3000.0f;    // 返程追手转向加速度（世界单位/秒²）
constexpr float kBoomerangCatchRadius = 18.0f;           // 回到手心的捕获半径（世界单位）
constexpr int kBoomerangLifeTicks = 900;                 // 抛掷安全存活上限（15 秒）
constexpr float kBoomerangRadiusMin = 8.0f;              // 碰撞半径下限（世界单位）
constexpr float kBoomerangRadiusScale = 0.45f;           // 碰撞半径 = 长度 * 该比例
constexpr float kBoomerangKnockMass = 2.2f;              // 反弹动量交换用的等效质量（角色总质量记为 1）
constexpr float kBoomerangAngularInherit = 1.0f;         // 出手角速度继承倍率
constexpr float kBoomerangSpinBias = 8.0f;               // 飞行基础自旋角速度（rad/s）
constexpr float kBoomerangAngularDamping = 0.28f;        // 飞行自旋阻尼（1/s）
constexpr float kBoomerangAngularSpeedLimit = 22.0f;     // 飞行自旋角速度上限（rad/s）
constexpr int kBoomerangTerrainSubSteps = 4;             // 撞地形检测子步数（防高速穿墙）

// 回旋镖大招：五枚拟色飞镖按 15° 间隔扇形展开（Space），无视地形。
constexpr int kBoomerangFanCount = 5;                    // 飞镖数量
constexpr float kBoomerangFanAngleStep = kPi / 12.0f;    // 相邻飞镖夹角 15°
constexpr float kBoomerangFanSpeed = 640.0f;             // 飞镖飞行速度（世界单位/秒）
constexpr float kBoomerangFanRadius = 2.5f;              // 飞镖碰撞半径（世界单位）
constexpr float kBoomerangFanMaxDistance = 520.0f;       // 最大飞行距离（世界单位）
constexpr int kBoomerangFanLifeTicks = 240;              // 安全存活上限（4 秒）
constexpr int kBoomerangFanDamageFallback = 20;          // JSON 未配置 ultimate_dmg 时的单枚伤害
constexpr float kBoomerangWeaponLengthMin = 4.0f;        // 武器长度下限（世界单位）

float BoomerangThrowProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return 60.0f;
}

int ResolveBoomerangFarDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kBoomerangThrowDamageFallbackFar;
}

int ResolveBoomerangWaveDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kBoomerangThrowDamageFallbackWave;
}

int ResolveBoomerangFanDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kBoomerangFanDamageFallback;
}

void SolveActorSkeletonForBoomerang(const World& world, const Actor& actor, StickSkeleton& out) {
    if (actor.dead != 0) {
        SolveRagdollSkeleton(actor.ragdoll, 1.0f, out);
        return;
    }
    SolveStickSkeleton(world.tune, actor.pose, out);
}

Vec2 BoomerangMoveTowardVec(Vec2 current, Vec2 target, float maxDelta) {
    const Vec2 delta = target - current;
    const float len = Length(delta);
    if (len <= maxDelta || len <= 1e-5f) {
        return target;
    }
    return current + delta * (maxDelta / len);
}

// 圆形回旋镖 vs 地形格子：返回圆心与实心块/平台的最深接触法向（从块指向圆心）与穿透深度。
bool BoomerangCircleTileContact(Vec2 center, float radius, int tx, int ty, Vec2& outNormal,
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
    // 圆心落在块内：取最近的一面作为反弹法向。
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

// 撞地形（墙/实心块/单向平台/地图边界）反弹：平台按完整实体处理，四面均可撞。
bool ResolveBoomerangTerrainBounce(const World& world, SkillEntity& entity, float radius) {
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
    if (entity.pos.x - radius < 0.0f) {
        consider({1.0f, 0.0f}, radius - entity.pos.x);
    }
    if (entity.pos.x + radius > worldW) {
        consider({-1.0f, 0.0f}, entity.pos.x + radius - worldW);
    }
    if (entity.pos.y - radius < 0.0f) {
        consider({0.0f, 1.0f}, radius - entity.pos.y);
    }

    const int tx0 = std::max(0, static_cast<int>(std::floor((entity.pos.x - radius) / TILE_SIZE)));
    const int tx1 = std::min(world.map.width - 1,
                             static_cast<int>(std::floor((entity.pos.x + radius) / TILE_SIZE)));
    const int ty0 = std::max(0, static_cast<int>(std::floor((entity.pos.y - radius) / TILE_SIZE)));
    const int ty1 = std::min(world.map.height - 1,
                             static_cast<int>(std::floor((entity.pos.y + radius) / TILE_SIZE)));
    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            if (world.map.solid[ty][tx] == 0 && world.map.oneWay[ty][tx] == 0) {
                continue;
            }
            Vec2 normal{};
            float depth = 0.0f;
            if (BoomerangCircleTileContact(entity.pos, radius, tx, ty, normal, depth)) {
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

// 圆形回旋镖 vs 一个角色的身体节点：返回最深重叠节点与从节点指向回旋镖的法向。
bool FindBoomerangBodyOverlap(const World& world, const Actor& actor, Vec2 center, float radius,
                              Vec2& outPoint, Vec2& outNormal, BodyNode& outNode,
                              float& outDepth) {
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

// 回旋镖撞角色：等大反向动量冲量反弹回旋镖并推开目标；每个目标一次连续接触只结算一次伤害。
void ResolveBoomerangActors(World& world, SkillEntity& entity, float radius) {
    const Tuning& t = world.tune;
    const float mass = std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass
                                                             : kBoomerangKnockMass);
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
        if (!FindBoomerangBodyOverlap(world, target, entity.pos, radius, point, normal, node,
                                      depth)) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit); // 断开后可再次命中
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

// 回旋镖撞其他角色手中的武器：借通用武器-圆形实体碰撞反弹回旋镖并给武器反作用。
void ResolveBoomerangHeldWeapons(World& world, SkillEntity& entity, float radius) {
    const float mass = std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass
                                                             : kBoomerangKnockMass);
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

// 回旋镖撞其他飞行中的物理技能实体（投掷武器/飞盾/榴弹）：按圆形近似反弹双方。
void ResolveBoomerangVsThrownEntities(World& world, SkillEntity& entity, int selfIndex,
                                      float radius) {
    const float mass = std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass
                                                             : kBoomerangKnockMass);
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
            other.kind != SKILL_ENTITY_PISTOL_GRENADE && other.kind != SKILL_ENTITY_POISON_JAR &&
            other.kind != SKILL_ENTITY_BOOMERANG_THROWN && other.kind != SKILL_ENTITY_BOOMERANG_WAVE &&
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

// 回到持有者手心或超时：恢复手持状态并同步捕获瞬间的旋转角速度。
void FinishBoomerangThrow(World& world, SkillEntity& entity, bool caught) {
    if (entity.ownerIndex < MAX_ACTORS) {
        Actor& owner = world.actors[entity.ownerIndex];
        if (owner.weaponThrown != 0) {
            owner.weaponThrown = 0;
            if (caught) {
                StickSkeleton skel{};
                SolveActorSkeletonForBoomerang(world, owner, skel);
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

} // namespace

namespace skill {

bool ActivateBoomerangSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (actor.weaponThrown != 0) {
        return false; // 回旋镖离手期间不重复抛掷，等飞回手中后再按 M
    }

    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);

    // 首次技能的 60% 概率走远抛（无视地形），其余 40% 走双轮光波抛掷。
    const uint32_t roll = NextRandom(world.rngState) % 100u;
    const bool farThrow = static_cast<float>(roll) < BoomerangThrowProbability(actor);
    const uint8_t kind = farThrow ? SKILL_ENTITY_BOOMERANG_THROWN : SKILL_ENTITY_BOOMERANG_WAVE;

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    const float length = std::max(kBoomerangWeaponLengthMin, actor.weaponTuning.length);
    const float releaseAngle = WrapAngle(actor.weaponPose.angle);
    const Vec2 releaseDir{std::cos(releaseAngle), std::sin(releaseAngle)};

    entity->kind = kind;
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Boomerang);
    entity->phase = 0; // 0 = 飞出，1 = 飞回
    entity->hitMask = 0;
    entity->weaponHitMask = 0;
    entity->spawnHitEffect = 1; // 命中沿用回旋镖专属打击特效
    entity->damage = farThrow ? ResolveBoomerangFarDamage(actor) : ResolveBoomerangWaveDamage(actor);
    entity->ageTicks = 0;
    entity->lifeTicks = kBoomerangLifeTicks;
    // 起点取回旋镖中心（手位置沿武器方向半长），线速度方向取小臂指向。
    entity->pos = handPos + releaseDir * (length * 0.5f);
    entity->prevPos = entity->pos;
    entity->origin = entity->pos;
    entity->dir = handDir;
    entity->vel = handDir * (farThrow ? kBoomerangThrowSpeedFar : kBoomerangThrowSpeedWave);
    entity->angle = releaseAngle;
    entity->prevAngle = entity->angle;
    entity->angularVel =
        Clamp(actor.weaponPose.angularVel * kBoomerangAngularInherit + kBoomerangSpinBias,
              -kBoomerangAngularSpeedLimit, kBoomerangAngularSpeedLimit);
    entity->angularDamping = kBoomerangAngularDamping;
    entity->angularSpeedLimit = kBoomerangAngularSpeedLimit;
    entity->restitution =
        farThrow ? kBoomerangThrowRestitutionFar : kBoomerangThrowRestitutionWave;
    entity->knockMass = kBoomerangKnockMass;
    entity->radius = std::max(kBoomerangRadiusMin, length * kBoomerangRadiusScale);
    entity->length = length;
    entity->bladeRadius = std::max(2.0f, actor.weaponTuning.collisionRadius);
    entity->traveled = 0.0f;
    entity->maxDistance =
        farThrow ? kBoomerangThrowMaxDistanceFar : kBoomerangThrowMaxDistanceWave;
    entity->returnSpeed = kBoomerangReturnSpeed;
    entity->returnSteerAccel = kBoomerangReturnSteerAccel;
    entity->catchRadius = kBoomerangCatchRadius;
    actor.weaponThrown = 1; // 离手期间隐藏手持回旋镖并禁用普通刃部接触
    return true;
}

bool ActivateBoomerangUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    const int damage = ResolveBoomerangFanDamage(actor);

    Vec2 handPos{};
    Vec2 baseDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, baseDir);
    if (LengthSq(baseDir) < 1e-6f) {
        baseDir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f}; // 退化兜底：朝向前方
    }
    baseDir = Normalize(baseDir);

    // 起点始终为回旋镖本身：掷出时取飞行中的回旋镖中心，在手时取镖身中心。
    Vec2 origin = handPos;
    bool resolved = false;
    if (actor.weaponThrown != 0) {
        for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
            const SkillEntity& entity = world.skillEntities[i];
            const bool boomerang = entity.kind == SKILL_ENTITY_BOOMERANG_THROWN ||
                                   entity.kind == SKILL_ENTITY_BOOMERANG_WAVE;
            if (entity.active != 0 && boomerang &&
                entity.ownerIndex == static_cast<uint8_t>(actorIndex)) {
                origin = entity.pos; // 起点：飞行中的回旋镖中心
                resolved = true;
                break;
            }
        }
    }
    if (!resolved) {
        const float length = std::max(kBoomerangWeaponLengthMin, actor.weaponTuning.length);
        const Vec2 boomerangDir{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
        origin = handPos + boomerangDir * (length * 0.5f); // 起点：镖身中心
    }

    int spawned = 0; // 本次大招实际生成的飞镖数量
    for (int i = 0; i < kBoomerangFanCount; ++i) {
        // 以基准方向为中心对称展开：-30°、-15°、0°、+15°、+30°。
        const float offset =
            (static_cast<float>(i) - static_cast<float>(kBoomerangFanCount - 1) * 0.5f) *
            kBoomerangFanAngleStep;
        const float c = std::cos(offset);
        const float s = std::sin(offset);
        const Vec2 dir = {baseDir.x * c - baseDir.y * s, baseDir.x * s + baseDir.y * c};
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            break;
        }
        entity->kind = SKILL_ENTITY_BOOMERANG_FAN;
        entity->ownerIndex = static_cast<uint8_t>(actorIndex);
        entity->weaponKind = static_cast<uint8_t>(WeaponKind::Boomerang);
        entity->hitMask = 0;
        entity->spawnHitEffect = 1;
        entity->damage = damage;
        entity->lifeTicks = kBoomerangFanLifeTicks;
        entity->pos = origin;
        entity->prevPos = origin;
        entity->origin = origin;
        entity->dir = dir;
        entity->vel = dir * kBoomerangFanSpeed;
        entity->angle = std::atan2(dir.y, dir.x);
        entity->prevAngle = entity->angle;
        entity->radius = kBoomerangFanRadius;
        entity->traveled = 0.0f;
        entity->maxDistance = kBoomerangFanMaxDistance;
        ++spawned;
    }
    return spawned > 0;
}

void UpdateBoomerangThrown(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    const bool wave = entity.kind == SKILL_ENTITY_BOOMERANG_WAVE; // 含地形反弹的双轮光波变体
    const float radius = std::max(4.0f, entity.radius);

    if (entity.phase == 0) {
        // 去程：光波变体按子步扫掠撞地形反弹；远抛变体无视地形直接推进。
        const int steps = wave ? kBoomerangTerrainSubSteps : 1;
        const float subDt = DT / static_cast<float>(steps);
        for (int sub = 0; sub < steps; ++sub) {
            entity.pos += entity.vel * subDt;
            entity.traveled += Length(entity.vel) * subDt;
            if (wave) {
                ResolveBoomerangTerrainBounce(world, entity, radius);
            }
        }
    } else {
        // 返程：用有限转向加速度追向持有者当前持武器手，回到手心即恢复手持状态。
        Vec2 targetHand = entity.origin;
        bool hasOwner = false;
        if (entity.ownerIndex < MAX_ACTORS) {
            const Actor& owner = world.actors[entity.ownerIndex];
            if (owner.active != 0) {
                StickSkeleton skel{};
                SolveActorSkeletonForBoomerang(world, owner, skel);
                targetHand = (owner.weaponHand != 0) ? skel.handR : skel.handL;
                hasOwner = true;
            }
        }
        const Vec2 toOwner = targetHand - entity.pos;
        const float dist = Length(toOwner);
        if (hasOwner && dist <= entity.catchRadius) {
            FinishBoomerangThrow(world, entity, true);
            return;
        }
        const Vec2 dir = (dist > 1e-5f) ? (toOwner / dist) : entity.dir;
        entity.dir = dir;
        const Vec2 desiredVel = dir * entity.returnSpeed;
        if (entity.returnSteerAccel > 0.0f) {
            entity.vel = BoomerangMoveTowardVec(entity.vel, desiredVel, entity.returnSteerAccel * DT);
        } else {
            entity.vel = desiredVel;
        }
        entity.pos += entity.vel * DT;
        entity.traveled += Length(entity.vel) * DT;
    }

    // 自旋：继承出手角速度，飞行途中逐渐阻尼，不强制匀速旋转。
    entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);
    if (entity.angularDamping > 0.0f) {
        entity.angularVel *= std::max(0.0f, 1.0f - entity.angularDamping * DT);
    }
    entity.angularVel = Clamp(entity.angularVel, -kBoomerangAngularSpeedLimit,
                              kBoomerangAngularSpeedLimit);

    // 碰撞：撞角色/手持武器/其他飞行实体，反弹且对角色结算伤害（每目标连续接触一次）。
    ResolveBoomerangActors(world, entity, radius);
    ResolveBoomerangHeldWeapons(world, entity, radius);
    ResolveBoomerangVsThrownEntities(world, entity, entityIndex, radius);

    if (entity.phase == 0 &&
        (entity.traveled >= entity.maxDistance || entity.ageTicks >= kBoomerangOutboundTicks)) {
        entity.phase = 1; // 达到路程/时间上限后飞回持有者
    }
    if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
        FinishBoomerangThrow(world, entity, false); // 超时保护：恢复手持并回收实体
    }
}

} // namespace skill

} // namespace sf
