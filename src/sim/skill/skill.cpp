#include <algorithm>
#include <bit>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/sim.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/world.h"

namespace sf {

namespace {

// 刀剑类大招通用参数（katana / lightsaber 共用）。
constexpr float kUltimateWaveSpeed = 300.0f;          // 新月冲击波飞行速度（世界单位/秒）
constexpr float kUltimateWaveRadius = 38.0f;          // 新月冲击波碰撞半径（世界单位）
constexpr float kUltimateWaveAngleStep = kPi / 9.0f;  // 相邻新月冲击波夹角 20°（π/9）
// 大招是否写入 HitEvent 由各武器在 SpawnCrescentUltimate 中显式指定。

// 投掷光剑刃部碰撞采样。
constexpr int kThrownBladeSamples = 6; // 投掷光剑刃部碰撞采样点数量
// 新月冲击波碰撞目标时的推开参数（冲击波自身不被阻挡、不消失，只会推开目标）。
constexpr float kCrescentWeaponClashRecoil = 4.0f;        // 撞到持有武器时附加给武器的角速度（rad/s）
constexpr float kCrescentWeaponHolderPushSpeed = 440.0f;  // 撞到持有武器时推开武器持有者的速度增量（世界单位/秒，刀剑类翻倍）
constexpr float kWeaponAngularSpeedLimit = 60.0f;         // 武器角速度上限（rad/s）
constexpr int kWeaponClashSamples = 6;                    // 武器轴碰撞采样点数量
constexpr float kCrescentThrownRecoilSpeed = 280.0f;      // 新月撞到投掷光剑时推开它的速度增量（世界单位/秒，刀剑类翻倍）
constexpr float kCrescentThrownSpinKick = 8.0f;           // 新月撞到投掷光剑时附加的角速度扰动（rad/s）
constexpr float kCrescentOrbPushSpeed = 200.0f;           // 新月推开光球时的速度增量（世界单位/秒）
constexpr float kCrescentWavePushSpeed = 140.0f;          // 新月推开其他新月波时的速度增量（世界单位/秒）
constexpr float kThrownWeaponClashRecoil = 4.0f;          // 投掷光剑撞到其他手持武器时给武器的角速度反冲（rad/s）
constexpr float kThrownWeaponClashSpinKick = 3.0f;        // 投掷光剑撞到其他手持武器时自身的角速度扰动（rad/s）
constexpr float kThrownAngularSpeedFallback = 60.0f;      // 未设置角速度上限时的统一上限（rad/s）
constexpr float kThrownWeaponMassFallback = 1.0f;        // 投掷武器未配置等效质量时的默认值（角色总质量记为 1）
constexpr float kSkillPistolBulletGravity = 420.0f; // 手枪普通子弹重力加速度（世界单位/秒²）
constexpr float kSkillPistolGrenadeGravity = 260.0f; // 手枪榴弹重力加速度（世界单位/秒²）
constexpr float kSkillPistolExplosionRadius = 42.0f; // 手枪榴弹爆炸伤害半径（世界单位）
constexpr float kPistolProjectileMass = 0.1f; // 武器挡弹解算的投射物质量
constexpr float kPistolSweepStep = 2.0f; // 子弹连续碰撞采样间距（世界单位）
constexpr float kPistolBounceRestitution = 0.9f; // 手枪小技能子弹撞地形反弹的速度保留系数
constexpr int kPistolMaxBounces = 5; // 小技能子弹最大反弹次数（超过后消散）
constexpr int kAkUltMaxBounces = 2; // AK47 大招子弹最多反弹次数（第三次碰撞碎裂消失）
constexpr float kAkUltWeaponRecoil = 5.0f; // AK47 大招子弹撞武器时给武器的角速度反冲（rad/s）
constexpr float kAkOutOfBoundsMargin = 96.0f; // AK47 子弹飞出地图该距离后回收（无限射程的地图外清理）
constexpr int kSkillInputBufferTicks = 8; // M/Space 输入缓冲时长（tick，约 0.13 秒）

float SkillCross2(Vec2 a, Vec2 b) {
    return a.x * b.y - a.y * b.x;
}

Vec2 MoveTowardVec(Vec2 current, Vec2 target, float maxDelta) {
    const Vec2 delta = target - current;
    const float len = Length(delta);
    if (len <= maxDelta || len <= 1e-6f) {
        return target;
    }
    return current + delta * (maxDelta / len);
}

void ClampThrownAngularSpeed(SkillEntity& entity) {
    const float limit =
        (entity.angularSpeedLimit > 0.0f) ? entity.angularSpeedLimit : kThrownAngularSpeedFallback;
    entity.angularVel = Clamp(entity.angularVel, -limit, limit);
}

bool IsValidActorIndex(int index) {
    return index >= 0 && index < MAX_ACTORS;
}

// 取角色当前骨架：活人用程序姿态（已经是本 tick 世界坐标），死人用布娃娃当前节点。
void SolveActorSkeletonCurrent(const World& world, const Actor& actor, StickSkeleton& out) {
    if (actor.dead != 0) {
        SolveRagdollSkeleton(actor.ragdoll, 1.0f, out);
        return;
    }
    SolveStickSkeleton(world.tune, actor.pose, out);
}

// 圆形技能实体 vs 角色身体节点：返回是否重叠，并给出体表接触点/法向（从技能实体指向身体）。
// outNode 可选取重叠最深的身体节点，借助其 part/limb 信息把冲击波推力施加到对应身体部位。
bool FindCircleBodyOverlap(const World& world, const Actor& actor, Vec2 center, float radius,
                           Vec2& outPoint, Vec2& outNormal, BodyNode* outNode = nullptr,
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
            if (outNode != nullptr) {
                *outNode = node;
            }
        }
    }
    return found;
}

// 旋转中的投掷光剑（中心 + 当前角度）vs 角色身体节点：按刃长均匀采样，返回重叠点/法向。
bool FindSpinningBladeBodyOverlap(const World& world, const Actor& actor, Vec2 center, float angle,
                                  float length, float bladeRadius, Vec2& outPoint,
                                  Vec2& outNormal, const StickBody* cachedBody = nullptr) {
    StickBody localBody{};
    if (cachedBody == nullptr) {
        BuildStickBody(world, actor, {0.0f, 0.0f}, localBody);
    }
    const StickBody& body = (cachedBody != nullptr) ? *cachedBody : localBody;
    const Vec2 dir = {std::cos(angle), std::sin(angle)};
    const float halfLen = std::max(0.0f, length) * 0.5f;
    bool found = false;
    float bestDepth = 0.0f;
    for (int si = 0; si < kThrownBladeSamples; ++si) {
        const float u = static_cast<float>(si) / static_cast<float>(kThrownBladeSamples - 1);
        const float along = (-1.0f + 2.0f * u) * halfLen;
        const Vec2 sample = center + dir * along;
        for (int ni = 0; ni < body.count; ++ni) {
            const BodyNode& node = body.nodes[ni];
            const Vec2 delta = node.center - sample;
            const float rSum = bladeRadius + node.radius;
            const float distSq = LengthSq(delta);
            if (distSq >= rSum * rSum) {
                continue;
            }
            const float dist = std::sqrt(distSq);
            // 反弹法向取“投掷光剑中心 -> 被撞身体节点”，避免长刃穿过身体时
            // 采样点落到另一侧导致法向反向、无法产生碰撞反弹。
            const Vec2 centerDelta = node.center - center;
            const Vec2 normal =
                (LengthSq(centerDelta) > 1e-6f) ? Normalize(centerDelta) : Vec2{0.0f, 1.0f};
            const float depth = rSum - dist;
            if (!found || depth > bestDepth) {
                found = true;
                bestDepth = depth;
                outNormal = normal;
                outPoint = node.center - normal * node.radius;
            }
        }
    }
    return found;
}

// 把掷出的武器（飞刀）收回持有者手里（或超时消失）：恢复手持状态并同步捕获瞬间的旋转，
// 使重新出现的武器延续滚动角速度而不是瞬间跳角。独立激光棍只回收实体，不影响手持光剑。
void FinishThrownWeapon(World& world, SkillEntity& entity, bool caught) {
    if (entity.kind == SKILL_ENTITY_THROWN_WEAPON && IsValidActorIndex(entity.ownerIndex)) {
        Actor& owner = world.actors[entity.ownerIndex];
        if (owner.weaponThrown != 0) {
            owner.weaponThrown = 0;
            if (caught) {
                // 捕获瞬间把武器握点同步到当前手心，避免二级摆握点速度产生跳变。
                StickSkeleton skel{};
                SolveActorSkeletonCurrent(world, owner, skel);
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

bool IsThrownProjectileKind(uint8_t kind) {
    return kind == SKILL_ENTITY_THROWN_WEAPON || kind == SKILL_ENTITY_LIGHTSABER_BATON;
}

void DeactivateSkillEntity(SkillEntity& entity) {
    entity.active = 0;
}

// 技能实体命中角色后统一走 ApplySkillDamage 并标记该目标处于本次连续接触中；
// 调用方在接触断开后清除 hitMask 对应位，使下一次实际接触可以再次造成伤害。
// 带击退的实体（手枪子弹/榴弹爆炸）在伤害后额外向躯干施加一次身体冲量。
void HitActorWithEntity(World& world, SkillEntity& entity, int targetIndex, Vec2 point,
                        Vec2 normal) {
    const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
    entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
    skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, point, normal,
                            entity.weaponKind, entity.spawnHitEffect != 0,
                            entity.isUltimate != 0);
    if (entity.knockback > 0.0f && LengthSq(normal) > 1e-8f) {
        ApplyActorBodyImpulse(world, targetIndex,
                              normal * (entity.knockback * entity.knockbackScale), point,
                              BODY_TORSO, LIMB_NONE, 0, 0.5f, normal);
    }
}

void EmitSkillEffectEvent(World& world, const SkillEntity& entity, uint8_t effectKind) {
    const uint32_t serial = world.hitSerial + 1u;
    world.hitSerial = serial;
    HitEvent& event = world.hitEvents[world.hitEventHead];
    event = HitEvent{};
    event.serial = serial;
    event.weaponKind = entity.weaponKind;
    event.attackerIndex = entity.ownerIndex;
    event.targetIndex = entity.ownerIndex;
    event.point = entity.pos;
    event.valid = 1;
    event.effectKind = effectKind;
    world.hitEventHead = (world.hitEventHead + 1u) % static_cast<uint32_t>(MAX_HIT_EVENTS);
}

bool FindSweptCircleBodyOverlap(const World& world, const Actor& actor, Vec2 start, Vec2 end,
                                float radius, float& outFraction, Vec2& outPoint,
                                Vec2& outNormal, const StickBody* cachedBody = nullptr) {
    StickBody localBody{};
    if (cachedBody == nullptr) {
        BuildStickBody(world, actor, {0.0f, 0.0f}, localBody);
    }
    const StickBody& body = (cachedBody != nullptr) ? *cachedBody : localBody;
    const Vec2 segment = end - start;
    const float segmentLenSq = LengthSq(segment);
    bool found = false;
    outFraction = 1.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        const float fraction = (segmentLenSq > 1e-8f)
                                   ? Clamp(Dot(node.center - start, segment) / segmentLenSq,
                                           0.0f, 1.0f)
                                   : 0.0f;
        const Vec2 center = start + segment * fraction;
        const Vec2 delta = node.center - center;
        const float combinedRadius = radius + node.radius;
        const float distSq = LengthSq(delta);
        if (distSq >= combinedRadius * combinedRadius || (found && fraction >= outFraction)) {
            continue;
        }
        const float dist = std::sqrt(distSq);
        outFraction = fraction;
        outNormal = (dist > 1e-4f) ? delta / dist : Vec2{0.0f, 1.0f};
        outPoint = node.center - outNormal * node.radius;
        found = true;
    }
    return found;
}

bool CircleTouchesPistolTerrain(const World& world, Vec2 center, float radius, bool platformsSolid) {
    const float worldWidth = static_cast<float>(world.map.width * TILE_SIZE);
    if (center.x - radius < 0.0f || center.x + radius > worldWidth ||
        center.y - radius < 0.0f) {
        return true;
    }

    const int tx0 = std::max(0, TileFloor((center.x - radius)));
    const int tx1 = std::min(world.map.width - 1, TileFloor((center.x + radius)));
    const int ty0 = std::max(0, TileFloor((center.y - radius)));
    const int ty1 = std::min(world.map.height - 1, TileFloor((center.y + radius)));
    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            // platformsSolid：单向平台按完整实体块参与碰撞（AK47 大招四面反弹）。
            const bool solidTile = world.map.solid[ty][tx] != 0;
            const bool platformTile = platformsSolid && world.map.oneWay[ty][tx] != 0;
            if (!solidTile && !platformTile) {
                continue;
            }
            const float minX = static_cast<float>(tx * TILE_SIZE);
            const float minY = static_cast<float>(ty * TILE_SIZE);
            const float maxX = minX + static_cast<float>(TILE_SIZE);
            const float maxY = minY + static_cast<float>(TILE_SIZE);
            const Vec2 closest{Clamp(center.x, minX, maxX), Clamp(center.y, minY, maxY)};
            if (LengthSq(center - closest) < radius * radius) {
                return true;
            }
        }
    }
    return false;
}

