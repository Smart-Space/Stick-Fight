#include <algorithm>
#include <cmath>
#include <cstdint>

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

// 手里剑技能参数（世界单位、tick、rad）。
// 通用：
constexpr uint32_t kShurikenRollRange = 100u;       // 概率随机数取模范围（0..99）
constexpr float kShurikenWeaponLengthMin = 4.0f;    // 武器长度下限（世界单位）
constexpr float kShurikenTerrainSkin = 0.2f;        // 碰撞分离额外间隙（世界单位）
constexpr int kShurikenWeaponClashSamples = 6;      // 手持武器格挡检测采样点数
constexpr int kShurikenTerrainSubSteps = 4;         // 撞地形检测子步数（防高速穿墙）

// 数值回退（JSON 未配置时使用）：
constexpr int kShurikenThrowDamageFallback = 18;    // 小技能1（扔出返回）伤害
constexpr int kShurikenSpinDamageFallback = 16;     // 小技能2（变大定身旋转）伤害
constexpr int kShurikenUltDamageFallback = 18;      // 大招单枚手里剑伤害

// 小技能1（50%）：扔出去再飞回来，考虑地形与实体碰撞。
constexpr float kShurikenThrowSpeed = 640.0f;          // 掷出初速度（世界单位/秒）
constexpr float kShurikenThrowMaxDistance = 480.0f;    // 去程最大路程（世界单位）
constexpr int kShurikenThrowOutboundTicks = 130;       // 去程最长 tick（约 2.17 秒）
constexpr float kShurikenThrowReturnSpeed = 660.0f;    // 飞回速度（世界单位/秒）
constexpr float kShurikenThrowReturnSteerAccel = 3000.0f; // 飞回追手转向加速度（世界单位/秒²）
constexpr float kShurikenThrowCatchRadius = 18.0f;     // 回到手心捕获半径（世界单位）
constexpr int kShurikenThrowLifeTicks = 900;           // 飞出+飞回总存活上限（15 秒）
constexpr float kShurikenThrowRadius = 9.0f;           // 碰撞/视觉半径（世界单位）
constexpr float kShurikenThrowSpinSpeed = 30.0f;       // 飞行自旋角速度（rad/s）
constexpr float kShurikenThrowRestitution = 0.72f;     // 撞地形/角色/实体的恢复系数（0..1）
constexpr float kShurikenThrowKnockback = 600.0f;      // 命中时施加的打击冲量
constexpr float kShurikenThrowMass = 1.4f;             // 被手持武器格挡时的等效质量

// 小技能2（50%）：扔出一段距离，逐渐变大，定住并高速旋转一段时间。
constexpr float kShurikenSpinThrowSpeed = 620.0f;      // 掷出初速度（世界单位/秒）
constexpr float kShurikenSpinThrowDistance = 200.0f;   // 定身前的直线射出距离（世界单位）
constexpr float kShurikenSpinStartRadius = 9.0f;       // 初始碰撞/视觉半径（世界单位）
constexpr float kShurikenSpinEndRadius = 26.0f;        // 渐变后的最大碰撞/视觉半径（世界单位）
constexpr int kShurikenSpinGrowTicks = 32;             // 渐变变大所需 tick（约 0.53 秒）
constexpr int kShurikenSpinLifeTicks = 120;            // 总存活 tick（约 2 秒）
constexpr float kShurikenSpinAngularSpeed = 34.0f;     // 高速自旋角速度（rad/s）
constexpr float kShurikenSpinKnockback = 550.0f;       // 命中时施加的打击冲量

// 大招（15 秒冷却，每枚 18 伤害）：三枚拟色手里剑不扔出持有武器，
// 三枚平行同向飞行；中间走直线，上下两枚沿三角波曲线摆动前进。
constexpr int kShurikenUltCount = 3;                   // 拟色手里剑数量
constexpr float kShurikenUltSpeed = 560.0f;            // 前进速度（世界单位/秒）
constexpr float kShurikenUltRadius = 9.0f;             // 碰撞/视觉半径（世界单位）
constexpr float kShurikenUltLaneSpacing = 24.0f;       // 三条平行轨道初始间距（世界单位）
constexpr float kShurikenUltWaveAmplitude = 16.0f;     // 上下两枚三角波摆动幅度（世界单位）
constexpr float kShurikenUltWaveLength = 280.0f;       // 三角波一个完整周期对应的前进距离（世界单位，放慢摆动频率）
constexpr float kShurikenUltSpinSpeed = 26.0f;         // 大招手里剑自旋角速度（rad/s）
constexpr float kShurikenUltKnockback = 750.0f;        // 每枚命中时施加的打击冲量
constexpr float kShurikenUltMass = 1.2f;               // 被手持武器格挡时的等效质量

