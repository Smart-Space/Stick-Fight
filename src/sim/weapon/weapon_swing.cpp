#include <algorithm>
#include <cmath>
#include <cstring>

#include "sim/math.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/world.h"

namespace sf {

int SampleHeldWeaponBodyWithDir(const WeaponTuning& wt, const WeaponPose& pose,
                                const WeaponStrikeProfile& strike, float startRatio, float endRatio,
                                int count, Vec2* outPoints, float* outRadii, float* outAlong,
                                const Vec2* presetDir);


namespace {

// 武器碰撞采样节点数（沿握点到尖端分布）。
constexpr int kWeaponCollisionSamples = 6;
constexpr int kWeaponFullBodyCollisionSamples = 8; // 含杆/柄的整把武器物理碰撞采样点数
constexpr int kWeaponCollisionSampleCapacity = 8;
constexpr int kCollisionIterationsPerSubStep = 2;
constexpr int kWeaponSubSteps = 12;

// 握点加速度限幅，避免指向 IK 瞬间甩手把武器弹飞。
constexpr float kMaxGripAccel = 4000.0f;
constexpr float kMaxWeaponAngularSpeed = 60.0f;

float Cross2(Vec2 a, Vec2 b) {
    return a.x * b.y - a.y * b.x;
}

// 取普通攻击剖面的刃部伤害区间（比例），并保证 start <= end。
void WeaponBladeSampleRange(const WeaponStrikeProfile& strike, float& outStart, float& outEnd) {
    const float start = Clamp(strike.bladeStart, 0.0f, 1.0f);
    const float end = Clamp(strike.bladeEnd, start, 1.0f);
    outStart = start;
    outEnd = end;
}

// 每个角色每 tick 固定的武器碰撞参数（调参/剖面/惯量/力道等）。
// 武器子步循环内只解析一次，避免每个子步、每次迭代、每个对手都重复分派。
struct WeaponContactProfile {
    WeaponTuning tuning;
    WeaponPhysicsProfile physics;
    WeaponStrikeProfile strike;
    float sampleStart;
    float sampleEnd;
    float damageStart;
    float damageEnd;
    float inertia;
    float rest;
    float force;
    // 从握点到任意武器采样球表面的保守最大距离（宽相剔除用）。
    float reach;
};

// 其他角色身体节点相对 actor.pos 的保守包围半径：覆盖姿态拉伸/布娃娃伸展。
constexpr float kWeaponOtherBodyBroadReach = 128.0f;

WeaponContactProfile MakeWeaponContactProfile(WeaponKind kind, const WeaponTuning& wt) {
    WeaponContactProfile profile;
    profile.tuning = wt;
    profile.physics = ResolveWeaponPhysics(kind, wt);
    profile.strike = ResolveWeaponStrike(kind, wt);
    WeaponBladeSampleRange(profile.strike, profile.damageStart, profile.damageEnd);
    WeaponPhysicalSampleRange(profile.strike, profile.sampleStart, profile.sampleEnd);
    profile.inertia = profile.physics.inertia;
    profile.rest = Clamp(wt.restitution, 0.0f, 1.0f);
    profile.force = std::max(0.0f, wt.force) * profile.physics.impactScale;
    const float length = std::max(4.0f, wt.length);
    const float radiusScale = std::max(0.0f, profile.strike.bodyRadiusScale);
    profile.reach = std::max(length, length * radiusScale) +
                    std::max(0.0f, wt.collisionRadius) + 2.0f;
    return profile;
}

// 武器当前姿态的采样点/AABB 缓存：姿态（角度、握点、长度/形状）不变时
// 跨子步与迭代复用，避免重复 cos/sin 与采样点生成。
struct WeaponSampleCache {
    Vec2 points[kWeaponCollisionSampleCapacity];
    float radii[kWeaponCollisionSampleCapacity];
    float along[kWeaponCollisionSampleCapacity];
    uint8_t sampleDamaging[kWeaponCollisionSampleCapacity];
    Vec2 dir;
    Vec2 grip;
    float minX;
    float maxX;
    float minY;
    float maxY;
    float angle;
    float length;
    float collisionRadius;
    float start;
    float end;
    float damageStart;
    float damageEnd;
    float radiusScale;
    uint8_t shape;
    int count;
    bool valid;
};

void PrepareWeaponSampleCache(const WeaponContactProfile& profile, WeaponSampleCache& cache) {
    const WeaponTuning& wt = profile.tuning;
    const WeaponStrikeProfile& strike = profile.strike;
    cache.length = wt.length;
    cache.collisionRadius = std::max(0.0f, wt.collisionRadius);
    cache.start = profile.sampleStart;
    cache.end = profile.sampleEnd;
    cache.damageStart = profile.damageStart;
    cache.damageEnd = profile.damageEnd;
    cache.shape = static_cast<uint8_t>(strike.bodyShape);
    cache.radiusScale = std::max(0.0f, strike.bodyRadiusScale);
    cache.valid = false;
}

void RefreshWeaponSampleCache(const WeaponContactProfile& profile, const WeaponPose& pose,
                              WeaponSampleCache& cache) {
    const WeaponTuning& wt = profile.tuning;
    const WeaponStrikeProfile& strike = profile.strike;
    if (cache.valid && cache.angle == pose.angle && cache.grip.x == pose.grip.x &&
        cache.grip.y == pose.grip.y) {
        return;
    }
    Vec2 dir{};
    if (cache.valid) {
        // 同一 tick 内武器角度连续变化：从缓存方向按小角度增量旋转，避免每子步调 sin/cos。
        const float delta = WrapAngle(pose.angle - cache.angle);
        if (delta > -0.3f && delta < 0.3f) {
            float dS = 0.0f, dC = 1.0f;
            SmallAngleSinCos(delta, dS, dC);
            dir = {cache.dir.x * dC - cache.dir.y * dS, cache.dir.x * dS + cache.dir.y * dC};
        } else {
            float angleS = 0.0f;
            float angleC = 1.0f;
            CachedSinCos(pose.angle, angleS, angleC);
            dir = {angleC, angleS};
        }
    } else {
        float angleS = 0.0f;
        float angleC = 1.0f;
        CachedSinCos(pose.angle, angleS, angleC);
        dir = {angleC, angleS};
    }
    const int sampleCount = strike.fullLengthBodyCollision ? kWeaponFullBodyCollisionSamples
                                                           : kWeaponCollisionSamples;
    cache.count = SampleHeldWeaponBodyWithDir(wt, pose, strike, profile.sampleStart, profile.sampleEnd,
                                              sampleCount, cache.points, cache.radii, cache.along,
                                              &dir);
    const bool lineShape = (strike.bodyShape == WeaponBodyShape::Line);
    const float damageStartAlong = profile.damageStart * std::max(4.0f, wt.length);
    const float damageEndAlong = profile.damageEnd * std::max(4.0f, wt.length);
    for (int si = 0; si < cache.count; ++si) {
        if (!strike.enabled) {
            cache.sampleDamaging[si] = 0;
        } else if (!lineShape) {
            cache.sampleDamaging[si] = 1;
        } else {
            cache.sampleDamaging[si] =
                (cache.along[si] >= damageStartAlong - 1e-3f &&
                 cache.along[si] <= damageEndAlong + 1e-3f)
                    ? 1
                    : 0;
        }
    }
    cache.dir = dir;
    const Vec2 first = cache.points[0];
    const float firstRadius = cache.radii[0];
    cache.minX = first.x - firstRadius;
    cache.maxX = first.x + firstRadius;
    cache.minY = first.y - firstRadius;
    cache.maxY = first.y + firstRadius;
    for (int si = 1; si < cache.count; ++si) {
        const Vec2& point = cache.points[si];
        const float radius = cache.radii[si];
        cache.minX = std::min(cache.minX, point.x - radius);
        cache.maxX = std::max(cache.maxX, point.x + radius);
        cache.minY = std::min(cache.minY, point.y - radius);
        cache.maxY = std::max(cache.maxY, point.y + radius);
    }
    cache.angle = pose.angle;
    cache.grip = pose.grip;
    cache.valid = true;
}

// 快路径内联：姿态未变化时跳过函数调用，只在角度/握点变化时重建采样点。
inline void EnsureWeaponSampleCache(const WeaponContactProfile& profile, const WeaponPose& pose,
                                   WeaponSampleCache& cache) {
    if (cache.valid && cache.angle == pose.angle && cache.grip.x == pose.grip.x &&
        cache.grip.y == pose.grip.y) {
        return;
    }
    RefreshWeaponSampleCache(profile, pose, cache);
}

int WeaponHandIndex(const Actor& actor) {
    return (actor.weaponHand != 0) ? 1 : 0;
}

// 仅解算持握武器的单手位置（与 SolveStickSkeletonInternal 的手部结果逐位一致），
// 避免武器握点更新时构建整副骨架与双腿 IK。
void SolveActorWeaponHand(const World& world, const Actor& actor, Vec2& outHand) {
    const int hand = WeaponHandIndex(actor);
    if (actor.dead != 0) {
        const RagdollNode& n =
            actor.ragdoll.nodes[(hand == 0) ? RAGDOLL_HAND_L : RAGDOLL_HAND_R];
        outHand = Lerp(n.prevPos, n.pos, 1.0f);
        return;
    }
    const Tuning& tune = world.tune;
    const StickPose& pose = actor.pose;
    const Vec2 offset = actor.pos - actor.prevPos;
    const Vec2 hip = pose.hip + offset;
    float rotS = 0.0f;
    float rotC = 0.0f;
    CachedSinCos(pose.bodyAngle, rotS, rotC);
    float leanS = 0.0f;
    float leanC = 0.0f;
    CachedSinCos(pose.torsoLean, leanS, leanC);
    const Vec2 up = {leanS, leanC};
    const Vec2 shoulder = hip + up * (std::max(4.0f, tune.torsoLen) * 0.86f);
    const float armSeg = std::max(4.0f, tune.armLen) * 0.5f;
    float upperS = 0.0f, upperC = 0.0f, foreS = 0.0f, foreC = 0.0f;
    CachedSinCos(pose.armUpperAngle[hand], upperS, upperC);
    CachedSinCos(pose.armForeAngle[hand], foreS, foreC);
    const Vec2 upper = {upperC, upperS};
    const Vec2 fore = {foreC, foreS};
    const Vec2 elbow = shoulder + upper * armSeg;
    const Vec2 handPos = elbow + fore * armSeg;
    const Vec2 d = handPos - hip;
    outHand = {hip.x + d.x * rotC + d.y * rotS, hip.y - d.x * rotS + d.y * rotC};
}

// 武器追随的目标角度：默认跟随持握手的绝对角度；双手武器指向时对齐到双手中线方向。
float WeaponTargetAngle(const Actor& actor) {
    const StickPose& p = actor.pose;
    if (actor.dead != 0) {
        // 死亡后武器跟随布娃娃小臂方向自然垂落，不再由瞄准/身体姿态驱动。
        const int hand = WeaponHandIndex(actor);
        const RagdollNode& elbow =
            actor.ragdoll.nodes[(hand == 0) ? RAGDOLL_ELBOW_L : RAGDOLL_ELBOW_R];
        const RagdollNode& handNode =
            actor.ragdoll.nodes[(hand == 0) ? RAGDOLL_HAND_L : RAGDOLL_HAND_R];
        const Vec2 d = handNode.pos - elbow.pos;
        if (LengthSq(d) > 1e-6f) {
            return std::atan2(d.y, d.x);
        }
        return 0.0f;
    }
    if (actor.weaponGrip == WEAPON_GRIP_TWO_HAND && p.armHold > 0.0f) {
        // 双手武器对齐双手中线；叠加持手颤抖，让武器本体也跟着抖。
        return WrapAngle(p.armAimAngle + p.armHold * p.aimTremor);
    }
    // 单手持武器跟随小臂的世界方向；手臂局部角在 SolveStickSkeleton 中会随
    // bodyAngle 一起旋转，因此这里同步减去 bodyAngle，翻滚时武器不会偏离手部。
    return WrapAngle(p.armForeAngle[WeaponHandIndex(actor)] - p.bodyAngle);
}

// 单把武器在当前子步内的碰撞解算：
// - 与其他角色身体节点碰撞（不碰持有者自身，不碰地形格子）
// - 与其他角色的武器碰撞（双方各用自己的 pendulum 参数）
// 只在步进子步内调用，避免高速扫掠穿透到错误一侧。
void ResolveWeaponContacts(World& world, int ownerIndex, bool (&touched)[MAX_ACTORS],
                           bool (&impulseDone)[MAX_ACTORS], int iterations,
                           StickBodyCache (&bodyCache)[MAX_ACTORS],
                           const WeaponContactProfile (&profiles)[MAX_ACTORS],
                           WeaponSampleCache (&sampleCaches)[MAX_ACTORS]) {
    const Tuning& t = world.tune;
    Actor& owner = world.actors[ownerIndex];
    WeaponPose& wp = owner.weaponPose;
    const WeaponContactProfile& profileA = profiles[ownerIndex];
    const WeaponStrikeProfile& strikeA = profileA.strike;
    const float inertiaA = profileA.inertia;
    const float restA = profileA.rest;
    const float forceA = profileA.force;
    const float torsoMassRatio = Clamp(t.torsoMassRatio, 0.05f, 0.8f);

    for (int iter = 0; iter < iterations; ++iter) {
        bool anyContact = false;
        EnsureWeaponSampleCache(profileA, wp, sampleCaches[ownerIndex]);

        // --- 1) 武器 vs 其他角色身体 ---
        for (int otherIndex = 0; otherIndex < MAX_ACTORS; ++otherIndex) {
            if (otherIndex == ownerIndex) {
                continue; // 武器不与持有者自身碰撞
            }
            Actor& other = world.actors[otherIndex];
            if (other.active == 0) {
                continue;
            }

            {
                const WeaponSampleCache& weaponPrev = sampleCaches[ownerIndex];
                const StickBodyCache& cached = bodyCache[otherIndex];
                if (cached.valid && cached.builtDead == other.dead && other.dead == 0) {
                    const float shiftX = other.pos.x - cached.builtPos.x;
                    const float shiftY = other.pos.y - cached.builtPos.y;
                    if (weaponPrev.maxX < cached.minX + shiftX ||
                        weaponPrev.minX > cached.maxX + shiftX ||
                        weaponPrev.maxY < cached.minY + shiftY ||
                        weaponPrev.minY > cached.maxY + shiftY) {
                        continue;
                    }
                }
            }
            RefreshStickBodyCache(world, other, bodyCache[otherIndex]);
            const StickBodyCache& bodyEntry = bodyCache[otherIndex];
            const StickBody& body = bodyEntry.body;
            if (body.count <= 0) {
                continue;
            }
            const WeaponSampleCache& weaponA = sampleCaches[ownerIndex];
            // 整把武器的 AABB 粗筛：不相交时无需逐节点测试。
            if (weaponA.maxX < bodyEntry.minX || weaponA.minX > bodyEntry.maxX ||
                weaponA.maxY < bodyEntry.minY || weaponA.minY > bodyEntry.maxY) {
                continue;
            }

            // 找当前最深穿透的武器节点-身体节点对。
            bool found = false;
            float bestDepth = 0.0f;
            Vec2 bestNormal{0.0f, 1.0f};
            Vec2 bestContact{};
            Vec2 bestLever{}; // 采样点相对握点的实际向量（兼容横向弓臂等非轴向形状）
            BodyNode bestBodyNode{};
            const int sampleCount = weaponA.count;
            bool hasDamageContact = false;
            float bestDamageDepth = 0.0f;
            Vec2 bestDamageNormal{0.0f, 1.0f};
            Vec2 bestDamageContact{};
            BodyNode bestDamageBodyNode{};
            if (strikeA.fullLengthBodyCollision && strikeA.bodyShape == WeaponBodyShape::Line) {
                // 整把长条武器用连续胶囊求接触：杆/柄按垂直或端点法向推出，避免沿轴向
                // 滑入刃部；刃部伤害用刃段胶囊单独判定。
                const Vec2 weaponDir = weaponA.dir;
                const float weaponLength = std::max(4.0f, profileA.tuning.length);
                const float weaponRadius = std::max(0.0f, profileA.tuning.collisionRadius);
                const Vec2 weaponSide{-weaponDir.y, weaponDir.x};
                auto considerCapsule = [&](const BodyNode& node, float startAlong, float endAlong,
                                           bool damagePass) {
                    const float projection = Dot(node.center - wp.grip, weaponDir);
                    const float along = Clamp(projection, startAlong, endAlong);
                    const Vec2 axisPoint = wp.grip + weaponDir * along;
                    const Vec2 delta = node.center - axisPoint;
                    const float rSum = node.radius + weaponRadius;
                    const float distSq = LengthSq(delta);
                    if (distSq >= rSum * rSum) {
                        return;
                    }
                    const float dist = std::sqrt(distSq);
                    const Vec2 normal = (dist > 1e-4f) ? (delta / dist) : weaponSide;
                    const float depth = rSum - dist;
                    if (!damagePass) {
                        if (!found || depth > bestDepth) {
                            found = true;
                            bestDepth = depth;
                            bestNormal = normal;
                            bestContact = node.center;
                            bestLever = axisPoint - wp.grip;
                            bestBodyNode = node;
                        }
                    } else if (!hasDamageContact || depth > bestDamageDepth) {
                        hasDamageContact = true;
                        bestDamageDepth = depth;
                        bestDamageNormal = normal;
                        bestDamageContact = node.center;
                        bestDamageBodyNode = node;
                    }
                };
                const float physicalStart = profileA.sampleStart * weaponLength;
                const float physicalEnd = profileA.sampleEnd * weaponLength;
                const float damageStart = profileA.damageStart * weaponLength;
                const float damageEnd = profileA.damageEnd * weaponLength;
                for (int ni = 0; ni < body.count; ++ni) {
                    const BodyNode& node = body.nodes[ni];
                    considerCapsule(node, physicalStart, physicalEnd, false);
                    if (strikeA.enabled) {
                        considerCapsule(node, damageStart, damageEnd, true);
                    }
                }
            } else {
                for (int si = 0; si < sampleCount; ++si) {
                    const Vec2 point = weaponA.points[si];
                    const float sampleRadius = weaponA.radii[si];
                    if (point.x + sampleRadius < bodyEntry.minX ||
                        point.x - sampleRadius > bodyEntry.maxX ||
                        point.y + sampleRadius < bodyEntry.minY ||
                        point.y - sampleRadius > bodyEntry.maxY) {
                        continue;
                    }
                    for (int ni = 0; ni < body.count; ++ni) {
                        const BodyNode& node = body.nodes[ni];
                        const Vec2 delta = node.center - point;
                        const float rSum = node.radius + sampleRadius;
                        const float distSq = LengthSq(delta);
                        if (distSq >= rSum * rSum) {
                            continue;
                        }
                        const float dist = std::sqrt(distSq);
                        const Vec2 normal = (dist > 1e-4f) ? (delta / dist) : Vec2{1.0f, 0.0f};
                        const float depth = rSum - dist;
                        if (!found || depth > bestDepth) {
                            found = true;
                            bestDepth = depth;
                            bestNormal = normal; // 从武器指向对方身体
                            bestContact = node.center;
                            bestLever = point - wp.grip;
                            bestBodyNode = node;
                        }
                        // 整把武器碰撞时杆/柄也参与物理推出，但只有刃部采样点记录接触伤害。
                        if (weaponA.sampleDamaging[si] != 0 &&
                            (!hasDamageContact || depth > bestDamageDepth)) {
                            hasDamageContact = true;
                            bestDamageDepth = depth;
                            bestDamageNormal = normal;
                            bestDamageContact = node.center;
                            bestDamageBodyNode = node;
                        }
                    }
                }
            }
            if (!found) {
                continue;
            }

            anyContact = true;
            touched[otherIndex] = true;
            if (strikeA.enabled && hasDamageContact) {
                // 记录本 tick 的刃部接触，交由 StepCombat 统一结算普通伤害/命中事件。
                const uint8_t otherBit = static_cast<uint8_t>(1u << otherIndex);
                owner.weaponContactMask |= otherBit;
                WeaponContact& wc = owner.weaponContacts[otherIndex];
                if (wc.valid == 0) {
                    wc.valid = 1;
                    // 记录身体朝向武器的表面接触点，便于渲染层在命中位置生成特效。
                    wc.point = bestDamageContact - bestDamageNormal * bestDamageBodyNode.radius;
                    wc.normal = bestDamageNormal;
                }
            }

            const Vec2 r = bestLever;
            const float j = Cross2(r, bestNormal); // r x n，旋转对法向速度的力臂
            const float invWeapon = (j * j) / inertiaA;
            const float invOther = 1.0f; // 角色总质量视为 1
            const float totalInv = invOther + invWeapon;
            if (totalInv <= 1e-8f) {
                continue;
            }

            // 位置修正：对方根节点平移 + 武器绕握点旋转，按逆质量分配。
            const float actorShare = invOther / totalInv;
            if (other.dead != 0) {
                RagdollTranslateSafely(world, other, bestNormal * (bestDepth * actorShare));
                bodyCache[otherIndex].valid = false;
            } else {
                TranslateActorWithBodyCache(world, other, bodyCache[otherIndex],
                                            bestNormal * (bestDepth * actorShare));
            }
            const float deltaAngle = -(bestDepth / totalInv) * (j / inertiaA);
            wp.angle = WrapAngle(wp.angle + deltaAngle);
            EnsureWeaponSampleCache(profileA, wp, sampleCaches[ownerIndex]);

            // 速度冲量：力道放大击飞冲量；对方获得 +n 冲量，武器获得绕握点的反作用力矩。
            const Vec2 comOther =
                (other.dead != 0)
                    ? RagdollBodyPointVelocity(other, bestBodyNode.part, bestBodyNode.limb,
                                               bestBodyNode.side, bestBodyNode.along, bestContact)
                    : (other.vel + other.pose.hipVel * torsoMassRatio);
            const Vec2 perpR = {-r.y, r.x};
            const Vec2 weaponPointVel = wp.gripVel + perpR * wp.angularVel;
            const float relVel = Dot(comOther - weaponPointVel, bestNormal);
            if (relVel < 0.0f && !impulseDone[otherIndex]) {
                const float impulseMag = -(1.0f + restA) * relVel / totalInv * forceA;
                if (impulseMag > 0.0f) {
                    // 同一把武器每次 StepWeapon（每 tick）对同一目标只施加一次速度冲量。
                    // 刀身夹在躯干与手臂等反向接触面之间时，若每个子步/迭代都重复按
                    // 当前最深接触施加带恢复系数的冲量，正反面会交替把角色越推越快；
                    // 位置和接触检测仍继续做，伤害仍由每 tick 的 weaponContactMask 去重。
                    impulseDone[otherIndex] = true;
                    const Vec2 impulseOnOther = bestNormal * impulseMag;
                    ApplyActorBodyImpulse(world, otherIndex, impulseOnOther, bestContact,
                                          bestBodyNode.part, bestBodyNode.limb, bestBodyNode.side,
                                          bestBodyNode.along, bestNormal);
                    wp.angularVel = Clamp(wp.angularVel - (impulseMag * j) / inertiaA,
                                          -kMaxWeaponAngularSpeed, kMaxWeaponAngularSpeed);
                }
            }
        }

        // --- 2) 武器 vs 其他武器 ---
        EnsureWeaponSampleCache(profileA, wp, sampleCaches[ownerIndex]);
        bool ownerSamplesDirty = false;
        for (int otherIndex = 0; otherIndex < MAX_ACTORS; ++otherIndex) {
            if (otherIndex == ownerIndex) {
                continue;
            }
            Actor& other = world.actors[otherIndex];
            if (other.active == 0) {
                continue;
            }
            const WeaponContactProfile& profileB = profiles[otherIndex];
            const float inertiaB = profileB.inertia;
            const float rest = 0.5f * (restA + profileB.rest);
            const float forceB = profileB.force;

            WeaponPose& owp = other.weaponPose;
            if (ownerSamplesDirty) {
                EnsureWeaponSampleCache(profileA, wp, sampleCaches[ownerIndex]);
                ownerSamplesDirty = false;
            }
            EnsureWeaponSampleCache(profileB, owp, sampleCaches[otherIndex]);
            const WeaponSampleCache& weaponA = sampleCaches[ownerIndex];
            const WeaponSampleCache& weaponB = sampleCaches[otherIndex];
            const Vec2* pointsA = weaponA.points;
            const float* radiiA = weaponA.radii;
            const Vec2* pointsB = weaponB.points;
            const float* radiiB = weaponB.radii;
            const int countA = weaponA.count;
            const int countB = weaponB.count;
            if (weaponA.maxX < weaponB.minX || weaponB.maxX < weaponA.minX ||
                weaponA.maxY < weaponB.minY || weaponB.maxY < weaponA.minY) {
                continue;
            }

            bool found = false;
            float bestDepth = 0.0f;
            Vec2 bestNormal{1.0f, 0.0f};
            Vec2 bestLeverA{};
            Vec2 bestLeverB{};
            for (int si = 0; si < countA; ++si) {
                for (int sj = 0; sj < countB; ++sj) {
                    const Vec2 delta = pointsB[sj] - pointsA[si];
                    const float rSum = radiiA[si] + radiiB[sj];
                    if (rSum <= 0.0f) {
                        continue;
                    }
                    const float distSq = LengthSq(delta);
                    if (distSq >= rSum * rSum) {
                        continue;
                    }
                    const float dist = std::sqrt(distSq);
                    const Vec2 normal = (dist > 1e-4f) ? (delta / dist) : Vec2{1.0f, 0.0f};
                    const float depth = rSum - dist;
                    if (!found || depth > bestDepth) {
                        found = true;
                        bestDepth = depth;
                        bestNormal = normal; // 从武器 A 指向武器 B
                        bestLeverA = pointsA[si] - wp.grip;
                        bestLeverB = pointsB[sj] - owp.grip;
                    }
                }
            }
            if (!found) {
                continue;
            }

            anyContact = true;

            const Vec2 rA = bestLeverA;
            const Vec2 rB = bestLeverB;
            const float jA = Cross2(rA, bestNormal);
            const float jB = Cross2(rB, bestNormal);
            const float invA = (jA * jA) / inertiaA;
            const float invB = (jB * jB) / inertiaB;
            const float totalInv = invA + invB;

            const Vec2 perpA = {-rA.y, rA.x};
            const Vec2 perpB = {-rB.y, rB.x};
            const Vec2 vA = wp.gripVel + perpA * wp.angularVel;
            const Vec2 vB = owp.gripVel + perpB * owp.angularVel;

            if (totalInv <= 1e-8f) {
                // 两把武器几乎共线顶住时旋转无法分离：退回推持有者根节点。
                const Vec2 pushA = bestNormal * (-bestDepth * 0.5f);
                const Vec2 pushB = bestNormal * (bestDepth * 0.5f);
                Vec2 appliedA{};
                Vec2 appliedB{};
                if (owner.dead != 0) {
                    RagdollTranslateSafely(world, owner, pushA);
                    bodyCache[ownerIndex].valid = false;
                    appliedA = pushA;
                } else {
                    RefreshStickBodyCache(world, owner, bodyCache[ownerIndex]);
                    appliedA =
                        TranslateActorWithBodyCache(world, owner, bodyCache[ownerIndex], pushA);
                }
                if (other.dead != 0) {
                    RagdollTranslateSafely(world, other, pushB);
                    bodyCache[otherIndex].valid = false;
                    appliedB = pushB;
                } else {
                    RefreshStickBodyCache(world, other, bodyCache[otherIndex]);
                    appliedB =
                        TranslateActorWithBodyCache(world, other, bodyCache[otherIndex], pushB);
                }
                wp.grip += appliedA;
                owp.grip += appliedB;
                ownerSamplesDirty = true;
                touched[ownerIndex] = true;
                touched[otherIndex] = true;

                const float relVel = Dot(vB - vA, bestNormal);
                if (relVel < 0.0f) {
                    const float intoA = Dot(vA, bestNormal);
                    const float intoB = -Dot(vB, bestNormal);
                    const float forceScale = (intoA >= intoB) ? forceA : forceB;
                    const float impulseMag = -(1.0f + rest) * relVel / 2.0f * forceScale;
                    if (impulseMag > 0.0f) {
                        owner.vel -= bestNormal * impulseMag;
                        other.vel += bestNormal * impulseMag;
                        wp.gripVel -= bestNormal * impulseMag;
                        owp.gripVel += bestNormal * impulseMag;
                    }
                }
                continue;
            }

            // 位置修正：两把武器按各自转动惯量分配角度修正。
            const float lambda = bestDepth / totalInv;
            wp.angle = WrapAngle(wp.angle - lambda * (jA / inertiaA));
            owp.angle = WrapAngle(owp.angle + lambda * (jB / inertiaB));
            ownerSamplesDirty = true;

            // 速度冲量：武器 B 得 +n 冲量，武器 A 得 -n 反作用；
            // 推撞更主动的一方用其力道放大冲量。
            const float relVel = Dot(vB - vA, bestNormal);
            if (relVel < 0.0f) {
                const float intoA = Dot(vA, bestNormal);
                const float intoB = -Dot(vB, bestNormal);
                const float forceScale = (intoA >= intoB) ? forceA : forceB;
                const float impulseMag = -(1.0f + rest) * relVel / totalInv * forceScale;
                if (impulseMag > 0.0f) {
                    wp.angularVel = Clamp(wp.angularVel - (impulseMag * jA) / inertiaA,
                                          -kMaxWeaponAngularSpeed, kMaxWeaponAngularSpeed);
                    owp.angularVel = Clamp(owp.angularVel + (impulseMag * jB) / inertiaB,
                                           -kMaxWeaponAngularSpeed, kMaxWeaponAngularSpeed);
                }
            }
        }

        if (!anyContact) {
            break;
        }
    }
}

} // namespace

void WeaponPhysicalSampleRange(const WeaponStrikeProfile& strike, float& outStart, float& outEnd) {
    if (strike.fullLengthBodyCollision) {
        outStart = 0.0f;
        outEnd = 1.0f;
        return;
    }
    WeaponBladeSampleRange(strike, outStart, outEnd);
}

int SampleHeldWeaponBodyWithDir(const WeaponTuning& wt, const WeaponPose& pose,
                                const WeaponStrikeProfile& strike, float startRatio, float endRatio,
                                int count, Vec2* outPoints, float* outRadii, float* outAlong,
                                const Vec2* presetDir) {
    if (outPoints == nullptr || outRadii == nullptr || count <= 0) {
        return 0;
    }
    const float length = std::max(4.0f, wt.length);
    if (strike.bodyShape == WeaponBodyShape::Disc) {
        outPoints[0] = pose.grip;
        outRadii[0] = std::max(4.0f, length * std::max(0.0f, strike.bodyRadiusScale));
        if (outAlong != nullptr) {
            outAlong[0] = 0.0f;
        }
        return 1;
    }
    Vec2 dir{};
    if (presetDir != nullptr) {
        dir = *presetDir;
    } else {
        float angleS = 0.0f, angleC = 0.0f;
        CachedSinCos(pose.angle, angleS, angleC);
        dir = {angleC, angleS};
    }
    if (strike.bodyShape == WeaponBodyShape::PerpendicularLine) {
        const Vec2 side = {-dir.y, dir.x};
        const float halfSpan = length * std::max(0.0f, strike.bodyRadiusScale);
        const float radius = std::max(0.0f, wt.collisionRadius);
        for (int i = 0; i < count; ++i) {
            const float u = (count > 1) ? static_cast<float>(i) / static_cast<float>(count - 1) : 0.5f;
            const float offset = (-1.0f + 2.0f * u) * halfSpan;
            outPoints[i] = pose.grip + side * offset;
            outRadii[i] = radius;
            if (outAlong != nullptr) {
                outAlong[i] = 0.0f;
            }
        }
        return count;
    }
    const float start = Clamp(startRatio, 0.0f, 1.0f);
    const float end = Clamp(endRatio, start, 1.0f);
    const float radius = std::max(0.0f, wt.collisionRadius);
    for (int i = 0; i < count; ++i) {
        const float u = (count > 1) ? static_cast<float>(i) / static_cast<float>(count - 1) : 0.5f;
        const float along = length * (start + (end - start) * u);
        outPoints[i] = pose.grip + dir * along;
        outRadii[i] = radius;
        if (outAlong != nullptr) {
            outAlong[i] = along;
        }
    }
    return count;
}

int SampleHeldWeaponBody(const WeaponTuning& wt, const WeaponPose& pose,
                         const WeaponStrikeProfile& strike, float startRatio, float endRatio,
                         int count, Vec2* outPoints, float* outRadii, float* outAlong) {
    return SampleHeldWeaponBodyWithDir(wt, pose, strike, startRatio, endRatio, count,
                                       outPoints, outRadii, outAlong, nullptr);
}

void SolveWeaponSkeleton(const WeaponTuning& wt, const WeaponPose& pose, Vec2 grip,
                         WeaponSkeleton& out) {
    const float length = std::max(4.0f, wt.length);
    float angleS = 0.0f, angleC = 0.0f;
    CachedSinCos(pose.angle, angleS, angleC);
    const Vec2 dir = {angleC, angleS};
    out.grip = grip;
    out.angle = pose.angle;
    out.tip = grip + dir * length;
}

void InitWeaponPose(const World& world, Actor& actor) {
    WeaponPose& wp = actor.weaponPose;
    wp = WeaponPose{};

    Vec2 handPos{};
    SolveActorWeaponHand(world, actor, handPos);
    wp.grip = handPos;
    wp.prevGrip = wp.grip;
    wp.gripVel = {};

    const float target = WeaponTargetAngle(actor);
    wp.angle = WrapAngle(target);
    wp.prevAngle = wp.angle;
    wp.angularVel = 0.0f;
}

static void FillWeaponProfiles(const World& world,
                               WeaponContactProfile (&profiles)[MAX_ACTORS]) {
    struct CacheEntry {
        bool valid = false;
        WeaponKind kind = WeaponKind::Generic;
        WeaponTuning tuning{};
        WeaponContactProfile profile{};
    };
    // 纯函数记忆化：同一角色的武器种类/调参在绝大多数 tick 不变，避免每 tick 重算
    // 武器物理/攻击剖面与惯量等固定参数。缓存只依赖 (kind, tuning)，不进模拟状态。
    static CacheEntry cache[MAX_ACTORS];
    for (int i = 0; i < MAX_ACTORS; ++i) {
        const Actor& other = world.actors[i];
        if (other.active == 0) {
            continue;
        }
        const WeaponKind kind = other.weaponKind;
        const WeaponTuning wt = EffectiveWeaponTuning(other);
        CacheEntry& entry = cache[i];
        if (!entry.valid || entry.kind != kind ||
            std::memcmp(&entry.tuning, &wt, sizeof(WeaponTuning)) != 0) {
            entry.profile = MakeWeaponContactProfile(kind, wt);
            entry.kind = kind;
            entry.tuning = wt;
            entry.valid = true;
        }
        profiles[i] = entry.profile;
    }
}

static void StepWeaponWithCache(World& world, int actorIndex,
                                StickBodyCache (&otherBodyCache)[MAX_ACTORS],
                                WeaponContactProfile (&profiles)[MAX_ACTORS],
                                WeaponSampleCache (&sampleCaches)[MAX_ACTORS]) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0) {
        return;
    }

    const Tuning& t = world.tune;
    const WeaponContactProfile& profileA = profiles[actorIndex];
    const WeaponTuning& wt = profileA.tuning;
    const StickPose& sp = actor.pose;
    WeaponPose& wp = actor.weaponPose;

    // 接触掩码每个 tick 重新采集；命中历史（weaponHitMask）由 StepCombat 维护。
    actor.weaponContactMask = 0;
    for (int i = 0; i < MAX_ACTORS; ++i) {
        actor.weaponContacts[i] = WeaponContact{};
    }

    wp.prevAngle = wp.angle;

    // D9：武器被掷出离手期间不做手持二级摆与普通碰撞（实体由技能系统推进，
    // 飞回手中时 FinishThrownWeapon 会把捕获瞬间角度/角速度写回 weaponPose）。
    if (actor.weaponThrown != 0) {
        wp.prevGrip = wp.grip;
        wp.gripVel = {};
        return;
    }

    // 更新握点世界位置与速度/加速度估计。
    Vec2 newGrip{};
    SolveActorWeaponHand(world, actor, newGrip);
    const Vec2 newGripVel = (newGrip - wp.grip) / DT;
    Vec2 gripAccel = (newGripVel - wp.gripVel) / DT;
    const float accelLen = Length(gripAccel);
    if (accelLen > kMaxGripAccel && accelLen > 1e-4f) {
        gripAccel *= kMaxGripAccel / accelLen;
    }
    wp.prevGrip = wp.grip;
    wp.grip = newGrip;
    wp.gripVel = newGripVel;

    const float length = std::max(4.0f, wt.length);
    const float weight = std::max(0.05f, wt.weight);
    const float leverCom = length * 0.5f; // 简化重心在武器中点
    const WeaponPhysicsProfile& physics = profileA.physics;
    const float inertia = physics.inertia;

    const float hold = (actor.dead != 0) ? 0.0f : Clamp(sp.armHold, 0.0f, 1.0f);
    const float aimMul = std::max(0.0f, wt.aimFollowMul);
    const float tight = 1.0f + (aimMul - 1.0f) * hold;
    const float stiffness = std::max(0.0f, wt.followStiffness) * tight;
    const float damping = std::max(0.0f, wt.followDamping) * tight;
    const float gravityScale = std::max(0.0f, wt.gravityScale);
    // 主动起跳翻滚时手虽然保持指向不变，但肩部绕髋部公转会让握点产生很大的向心加速度；
    // 此时关闭握点加速度耦合，避免武器被身体旋转甩偏，保持原来的世界指向。
    const float accelCoupling =
        (sp.jumpRollActive != 0) ? 0.0f : std::max(0.0f, wt.accelCoupling);
    const float g = std::max(0.0f, t.gravity);
    const float target = WeaponTargetAngle(actor);
    const float reachA = profileA.reach;

    bool touched[MAX_ACTORS] = {};
    bool impulseDone[MAX_ACTORS] = {};
    // 握点在整个子步循环中保持不变；若开始时附近没有任何目标，子步内也不会产生接触，
    // 可直接跳过每个子步的宽相扫描。
    const float bodyReach = reachA + kWeaponOtherBodyBroadReach;
    const float bodyReachSq = bodyReach * bodyReach;
    bool baseMayContact = false;
    for (int otherIndex = 0; otherIndex < MAX_ACTORS; ++otherIndex) {
        if (otherIndex == actorIndex) {
            continue;
        }
        const Actor& other = world.actors[otherIndex];
        if (other.active == 0) {
            continue;
        }
        if (LengthSq(other.pos - wp.grip) <= bodyReachSq) {
            baseMayContact = true;
            break;
        }
        const float weaponReach = reachA + profiles[otherIndex].reach;
        if (LengthSq(other.weaponPose.grip - wp.grip) <= weaponReach * weaponReach) {
            baseMayContact = true;
            break;
        }
    }
    const float subDt = DT / static_cast<float>(kWeaponSubSteps);
    float phi = wp.angle;
    float omega = wp.angularVel;
    float phiS = 0.0f, phiC = 1.0f;
    CachedSinCos(phi, phiS, phiC);
    for (int step = 0; step < kWeaponSubSteps; ++step) {
        const Vec2 tang = {-phiS, phiC};
        const float torque = stiffness * WrapAngle(target - phi) - damping * omega -
                             weight * g * leverCom * gravityScale * physics.gravityTorque *
                                 tang.y -
                             weight * leverCom * accelCoupling * Dot(gripAccel, tang);
        omega += (torque / inertia) * subDt;
        omega = Clamp(omega, -kMaxWeaponAngularSpeed, kMaxWeaponAngularSpeed);
        const float dPhi = omega * subDt;
        phi = WrapAngle(phi + dPhi);

        // 每个子步修正碰撞并同步被碰撞反弹修正后的角度与角速度。
        wp.angle = phi;
        wp.angularVel = omega;
        // 宽相剔除：附近没有任何角色身体/武器可能进入武器触及范围时跳过整个碰撞解算。
        bool mayContact = baseMayContact;
        if (baseMayContact) {
            mayContact = false;
            for (int otherIndex = 0; otherIndex < MAX_ACTORS; ++otherIndex) {
                if (otherIndex == actorIndex) {
                    continue;
                }
                const Actor& other = world.actors[otherIndex];
                if (other.active == 0) {
                    continue;
                }
                if (LengthSq(other.pos - wp.grip) <= bodyReachSq) {
                    mayContact = true;
                    break;
                }
                const float weaponReach = reachA + profiles[otherIndex].reach;
                if (LengthSq(other.weaponPose.grip - wp.grip) <= weaponReach * weaponReach) {
                    mayContact = true;
                    break;
                }
            }
        }
        bool phiChangedByContact = false;
        if (mayContact) {
            ResolveWeaponContacts(world, actorIndex, touched, impulseDone,
                                  kCollisionIterationsPerSubStep, otherBodyCache, profiles,
                                  sampleCaches);
            if (wp.angle != phi) {
                phi = wp.angle;
                phiChangedByContact = true;
            }
        }
        omega = wp.angularVel;
        // 无碰撞时相机角度增量很小，用多项式增量更新 sin/cos；碰撞改角后重新取值。
        if (phiChangedByContact || dPhi > 0.3f || dPhi < -0.3f) {
            CachedSinCos(phi, phiS, phiC);
        } else {
            float dS = 0.0f, dC = 1.0f;
            SmallAngleSinCos(dPhi, dS, dC);
            const float nextS = phiS * dC + phiC * dS;
            const float nextC = phiC * dC - phiS * dS;
            phiS = nextS;
            phiC = nextC;
        }
    }
    wp.angle = WrapAngle(phi);
    wp.angularVel = omega;

    // 被武器推开的角色不能因此卡进平台。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        if (!touched[i] || world.actors[i].active == 0) {
            continue;
        }
        Actor& a = world.actors[i];
        const BodyTileResult r = ResolveActorBodyTilesWithCache(world, a, otherBodyCache[i]);
        if (r.grounded) {
            a.onGround = 1;
        }
        if (r.landImpact > a.landingImpact) {
            a.landingImpact = r.landImpact;
        }
        // 地形解算会重建身体姿态缓存，标记失效以便下一 tick 重新缓存。
        otherBodyCache[i].valid = false;
    }
}