enum PistolCollisionKind : uint8_t {
    PISTOL_COLLISION_NONE = 0,
    PISTOL_COLLISION_ACTOR = 1,
    PISTOL_COLLISION_WEAPON = 2,
    PISTOL_COLLISION_TERRAIN = 3,
    PISTOL_COLLISION_SKILL_ENTITY = 4,
};

struct PistolCollision {
    uint8_t kind = PISTOL_COLLISION_NONE;
    int actorIndex = -1;
    float fraction = 1.0f;
    Vec2 point{};
    Vec2 normal{};
};

// 地形接触外法向（用于子弹反弹）：实体格子取重叠最深的一面，单向平台按顶面向上；
// platformsSolid 时单向平台与实体格子一样按完整方块求法向（AK47 大招四面反弹）。
void SolveTerrainContactNormal(const World& world, Vec2 center, float radius,
                               bool platformsSolid, Vec2& outNormal) {
    const float worldWidth = static_cast<float>(world.map.width * TILE_SIZE);
    outNormal = {0.0f, 1.0f};
    if (center.x - radius < 0.0f) {
        outNormal = {1.0f, 0.0f};
        return;
    }
    if (center.x + radius > worldWidth) {
        outNormal = {-1.0f, 0.0f};
        return;
    }
    if (center.y - radius < 0.0f) {
        outNormal = {0.0f, 1.0f};
        return;
    }

    bool found = false;
    float bestDepth = 0.0f;
    const int tx0 = std::max(0, TileFloor((center.x - radius)));
    const int tx1 = std::min(world.map.width - 1, TileFloor((center.x + radius)));
    const int ty0 = std::max(0, TileFloor((center.y - radius)));
    const int ty1 = std::min(world.map.height - 1, TileFloor((center.y + radius)));
    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            const float minX = static_cast<float>(tx * TILE_SIZE);
            const float minY = static_cast<float>(ty * TILE_SIZE);
            const float maxX = minX + static_cast<float>(TILE_SIZE);
            const float maxY = minY + static_cast<float>(TILE_SIZE);
            const bool solidTile = world.map.solid[ty][tx] != 0;
            const bool platformTile = world.map.oneWay[ty][tx] != 0;
            if (solidTile || (platformsSolid && platformTile)) {
                const Vec2 closest{Clamp(center.x, minX, maxX), Clamp(center.y, minY, maxY)};
                const Vec2 delta = center - closest;
                const float distSq = LengthSq(delta);
                if (distSq >= radius * radius) {
                    continue;
                }
                Vec2 normal{0.0f, 1.0f};
                float depth = 0.0f;
                if (distSq > 1e-8f) {
                    const float dist = std::sqrt(distSq);
                    normal = delta / dist;
                    depth = radius - dist;
                } else {
                    // 圆心在格子内部：取最近的一面。
                    const float dl = center.x - minX;
                    const float dr = maxX - center.x;
                    const float db = center.y - minY;
                    const float dt = maxY - center.y;
                    const float m = std::min(std::min(dl, dr), std::min(db, dt));
                    if (m == dt) {
                        normal = {0.0f, 1.0f};
                    } else if (m == db) {
                        normal = {0.0f, -1.0f};
                    } else if (m == dl) {
                        normal = {-1.0f, 0.0f};
                    } else {
                        normal = {1.0f, 0.0f};
                    }
                    depth = radius + m;
                }
                if (!found || depth > bestDepth) {
                    found = true;
                    bestDepth = depth;
                    outNormal = normal;
                }
            } else if (platformTile) {
                const float platformTop = maxY;
                if (center.y >= platformTop - radius && center.y <= platformTop + radius &&
                    center.x + radius >= minX && center.x - radius <= maxX) {
                    const float depth = platformTop + radius - center.y;
                    if (!found || depth > bestDepth) {
                        found = true;
                        bestDepth = depth;
                        outNormal = {0.0f, 1.0f};
                    }
                }
            }
        }
    }
}

// 扫掠路径宽相：整段线段扫过的 AABB 内没有地形格子/旋转板时，直接跳过逐 2px 采样。
bool PistolSweepMayHitTerrain(const World& world, Vec2 start, Vec2 end, float radius,
                              bool platformsSolid) {
    const float worldWidth = static_cast<float>(world.map.width * TILE_SIZE);
    const float minX = std::min(start.x, end.x) - radius;
    const float maxX = std::max(start.x, end.x) + radius;
    const float minY = std::min(start.y, end.y) - radius;
    const float maxY = std::max(start.y, end.y) + radius;
    if (minX < 0.0f || maxX > worldWidth || minY < 0.0f) {
        return true;
    }
    const int tx0 = std::max(0, TileFloor(minX));
    const int tx1 = std::min(world.map.width - 1, TileFloor(maxX));
    const int ty0 = std::max(0, TileFloor(minY - static_cast<float>(TILE_SIZE)));
    const int ty1 = std::min(world.map.height - 1,
                             TileFloor(maxY + static_cast<float>(TILE_SIZE)));
    if (tx0 <= tx1 && ty0 <= ty1) {
        const int rowCount = ty1 - ty0 + 1;
        const uint32_t rowMask =
            (rowCount >= 32) ? 0xFFFFFFFFu : (((1u << rowCount) - 1u) << ty0);
        for (int tx = tx0; tx <= tx1; ++tx) {
            if ((world.map.solidRowsByColumn[tx] & rowMask) != 0u) {
                return true;
            }
            if ((world.map.oneWayRowsByColumn[tx] & rowMask) != 0u) {
                // platformsSolid 时单向平台是完整实体；否则仅在从上方越过时阻挡，
                // 这里保守地认为存在潜在阻挡，留给逐点采样判定。
                return true;
            }
        }
    }
    uint32_t boardMask = world.map.rotatingBoardMask;
    while (boardMask != 0u) {
        const int i = std::countr_zero(boardMask);
        boardMask &= boardMask - 1u;
        const MapEntity& board = world.map.entities[i];
        if (board.active == 0) {
            continue;
        }
        if (maxX < board.min.x || minX > board.max.x || maxY < board.min.y ||
            minY > board.max.y) {
            continue;
        }
        return true;
    }
    (void)platformsSolid;
    return false;
}

bool FindPistolTerrainHit(const World& world, const SkillEntity& entity, Vec2 start, Vec2 end,
                          bool platformsSolid, PistolCollision& result) {
    if (!PistolSweepMayHitTerrain(world, start, end, entity.radius, platformsSolid)) {
        return false;
    }
    const float distance = Length(end - start);
    const int steps = std::max(1, CeilToInt(distance / kPistolSweepStep));
    const Vec2 stepMotion = (end - start) / static_cast<float>(steps);
    for (int step = 1; step <= steps; ++step) {
        const float fraction = static_cast<float>(step) / static_cast<float>(steps);
        const Vec2 pos = start + (end - start) * fraction;
        bool hit = CircleTouchesPistolTerrain(world, pos, entity.radius, platformsSolid);
        Vec2 boardNormal{};
        float boardDepth = 0.0f;
        int boardIndex = -1;
        bool boardHit = false;
        if (world.map.rotatingBoardMask != 0u) {
            boardHit = CircleRotatingBoardContact(world, pos, entity.radius, stepMotion, true,
                                                  boardNormal, boardDepth, boardIndex);
        }
        if (!hit && !platformsSolid) {
            // 普通子弹/射线：单向平台只在从上方越过时挡下（下方可穿过）。
            const int tx0 = std::max(0, TileFloor((pos.x - entity.radius)));
            const int tx1 = std::min(world.map.width - 1, TileFloor((pos.x + entity.radius)));
            const float prevY = start.y + (end.y - start.y) *
                                            (static_cast<float>(step - 1) /
                                             static_cast<float>(steps));
            for (int tx = tx0; tx <= tx1 && !hit; ++tx) {
                // 用列位图只访问该项目中的单向平台行，不再从地面扫到天空。
                uint32_t rowMask = world.map.oneWayRowsByColumn[tx];
                const float tileMinX = static_cast<float>(tx * TILE_SIZE);
                const float tileMaxX = static_cast<float>((tx + 1) * TILE_SIZE);
                while (rowMask != 0u) {
                    const int ty = std::countr_zero(rowMask);
                    rowMask &= rowMask - 1u;
                    const float platformTop = static_cast<float>((ty + 1) * TILE_SIZE);
                    if (prevY >= platformTop + entity.radius && pos.y <= platformTop + entity.radius &&
                        pos.x + entity.radius >= tileMinX && pos.x - entity.radius <= tileMaxX) {
                        hit = true;
                        break;
                    }
                }
            }
        }
        if (hit || boardHit) {
            result.kind = PISTOL_COLLISION_TERRAIN;
            result.fraction = fraction;
            result.point = pos;
            if (hit) {
                SolveTerrainContactNormal(world, pos, entity.radius, platformsSolid,
                                          result.normal);
            } else {
                result.normal = boardNormal;
            }
            return true;
        }
    }
    return false;
}