Vec2 ShurikenNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

float ShurikenThrowProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return 50.0f;
}

int ShurikenThrowDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kShurikenThrowDamageFallback;
}

int ShurikenSpinDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kShurikenSpinDamageFallback;
}

int ShurikenUltDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                : kShurikenUltDamageFallback;
}

// 起始点：持武器手沿武器方向前移半个武器长度（手里剑以手心为握持中心）。
Vec2 ShurikenOrigin(const Actor& actor, const StickSkeleton& skeleton, Vec2& outDirection) {
    Vec2 hand{};
    Vec2 handDir{};
    skill::SolveWeaponHandAim(actor, skeleton, hand, handDir);
    outDirection = ShurikenNormalizeOr(handDir,
                                       {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    const float length = std::max(kShurikenWeaponLengthMin, actor.weaponTuning.length);
    return hand + outDirection * (length * 0.5f);
}

Vec2 ShurikenMoveToward(Vec2 current, Vec2 target, float maxDelta) {
    const Vec2 delta = target - current;
    const float len = Length(delta);
    if (len <= maxDelta || len <= 1e-5f) {
        return target;
    }
    return current + delta * (maxDelta / len);
}

void SolveActorSkeletonForShuriken(const World& world, const Actor& actor, StickSkeleton& out) {
    if (actor.dead != 0) {
        SolveRagdollSkeleton(actor.ragdoll, 1.0f, out);
        return;
    }
    SolveStickSkeleton(world.tune, actor.pose, out);
}

// 三角形波：输入周期数，输出 0 -> +1 -> 0 -> -1 -> 0 的线性折返值。
float ShurikenTriangleWave(float turns) {
    const float u = turns - std::floor(turns);
    if (u < 0.25f) {
        return u * 4.0f;
    }
    if (u < 0.75f) {
        return 2.0f - u * 4.0f;
    }
    return u * 4.0f - 4.0f;
}

// 圆形 vs 角色身体节点：返回最深重叠节点与从身体指向圆心的法向。
bool FindShurikenBodyOverlap(const World& world, const Actor& actor, Vec2 center, float radius,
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

// 统一命中结算：伤害 + 血丝特效 + 一定打击冲量。
void ApplyShurikenHitDamage(World& world, SkillEntity& entity, int targetIndex, Vec2 point,
                            Vec2 hitNormal, Vec2 impulseDir) {
    skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, point, hitNormal,
                            entity.weaponKind, entity.spawnHitEffect != 0,
                            entity.isUltimate != 0);
    if (entity.knockback > 0.0f) {
        const Vec2 dir = ShurikenNormalizeOr(impulseDir, hitNormal);
        const float impulse = entity.knockback * entity.knockbackScale;
        ApplyActorBodyImpulse(world, targetIndex, dir * impulse, point, BODY_TORSO, LIMB_NONE, 0,
                              0.5f, dir);
    }
}

// 收回/结束时恢复手持状态并同步握点与旋转，再回收实体。
void FinishShurikenSmall(World& world, SkillEntity& entity, bool caught) {
    if (entity.kind == SKILL_ENTITY_SHURIKEN_THROWN || entity.kind == SKILL_ENTITY_SHURIKEN_SPIN) {
        if (entity.ownerIndex < MAX_ACTORS) {
            Actor& owner = world.actors[entity.ownerIndex];
            if (owner.weaponThrown != 0) {
                owner.weaponThrown = 0;
                if (caught && owner.dead == 0) {
                    StickSkeleton skel{};
                    SolveActorSkeletonForShuriken(world, owner, skel);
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
    }
    entity.active = 0;
}

// 圆形手里剑沿速度方向前进并处理地形反弹（子步防高速穿墙）。
void StepShurikenWithTerrain(World& world, SkillEntity& entity, float radius) {
    const float subDt = DT / static_cast<float>(kShurikenTerrainSubSteps);
    for (int sub = 0; sub < kShurikenTerrainSubSteps; ++sub) {
        entity.pos += entity.vel * subDt;
        entity.traveled += Length(entity.vel) * subDt;
        ResolveCircleTerrainBounce(world, entity, radius, TCOL_MASK_WEAPON_BOUNCE_ALL);
    }
}

// 小技能1：撞角色反弹并造成伤害（每目标连续接触一次），撞手持武器也反弹。
void ResolveShurikenThrownActors(World& world, SkillEntity& entity, float radius) {
    const Tuning& t = world.tune;
    const float rest = Clamp(entity.restitution, 0.0f, 0.95f);
    const float torsoMassRatio = Clamp(t.torsoMassRatio, 0.05f, 0.8f);
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        if (target.active == 0) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            continue;
        }
        Vec2 point{};
        Vec2 normal{};
        BodyNode node{};
        float depth = 0.0f;
        if (!FindShurikenBodyOverlap(world, target, entity.pos, radius, point, normal, node,
                                     depth)) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit); // 断开后可再次命中
            continue;
        }
        entity.pos += normal * (depth + kShurikenTerrainSkin);
        const Vec2 actorVel =
            (target.dead != 0)
                ? RagdollBodyPointVelocity(target, node.part, node.limb, node.side, node.along,
                                           point)
                : (target.vel + target.pose.hipVel * torsoMassRatio);
        const float vn = Dot(entity.vel - actorVel, normal);
        if (vn < 0.0f) {
            entity.vel -= normal * ((1.0f + rest) * vn);
            ++entity.bounceCount;
        }
        if (target.dead == 0 && (entity.hitMask & bit) == 0) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
            const Vec2 hitNormal = ShurikenNormalizeOr(-normal, entity.dir);
            ApplyShurikenHitDamage(world, entity, ti, point, hitNormal, hitNormal);
        }
    }
}

