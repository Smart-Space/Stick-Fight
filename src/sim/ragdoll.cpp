#include <algorithm>
#include <cmath>

#include "sim/ragdoll.h"
#include "sim/sim.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {

namespace {

constexpr int kConstraintIterations = 8;
constexpr int kPostContactIterations = 4;
constexpr float kAirDragPerSecond = 0.35f;
constexpr float kGroundFrictionPerSecond = 9.0f;
constexpr float kMaxRagdollNodeSpeed = 950.0f;
constexpr float kDeathToppleSpin = 1.8f; // rad/s，仅给死亡瘫倒一个明确倒向
constexpr float kDecapHeadKickSpeed = 500.0f; // 大招断头时头部沿击杀方向的额外击飞速度（世界单位/秒）
constexpr float kDecapHeadPopSpeed = 200.0f;  // 大招断头时头部额外向上弹起速度（世界单位/秒）
constexpr float kSeverLimbKickSpeed = 420.0f; // 小技能断手/断脚时断肢沿击杀方向的额外击飞速度（世界单位/秒）
constexpr float kSeverLimbPopSpeed = 150.0f;  // 小技能断手/断脚时断肢额外向上弹起速度（世界单位/秒）

inline bool RagdollNodeMayHitSolidTile(const TileMap& map, int tx0, int tx1, int ty0, int ty1) {
    if (tx0 < 0 || tx1 >= map.width || ty0 < 0) {
        return true;
    }
    if (ty0 >= map.height) {
        return false;
    }
    const int hi = std::min(ty1, map.height - 1);
    const int count = hi - ty0 + 1;
    const uint32_t rangeMask =
        (count >= 32) ? 0xFFFFFFFFu : (((1u << count) - 1u) << ty0);
    for (int tx = tx0; tx <= tx1; ++tx) {
        if (((map.solidRowsByColumn[tx] | map.oneWayRowsByColumn[tx]) & rangeMask) != 0u) {
            return true;
        }
    }
    return false;
}

bool IsTileSolidForRagdoll(const World& world, int tx, int ty) {
    if (tx < 0 || tx >= world.map.width || ty < 0) {
        return true;
    }
    if (ty >= world.map.height) {
        return false;
    }
    return world.map.solid[ty][tx] != 0 || world.map.oneWay[ty][tx] != 0;
}

// Circle vs tile box contact (same semantics as body collision).
bool CircleTileContactR(Vec2 center, float radius, int tx, int ty, Vec2& outNormal,
                        float& outDepth) {
    const float minX = static_cast<float>(tx * TILE_SIZE);
    const float maxX = static_cast<float>((tx + 1) * TILE_SIZE);
    const float minY = static_cast<float>(ty * TILE_SIZE);
    const float maxY = static_cast<float>((ty + 1) * TILE_SIZE);

    const float qx = Clamp(center.x, minX, maxX);
    const float qy = Clamp(center.y, minY, maxY);
    const Vec2 delta = {center.x - qx, center.y - qy};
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

Vec2 ClampSpeed(Vec2 v, float maxSpeed) {
    const float len = Length(v);
    if (len > maxSpeed && len > 1e-5f) {
        return v * (maxSpeed / len);
    }
    return v;
}

bool ResolveNodeTiles(const World& world, RagdollNode& node, Vec2& outNormal,
                      const int* platformIndices, int platformCount,
                      const RotatingBoardCollisionFrame* boardFrames, int boardCount) {
    const float r = std::max(0.5f, node.radius);
    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    bool touched = false;
    Vec2 lastNormal{};

    if (node.pos.x < r) {
        node.pos.x = r;
        lastNormal = {1.0f, 0.0f};
        touched = true;
    } else if (node.pos.x > worldW - r) {
        node.pos.x = worldW - r;
        lastNormal = {-1.0f, 0.0f};
        touched = true;
    }
    if (node.pos.y < r) {
        node.pos.y = r;
        lastNormal = {0.0f, 1.0f};
        touched = true;
    } else if (node.pos.y > worldH - r) {
        node.pos.y = worldH - r;
        lastNormal = {0.0f, -1.0f};
        touched = true;
    }

    for (int iter = 0; iter < 4; ++iter) {
        int tx0 = static_cast<int>(std::floor((node.pos.x - r) / static_cast<float>(TILE_SIZE)));
        int tx1 = static_cast<int>(std::floor((node.pos.x + r) / static_cast<float>(TILE_SIZE)));
        int ty0 = static_cast<int>(std::floor((node.pos.y - r) / static_cast<float>(TILE_SIZE)));
        int ty1 = static_cast<int>(std::floor((node.pos.y + r) / static_cast<float>(TILE_SIZE)));
        tx0 = std::max(tx0, 0);
        tx1 = std::min(tx1, world.map.width - 1);
        ty0 = std::max(ty0, 0);
        ty1 = std::min(ty1, world.map.height - 1);

        bool found = false;
        float bestDepth = 0.0f;
        Vec2 bestNormal{};
        if (RagdollNodeMayHitSolidTile(world.map, tx0, tx1, ty0, ty1)) {
        for (int ty = ty0; ty <= ty1; ++ty) {
            for (int tx = tx0; tx <= tx1; ++tx) {
                if (!IsTileSolidForRagdoll(world, tx, ty)) {
                    continue;
                }
                Vec2 normal{};
                float depth = 0.0f;
                if (!CircleTileContactR(node.pos, r, tx, ty, normal, depth)) {
                    continue;
                }
                if (!found || depth > bestDepth) {
                    found = true;
                    bestDepth = depth;
                    bestNormal = normal;
                }
            }
        }
        }
        // D10：死亡布娃娃节点同样与移动平台碰撞。
        for (int pi = 0; pi < platformCount; ++pi) {
            const MapEntity& entity = world.map.entities[platformIndices[pi]];
            if (node.pos.x + r < entity.min.x || node.pos.x - r > entity.max.x ||
                node.pos.y + r < entity.min.y || node.pos.y - r > entity.max.y) {
                continue;
            }
            Vec2 platformNormal{};
            float platformDepth = 0.0f;
            if (!CircleAABBContact(node.pos, r, entity.min, entity.max, platformNormal,
                                   platformDepth)) {
                continue;
            }
            if (!found || platformDepth > bestDepth) {
                found = true;
                bestDepth = platformDepth;
                bestNormal = platformNormal;
            }
        }
        // 旋转板对布娃娃是完整实体（不可穿过）。
        for (int bi = 0; bi < boardCount; ++bi) {
            const RotatingBoardCollisionFrame& frame = boardFrames[bi];
            if (node.pos.x + r < frame.aabbMin.x || node.pos.x - r > frame.aabbMax.x ||
                node.pos.y + r < frame.aabbMin.y || node.pos.y - r > frame.aabbMax.y) {
                continue;
            }
            Vec2 boardNormal{};
            float boardDepth = 0.0f;
            if (!CircleRotatingBoardContactFrame(frame, node.pos, r, node.vel * DT, false,
                                                 boardNormal, boardDepth)) {
                continue;
            }
            if (!found || boardDepth > bestDepth) {
                found = true;
                bestDepth = boardDepth;
                bestNormal = boardNormal;
            }
        }
        if (!found) {
            break;
        }
        node.pos += bestNormal * bestDepth;
        lastNormal = bestNormal;
        touched = true;
    }

    if (touched) {
        outNormal = lastNormal;
    }
    return touched;
}

void AddConstraint(RagdollState& r, int a, int b, float stiffness = 1.0f) {
    if (r.constraintCount >= MAX_RAGDOLL_CONSTRAINTS || a == b) {
        return;
    }
    const Vec2 delta = r.nodes[b].pos - r.nodes[a].pos;
    RagdollConstraint& c = r.constraints[r.constraintCount++];
    c.a = static_cast<uint8_t>(a);
    c.b = static_cast<uint8_t>(b);
    c.restLength = std::max(0.01f, Length(delta));
    c.stiffness = stiffness;
}

void SolveConstraintsOnce(RagdollState& r) {
    for (int ci = 0; ci < r.constraintCount; ++ci) {
        const RagdollConstraint& c = r.constraints[ci];
        RagdollNode& na = r.nodes[c.a];
        RagdollNode& nb = r.nodes[c.b];
        const Vec2 delta = nb.pos - na.pos;
        const float len = Length(delta);
        if (len <= 1e-5f) {
            continue;
        }
        const float stiffness = Clamp(c.stiffness, 0.0f, 1.0f);
        const float diff = ((len - c.restLength) / len) * 0.5f * stiffness;
        const Vec2 correction = delta * diff;
        na.pos += correction;
        nb.pos -= correction;
    }
}

bool SolveRagdollPositions(const World& world, RagdollState& r, int iterations,
                           bool (&contact)[RAGDOLL_NODE_COUNT],
                           Vec2 (&normals)[RAGDOLL_NODE_COUNT]) {
    int platformIndices[MAX_MAP_ENTITIES];
    const int platformCount = GatherActiveEntityIndices(world.map, world.map.movingPlatformMask,
                                                        platformIndices);
    RotatingBoardCollisionFrame boardFrames[MAX_MAP_ENTITIES];
    const int boardCount = GatherRotatingBoardCollisionFrames(world.map, boardFrames);
    float maxNodeRadius = 0.0f;
    for (int i = 0; i < RAGDOLL_NODE_COUNT; ++i) {
        contact[i] = false;
        normals[i] = {};
        maxNodeRadius = std::max(maxNodeRadius, r.nodes[i].radius);
    }
    const float nodeMoveMargin =
        4.0f * (maxNodeRadius + static_cast<float>(TILE_SIZE) * 0.5f) + 1.0f;
    int nearPlatforms[MAX_MAP_ENTITIES];
    RotatingBoardCollisionFrame nearBoards[MAX_MAP_ENTITIES];
    bool anyGrounded = false;
    for (int iter = 0; iter < iterations; ++iter) {
        SolveConstraintsOnce(r);
        const int* usePlatforms = platformIndices;
        int usePlatformCount = platformCount;
        const RotatingBoardCollisionFrame* useBoards = boardFrames;
        int useBoardCount = boardCount;
        if (platformCount > 2 || boardCount > 1) {
            float minX = r.nodes[0].pos.x;
            float maxX = minX;
            float minY = r.nodes[0].pos.y;
            float maxY = minY;
            for (int i = 1; i < RAGDOLL_NODE_COUNT; ++i) {
                const Vec2 p = r.nodes[i].pos;
                minX = std::min(minX, p.x);
                maxX = std::max(maxX, p.x);
                minY = std::min(minY, p.y);
                maxY = std::max(maxY, p.y);
            }
            if (platformCount > 2) {
                int nearCount = 0;
                for (int pi = 0; pi < platformCount; ++pi) {
                    const MapEntity& entity = world.map.entities[platformIndices[pi]];
                    if (maxX + nodeMoveMargin < entity.min.x ||
                        minX - nodeMoveMargin > entity.max.x ||
                        maxY + nodeMoveMargin < entity.min.y ||
                        minY - nodeMoveMargin > entity.max.y) {
                        continue;
                    }
                    nearPlatforms[nearCount++] = platformIndices[pi];
                }
                usePlatforms = nearPlatforms;
                usePlatformCount = nearCount;
            }
            if (boardCount > 1) {
                int nearCount = 0;
                for (int bi = 0; bi < boardCount; ++bi) {
                    const RotatingBoardCollisionFrame& frame = boardFrames[bi];
                    if (maxX + nodeMoveMargin < frame.aabbMin.x ||
                        minX - nodeMoveMargin > frame.aabbMax.x ||
                        maxY + nodeMoveMargin < frame.aabbMin.y ||
                        minY - nodeMoveMargin > frame.aabbMax.y) {
                        continue;
                    }
                    nearBoards[nearCount++] = frame;
                }
                useBoards = nearBoards;
                useBoardCount = nearCount;
            }
        }
        for (int i = 0; i < RAGDOLL_NODE_COUNT; ++i) {
            Vec2 normal{};
            if (ResolveNodeTiles(world, r.nodes[i], normal, usePlatforms, usePlatformCount,
                                 useBoards, useBoardCount)) {
                contact[i] = true;
                normals[i] = normal;
                if (normal.y > 0.45f) {
                    anyGrounded = true;
                }
            }
        }
    }
    return anyGrounded;
}

void ApplyTileContactVelocity(const World& world, RagdollNode& node, Vec2 normal) {
    const float nLen = Length(normal);
    if (nLen <= 1e-4f) {
        return;
    }
    normal = normal / nLen;
    const float vn = Dot(node.vel, normal);
    if (vn < 0.0f) {
        node.vel -= normal * vn;
    }
    const uint8_t terrain =
        QueryTerrainContact(world, node.pos, Vec2{node.radius, node.radius});
    float frictionPerSecond = kGroundFrictionPerSecond;
    if ((terrain & ACTOR_TERRAIN_ICE) != 0) {
        frictionPerSecond *= 0.08f;
    } else if ((terrain & ACTOR_TERRAIN_HONEY) != 0) {
        frictionPerSecond *= 4.5f;
    }
    const float friction = Clamp(frictionPerSecond * DT, 0.0f, 1.0f);
    const float normalPart = Dot(node.vel, normal);
    const Vec2 tangent = node.vel - normal * normalPart;
    node.vel -= tangent * friction;
}

struct PartNodeWeights {
    int index[3] = {0, 0, 0};
    float weight[3] = {0.0f, 0.0f, 0.0f};
    int count = 0;
};

PartNodeWeights GatherPartNodes(const Actor& actor, uint8_t part, uint8_t limb, int side,
                                float along, Vec2 contactPoint) {
    PartNodeWeights out{};
    const RagdollState& r = actor.ragdoll;
    if (r.active == 0) {
        return out;
    }

    auto AddSingle = [&](int nodeIndex) {
        out.index[0] = nodeIndex;
        out.weight[0] = 1.0f;
        out.count = 1;
    };

    if (part == BODY_HEAD) {
        AddSingle(RAGDOLL_HEAD);
        return out;
    }
    if (part == BODY_TORSO) {
        const int candidates[3] = {RAGDOLL_HIP, RAGDOLL_SHOULDER, RAGDOLL_NECK};
        float sum = 0.0f;
        for (int i = 0; i < 3; ++i) {
            const Vec2 delta = r.nodes[candidates[i]].pos - contactPoint;
            const float w = 1.0f / (LengthSq(delta) + 16.0f);
            out.index[i] = candidates[i];
            out.weight[i] = w;
            sum += w;
        }
        if (sum > 1e-6f) {
            for (int i = 0; i < 3; ++i) {
                out.weight[i] /= sum;
            }
            out.count = 3;
        }
        return out;
    }
    if (part == BODY_ARM) {
        const int s = (side == 0) ? 0 : 1;
        const bool fore = (limb == LIMB_ARM_FORE) ||
                          (limb == LIMB_NONE && along > 0.5f);
        AddSingle(fore ? (s == 0 ? RAGDOLL_HAND_L : RAGDOLL_HAND_R)
                       : (s == 0 ? RAGDOLL_ELBOW_L : RAGDOLL_ELBOW_R));
        return out;
    }
    if (part == BODY_LEG) {
        const int s = (side == 0) ? 0 : 1;
        const bool shin = (limb == LIMB_LEG_SHIN) ||
                          (limb == LIMB_NONE && along > 0.5f);
        AddSingle(shin ? (s == 0 ? RAGDOLL_FOOT_L : RAGDOLL_FOOT_R)
                       : (s == 0 ? RAGDOLL_KNEE_L : RAGDOLL_KNEE_R));
        return out;
    }
    return out;
}

} // namespace

void InitRagdoll(World& world, int actorIndex, Vec2 fallDir, bool decapitate, uint8_t severMask) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return;
    }

    const Tuning& t = world.tune;
    StickSkeleton skel{};
    SolveStickSkeleton(t, actor.pose, skel);

    RagdollState r{};
    const float headR = std::max(1.5f, t.headRadius);
    const float torsoR = std::max(1.5f, t.torsoLen * 0.17f);
    const float limbR = std::max(1.2f, t.legLen * 0.085f);

    auto SetNode = [&](int id, Vec2 pos, float radius, uint8_t part, uint8_t limb, int side,
                       float along) {
        RagdollNode& n = r.nodes[id];
        n = RagdollNode{};
        n.pos = pos;
        n.prevPos = pos;
        n.radius = radius;
        n.part = part;
        n.limb = limb;
        n.side = static_cast<int8_t>(side);
        n.along = along;
    };

    SetNode(RAGDOLL_HEAD, skel.head, headR, BODY_HEAD, LIMB_NONE, 0, 0.0f);
    SetNode(RAGDOLL_NECK, skel.neck, torsoR, BODY_TORSO, LIMB_NONE, 0, 0.0f);
    SetNode(RAGDOLL_SHOULDER, skel.shoulder, torsoR, BODY_TORSO, LIMB_NONE, 0, 0.0f);
    SetNode(RAGDOLL_HIP, skel.hip, torsoR, BODY_TORSO, LIMB_NONE, 0, 0.0f);
    SetNode(RAGDOLL_ELBOW_L, skel.elbowL, limbR, BODY_ARM, LIMB_ARM_UPPER, 0, 1.0f);
    SetNode(RAGDOLL_HAND_L, skel.handL, limbR, BODY_ARM, LIMB_ARM_FORE, 0, 1.0f);
    SetNode(RAGDOLL_ELBOW_R, skel.elbowR, limbR, BODY_ARM, LIMB_ARM_UPPER, 1, 1.0f);
    SetNode(RAGDOLL_HAND_R, skel.handR, limbR, BODY_ARM, LIMB_ARM_FORE, 1, 1.0f);
    SetNode(RAGDOLL_KNEE_L, skel.kneeL, limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 1.0f);
    SetNode(RAGDOLL_FOOT_L, skel.footL, limbR, BODY_LEG, LIMB_LEG_SHIN, 0, 1.0f);
    SetNode(RAGDOLL_KNEE_R, skel.kneeR, limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 1.0f);
    SetNode(RAGDOLL_FOOT_R, skel.footR, limbR, BODY_LEG, LIMB_LEG_SHIN, 1, 1.0f);
    // 四肢根部：未断开时与躯干肩/髋重合，只通过关节约束跟随躯干；断开后随整条肢体飞行。
    SetNode(RAGDOLL_ARM_ROOT_L, skel.shoulderL, limbR, BODY_ARM, LIMB_ARM_UPPER, 0, 0.0f);
    SetNode(RAGDOLL_ARM_ROOT_R, skel.shoulderR, limbR, BODY_ARM, LIMB_ARM_UPPER, 1, 0.0f);
    SetNode(RAGDOLL_LEG_ROOT_L, skel.hip, limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 0.0f);
    SetNode(RAGDOLL_LEG_ROOT_R, skel.hip, limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 0.0f);

    const bool severArmL = (severMask & RAGDOLL_SEVER_ARM_L) != 0;
    const bool severArmR = (severMask & RAGDOLL_SEVER_ARM_R) != 0;
    const bool severLegL = (severMask & RAGDOLL_SEVER_LEG_L) != 0;
    const bool severLegR = (severMask & RAGDOLL_SEVER_LEG_R) != 0;

    // 躯干：三点（head/neck/hip）与 shoulder 锚点保持原有直线/刚性。
    // 被大招击杀时头部脱离约束，颈/躯干仍由 neck-hip/shoulder 约束保持直立形状。
    if (!decapitate) {
        AddConstraint(r, RAGDOLL_HEAD, RAGDOLL_NECK);
        AddConstraint(r, RAGDOLL_HEAD, RAGDOLL_HIP);
    }
    AddConstraint(r, RAGDOLL_NECK, RAGDOLL_HIP);
    AddConstraint(r, RAGDOLL_NECK, RAGDOLL_SHOULDER);
    AddConstraint(r, RAGDOLL_SHOULDER, RAGDOLL_HIP);
    // 四肢：根部关节可被小技能击杀断开；断开的整条手臂/腿仍由两段固定长度保持形状。
    if (!severArmL) {
        AddConstraint(r, RAGDOLL_SHOULDER, RAGDOLL_ARM_ROOT_L);
    }
    AddConstraint(r, RAGDOLL_ARM_ROOT_L, RAGDOLL_ELBOW_L);
    AddConstraint(r, RAGDOLL_ELBOW_L, RAGDOLL_HAND_L);
    if (!severArmR) {
        AddConstraint(r, RAGDOLL_SHOULDER, RAGDOLL_ARM_ROOT_R);
    }
    AddConstraint(r, RAGDOLL_ARM_ROOT_R, RAGDOLL_ELBOW_R);
    AddConstraint(r, RAGDOLL_ELBOW_R, RAGDOLL_HAND_R);
    if (!severLegL) {
        AddConstraint(r, RAGDOLL_HIP, RAGDOLL_LEG_ROOT_L);
    }
    AddConstraint(r, RAGDOLL_LEG_ROOT_L, RAGDOLL_KNEE_L);
    AddConstraint(r, RAGDOLL_KNEE_L, RAGDOLL_FOOT_L);
    if (!severLegR) {
        AddConstraint(r, RAGDOLL_HIP, RAGDOLL_LEG_ROOT_R);
    }
    AddConstraint(r, RAGDOLL_LEG_ROOT_R, RAGDOLL_KNEE_R);
    AddConstraint(r, RAGDOLL_KNEE_R, RAGDOLL_FOOT_R);

    // 继承根速度与整体角速度，并给一个绕髋部的倒向旋转（不额外平移 COM）。
    Vec2 dir = fallDir;
    if (LengthSq(dir) < 1e-6f) {
        dir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f};
    }
    dir = Normalize(dir);
    const float toppleOmega = (dir.x >= 0.0f ? 1.0f : -1.0f) * kDeathToppleSpin;
    const float bodyOmega = actor.pose.bodyAngVel; // 现有约定：正 = 顺时针
    const Vec2 hipPos = r.nodes[RAGDOLL_HIP].pos;
    const Vec2 baseVel = ClampSpeed(actor.vel, kMaxRagdollNodeSpeed);
    for (int i = 0; i < RAGDOLL_NODE_COUNT; ++i) {
        RagdollNode& n = r.nodes[i];
        const Vec2 lever = n.pos - hipPos;
        const float omega = bodyOmega + toppleOmega;
        // 顺时针角速度 omega 在 Y 向上坐标系中：v = (omega * lever.y, -omega * lever.x)
        const Vec2 spinVel = {omega * lever.y, -omega * lever.x};
        n.vel = ClampSpeed(baseVel + spinVel, kMaxRagdollNodeSpeed);
    }
    if (decapitate) {
        // 头部脱离身体并作为独立刚体被击飞：继承身体速度后叠加沿击杀方向的冲量与向上弹起，
        // 之后由 StepRagdoll 独立进行重力、地形/平台/旋转板碰撞和阻尼模拟。
        RagdollNode& head = r.nodes[RAGDOLL_HEAD];
        head.vel = ClampSpeed(head.vel + dir * kDecapHeadKickSpeed + Vec2{0.0f, kDecapHeadPopSpeed},
                              kMaxRagdollNodeSpeed);
    }
    // 小技能断手/断脚：整条肢体（根部 + 两段）获得相同额外击飞速度，保持形状并沿击杀方向飞出。
    auto KickSeveredLimb = [&](bool severed, int root, int mid, int end) {
        if (!severed) {
            return;
        }
        const Vec2 kick = dir * kSeverLimbKickSpeed + Vec2{0.0f, kSeverLimbPopSpeed};
        const int ids[3] = {root, mid, end};
        for (int k = 0; k < 3; ++k) {
            RagdollNode& n = r.nodes[ids[k]];
            n.vel = ClampSpeed(n.vel + kick, kMaxRagdollNodeSpeed);
        }
    };
    KickSeveredLimb(severArmL, RAGDOLL_ARM_ROOT_L, RAGDOLL_ELBOW_L, RAGDOLL_HAND_L);
    KickSeveredLimb(severArmR, RAGDOLL_ARM_ROOT_R, RAGDOLL_ELBOW_R, RAGDOLL_HAND_R);
    KickSeveredLimb(severLegL, RAGDOLL_LEG_ROOT_L, RAGDOLL_KNEE_L, RAGDOLL_FOOT_L);
    KickSeveredLimb(severLegR, RAGDOLL_LEG_ROOT_R, RAGDOLL_KNEE_R, RAGDOLL_FOOT_R);

    r.constraintCount = std::min(r.constraintCount, MAX_RAGDOLL_CONSTRAINTS);
    r.active = 1;
    r.grounded = 0;
    r.headDetached = decapitate ? 1 : 0;
    r.severedMask = static_cast<uint8_t>(
        severMask & (RAGDOLL_SEVER_ARM_L | RAGDOLL_SEVER_ARM_R |
                     RAGDOLL_SEVER_LEG_L | RAGDOLL_SEVER_LEG_R));

    actor.ragdoll = r;
    actor.dead = 1;
    actor.deathTick = world.tick;
    actor.lastHurtTick = world.tick;
    actor.jumpCharge = 0;
    actor.jumpBufferTicks = 0;
    actor.coyoteTicks = 0;
    actor.jumpActive = 0;
    actor.prevButtons = 0;
    actor.pose.jumpRollActive = 0;
    actor.pose.jumpRollUsed = 0;
    actor.pose.jumpRollDir = 0;
    actor.pose.jumpRollElbowSign = 0;
    actor.pose.jumpRollElapsed = 0.0f;
    actor.pose.jumpRollStartAngle = 0.0f;
    actor.pose.jumpRollSweep = 0.0f;
    actor.weaponContactMask = 0;
    actor.weaponHitMask = 0;
    actor.onGround = 0;
    actor.pos = r.nodes[RAGDOLL_HIP].pos;
    actor.prevPos = actor.pos;
}