bool FindPistolWeaponHit(const World& world, const SkillEntity& entity, Vec2 start, Vec2 end,
                         PistolCollision& result) {
    // 武器采样只依赖持有者当前姿态，与扫掠步无关：每 tick 每个持有者只采样一次。
    Vec2 heldPoints[MAX_ACTORS][kWeaponClashSamples];
    float heldRadii[MAX_ACTORS][kWeaponClashSamples];
    int heldCounts[MAX_ACTORS] = {};
    const float sweepMinX = std::min(start.x, end.x) - entity.radius;
    const float sweepMaxX = std::max(start.x, end.x) + entity.radius;
    const float sweepMinY = std::min(start.y, end.y) - entity.radius;
    const float sweepMaxY = std::max(start.y, end.y) + entity.radius;
    bool anyHeld = false;
    for (int ownerIndex = 0; ownerIndex < MAX_ACTORS; ++ownerIndex) {
        if (ownerIndex == entity.ownerIndex) {
            continue;
        }
        const Actor& owner = world.actors[ownerIndex];
        if (owner.active == 0 || owner.dead != 0 || owner.weaponThrown != 0) {
            continue;
        }
        const WeaponPose& pose = owner.weaponPose;
        const WeaponTuning heldTuning = EffectiveWeaponTuning(owner);
        const WeaponStrikeProfile heldStrike = ResolveWeaponStrike(owner.weaponKind, heldTuning);
        // 粗相剔除：本段扫掠胶囊离该武器握点超过保守臂长+武器半径时不可能接触。
        const float weaponLen = std::max(4.0f, heldTuning.length);
        const float radiusScale = std::max(0.0f, heldStrike.bodyRadiusScale);
        const float reach = std::max(weaponLen, weaponLen * radiusScale) +
                            std::max(0.0f, heldTuning.collisionRadius) + 2.0f;
        if (pose.grip.x + reach < sweepMinX || pose.grip.x - reach > sweepMaxX ||
            pose.grip.y + reach < sweepMinY || pose.grip.y - reach > sweepMaxY) {
            continue;
        }
        float heldStart = 0.25f;
        float heldEnd = 1.0f;
        WeaponPhysicalSampleRange(heldStrike, heldStart, heldEnd);
        heldCounts[ownerIndex] =
            SampleHeldWeaponBody(heldTuning, pose, heldStrike, heldStart, heldEnd,
                                 kWeaponClashSamples, heldPoints[ownerIndex],
                                 heldRadii[ownerIndex], nullptr);
        anyHeld = anyHeld || heldCounts[ownerIndex] > 0;
    }
    if (!anyHeld) {
        return false;
    }

    const float distance = Length(end - start);
    const int steps = std::max(1, CeilToInt(distance / kPistolSweepStep));
    for (int step = 1; step <= steps; ++step) {
        const float fraction = static_cast<float>(step) / static_cast<float>(steps);
        const Vec2 projectilePos = start + (end - start) * fraction;
        for (int ownerIndex = 0; ownerIndex < MAX_ACTORS; ++ownerIndex) {
            for (int sample = 0; sample < heldCounts[ownerIndex]; ++sample) {
                const float sumRadius = entity.radius + heldRadii[ownerIndex][sample];
                const Vec2 delta = projectilePos - heldPoints[ownerIndex][sample];
                const float distSq = LengthSq(delta);
                if (distSq < sumRadius * sumRadius) {
                    result.kind = PISTOL_COLLISION_WEAPON;
                    result.actorIndex = ownerIndex;
                    result.fraction = fraction;
                    result.point = projectilePos;
                    // 从武器表面指向子弹的法向（供大招反弹使用）。
                    result.normal = (distSq > 1e-8f)
                                        ? Normalize(delta)
                                        : ((LengthSq(start - end) > 1e-8f) ? Normalize(start - end)
                                                                          : Vec2{0.0f, 1.0f});
                    return true;
                }
            }
        }
    }
    return false;
}

// 连射射线/子弹 vs 其他技能实体：通过公共查询按碰撞层过滤（区域效果不阻挡、投掷武器
// 按刃部胶囊、其余按圆形）。weaponsOnly=true 时只把武器本体（投掷武器/飞盾/流星锤）
// 当作可挡子弹的实体；自己的技能不挡自己的子弹。
bool FindPistolSkillEntityHit(const World& world, const SkillEntity& entity, int selfIndex,
                              Vec2 start, Vec2 end, bool weaponsOnly,
                              PistolCollision& result) {
    const uint16_t queryMask = weaponsOnly ? SCOL_WEAPON_BODY : SCOL_SHOT_BLOCKER;
    SkillEntityHit hit{};
    if (!QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, entity.radius,
                             queryMask, SSQ_CIRCLE_OR_SPIN, false, hit)) {
        return false;
    }
    result.kind = PISTOL_COLLISION_SKILL_ENTITY;
    result.fraction = hit.fraction;
    result.point = hit.point;
    result.normal = hit.normal;
    return true;
}

PistolCollision FindPistolProjectileCollision(const World& world, const SkillEntity& entity,
                                              Vec2 start, Vec2 end, bool checkTerrain,
                                              bool platformsSolid,
                                              StickBodyCache* actorBodies = nullptr) {
    PistolCollision collision{};
    const float sweepMinX = std::min(start.x, end.x) - entity.radius;
    const float sweepMaxX = std::max(start.x, end.x) + entity.radius;
    const float sweepMinY = std::min(start.y, end.y) - entity.radius;
    const float sweepMaxY = std::max(start.y, end.y) + entity.radius;
    for (int actorIndex = 0; actorIndex < MAX_ACTORS; ++actorIndex) {
        if (actorIndex == entity.ownerIndex) {
            continue;
        }
        const Actor& target = world.actors[actorIndex];
        if (target.active == 0) {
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
        if (FindSweptCircleBodyOverlap(world, target, start, end, entity.radius, fraction,
                                       point, normal, cachedBody) &&
            (collision.kind == PISTOL_COLLISION_NONE || fraction < collision.fraction)) {
            collision.kind = PISTOL_COLLISION_ACTOR;
            collision.actorIndex = actorIndex;
            collision.fraction = fraction;
            collision.point = point;
            collision.normal = normal;
        }
    }
    PistolCollision candidate{};
    if (checkTerrain && FindPistolTerrainHit(world, entity, start, end, platformsSolid, candidate) &&
        (collision.kind == PISTOL_COLLISION_NONE || candidate.fraction < collision.fraction)) {
        collision = candidate;
    }
    candidate = PistolCollision{};
    if (FindPistolWeaponHit(world, entity, start, end, candidate) &&
        (collision.kind == PISTOL_COLLISION_NONE || candidate.fraction < collision.fraction)) {
        collision = candidate;
    }
    return collision;
}

void ExplodePistolGrenade(World& world, SkillEntity& entity,
                          StickBodyCache* actorBodies = nullptr) {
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
        if (!FindCircleBodyOverlap(world, target, entity.pos, kSkillPistolExplosionRadius,
                                   point, normal, nullptr, cachedBody)) {
            continue;
        }
        HitActorWithEntity(world, entity, targetIndex, point, normal);
    }
    EmitSkillEffectEvent(world, entity, HIT_EVENT_PISTOL_GRENADE);
    entity.active = 0;
}

// 新月冲击波与角色手持武器/投掷光剑的碰撞：冲击波不会被挡下或消失，
// 只推开武器持有者并给武器角速度反冲 / 推开投掷中的光剑。
void ResolveCrescentWaveWeaponPush(World& world, SkillEntity& wave) {
    if (wave.kind != SKILL_ENTITY_CRESCENT_WAVE) {
        return;
    }
    // 仅对其他角色（不推自己）的武器做碰撞。
    for (int ownerIndex = 0; ownerIndex < MAX_ACTORS; ++ownerIndex) {
        if (ownerIndex == wave.ownerIndex) {
            continue; // 自己的武器不与自己的冲击波碰撞
        }
        const uint8_t ownerBit = static_cast<uint8_t>(1u << ownerIndex);
        if ((wave.weaponHitMask & ownerBit) != 0) {
            continue;
        }
        Actor& owner = world.actors[ownerIndex];
        if (owner.active == 0 || owner.dead != 0 || owner.weaponThrown != 0) {
            continue;
        }
        const WeaponTuning wt = EffectiveWeaponTuning(owner);
        const WeaponPose& wp = owner.weaponPose;
        const Vec2 weaponDir = {std::cos(wp.angle), std::sin(wp.angle)};
        const WeaponStrikeProfile heldStrike = ResolveWeaponStrike(owner.weaponKind, wt);
        Vec2 heldPoints[kWeaponClashSamples];
        float heldRadii[kWeaponClashSamples];
        const int heldSamples =
            SampleHeldWeaponBody(wt, wp, heldStrike, 0.0f, 1.0f, kWeaponClashSamples, heldPoints,
                                 heldRadii, nullptr);
        bool hit = false;
        for (int si = 0; si < heldSamples; ++si) {
            const float rSum = heldRadii[si] + wave.radius;
            if (LengthSq(heldPoints[si] - wave.pos) < rSum * rSum) {
                hit = true;
                break;
            }
        }
        if (!hit) {
            continue;
        }
        // 推力方向从冲击波中心指向持有者（不取武器采样点，避免长武器穿到波后方时反向推）。
        Vec2 pushDir = owner.pos - wave.pos;
        if (LengthSq(pushDir) < 1e-6f) {
            pushDir = wave.dir;
        } else {
            pushDir = Normalize(pushDir);
        }
        wave.weaponHitMask = static_cast<uint8_t>(wave.weaponHitMask | ownerBit);
        // 武器被震开（反作用角速度），持有者也被冲击波推开。
        const Vec2 leverDir = wave.pos - wp.grip;
        const float side = weaponDir.x * leverDir.y - weaponDir.y * leverDir.x;
        const float sign = (side >= 0.0f) ? 1.0f : -1.0f;
        owner.weaponPose.angularVel = Clamp(
            owner.weaponPose.angularVel + sign * kCrescentWeaponClashRecoil,
            -kWeaponAngularSpeedLimit, kWeaponAngularSpeedLimit);
        owner.vel += pushDir * kCrescentWeaponHolderPushSpeed;
    }

    // 飞行中的投掷光剑也是武器本体：被冲击波推开并产生旋转扰动，冲击波继续前进。
    for (int ei = 0; ei < MAX_SKILL_ENTITIES; ++ei) {
        SkillEntity& thrown = world.skillEntities[ei];
        if (thrown.active == 0 || (thrown.collisionFlags & SCF_THROWN_WEAPON) == 0 ||
            thrown.ownerIndex == wave.ownerIndex) {
            continue;
        }
        const uint8_t ownerBit = static_cast<uint8_t>(1u << thrown.ownerIndex);
        if ((wave.weaponHitMask & ownerBit) != 0) {
            continue;
        }
        const Vec2 bladeDir = {std::cos(thrown.angle), std::sin(thrown.angle)};
        const float halfLen = std::max(0.0f, thrown.length) * 0.5f;
        const float bladeRadius = std::max(0.5f, thrown.bladeRadius);
        const float rSum = bladeRadius + wave.radius;
        bool hit = false;
        for (int si = 0; si < kThrownBladeSamples; ++si) {
            const float u = static_cast<float>(si) / static_cast<float>(kThrownBladeSamples - 1);
            const Vec2 sample = thrown.pos + bladeDir * ((-1.0f + 2.0f * u) * halfLen);
            if (LengthSq(sample - wave.pos) < rSum * rSum) {
                hit = true;
                break;
            }
        }
        if (!hit) {
            continue;
        }
        wave.weaponHitMask = static_cast<uint8_t>(wave.weaponHitMask | ownerBit);
        Vec2 away = thrown.pos - wave.pos;
        if (LengthSq(away) < 1e-6f) {
            away = {-bladeDir.y, bladeDir.x};
        } else {
            away = Normalize(away);
        }
        thrown.vel += away * kCrescentThrownRecoilSpeed;
        const float spinSign = (SkillCross2(away, bladeDir) >= 0.0f) ? 1.0f : -1.0f;
        thrown.angularVel += spinSign * kCrescentThrownSpinKick;
        ClampThrownAngularSpeed(thrown);
    }
}