// 小技能1：撞其他角色手持武器，借通用武器-圆形实体碰撞反弹。
void ResolveShurikenThrownHeldWeapons(World& world, SkillEntity& entity, float radius) {
    const float mass = std::max(0.5f, entity.knockMass > 0.0f ? entity.knockMass
                                                             : kShurikenThrowMass);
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
        Vec2 heldPoints[kShurikenWeaponClashSamples];
        float heldRadii[kShurikenWeaponClashSamples];
        const int heldCount = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, heldStart, heldEnd,
            kShurikenWeaponClashSamples, heldPoints, heldRadii, nullptr);
        bool touch = false;
        for (int si = 0; si < heldCount; ++si) {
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

// 小技能1：撞其他飞行中的物理技能实体（公共碰撞层查询），按圆形近似反弹。
void ResolveShurikenThrownSkillEntities(World& world, SkillEntity& entity, int selfIndex,
                                        float radius) {
    const Vec2 start = entity.prevPos;
    const Vec2 end = entity.pos;
    SkillEntityHit hit{};
    if (!QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, radius,
                             entity.collisionMask, SSQ_CIRCLE_OR_SPIN, false, hit)) {
        return;
    }
    const Vec2 normal = ShurikenNormalizeOr(hit.normal, entity.dir);
    const float rest = Clamp(entity.restitution, 0.0f, 0.95f);
    entity.pos += normal * (hit.depth + kShurikenTerrainSkin);
    const float vn = Dot(entity.vel, normal);
    if (vn < 0.0f) {
        entity.vel -= normal * ((1.0f + rest) * vn);
        ++entity.bounceCount;
    }
}