void StepRagdoll(World& world, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead == 0 || actor.ragdoll.active == 0) {
        return;
    }

    RagdollState& r = actor.ragdoll;
    const float g = std::max(0.0f, world.tune.gravity);
    const float damp = std::max(0.0f, 1.0f - kAirDragPerSecond * DT);

    for (int i = 0; i < RAGDOLL_NODE_COUNT; ++i) {
        RagdollNode& n = r.nodes[i];
        n.prevPos = n.pos;
        n.vel.x *= damp;
        n.vel.y *= damp;
        n.vel.y -= g * DT;
        n.vel = ClampSpeed(n.vel, kMaxRagdollNodeSpeed);
        n.pos += n.vel * DT;
    }

    bool contact[RAGDOLL_NODE_COUNT];
    Vec2 normals[RAGDOLL_NODE_COUNT];
    const bool grounded = SolveRagdollPositions(world, r, kConstraintIterations, contact, normals);

    for (int i = 0; i < RAGDOLL_NODE_COUNT; ++i) {
        RagdollNode& n = r.nodes[i];
        n.vel = ClampSpeed((n.pos - n.prevPos) / DT, kMaxRagdollNodeSpeed);
        if (contact[i]) {
            ApplyTileContactVelocity(world, n, normals[i]);
        }
    }

    r.grounded = grounded ? 1 : 0;
    actor.onGround = r.grounded;
    actor.prevPos = r.nodes[RAGDOLL_HIP].prevPos;
    actor.pos = r.nodes[RAGDOLL_HIP].pos;
    actor.vel = r.nodes[RAGDOLL_HIP].vel;
}