void StepWeapon(World& world, int actorIndex) {
    StickBodyCache sharedBodyCache[MAX_ACTORS];
    for (int i = 0; i < MAX_ACTORS; ++i) {
        sharedBodyCache[i].valid = false;
    }
    WeaponContactProfile profiles[MAX_ACTORS];
    FillWeaponProfiles(world, profiles);
    WeaponSampleCache sharedSampleCaches[MAX_ACTORS];
    for (int i = 0; i < MAX_ACTORS; ++i) {
        if (world.actors[i].active != 0) {
            PrepareWeaponSampleCache(profiles[i], sharedSampleCaches[i]);
        } else {
            sharedSampleCaches[i].valid = false;
        }
    }
    StepWeaponWithCache(world, actorIndex, sharedBodyCache, profiles, sharedSampleCaches);
}

void StepWeapons(World& world) {
    StickBodyCache sharedBodyCache[MAX_ACTORS];
    for (int i = 0; i < MAX_ACTORS; ++i) {
        sharedBodyCache[i].valid = false;
    }
    WeaponContactProfile profiles[MAX_ACTORS];
    FillWeaponProfiles(world, profiles);
    WeaponSampleCache sharedSampleCaches[MAX_ACTORS];
    for (int i = 0; i < MAX_ACTORS; ++i) {
        if (world.actors[i].active != 0) {
            PrepareWeaponSampleCache(profiles[i], sharedSampleCaches[i]);
        } else {
            sharedSampleCaches[i].valid = false;
        }
    }
    for (int i = 0; i < MAX_ACTORS; ++i) {
        StepWeaponWithCache(world, i, sharedBodyCache, profiles, sharedSampleCaches);
    }
}