void UpdateShurikenThrown(World& world, SkillEntity& entity, int selfIndex) {
    const float radius = std::max(4.0f, entity.radius);
    if (entity.phase == 0) {
        StepShurikenWithTerrain(world, entity, radius);
        if (entity.traveled >= entity.maxDistance || entity.ageTicks >= kShurikenThrowOutboundTicks) {
            entity.phase = 1; // 达到路程/时间上限后进入飞回阶段
        }
    } else {
        Vec2 targetHand = entity.origin;
        bool hasOwner = false;
        if (entity.ownerIndex < MAX_ACTORS) {
            const Actor& owner = world.actors[entity.ownerIndex];
            if (owner.active != 0) {
                StickSkeleton skel{};
                SolveActorSkeletonForShuriken(world, owner, skel);
                targetHand = (owner.weaponHand != 0) ? skel.handR : skel.handL;
                hasOwner = true;
            }
        }
        const Vec2 toOwner = targetHand - entity.pos;
        const float dist = Length(toOwner);
        if (hasOwner && dist <= entity.catchRadius) {
            FinishShurikenSmall(world, entity, true);
            return;
        }
        const Vec2 dir = (dist > 1e-5f) ? (toOwner / dist) : entity.dir;
        entity.dir = dir;
        const Vec2 desiredVel = dir * entity.returnSpeed;
        if (entity.returnSteerAccel > 0.0f) {
            entity.vel = ShurikenMoveToward(entity.vel, desiredVel, entity.returnSteerAccel * DT);
        } else {
            entity.vel = desiredVel;
        }
        // 返程与其他飞刀类武器一致：不再处理地形碰撞，直接追回持有者手中。
        entity.pos += entity.vel * DT;
        entity.traveled += Length(entity.vel) * DT;
    }

    // 高速旋转：飞行/返程均保持恒定自旋角速度。
    entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);

    // 去程和返程都结算角色、手持武器、物理技能实体的碰撞与伤害。
    ResolveShurikenThrownActors(world, entity, radius);
    ResolveShurikenThrownHeldWeapons(world, entity, radius);
    ResolveShurikenThrownSkillEntities(world, entity, selfIndex, radius);

    if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
        FinishShurikenSmall(world, entity, false);
    }
}

void UpdateShurikenSpin(World& world, SkillEntity& entity) {
    if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
        FinishShurikenSmall(world, entity, true);
        return;
    }

    // 渐变变大：按存活时间线性放大到最大半径。
    const float grow = Clamp(static_cast<float>(entity.ageTicks) /
                                 static_cast<float>(std::max(1, kShurikenSpinGrowTicks)),
                             0.0f, 1.0f);
    entity.radius = kShurikenSpinStartRadius +
                    (kShurikenSpinEndRadius - kShurikenSpinStartRadius) * grow;

    if (entity.phase == 0) {
        // 飞出阶段：沿瞄准方向直线飞出一段距离，期间同样高速旋转。
        const Vec2 step = entity.vel * DT;
        entity.pos += step;
        entity.traveled += Length(step);
        if (entity.traveled >= entity.maxDistance) {
            entity.phase = 1; // 到达距离后定在当前位置高速旋转
            entity.vel = {};
        }
    }
    entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);

    const float radius = std::max(4.0f, entity.radius);
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        if (target.active == 0 || target.dead != 0) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            continue;
        }
        Vec2 point{};
        Vec2 normal{};
        BodyNode node{};
        float depth = 0.0f;
        if (!FindShurikenBodyOverlap(world, target, entity.pos, radius, point, normal, node,
                                     depth)) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit); // 断开后可再次命中
            continue;
        }
        if ((entity.hitMask & bit) != 0) {
            continue; // 持续接触不重复结算
        }
        entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
        const Vec2 hitNormal = ShurikenNormalizeOr(-normal, entity.dir);
        ApplyShurikenHitDamage(world, entity, ti, point, hitNormal, hitNormal);
    }
}

// 大招：检查是否碰到其他角色手持武器（命中即被格挡消失，并给武器反作用）。
bool ResolveShurikenUltHeldWeaponBlock(World& world, SkillEntity& entity, float radius) {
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
        Vec2 heldPoints[kShurikenWeaponClashSamples];
        float heldRadii[kShurikenWeaponClashSamples];
        const int heldCount = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, heldStart, heldEnd,
            kShurikenWeaponClashSamples, heldPoints, heldRadii, nullptr);
        for (int si = 0; si < heldCount; ++si) {
            const float rSum = radius + heldRadii[si];
            if (LengthSq(heldPoints[si] - entity.pos) >= rSum * rSum) {
                continue;
            }
            Vec2 posCopy = entity.pos;
            Vec2 velCopy = entity.vel;
            (void)ResolveWeaponVsCircleEntity(world, ownerIndex, posCopy, radius, velCopy,
                                              kShurikenUltMass);
            return true;
        }
    }
    return false;
}