// 新月冲击波推开其他“非武器本体”技能效果（光球、其他新月波）：
// - 光球自身不可碰撞但会被冲击波推开（速度/方向改变，不消失）；
// - 其他批次的新月波被推开（速度与飞行方向改变，不消失）；
// - 同一次大招生成的三道波互不推挤；自己的光球不与自己的冲击波碰撞。
void ResolveCrescentWaveSkillEntityPush(World& world, int selfIndex, SkillEntity& wave) {
    for (int ei = 0; ei < MAX_SKILL_ENTITIES; ++ei) {
        if (ei == selfIndex) {
            continue;
        }
        SkillEntity& other = world.skillEntities[ei];
        if (other.active == 0 || (other.collisionLayer & SCOL_CRESCENT_PUSH) == 0) {
            continue;
        }
        // 新月波带 SCF_IMMOVABLE（无限质量）；光球没有该标志。
        if ((other.collisionFlags & SCF_IMMOVABLE) == 0) {
            if (other.ownerIndex == wave.ownerIndex) {
                continue; // 自己的光球不推挤自己的冲击波
            }
            const uint8_t bit = static_cast<uint8_t>(1u << other.ownerIndex);
            if ((wave.effectHitMask & bit) != 0) {
                continue;
            }
            const float rSum = wave.radius + other.radius;
            if (LengthSq(other.pos - wave.pos) >= rSum * rSum) {
                continue;
            }
            wave.effectHitMask = static_cast<uint8_t>(wave.effectHitMask | bit);
            Vec2 away = other.pos - wave.pos;
            away = (LengthSq(away) > 1e-6f) ? Normalize(away) : wave.dir;
            other.vel += away * kCrescentOrbPushSpeed;
            const float speed = Length(other.vel);
            if (speed > 1e-4f) {
                other.dir = other.vel / speed;
                other.angle = std::atan2(other.dir.y, other.dir.x);
            }
            continue;
        }
        {
            const bool sameCast = other.ownerIndex == wave.ownerIndex &&
                                  other.spawnTick == wave.spawnTick;
            if (sameCast) {
                continue; // 同一次大招生成的并排三道波互不推挤
            }
            const uint8_t bit = static_cast<uint8_t>(1u << other.ownerIndex);
            if ((wave.effectHitMask & bit) != 0) {
                continue;
            }
            const float rSum = wave.radius + other.radius;
            if (LengthSq(other.pos - wave.pos) >= rSum * rSum) {
                continue;
            }
            wave.effectHitMask = static_cast<uint8_t>(wave.effectHitMask | bit);
            Vec2 away = other.pos - wave.pos;
            away = (LengthSq(away) > 1e-6f) ? Normalize(away) : wave.dir;
            other.vel += away * kCrescentWavePushSpeed;
            const float speed = Length(other.vel);
            if (speed > 1e-4f) {
                other.dir = other.vel / speed;
                other.angle = std::atan2(other.dir.y, other.dir.x);
            }
        }
    }
}

// 投掷光剑 vs 其他角色手中的武器：可以碰撞，影响投掷光剑与对方武器的速度/角速度。
// 每个目标武器每次投掷只触发一次碰撞反应（weaponHitMask 去重）。
void ResolveThrownVsHeldWeapons(World& world, SkillEntity& thrown) {
    if (!IsThrownProjectileKind(thrown.kind)) {
        return;
    }
    const Vec2 thrownDir = {std::cos(thrown.angle), std::sin(thrown.angle)};
    const float halfLen = std::max(0.0f, thrown.length) * 0.5f;
    const float thrownRadius = std::max(0.5f, thrown.bladeRadius);

    for (int ownerIndex = 0; ownerIndex < MAX_ACTORS; ++ownerIndex) {
        if (ownerIndex == thrown.ownerIndex) {
            continue;
        }
        const uint8_t ownerBit = static_cast<uint8_t>(1u << ownerIndex);
        if ((thrown.weaponHitMask & ownerBit) != 0) {
            continue;
        }
        Actor& owner = world.actors[ownerIndex];
        if (owner.active == 0 || owner.dead != 0 || owner.weaponThrown != 0) {
            continue;
        }
        const WeaponTuning wt = EffectiveWeaponTuning(owner);
        const WeaponPose& wp = owner.weaponPose;
        const WeaponStrikeProfile heldStrike = ResolveWeaponStrike(owner.weaponKind, wt);
        Vec2 heldPoints[kWeaponClashSamples];
        float heldRadii[kWeaponClashSamples];
        const int heldSamples =
            SampleHeldWeaponBody(wt, wp, heldStrike, 0.0f, 1.0f, kWeaponClashSamples, heldPoints,
                                 heldRadii, nullptr);

        bool found = false;
        float bestDepth = 0.0f;
        Vec2 bestNormal{};
        Vec2 bestPoint{};
        for (int si = 0; si < kThrownBladeSamples; ++si) {
            const float u = static_cast<float>(si) / static_cast<float>(kThrownBladeSamples - 1);
            const Vec2 thrownSample = thrown.pos + thrownDir * ((-1.0f + 2.0f * u) * halfLen);
            for (int hi = 0; hi < heldSamples; ++hi) {
                const Vec2 delta = heldPoints[hi] - thrownSample;
                const float rSum = thrownRadius + heldRadii[hi];
                const float distSq = LengthSq(delta);
                if (distSq >= rSum * rSum) {
                    continue;
                }
                const float dist = std::sqrt(distSq);
                const float depth = rSum - dist;
                if (!found || depth > bestDepth) {
                    found = true;
                    bestDepth = depth;
                    bestNormal = (dist > 1e-4f) ? (delta / dist) : Vec2{1.0f, 0.0f};
                    bestPoint = heldPoints[hi];
                }
            }
        }
        if (!found) {
            continue;
        }
        thrown.weaponHitMask = static_cast<uint8_t>(thrown.weaponHitMask | ownerBit);

        // 对方武器被撞得产生反作用角速度；投掷武器同时有额外旋转扰动。
        const Vec2 heldLeverVec = bestPoint - wp.grip;
        const float side = SkillCross2(heldLeverVec, bestNormal);
        const float sign = (side >= 0.0f) ? 1.0f : -1.0f;
        owner.weaponPose.angularVel = Clamp(
            owner.weaponPose.angularVel + sign * kThrownWeaponClashRecoil,
            -kWeaponAngularSpeedLimit, kWeaponAngularSpeedLimit);
        thrown.angularVel += sign * kThrownWeaponClashSpinKick;
        ClampThrownAngularSpeed(thrown);
    }
}

// 武器/技能默认规则说明：
// - 光球（LIGHTSABER_ORB）：不可被武器格挡、无视地形；对角色命中造成伤害且命中后不消失，
//   飞满有限射程才消散；其他新月冲击波可以把它推开。
// - 投掷光剑：本身是武器本体，按武器规则不碰持有者与地形，可撞角色/武器（当前用刃部碰撞角色）。
// - 新月冲击波：无限射程且无视地形，不会因碰撞消失（仅飞出地图外时回收）；对角色持续
//   推着走（每 tick 推开直到不再重叠；同一连续接触每目标只结算一次伤害，断开后再次接触
//   可再次命中），并推开手持武器、投掷光剑、光球
//   与其他批次的新月波，自身保持原速度前进。
// - 手枪普通弹：抛物线飞行，无视平台地形，命中角色/手持武器或落到地图底部时消失；
//   手枪射线考虑角色、武器和地形碰撞，榴弹碰撞后爆炸。
// 具体参数由各武器文件设置，这里只实现通用的实体推进与命中。

} // namespace

void ResetActorSkillState(Actor& actor) {
    skill::CancelRuyiStaffExtension(actor); // 切换武器/重置时恢复伸长前的碰撞尺寸
    actor.katanaRushTicks = 0;       // 取消进行中的打刀冲击
    actor.katanaRushDirX = 1.0f;     // 复位冲击方向 x 分量
    actor.katanaRushDirY = 0.0f;     // 复位冲击方向 y 分量
    actor.katanaRushHitMask = 0;     // 清空本次冲击命中记录
    actor.rushContactMask = 0;       // 清空待结算碰撞目标
    for (int i = 0; i < MAX_ACTORS; ++i) {
        actor.rushContacts[i] = WeaponContact{};
    }
    actor.weaponThrown = 0;      // 恢复光剑在手状态
    actor.skillCooldown = 0;         // 小技能开局即可用（不进入初始冷却）
    actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 大招从开局起按该武器时长完整冷却
    actor.skillInputBufferTicks = 0;    // 清空技能输入缓冲
    actor.ultimateInputBufferTicks = 0; // 清空大招输入缓冲
}

namespace skill {

SkillEntity* SpawnSkillEntity(World& world) {
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        if (world.skillEntities[i].active == 0) {
            world.skillEntities[i] = SkillEntity{};
            world.skillEntities[i].active = 1;
            if (i < 64) {
                world.skillActiveLo |= (1ull << static_cast<unsigned>(i));
            } else {
                world.skillActiveHi |= (1ull << static_cast<unsigned>(i - 64));
            }
            return &world.skillEntities[i];
        }
    }
    return nullptr;
}