void ResolveRagdollTiles(World& world, Actor& actor) {
    if (actor.active == 0 || actor.dead == 0 || actor.ragdoll.active == 0) {
        return;
    }
    RagdollState& r = actor.ragdoll;
    bool contact[RAGDOLL_NODE_COUNT];
    Vec2 normals[RAGDOLL_NODE_COUNT];
    const bool grounded = SolveRagdollPositions(world, r, kPostContactIterations, contact, normals);
    for (int i = 0; i < RAGDOLL_NODE_COUNT; ++i) {
        if (contact[i]) {
            ApplyTileContactVelocity(world, r.nodes[i], normals[i]);
        }
    }
    r.grounded = grounded ? 1 : 0;
    actor.onGround = r.grounded;
    actor.pos = r.nodes[RAGDOLL_HIP].pos;
}

void RagdollTranslate(Actor& actor, Vec2 delta) {
    if (actor.dead == 0 || actor.ragdoll.active == 0) {
        return;
    }
    RagdollState& r = actor.ragdoll;
    for (int i = 0; i < RAGDOLL_NODE_COUNT; ++i) {
        r.nodes[i].pos += delta;
        r.nodes[i].prevPos += delta;
    }
    actor.pos += delta;
    actor.prevPos += delta;
}

void RagdollTranslateSafely(World& world, Actor& actor, Vec2 delta) {
    if (actor.dead == 0 || actor.ragdoll.active == 0) {
        return;
    }
    const float maxComp = std::max(std::fabs(delta.x), std::fabs(delta.y));
    if (maxComp <= 1e-6f) {
        return;
    }
    constexpr float kMaxStep = 4.0f;
    const int steps = std::max(1, static_cast<int>(std::ceil(maxComp / kMaxStep)));
    const Vec2 step = delta / static_cast<float>(steps);
    for (int i = 0; i < steps; ++i) {
        RagdollTranslate(actor, step);
        ResolveRagdollTiles(world, actor);
    }
}