void UpdateShurikenUltimate(World& world, SkillEntity& entity, int selfIndex) {
    const Vec2 baseDir = ShurikenNormalizeOr(entity.dir, {1.0f, 0.0f});
    const Vec2 side{-baseDir.y, baseDir.x};
    const Vec2 oldPos = entity.pos;

    // 前进距离按固定速度累积；上下轨道按三角波横向摆动，中间轨道保持直线。
    entity.traveled += kShurikenUltSpeed * DT;
    const float lane = 1.0f - static_cast<float>(entity.phase); // 0:+1(上) 1:0(中) 2:-1(下)
    const float wave =
        (lane == 0.0f)
            ? 0.0f
            : lane * kShurikenUltWaveAmplitude *
                  ShurikenTriangleWave(entity.traveled / kShurikenUltWaveLength);
    entity.pos = entity.origin + baseDir * entity.traveled + side * wave;
    entity.vel = (entity.pos - oldPos) / DT;
    entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);

    // 飞出地图立即消失（无限射程，无视地形）。
    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    if (entity.pos.x < 0.0f || entity.pos.x > worldW || entity.pos.y < 0.0f ||
        entity.pos.y > worldH) {
        entity.active = 0;
        return;
    }

    const float radius = std::max(4.0f, entity.radius);
    // 命中角色：造成 18 伤害与打击冲量后消失。
    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }
        Vec2 point{};
        Vec2 normal{};
        BodyNode node{};
        float depth = 0.0f;
        if (!FindShurikenBodyOverlap(world, target, entity.pos, radius, point, normal, node,
                                     depth)) {
            continue;
        }
        const Vec2 hitNormal = ShurikenNormalizeOr(-normal, baseDir);
        ApplyShurikenHitDamage(world, entity, ti, point, hitNormal, baseDir);
        entity.active = 0;
        return;
    }

    // 被其他角色手持武器格挡或撞上武器类技能实体：消失。
    if (ResolveShurikenUltHeldWeaponBlock(world, entity, radius)) {
        entity.active = 0;
        return;
    }
    SkillEntityHit hit{};
    if (QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, oldPos, entity.pos, radius,
                            SCOL_WEAPON_BODY, SSQ_CIRCLE_OR_SPIN, false, hit)) {
        entity.active = 0;
        return;
    }
}

} // namespace

namespace skill {

bool ActivateShurikenSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (actor.weaponThrown != 0) {
        return false; // 手里剑离手期间不重复触发，等飞回手中后再按 M
    }

    Vec2 direction{};
    const Vec2 origin = ShurikenOrigin(actor, skeleton, direction);
    const float length = std::max(kShurikenWeaponLengthMin, actor.weaponTuning.length);
    const float releaseAngle = WrapAngle(actor.weaponPose.angle);
    const Vec2 releaseDir{std::cos(releaseAngle), std::sin(releaseAngle)};
    const Vec2 spawnPos = origin; // 手心沿瞄准方向半个武器长度

    const uint32_t roll = NextRandom(world.rngState) % kShurikenRollRange;
    const bool throwAndReturn = static_cast<float>(roll) < ShurikenThrowProbability(actor);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }

    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Shuriken);
    entity->spawnHitEffect = 1; // 命中写入 HitEvent，渲染层播放复用血丝特效
    entity->hitMask = 0;
    entity->ageTicks = 0;
    entity->phase = 0; // 0 = 去程/飞出
    entity->pos = spawnPos;
    entity->prevPos = spawnPos;
    entity->origin = spawnPos;
    entity->dir = direction;
    entity->vel = direction * (throwAndReturn ? kShurikenThrowSpeed : kShurikenSpinThrowSpeed);
    entity->angle = throwAndReturn ? releaseAngle : std::atan2(releaseDir.y, releaseDir.x);
    entity->prevAngle = entity->angle;
    entity->traveled = 0.0f;
    entity->knockbackScale = 1.0f;

    if (throwAndReturn) {
        // 50%：扔出去再飞回来，考虑地形与实体碰撞，伤害 14。
        entity->kind = SKILL_ENTITY_SHURIKEN_THROWN;
        ConfigureSkillCollision(*entity);
        entity->damage = ShurikenThrowDamage(actor);
        entity->knockback = kShurikenThrowKnockback;
        entity->knockMass = kShurikenThrowMass;
        entity->restitution = kShurikenThrowRestitution;
        entity->lifeTicks = kShurikenThrowLifeTicks;
        entity->radius = kShurikenThrowRadius;
        entity->length = length;
        entity->bladeRadius = kShurikenThrowRadius;
        entity->maxDistance = kShurikenThrowMaxDistance;
        entity->angularVel = kShurikenThrowSpinSpeed;
        entity->returnSpeed = kShurikenThrowReturnSpeed;
        entity->returnSteerAccel = kShurikenThrowReturnSteerAccel;
        entity->catchRadius = kShurikenThrowCatchRadius;
    } else {
        // 50%：扔出一段距离，渐变变大，定住一段时间高速旋转，伤害 12。
        entity->kind = SKILL_ENTITY_SHURIKEN_SPIN;
        ConfigureSkillCollision(*entity);
        entity->damage = ShurikenSpinDamage(actor);
        entity->knockback = kShurikenSpinKnockback;
        entity->lifeTicks = kShurikenSpinLifeTicks;
        entity->radius = kShurikenSpinStartRadius;
        entity->length = length;
        entity->bladeRadius = kShurikenSpinStartRadius;
        entity->maxDistance = kShurikenSpinThrowDistance;
        entity->angularVel = kShurikenSpinAngularSpeed;
    }
    entity->angle = releaseAngle;
    entity->prevAngle = entity->angle;
    actor.weaponThrown = 1; // 离手期间隐藏手持手里剑并禁用普通刃部接触
    return true;
}