void SolveWeaponHandAim(const Actor& actor, const StickSkeleton& skeleton, Vec2& outHandPos,
                        Vec2& outHandDir) {
    const int handIndex = (actor.weaponHand != 0) ? 1 : 0;
    outHandPos = (handIndex == 0) ? skeleton.handL : skeleton.handR;
    const Vec2 elbow = (handIndex == 0) ? skeleton.elbowL : skeleton.elbowR;
    const Vec2 forearm = outHandPos - elbow;
    if (LengthSq(forearm) > 1e-6f) {
        outHandDir = Normalize(forearm);
    } else {
        outHandDir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f};
    }
}

float PointSegmentDistance(Vec2 p, Vec2 a, Vec2 b) {
    const Vec2 ab = b - a;
    const float lenSq = LengthSq(ab);
    const float k = (lenSq > 1e-8f) ? Clamp(Dot(p - a, ab) / lenSq, 0.0f, 1.0f) : 0.0f;
    return Length(p - (a + ab * k));
}

uint8_t SeverMaskFromBodyNode(const BodyNode& node) {
    if (node.part == BODY_ARM) {
        return (node.side == 0) ? RAGDOLL_SEVER_ARM_L : RAGDOLL_SEVER_ARM_R;
    }
    if (node.part == BODY_LEG) {
        return (node.side == 0) ? RAGDOLL_SEVER_LEG_L : RAGDOLL_SEVER_LEG_R;
    }
    return RAGDOLL_SEVER_NONE;
}

// 小技能致命击杀时按接触点判定命中部位：命中手臂/腿则断开对应整条肢体，
// 命中头/躯干则保持完整布娃娃（断头只属于大招）。
uint8_t SeverMaskForContactPoint(const World& world, const Actor& target, Vec2 point) {
    StickBody body{};
    BuildStickBody(world, target, {0.0f, 0.0f}, body);
    // 绝大多数技能传入的是命中身体节点的表面接触点：取离节点圆周最近的节点。
    // 容差很小，避免把位于肢体节点圆心的接触点（如打刀冲击）误判给相邻的粗躯干节点。
    int best = -1;
    float bestBoundaryDist = 0.25f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        const float boundaryDist = std::fabs(Length(node.center - point) - node.radius);
        if (boundaryDist < bestBoundaryDist) {
            best = i;
            bestBoundaryDist = boundaryDist;
        }
    }
    if (best >= 0) {
        return SeverMaskFromBodyNode(body.nodes[best]);
    }
    // 接触点未落在节点表面（例如命中节点圆心、区域中心或远离身体边缘的边缘技能）：
    // 回退到按骨架线段（躯干/头/手臂/腿）的最近距离判定部位。
    StickSkeleton skel{};
    if (target.dead != 0) {
        SolveRagdollSkeleton(target.ragdoll, 1.0f, skel);
    } else {
        SolveStickSkeleton(world.tune, target.pose, skel);
    }
    const Tuning& t = world.tune;
    const float limbR = std::max(1.2f, t.legLen * 0.085f);
    const float torsoR = std::max(1.5f, t.torsoLen * 0.17f);
    const float headR = std::max(1.5f, t.headRadius);
    auto CapsuleDist = [](Vec2 p, Vec2 a, Vec2 b, float radius) {
        return std::max(0.0f, PointSegmentDistance(p, a, b) - radius);
    };
    const float headDist = std::max(0.0f, Length(point - skel.head) - headR);
    const float torsoDist = CapsuleDist(point, skel.hip, skel.neck, torsoR);
    const float armLDist = std::min(CapsuleDist(point, skel.shoulderL, skel.elbowL, limbR),
                                    CapsuleDist(point, skel.elbowL, skel.handL, limbR));
    const float armRDist = std::min(CapsuleDist(point, skel.shoulderR, skel.elbowR, limbR),
                                    CapsuleDist(point, skel.elbowR, skel.handR, limbR));
    const float legLDist = std::min(CapsuleDist(point, skel.hipL, skel.kneeL, limbR),
                                    CapsuleDist(point, skel.kneeL, skel.footL, limbR));
    const float legRDist = std::min(CapsuleDist(point, skel.hipR, skel.kneeR, limbR),
                                    CapsuleDist(point, skel.kneeR, skel.footR, limbR));
    const uint8_t masks[6] = {RAGDOLL_SEVER_NONE,      RAGDOLL_SEVER_NONE,
                             RAGDOLL_SEVER_ARM_L,     RAGDOLL_SEVER_ARM_R,
                             RAGDOLL_SEVER_LEG_L,     RAGDOLL_SEVER_LEG_R};
    const float dists[6] = {headDist, torsoDist, armLDist, armRDist, legLDist, legRDist};
    int bestPart = 0;
    for (int i = 1; i < 6; ++i) {
        if (dists[i] < dists[bestPart]) {
            bestPart = i;
        }
    }
    return masks[bestPart];
}

void ApplySkillDamage(World& world, int attackerIndex, int targetIndex, int damage, Vec2 point,
                      Vec2 normal, uint8_t weaponKind, bool spawnHitEffect, bool isUltimate) {
    if (!IsValidActorIndex(attackerIndex) || !IsValidActorIndex(targetIndex) ||
        attackerIndex == targetIndex || damage <= 0) {
        return;
    }
    Actor& target = world.actors[targetIndex];
    if (target.active == 0 || target.dead != 0) {
        return;
    }

    ApplyGameRuleDamage(world, attackerIndex, targetIndex, damage);
    target.lastHurtTick = world.tick; // 受伤后血条显示 1 秒的计时起点
    target.lastAttacker = static_cast<uint8_t>(attackerIndex);

    if (spawnHitEffect) {
        // 写入既有命中事件环形缓冲：渲染层按 weaponKind 播放原武器打击特效（特效不变）。
        const uint32_t serial = world.hitSerial + 1u;
        world.hitSerial = serial;
        HitEvent& event = world.hitEvents[world.hitEventHead];
        event = HitEvent{};
        event.serial = serial;
        event.weaponKind = weaponKind;
        event.attackerIndex = static_cast<uint8_t>(attackerIndex);
        event.targetIndex = static_cast<uint8_t>(targetIndex);
        event.point = point;
        event.normal = normal;
        event.valid = 1;
        event.effectKind = HIT_EVENT_DAMAGE;
        world.hitEventHead = (world.hitEventHead + 1u) % static_cast<uint32_t>(MAX_HIT_EVENTS);
    }

    if (target.hp <= 0 && target.dead == 0) {
        Vec2 fallDir = normal;
        if (LengthSq(fallDir) < 1e-6f) {
            const Actor& attacker = world.actors[attackerIndex];
            fallDir = {static_cast<float>(attacker.facing >= 0 ? 1 : -1), 0.0f};
        }
        // 大招致命击杀：断头，头部与身体全部进入物理模拟（头部独立被击飞）。
        // 小技能致命击杀：按接触点部位断手/断脚，断肢同样独立做刚体物理。
        const uint8_t severMask =
            isUltimate ? RAGDOLL_SEVER_NONE : SeverMaskForContactPoint(world, target, point);
        InitRagdoll(world, targetIndex, fallDir, isUltimate, severMask);
    }
}

bool SpawnCrescentUltimate(World& world, int actorIndex, Vec2 origin, Vec2 baseDir, int damage,
                           uint8_t weaponKind, bool spawnHitEffect) {
    if (!IsValidActorIndex(actorIndex) || damage <= 0) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    Vec2 handDir = baseDir;
    if (LengthSq(handDir) < 1e-6f) {
        handDir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f}; // 退化兜底：朝向前方
    }
    handDir = Normalize(handDir);
    const Vec2 handPos = origin;
    int spawned = 0; // 本次大招实际生成的冲击波数量

    for (int step = -1; step <= 1; ++step) {
        const float angleOffset = static_cast<float>(step) * kUltimateWaveAngleStep; // 三道波按步长对称展开
        const float c = std::cos(angleOffset);
        const float s = std::sin(angleOffset);
        const Vec2 dir = {handDir.x * c - handDir.y * s, handDir.x * s + handDir.y * c};
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            break;
        }
        entity->kind = SKILL_ENTITY_CRESCENT_WAVE;
        ConfigureSkillCollision(*entity);
        entity->ownerIndex = static_cast<uint8_t>(actorIndex);
        entity->weaponKind = weaponKind;
        entity->isUltimate = 1; // 刀剑类大招生成的新月波：击杀目标触发断头
        entity->phase = 0;
        entity->hitMask = 0;
        entity->spawnTick = world.tick; // 同一大招批次的新月波组号（组内互不碰撞）
        entity->spawnHitEffect = spawnHitEffect ? 1 : 0; // 由武器决定大招是否写入血丝等 HitEvent
        entity->damage = damage;
        entity->knockbackScale = 1.5f; // 刀剑类大招冲击波击退冲量
        entity->ageTicks = 0;
        entity->lifeTicks = 0; // 无限射程：不按存活时间过期
        entity->pos = origin; // 三道新月共用同一个起点（手位置或光剑剑尖）
        entity->prevPos = entity->pos;
        entity->origin = entity->pos;
        entity->dir = dir;
        entity->vel = dir * kUltimateWaveSpeed;
        entity->angle = std::atan2(dir.y, dir.x);
        entity->prevAngle = entity->angle;
        entity->angularVel = 0.0f;
        entity->radius = kUltimateWaveRadius;
        entity->length = 0.0f;
        entity->bladeRadius = 0.0f;
        entity->traveled = 0.0f;
        entity->maxDistance = 0.0f; // 无限射程：不按飞行距离过期
        entity->returnSpeed = 0.0f;
        entity->catchRadius = 0.0f;
        ++spawned;
    }
    return spawned > 0;
}

} // namespace skill