Vec2 RagdollBodyPointVelocity(const Actor& actor, uint8_t part, uint8_t limb, int side, float along,
                              Vec2 contactPoint) {
    const PartNodeWeights w = GatherPartNodes(actor, part, limb, side, along, contactPoint);
    Vec2 v{};
    for (int i = 0; i < w.count; ++i) {
        v += actor.ragdoll.nodes[w.index[i]].vel * w.weight[i];
    }
    return v;
}

void ApplyRagdollImpulse(Actor& actor, Vec2 impulseOnActor, Vec2 contactPoint, uint8_t part,
                         uint8_t limb, int side, float along, Vec2 normal) {
    (void)normal;
    if (actor.dead == 0 || actor.ragdoll.active == 0) {
        return;
    }
    const PartNodeWeights w = GatherPartNodes(actor, part, limb, side, along, contactPoint);
    for (int i = 0; i < w.count; ++i) {
        RagdollNode& n = actor.ragdoll.nodes[w.index[i]];
        n.vel = ClampSpeed(n.vel + impulseOnActor * w.weight[i], kMaxRagdollNodeSpeed);
    }
}

void SolveRagdollSkeleton(const RagdollState& ragdoll, float alpha, StickSkeleton& out) {
    out = StickSkeleton{};
    if (ragdoll.active == 0) {
        return;
    }
    const float a = Clamp(alpha, 0.0f, 1.0f);
    auto P = [&](int id) -> Vec2 {
        const RagdollNode& n = ragdoll.nodes[id];
        return Lerp(n.prevPos, n.pos, a);
    };

    out.hip = P(RAGDOLL_HIP);
    out.hipL = P(RAGDOLL_LEG_ROOT_L);
    out.hipR = P(RAGDOLL_LEG_ROOT_R);
    out.neck = P(RAGDOLL_NECK);
    out.shoulder = P(RAGDOLL_SHOULDER);
    out.shoulderL = P(RAGDOLL_ARM_ROOT_L);
    out.shoulderR = P(RAGDOLL_ARM_ROOT_R);
    out.head = P(RAGDOLL_HEAD);
    out.elbowL = P(RAGDOLL_ELBOW_L);
    out.handL = P(RAGDOLL_HAND_L);
    out.elbowR = P(RAGDOLL_ELBOW_R);
    out.handR = P(RAGDOLL_HAND_R);
    out.kneeL = P(RAGDOLL_KNEE_L);
    out.footL = P(RAGDOLL_FOOT_L);
    out.kneeR = P(RAGDOLL_KNEE_R);
    out.footR = P(RAGDOLL_FOOT_R);
}

} // namespace sf