bool ActivateShurikenUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 base{};
    const Vec2 origin = ShurikenOrigin(actor, skeleton, base);
    const float length = std::max(kShurikenWeaponLengthMin, actor.weaponTuning.length);
    (void)length;
    const Vec2 side{-base.y, base.x};
    const int damage = ShurikenUltDamage(actor);

    SkillEntity* spawned[kShurikenUltCount] = {};
    for (int i = 0; i < kShurikenUltCount; ++i) {
        spawned[i] = SpawnSkillEntity(world);
        if (spawned[i] == nullptr) {
            for (int j = 0; j < i; ++j) {
                spawned[j]->active = 0;
            }
            return false;
        }
    }
    for (int i = 0; i < kShurikenUltCount; ++i) {
        // 三枚平行同向扔出：上(+1)/中(0)/下(-1) 三条平行轨道，持有武器不消失。
        const float lane = 1.0f - static_cast<float>(i);
        const Vec2 spawnPos = origin + side * (lane * kShurikenUltLaneSpacing);
        SkillEntity& entity = *spawned[i];
        entity.kind = SKILL_ENTITY_SHURIKEN_ULT;
        ConfigureSkillCollision(entity);
        entity.ownerIndex = static_cast<uint8_t>(actorIndex);
        entity.weaponKind = static_cast<uint8_t>(WeaponKind::Shuriken);
        entity.isUltimate = 1; // 大招手里剑：致命击杀会断头
        entity.phase = static_cast<uint8_t>(i); // 0=上 1=中 2=下
        entity.spawnHitEffect = 1;
        entity.hitMask = 0;
        entity.damage = damage;
        entity.knockback = kShurikenUltKnockback;
        entity.knockbackScale = 1.0f;
        entity.knockMass = kShurikenUltMass;
        entity.lifeTicks = 0; // 无限射程，飞出地图外才消失
        entity.pos = spawnPos;
        entity.prevPos = spawnPos;
        entity.origin = spawnPos;
        entity.dir = base;
        entity.vel = base * kShurikenUltSpeed;
        entity.angle = std::atan2(base.y, base.x);
        entity.prevAngle = entity.angle;
        entity.radius = kShurikenUltRadius;
        entity.length = 0.0f;
        entity.bladeRadius = kShurikenUltRadius;
        entity.traveled = 0.0f;
        entity.maxDistance = 0.0f;
        entity.angularVel = kShurikenUltSpinSpeed;
    }
    return true;
}

void UpdateShurikenSkillEntity(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    if (entity.kind == SKILL_ENTITY_SHURIKEN_THROWN) {
        UpdateShurikenThrown(world, entity, entityIndex);
    } else if (entity.kind == SKILL_ENTITY_SHURIKEN_SPIN) {
        UpdateShurikenSpin(world, entity);
    } else if (entity.kind == SKILL_ENTITY_SHURIKEN_ULT) {
        UpdateShurikenUltimate(world, entity, entityIndex);
    }
}

} // namespace skill

} // namespace sf