bool ResolveWeaponVsCircleEntity(World& world, int ownerIndex, Vec2& entityPos, float entityRadius,
                                 Vec2& entityVel, float entityMass) {
    if (ownerIndex < 0 || ownerIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& owner = world.actors[ownerIndex];
    if (owner.active == 0) {
        return false;
    }

    const WeaponTuning wt = EffectiveWeaponTuning(owner);
    const WeaponPhysicsProfile physics = ResolveWeaponPhysics(owner.weaponKind, wt);
    const WeaponStrikeProfile strike = ResolveWeaponStrike(owner.weaponKind, wt);
    float sampleStart = 0.25f;
    float sampleEnd = 1.0f;
    WeaponPhysicalSampleRange(strike, sampleStart, sampleEnd);
    const float inertia = physics.inertia;
    const float restitution = Clamp(wt.restitution, 0.0f, 1.0f);
    const float forceScale = std::max(0.0f, wt.force) * physics.impactScale;

    WeaponPose& wp = owner.weaponPose;

    bool found = false;
    float bestDepth = 0.0f;
    Vec2 bestNormal{1.0f, 0.0f};
    Vec2 bestLever{};
    Vec2 samplePoints[kWeaponCollisionSampleCapacity];
    float sampleRadii[kWeaponCollisionSampleCapacity];
    const int sampleCount =
        SampleHeldWeaponBody(wt, wp, strike, sampleStart, sampleEnd,
                             strike.fullLengthBodyCollision ? kWeaponFullBodyCollisionSamples
                                                            : kWeaponCollisionSamples,
                             samplePoints, sampleRadii, nullptr);
    for (int si = 0; si < sampleCount; ++si) {
        const Vec2 point = samplePoints[si];
        const Vec2 delta = entityPos - point;
        const float rSum = entityRadius + sampleRadii[si];
        const float distSq = LengthSq(delta);
        if (distSq >= rSum * rSum) {
            continue;
        }
        const float dist = std::sqrt(distSq);
        const Vec2 normal = (dist > 1e-4f) ? (delta / dist) : Vec2{1.0f, 0.0f};
        const float depth = rSum - dist;
        if (!found || depth > bestDepth) {
            found = true;
            bestDepth = depth;
            bestNormal = normal; // 从武器指向实体
            bestLever = point - wp.grip;
        }
    }
    if (!found) {
        return false;
    }

    const Vec2 r = bestLever;
    const float j = Cross2(r, bestNormal);
    const float invWeapon = (j * j) / inertia;
    const float invEntity = (entityMass > 1e-4f) ? (1.0f / entityMass) : 0.0f;
    const float totalInv = invWeapon + invEntity;
    if (totalInv <= 1e-8f) {
        return true;
    }

    // 位置修正（静态实体只修正武器角度）。
    entityPos += bestNormal * (bestDepth * (invEntity / totalInv));
    wp.angle = WrapAngle(wp.angle - (bestDepth / totalInv) * (j / inertia));

    // 速度冲量：力道放大对实体/技能特效的击飞，并给武器同等反作用。
    const Vec2 perpR = {-r.y, r.x};
    const Vec2 weaponPointVel = wp.gripVel + perpR * wp.angularVel;
    const float relVel = Dot(entityVel - weaponPointVel, bestNormal);
    if (relVel < 0.0f) {
        const float impulseMag = -(1.0f + restitution) * relVel / totalInv * forceScale;
        if (impulseMag > 0.0f) {
            entityVel += bestNormal * (impulseMag * invEntity);
            wp.angularVel = Clamp(wp.angularVel - (impulseMag * j) / inertia,
                                  -kMaxWeaponAngularSpeed, kMaxWeaponAngularSpeed);
        }
    }
    return true;
}

} // namespace sf