void StepSkillInput(World& world, const InputCmd (&cmds)[MAX_ACTORS]) {
    // 每 tick 先清空上一 tick 记录的高速冲击碰撞缓存（真实碰撞会在本 tick 的
    // ResolveActorBodyCollisions 里重新写入）。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& actor = world.actors[i];
        actor.rushContactMask = 0;
        for (int j = 0; j < MAX_ACTORS; ++j) {
            actor.rushContacts[j] = WeaponContact{};
        }
    }

    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& actor = world.actors[i];
        if (actor.active == 0 || actor.dead != 0) {
            continue;
        }

        // 技能冷却按固定 tick 递减。
        if (actor.skillCooldown > 0) {
            --actor.skillCooldown;
        }
        if (actor.ultimateCooldown > 0) {
            --actor.ultimateCooldown;
        }

        const bool skillHeld = Held(cmds[i].buttons, BTN_DASH);  // M = 武器小技能
        const bool skillPrev = Held(actor.prevButtons, BTN_DASH);
        const bool skillPressed = skillHeld && !skillPrev;       // M 只在按下的边沿触发
        const bool ultHeld = Held(cmds[i].buttons, BTN_ULT); // Space = 武器大招
        const bool ultPrev = Held(actor.prevButtons, BTN_ULT);
        const bool ultPressed = ultHeld && !ultPrev;         // Space 只在按下的边沿触发

        // 正在高速冲击：每 tick 由技能模块按人物指向方向重新锁定冲击速度
        // （控制器跳过普通加减速、重力与跳跃输入）。
        if (actor.katanaRushTicks > 0) {
            skill::ApplyKatanaRushVelocity(actor);
        }

        // 技能按下后保留短暂输入缓冲：冷却/忙碌状态刚好结束或 tick
        // 采样间隙中的短按不会被直接丢弃。
        if (skillPressed) {
            actor.skillInputBufferTicks = kSkillInputBufferTicks;
        }
        if (ultPressed) {
            actor.ultimateInputBufferTicks = kSkillInputBufferTicks;
        }
        const bool trySmallSkill =
            actor.skillInputBufferTicks > 0 && actor.skillCooldown == 0;
        const bool tryUltimate =
            actor.ultimateInputBufferTicks > 0 && actor.ultimateCooldown == 0;
        if (actor.skillInputBufferTicks > 0) {
            --actor.skillInputBufferTicks;
        }
        if (actor.ultimateInputBufferTicks > 0) {
            --actor.ultimateInputBufferTicks;
        }
        if (!trySmallSkill && !tryUltimate) {
            continue;
        }

        // 施放方向取当前姿态骨架（手/剑方向在武器技能内部按需使用）。
        StickSkeleton skel{};
        SolveStickSkeleton(world.tune, actor.pose, skel);

        if (trySmallSkill) {
            // 只有冷却归零才允许施放；成功施放后进入完整小技能冷却。
            if (actor.weaponKind == WeaponKind::Katana && actor.skillCooldown == 0) {
                Vec2 aimDir{};
                if (actor.aimAnalog != 0) {
                    // 鼠标 / 分离后的指向：直接使用输入层给出的世界绝对角度。
                    aimDir = {std::cos(actor.aimAngle), std::sin(actor.aimAngle)};
                } else if (actor.aimIgnoreButtons != 0) {
                    aimDir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f};
                } else {
                    const bool left = Held(cmds[i].buttons, BTN_LEFT);
                    const bool right = Held(cmds[i].buttons, BTN_RIGHT);
                    const bool up = Held(cmds[i].buttons, BTN_UP);
                    const bool down = Held(cmds[i].buttons, BTN_DOWN);
                    const float aimX = static_cast<float>((right ? 1 : 0) - (left ? 1 : 0));
                    const float aimY = static_cast<float>((up ? 1 : 0) - (down ? 1 : 0));
                    if (aimX != 0.0f || aimY != 0.0f) {
                        aimDir = Normalize(Vec2{aimX, aimY}); // WASD 八向指向方向（含斜向/竖直）
                    } else {
                        aimDir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f};
                    }
                }
                if (skill::ActivateKatanaSmall(world, i, skel, aimDir)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 打刀专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::Lightsaber && actor.skillCooldown == 0) {
                if (skill::ActivateLightsaberSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 光剑专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::RuyiStaff && actor.skillCooldown == 0) {
                if (skill::ActivateRuyiStaffSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 金箍棒专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::MagicWand && actor.skillCooldown == 0) {
                if (skill::ActivateMagicWandSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 魔法棒专属小技能冷却（3 秒）
                }
            } else if (actor.weaponKind == WeaponKind::IceCone && actor.skillCooldown == 0) {
                if (skill::ActivateIceConeSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 冰锥专属小技能冷却（4 秒）
                }
            } else if (actor.weaponKind == WeaponKind::Bow && actor.skillCooldown == 0) {
                if (skill::ActivateBowSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 弓箭专属小技能冷却（2 秒）
                }
            } else if (actor.weaponKind == WeaponKind::Pistol && actor.skillCooldown == 0) {
                if (skill::ActivatePistolSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 手枪专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::AK47 && actor.skillCooldown == 0) {
                if (skill::ActivateAk47Small(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // AK47 专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::Laser && actor.skillCooldown == 0) {
                if (skill::ActivateLaserSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 激光枪专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::ThrowingKnife && actor.skillCooldown == 0) {
                if (skill::ActivateThrowingKnifeSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 飞刀专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::Boomerang && actor.skillCooldown == 0) {
                if (skill::ActivateBoomerangSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 回旋镖专属小技能冷却（4 秒）
                }
            } else if (actor.weaponKind == WeaponKind::Shield && actor.skillCooldown == 0) {
                if (skill::ActivateShieldSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 盾牌专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::Hammer && actor.skillCooldown == 0) {
                if (skill::ActivateHammerSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 锤子专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::MeteorHammer && actor.skillCooldown == 0) {
                if (skill::ActivateMeteorHammerSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 流星锤专属小技能冷却
                }
            } else if (actor.weaponKind == WeaponKind::PoisonJar && actor.skillCooldown == 0) {
                if (skill::ActivatePoisonJarSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 毒药罐专属小技能冷却（4 秒）
                }
            } else if (actor.weaponKind == WeaponKind::PlayingCard && actor.skillCooldown == 0) {
                if (skill::ActivatePlayingCardSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 扑克牌专属小技能冷却（4 秒）
                }
            } else if (actor.weaponKind == WeaponKind::Brush && actor.skillCooldown == 0) {
                if (skill::ActivateBrushSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 毛笔专属小技能冷却（4 秒）
                }
            } else if (actor.weaponKind == WeaponKind::Magnet && actor.skillCooldown == 0) {
                if (skill::ActivateMagnetSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // U型磁铁小技能冷却（3 秒）
                }
            } else if (actor.weaponKind == WeaponKind::Shuriken && actor.skillCooldown == 0) {
                if (skill::ActivateShurikenSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 手里剑小技能冷却（4 秒）
                }
            } else if (actor.weaponKind == WeaponKind::Trident && actor.skillCooldown == 0) {
                if (skill::ActivateTridentSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 三叉戟专属小技能冷却（4 秒）
                }
            } else if (actor.weaponKind == WeaponKind::Bomb && actor.skillCooldown == 0) {
                if (skill::ActivateBombSmall(world, i, skel)) {
                    actor.skillCooldown = actor.weaponSkills.skillCooldownTicks; // 炸弹小技能冷却（3 秒）
                }
            }
            actor.skillInputBufferTicks = 0; // 本次尝试后消费缓冲
        }

        if (tryUltimate) {
            // 大招冷却从开局开始计时；归零后成功施放才重新进入完整冷却。
            if (actor.ultimateCooldown == 0) {
                if (actor.weaponKind == WeaponKind::Katana) {
                    if (skill::ActivateKatanaUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 打刀专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::Lightsaber) {
                    if (skill::ActivateLightsaberUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 光剑专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::RuyiStaff) {
                    if (skill::ActivateRuyiStaffUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 金箍棒刀剑通用大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::MagicWand) {
                    if (skill::ActivateMagicWandUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 魔法棒专属大招冷却（13 秒）
                    }
                } else if (actor.weaponKind == WeaponKind::IceCone) {
                    if (skill::ActivateIceConeUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 冰锥专属大招冷却（14 秒）
                    }
                } else if (actor.weaponKind == WeaponKind::Bow) {
                    if (skill::ActivateBowUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 弓箭专属大招冷却（15 秒）
                    }
                } else if (actor.weaponKind == WeaponKind::Pistol) {
                    if (skill::ActivatePistolUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 手枪专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::AK47) {
                    if (skill::ActivateAk47Ultimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // AK47 专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::Laser) {
                    if (skill::ActivateLaserUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 激光枪专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::ThrowingKnife) {
                    if (skill::ActivateThrowingKnifeUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 飞刀专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::Boomerang) {
                    if (skill::ActivateBoomerangUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 回旋镖专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::Shield) {
                    if (skill::ActivateShieldUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 盾牌专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::Hammer) {
                    if (skill::ActivateHammerUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 锤子专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::MeteorHammer) {
                    if (skill::ActivateMeteorHammerUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 流星锤专属大招冷却
                    }
                } else if (actor.weaponKind == WeaponKind::PoisonJar) {
                    if (skill::ActivatePoisonJarUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 毒药罐专属大招冷却（16 秒）
                    }
                } else if (actor.weaponKind == WeaponKind::PlayingCard) {
                    if (skill::ActivatePlayingCardUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 扑克牌专属大招冷却（11 秒）
                    }
                } else if (actor.weaponKind == WeaponKind::Brush) {
                    if (skill::ActivateBrushUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 毛笔专属大招冷却（14 秒）
                    }
                } else if (actor.weaponKind == WeaponKind::Magnet) {
                    if (skill::ActivateMagnetUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // U型磁铁专属大招冷却（13 秒）
                    }
                } else if (actor.weaponKind == WeaponKind::Shuriken) {
                    if (skill::ActivateShurikenUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 手里剑专属大招冷却（15 秒）
                    }
                } else if (actor.weaponKind == WeaponKind::Trident) {
                    if (skill::ActivateTridentUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 三叉戟专属大招冷却（14 秒）
                    }
                } else if (actor.weaponKind == WeaponKind::Bomb) {
                    if (skill::ActivateBombUltimate(world, i, skel)) {
                        actor.ultimateCooldown = actor.weaponSkills.ultimateCooldownTicks; // 炸弹专属大招冷却（15 秒）
                    }
                }
            }
            actor.ultimateInputBufferTicks = 0; // 本次尝试后消费缓冲
        }
    }
}

void StepSkillEntities(World& world) {
    // 活跃技能实体位图重算：跳过空槽查询（SpawnSkillEntity 会即时置位；直接失活的旧位
    // 保留到下一 tick，查询时仍检查 active 标志，保证本 tick 内安全）。
    uint64_t activeLo = 0;
    uint64_t activeHi = 0;
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        if (world.skillEntities[i].active == 0) {
            continue;
        }
        if (i < 64) {
            activeLo |= (1ull << static_cast<unsigned>(i));
        } else {
            activeHi |= (1ull << static_cast<unsigned>(i - 64));
        }
    }
    world.skillActiveLo = activeLo;
    world.skillActiveHi = activeHi;

    // 1) 打刀高速冲击：消费角色碰撞记录的目标并扣伤害；冲击时长按 tick 递减。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& actor = world.actors[i];
        if (actor.active == 0) {
            continue;
        }
        if (actor.dead != 0) {
            actor.katanaRushTicks = 0;
            actor.rushContactMask = 0;
            continue;
        }
        if (actor.katanaRushTicks > 0 || actor.rushContactMask != 0) {
            skill::UpdateKatanaRush(world, i);
        }
        if (actor.ruyiStaffExtendTicks > 0) {
            skill::UpdateRuyiStaffExtension(world, i);
        }
    }

    // 2) 技能实体推进与命中。
    // 同一 tick 内角色姿态仅在技能位移时整体平移/死亡时切换，身体缓存可跨实体复用。
    StickBodyCache actorBodies[MAX_ACTORS];
    for (int i = 0; i < MAX_ACTORS; ++i) {
        actorBodies[i].valid = false;
    }
    for (int ei = 0; ei < MAX_SKILL_ENTITIES; ++ei) {
        SkillEntity& entity = world.skillEntities[ei];
        if (entity.active == 0) {
            continue;
        }

        entity.prevPos = entity.pos;
        entity.prevAngle = entity.angle;
        ++entity.ageTicks;

        // 回旋镖抛掷实体：两种小技能共用一套抛掷/反弹/飞回推进。
        if (entity.kind == SKILL_ENTITY_BOOMERANG_THROWN ||
            entity.kind == SKILL_ENTITY_BOOMERANG_WAVE) {
            skill::UpdateBoomerangThrown(world, ei);
            continue;
        }

        // 盾牌专属技能实体：可弹射的盾牌本体与大招隔离光圈。
        if (entity.kind == SKILL_ENTITY_SHIELD_THROWN) {
            skill::UpdateShieldThrown(world, ei);
            continue;
        }
        if (entity.kind == SKILL_ENTITY_SHIELD_RING) {
            skill::UpdateShieldRing(world, ei);
            continue;
        }

        // 激光枪专属技能实体：闪电 / 可反射细小激光 / 三箭头预警后发射的粗激光。
        if (entity.kind == SKILL_ENTITY_LASER_LIGHTNING ||
            entity.kind == SKILL_ENTITY_LASER_THIN ||
            entity.kind == SKILL_ENTITY_LASER_ULT) {
            skill::UpdateLaserSkillEntity(world, ei);
            continue;
        }

        // 锤子大招：三箭头预警后从自身发射无限射程的大激光闪电流。
        if (entity.kind == SKILL_ENTITY_HAMMER_ULT) {
            skill::UpdateHammerUlt(world, ei);
            continue;
        }

        // 流星锤小技能：远距离白线牵连抛掷（飞出后飞回）/ 近距离抛出后定在原处 1 秒。
        if (entity.kind == SKILL_ENTITY_METEOR_HAMMER_FAR ||
            entity.kind == SKILL_ENTITY_METEOR_HAMMER_ANCHOR) {
            skill::UpdateMeteorHammerThrown(world, ei);
            continue;
        }

        // 毒药罐专属技能实体：抛物线毒液滴 / 射线毒液 / 毒液滩 / 毒气罐 / 毒物气团。
        if (entity.kind == SKILL_ENTITY_POISON_DROP || entity.kind == SKILL_ENTITY_POISON_RAY ||
            entity.kind == SKILL_ENTITY_POISON_PUDDLE || entity.kind == SKILL_ENTITY_POISON_JAR ||
            entity.kind == SKILL_ENTITY_POISON_CLOUD) {
            skill::UpdatePoisonJarSkillEntity(world, ei, actorBodies);
            continue;
        }

        // 魔法棒小技能：星光场（一定范围内的星光点点，同一连续接触每目标只结算一次伤害）。
        if (entity.kind == SKILL_ENTITY_MAGIC_WAND_STARS) {
            skill::UpdateMagicWandSkillEntity(world, ei);
            continue;
        }

        // 冰锥小技能：细小冰刺带 / 可与其他技能实体物理碰撞的大冰锥。
        if (entity.kind == SKILL_ENTITY_ICE_CONE_SHARD ||
            entity.kind == SKILL_ENTITY_ICE_CONE_BIG) {
            skill::UpdateIceConeSkillEntity(world, ei);
            continue;
        }

        // 弓箭小技能/大招：抛物弓矢 / 随地形反射的激光箭。
        if (entity.kind == SKILL_ENTITY_BOW_ARROW ||
            entity.kind == SKILL_ENTITY_BOW_LASER_ARROW) {
            skill::UpdateBowSkillEntity(world, ei);
            continue;
        }

        // 毛笔小技能：墨水球 / 随机多边形空心涂鸦轮廓。
        if (entity.kind == SKILL_ENTITY_BRUSH_INK_BALL ||
            entity.kind == SKILL_ENTITY_BRUSH_GRAFFITI) {
            skill::UpdateBrushSkillEntity(world, ei);
            continue;
        }

        // U型磁铁小技能/大招：反弹光球 / 追踪光球 / 磁感线流。
        if (entity.kind == SKILL_ENTITY_MAGNET_ORB_BOUNCE ||
            entity.kind == SKILL_ENTITY_MAGNET_ORB_HOMING ||
            entity.kind == SKILL_ENTITY_MAGNET_FIELD) {
            skill::UpdateMagnetSkillEntity(world, ei);
            continue;
        }

        // 扑克牌小技能/大招：普通纸牌 / 魔法牌。
        if (entity.kind == SKILL_ENTITY_PLAYING_CARD_THROWN ||
            entity.kind == SKILL_ENTITY_PLAYING_CARD_MAGIC) {
            skill::UpdatePlayingCardSkillEntity(world, ei);
            continue;
        }

        // 手里剑小技能/大招：扔出返回 / 变大定身旋转 / 三枚拟色手里剑。
        if (entity.kind == SKILL_ENTITY_SHURIKEN_THROWN ||
            entity.kind == SKILL_ENTITY_SHURIKEN_SPIN ||
            entity.kind == SKILL_ENTITY_SHURIKEN_ULT) {
            skill::UpdateShurikenSkillEntity(world, ei);
            continue;
        }

        // 炸弹小技能/大招：可碰撞炸弹 / 无视地形的火花 / 爆炸视觉实体。
        if (entity.kind == SKILL_ENTITY_BOMB || entity.kind == SKILL_ENTITY_BOMB_SPARK ||
            entity.kind == SKILL_ENTITY_BOMB_EXPLOSION) {
            skill::UpdateBombSkillEntity(world, ei, actorBodies);
            continue;
        }

        // 三叉戟小技能：戟刃幻影 / 水龙卷。
        if (entity.kind == SKILL_ENTITY_TRIDENT_PHANTOM ||
            entity.kind == SKILL_ENTITY_TRIDENT_WATER_TORNADO) {
            skill::UpdateTridentSkillEntity(world, ei);
            continue;
        }

        const bool akBurst = entity.kind == SKILL_ENTITY_AK47_BURST;
        const bool akSingle = entity.kind == SKILL_ENTITY_AK47_BULLET;
        const bool akUlt = entity.kind == SKILL_ENTITY_AK47_ULT_BULLET;
        const bool akSmall = akBurst || akSingle;
        if (entity.kind == SKILL_ENTITY_PISTOL_BULLET ||
            entity.kind == SKILL_ENTITY_PISTOL_RAY ||
            entity.kind == SKILL_ENTITY_PISTOL_GRENADE ||
            entity.kind == SKILL_ENTITY_KNIFE_FAN ||
            entity.kind == SKILL_ENTITY_BOOMERANG_FAN ||
            entity.kind == SKILL_ENTITY_METEOR_HAMMER_FAN || akSmall || akUlt) {
            if ((entity.kind == SKILL_ENTITY_PISTOL_RAY || akBurst) &&
                entity.ageTicks <= static_cast<int>(entity.phase)) {
                continue; // 三连射/三连发按间隔依次出膛
            }
            if (entity.kind == SKILL_ENTITY_PISTOL_BULLET) {
                entity.vel.y -= kSkillPistolBulletGravity * DT;
            } else if (entity.kind == SKILL_ENTITY_PISTOL_GRENADE) {
                entity.vel.y -= kSkillPistolGrenadeGravity * DT;
            }

            const Vec2 start = entity.pos;
            const Vec2 end = start + entity.vel * DT;
            const bool grenade = entity.kind == SKILL_ENTITY_PISTOL_GRENADE;
            const bool ray = entity.kind == SKILL_ENTITY_PISTOL_RAY;
            const bool bullet = entity.kind == SKILL_ENTITY_PISTOL_BULLET;
            // 扇形飞刀/回旋镖大招飞镖：无视地形，飞满距离即消散。
            const bool fan = entity.kind == SKILL_ENTITY_KNIFE_FAN ||
                             entity.kind == SKILL_ENTITY_BOOMERANG_FAN ||
                             entity.kind == SKILL_ENTITY_METEOR_HAMMER_FAN;
            const bool bounced = ray || bullet; // 手枪小技能子弹撞地形反弹
            // 扇形飞刀与 AK 小技能子弹无视地形；AK 大招会在地形上反弹。
            const bool checkTerrain = !fan && (grenade || bounced || akUlt);
            PistolCollision collision =
                FindPistolProjectileCollision(world, entity, start, end, checkTerrain, akUlt,
                                              actorBodies);
            {
                // 所有武器都能挡子弹：连射射线与 AK 子弹被任意技能实体挡下
                // （AK 大招反弹），其他子弹只被飞行中的投掷武器（武器本体）挡下。
                PistolCollision candidate{};
                if (FindPistolSkillEntityHit(world, entity, ei, start, end,
                                            !(ray || akSmall || akUlt), candidate) &&
                    (collision.kind == PISTOL_COLLISION_NONE ||
                     candidate.fraction < collision.fraction)) {
                    collision = candidate;
                }
            }
            entity.pos = end;
            entity.traveled += Length(end - start);

            if (collision.kind != PISTOL_COLLISION_NONE) {
                entity.pos = start + (end - start) * collision.fraction;

                // AK47 大招：打到角色即消失并结算伤害；撞地形/武器/技能实体反弹，
                // 反弹两次后第三次碰撞碎裂消失。
                if (akUlt) {
                    if (collision.kind == PISTOL_COLLISION_ACTOR) {
                        if (collision.actorIndex >= 0 && collision.actorIndex < MAX_ACTORS) {
                            HitActorWithEntity(world, entity, collision.actorIndex,
                                               collision.point, collision.normal);
                        }
                        EmitSkillEffectEvent(world, entity, HIT_EVENT_GENERIC_SMOKE);
                        entity.active = 0;
                        continue;
                    }
                    if (entity.bounceCount >= kAkUltMaxBounces) {
                        EmitSkillEffectEvent(world, entity, HIT_EVENT_GENERIC_SMOKE);
                        entity.active = 0;
                        continue;
                    }
                    const Vec2 normal =
                        (LengthSq(collision.normal) > 1e-8f) ? Normalize(collision.normal)
                                                            : Normalize(start - end);
                    const float vn = Dot(entity.vel, normal);
                    entity.pos = collision.point + normal * (entity.radius + 0.5f);
                    if (vn < 0.0f) {
                        const float rest = Clamp(entity.restitution, 0.0f, 1.0f);
                        entity.vel -= normal * ((1.0f + rest) * vn); // 按法向反射
                        ++entity.bounceCount;
                    }
                    if (collision.kind == PISTOL_COLLISION_WEAPON &&
                        collision.actorIndex >= 0 && collision.actorIndex < MAX_ACTORS) {
                        // 被撞的武器也获得反作用角速度（子弹本身已经反弹）。
                        Actor& weaponOwner = world.actors[collision.actorIndex];
                        const Vec2 lever = collision.point - weaponOwner.weaponPose.grip;
                        const float side = lever.x * normal.y - lever.y * normal.x;
                        weaponOwner.weaponPose.angularVel = Clamp(
                            weaponOwner.weaponPose.angularVel +
                                (side >= 0.0f ? 1.0f : -1.0f) * kAkUltWeaponRecoil,
                            -kWeaponAngularSpeedLimit, kWeaponAngularSpeedLimit);
                    }
                    continue;
                }

                if (bounced && collision.kind == PISTOL_COLLISION_TERRAIN) {
                    // 撞地形（地板/平台/墙壁）反弹：按接触法向反射并保留部分速度，不消失。
                    const Vec2 normal =
                        (LengthSq(collision.normal) > 1e-8f) ? Normalize(collision.normal)
                                                            : Normalize(start - end);
                    const float vn = Dot(entity.vel, normal);
                    entity.pos += normal * (entity.radius + 0.5f);
                    if (vn < 0.0f) {
                        entity.vel -= normal * ((1.0f + kPistolBounceRestitution) * vn);
                        if (++entity.bounceCount > kPistolMaxBounces) {
                            EmitSkillEffectEvent(world, entity, HIT_EVENT_GENERIC_SMOKE);
                            entity.active = 0;
                        }
                    }
                    continue;
                }
                if (collision.kind == PISTOL_COLLISION_ACTOR && !grenade) {
                    if (collision.actorIndex >= 0 && collision.actorIndex < MAX_ACTORS) {
                        HitActorWithEntity(world, entity, collision.actorIndex,
                                           collision.point, collision.normal);
                    }
                } else if (collision.kind == PISTOL_COLLISION_WEAPON &&
                           collision.actorIndex >= 0 && collision.actorIndex < MAX_ACTORS) {
                    (void)ResolveWeaponVsCircleEntity(
                        world, collision.actorIndex, entity.pos, entity.radius, entity.vel,
                        kPistolProjectileMass);
                }
                if (grenade) {
                    ExplodePistolGrenade(world, entity, actorBodies);
                } else {
                    EmitSkillEffectEvent(world, entity, HIT_EVENT_GENERIC_SMOKE);
                    entity.active = 0;
                }
                continue;
            }

            entity.pos = end;
            if (akSmall || akUlt) {
                // 无限射程：飞出地图足够远后回收，避免实体永久占用池位。
                const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
                const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
                if (entity.pos.x < -kAkOutOfBoundsMargin ||
                    entity.pos.x > worldW + kAkOutOfBoundsMargin ||
                    entity.pos.y < -kAkOutOfBoundsMargin ||
                    entity.pos.y > worldH + kAkOutOfBoundsMargin) {
                    entity.active = 0;
                    continue;
                }
            }
            if (!grenade && entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
                EmitSkillEffectEvent(world, entity, HIT_EVENT_GENERIC_SMOKE);
                entity.active = 0;
            } else if (fan && entity.traveled >= entity.maxDistance) {
                DeactivateSkillEntity(entity);
            }
            continue;
        }

        if (entity.kind == SKILL_ENTITY_LIGHTSABER_ORB) {
            entity.pos += entity.vel * DT;
            entity.traveled += Length(entity.vel) * DT;

            // 光球不会因命中角色而消失：继续沿手方向飞到最大距离（有限射程）。
            // 同一连续接触只结算一次伤害；目标离开光球后清除掩码位，再次接触可再次命中。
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
                RefreshStickBodyCacheCurrentPose(world, target, actorBodies[ti]);
                if (!FindCircleBodyOverlap(world, target, entity.pos, entity.radius, point, normal,
                                           nullptr, &actorBodies[ti].body)) {
                    entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
                    continue;
                }
                if ((entity.hitMask & bit) != 0) {
                    continue;
                }
                HitActorWithEntity(world, entity, ti, point, normal);
            }
            if (entity.traveled >= entity.maxDistance ||
                (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks)) {
                DeactivateSkillEntity(entity);
            }
            continue;
        }

        if (IsThrownProjectileKind(entity.kind)) {
            if (entity.phase == 0) {
                // 掷出阶段：按出手时的线速度/角速度做物理推进；没有固定转速，
                // 是否旋转取决于出手时的角速度与途中碰撞。
                entity.pos += entity.vel * DT;
                entity.traveled += Length(entity.vel) * DT;
                entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);
                if (entity.angularDamping > 0.0f) {
                    entity.angularVel *= std::max(0.0f, 1.0f - entity.angularDamping * DT);
                }
                ClampThrownAngularSpeed(entity);
                if (entity.traveled >= entity.maxDistance) {
                    entity.phase = 1; // 达到最大距离后进入飞回阶段
                }
            } else {
                // 飞回阶段：用有限转向加速度追向持有者当前持武器手的位置（不是瞬移改速度），
                // 因此途中碰撞产生的速度/角速度变化也会真实影响回程轨迹。
                Vec2 targetHand = entity.origin;
                bool hasOwner = false;
                if (IsValidActorIndex(entity.ownerIndex)) {
                    const Actor& owner = world.actors[entity.ownerIndex];
                    if (owner.active != 0) {
                        StickSkeleton skel{};
                        SolveActorSkeletonCurrent(world, owner, skel);
                        targetHand = (owner.weaponHand != 0) ? skel.handR : skel.handL;
                        hasOwner = true;
                    }
                }
                const Vec2 toOwner = targetHand - entity.pos;
                const float dist = Length(toOwner);
                if (hasOwner && dist <= entity.catchRadius) {
                    // 回到手中：恢复手持渲染与武器二级摆角度/角速度。
                    FinishThrownWeapon(world, entity, true);
                    continue;
                }
                const Vec2 dir = (dist > 1e-5f) ? (toOwner / dist) : entity.dir;
                entity.dir = dir;
                const Vec2 desiredVel = dir * entity.returnSpeed;
                if (entity.returnSteerAccel > 0.0f) {
                    entity.vel = MoveTowardVec(entity.vel, desiredVel,
                                               entity.returnSteerAccel * DT);
                } else {
                    entity.vel = desiredVel;
                }
                entity.pos += entity.vel * DT;
                entity.traveled += Length(entity.vel) * DT;
                entity.angle = WrapAngle(entity.angle + entity.angularVel * DT);
                if (entity.angularDamping > 0.0f) {
                    entity.angularVel *= std::max(0.0f, 1.0f - entity.angularDamping * DT);
                }
                ClampThrownAngularSpeed(entity);
            }

            // 旋转刃部命中角色：每次连续接触结算一次伤害与物理碰撞；接触断开后
            // 同一目标可以再次被命中（飞去+飞回可多次命中），碰撞会改变投掷光剑的
            // 速度与角速度，之后继续飞行并返程。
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
                RefreshStickBodyCacheCurrentPose(world, target, actorBodies[ti]);
                if (!FindSpinningBladeBodyOverlap(world, target, entity.pos, entity.angle,
                                                  entity.length, entity.bladeRadius, point, normal,
                                                  &actorBodies[ti].body)) {
                    // 接触断开：重新武装该目标，下一次接触可再次命中。
                    entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
                    continue;
                }
                if ((entity.hitMask & bit) != 0) {
                    continue; // 本次连续接触已结算过
                }
                // 动量定理：按两体碰撞把投掷武器法向动量传给目标，J = (1+e) * v_rel * 约化质量
                // （角色总质量记为 1）。
                const float closingSpeed = Dot(entity.vel - target.vel, normal);
                if (closingSpeed > 0.0f) {
                    const float restitution = Clamp(entity.restitution, 0.0f, 1.0f);
                    const float thrownMass =
                        (entity.knockMass > 1e-4f) ? entity.knockMass : kThrownWeaponMassFallback;
                    const float reducedMass = thrownMass / (1.0f + thrownMass);
                    const float impulse = (1.0f + restitution) * closingSpeed * reducedMass *
                                          entity.knockbackScale;
                    ApplyActorBodyImpulse(world, ti, normal * impulse, point, BODY_TORSO, LIMB_NONE, 0, 0.5f, normal);
                }
                HitActorWithEntity(world, entity, ti, point, normal);
            }

            // 与途中其他角色的手持武器碰撞：影响投掷光剑和对方武器的速度/旋转。
            ResolveThrownVsHeldWeapons(world, entity);

            if (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks) {
                // 超时保护：未追上持有者也恢复手持状态并回收实体。
                FinishThrownWeapon(world, entity, false);
            }
            continue;
        }

        if (entity.kind == SKILL_ENTITY_CRESCENT_WAVE) {
            entity.pos += entity.vel * DT;
            entity.traveled += Length(entity.vel) * DT;

            // 新月冲击波无限射程且无视地形，碰撞不会使其消失：只推开其他角色武器、
            // 武器技能（光球/其他新月波）以及角色，自身保持原速度继续前进。
            ResolveCrescentWaveWeaponPush(world, entity);
            ResolveCrescentWaveSkillEntityPush(world, ei, entity);

            // 角色碰撞：同一次连续接触只结算一次伤害，接触断开后清除掩码位、再次接触可再次
            // 命中；推开是持续的——只要角色还与冲击波重叠，每 tick 都作为无限质量圆形实体
            // 把角色沿波前推开（推着走），死亡布娃娃也会被持续推动但不结算伤害。
            // 冲击波自身位置/速度不变。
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
                RefreshStickBodyCacheCurrentPose(world, target, actorBodies[ti]);
                if (!FindCircleBodyOverlap(world, target, entity.pos, entity.radius, point, normal,
                                           nullptr, &actorBodies[ti].body)) {
                    entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
                    continue;
                }
                if (target.dead == 0 && (entity.hitMask & bit) == 0) {
                    HitActorWithEntity(world, entity, ti, point, normal);
                }
                Vec2 wavePos = entity.pos; // 传给圆形碰撞的副本：无限质量（mass=0）不改变冲击波
                Vec2 waveVel = entity.vel;
                ResolveActorVsCircleEntity(world, ti, wavePos, entity.radius, waveVel, 0.0f,
                                           entity.knockbackScale, &actorBodies[ti]);
                actorBodies[ti].valid = false; // 推力可能整体平移姿态：下次重新从当前姿态构建
            }

            // 仅飞出地图外时回收（地图内无限飞行，不按时间/距离消失）。
            const float mapW = static_cast<float>(world.map.width * TILE_SIZE);
            const float mapH = static_cast<float>(world.map.height * TILE_SIZE);
            if (entity.pos.x < 0.0f || entity.pos.x > mapW || entity.pos.y < 0.0f ||
                entity.pos.y > mapH) {
                DeactivateSkillEntity(entity);
            }
            continue;
        }

        // 未知类型直接回收，避免占槽。
        DeactivateSkillEntity(entity);
    }
}

} // namespace sf
