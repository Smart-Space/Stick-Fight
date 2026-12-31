#include <algorithm>
#include <bit>
#include <cmath>

#include "sim/math.h"
#include "sim/sim.h"
#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"

namespace sf {

namespace {

inline bool NodeMayHitSolidTile(const TileMap& map, int tx0, int tx1, int ty0, int ty1) {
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

bool IsSolidTile(const World& w, int tx, int ty) {
    if (tx < 0 || tx >= w.map.width) {
        return true; // side walls
    }
    if (ty < 0) {
        return true; // bottom of the world is solid
    }
    if (ty >= w.map.height) {
        return false; // open sky
    }
    return w.map.solid[ty][tx] != 0 || w.map.oneWay[ty][tx] != 0;
}

void AddNode(StickBody& body, Vec2 center, float radius, BodyPart part, uint8_t limb = LIMB_NONE,
             int side = 0, float along = 0.0f) {
    if (body.count >= MAX_BODY_NODES) {
        return;
    }
    BodyNode& n = body.nodes[body.count++];
    n.center = center;
    n.radius = radius;
    n.part = static_cast<uint8_t>(part);
    n.limb = limb;
    n.side = static_cast<int8_t>(side);
    n.along = along;
}

// 手臂双摆接触信息：法向速度雅可比 j、广义逆质量与接触点旋转速度。
struct ArmContactInfo {
    Vec2 minvJ{};    // M^{-1} * j
    float effInv = 0.0f; // j^T M^{-1} j
    float rotNormal = 0.0f; // 肢体旋转造成的接触点法向速度
};

// 计算接触法向 n 下某手臂节点的双摆冲量响应参数（与 stickman.cpp 的双摆质量矩阵一致）。
ArmContactInfo ComputeArmContact(const Tuning& t, const StickPose& pose, int side, uint8_t limb,
                                 float along, Vec2 normal) {
    ArmContactInfo out{};
    if (limb != LIMB_ARM_UPPER && limb != LIMB_ARM_FORE) {
        return out;
    }
    const float armLen = std::max(4.0f, t.armLen);
    const float L = armLen * 0.5f;
    const float m = std::max(0.01f, t.armMass);
    const float m1 = m * 0.5f;
    const float m2 = m * 0.5f;
    const float a = pose.armUpperAngle[side];
    const float b = pose.armForeAngle[side];
    float sinA = 0.0f, cosA = 0.0f, sinB = 0.0f, cosB = 0.0f;
    CachedSinCos(a, sinA, cosA);
    CachedSinCos(b, sinB, cosB);
    const Vec2 tangA{-sinA, cosA};
    const Vec2 tangB{-sinB, cosB};

    float jA = 0.0f;
    float jB = 0.0f;
    if (limb == LIMB_ARM_UPPER) {
        jA = along * L * Dot(tangA, normal);
        out.rotNormal = jA * pose.armUpperVel[side];
    } else {
        jA = L * Dot(tangA, normal);
        jB = along * L * Dot(tangB, normal);
        out.rotNormal = jA * pose.armUpperVel[side] + jB * pose.armForeVel[side];
    }

    const float A = (m1 + m2) * L * L;
    const float C = m2 * L * L;
    float relSin = 0.0f, relCos = 0.0f;
    CachedSinCos(a - b, relSin, relCos);
    const float B = m2 * L * L * relCos;
    const float det = A * C - B * B;
    if (std::fabs(det) < 1e-6f) {
        return out;
    }
    out.minvJ = {(C * jA - B * jB) / det, (-B * jA + A * jB) / det};
    out.effInv = jA * out.minvJ.x + jB * out.minvJ.y;
    return out;
}

void AddArmImpulse(StickPose& pose, int side, const ArmContactInfo& info, float impulseAlongNormal) {
    pose.armUpperVel[side] =
        Clamp(pose.armUpperVel[side] + info.minvJ.x * impulseAlongNormal, -80.0f, 80.0f);
    pose.armForeVel[side] =
        Clamp(pose.armForeVel[side] + info.minvJ.y * impulseAlongNormal, -80.0f, 80.0f);
}

// 用双摆广义坐标修正把手臂节点沿接触法向推出 penetration（不移动角色根节点）。
void CorrectArmAngle(StickPose& pose, int side, const ArmContactInfo& info, float penetration) {
    if (info.effInv <= 1e-6f) {
        return;
    }
    const float lambda = penetration / info.effInv;
    const float da = Clamp(info.minvJ.x * lambda, -1.5f, 1.5f);
    const float db = Clamp(info.minvJ.y * lambda, -1.5f, 1.5f);
    pose.armUpperAngle[side] = WrapAngle(pose.armUpperAngle[side] + da);
    pose.armForeAngle[side] = WrapAngle(pose.armForeAngle[side] + db);
}

// Circle vs tile box contact. Returns true on overlap.
// 当圆心已经进入格子内部时，若提供上一安全位置 prevCenter（hasPrev=true），
// 优先从人物来向那一侧推出：强冲击把身体压过格子中线时，单纯取最近面会
// 把人物从墙的另一侧弹出（穿墙）；按来向选面可把人物推回墙内侧。
// 若上一位置本身已在格子里（姿态被弹簧压进墙角），再用 referenceCenter
// （通常取角色根节点上一安全位置）选朝向角色身体的一侧，避免从远侧弹出。
bool CircleTileContact(Vec2 center, float radius, int tx, int ty, Vec2& outNormal, float& outDepth,
                       Vec2 prevCenter = {}, bool hasPrev = false, Vec2 referenceCenter = {},
                       bool hasReference = false) {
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

    if (hasPrev) {
        // 只能从上一位置所在的那一侧（或相邻侧面）推出，取其中最近的一面。
        float bestDist = 1e30f;
        Vec2 chosenNormal{};
        float chosenDepth = 0.0f;
        bool chosen = false;
        if (prevCenter.x <= minX && dl < bestDist) {
            bestDist = dl;
            chosenNormal = {-1.0f, 0.0f};
            chosenDepth = radius + dl;
            chosen = true;
        }
        if (prevCenter.x >= maxX && dr < bestDist) {
            bestDist = dr;
            chosenNormal = {1.0f, 0.0f};
            chosenDepth = radius + dr;
            chosen = true;
        }
        if (prevCenter.y <= minY && db < bestDist) {
            bestDist = db;
            chosenNormal = {0.0f, -1.0f};
            chosenDepth = radius + db;
            chosen = true;
        }
        if (prevCenter.y >= maxY && dt < bestDist) {
            bestDist = dt;
            chosenNormal = {0.0f, 1.0f};
            chosenDepth = radius + dt;
            chosen = true;
        }
        if (chosen) {
            outNormal = chosenNormal;
            outDepth = chosenDepth;
            return true;
        }
        // 上一位置也已在格内：改为朝角色根节点所在的一侧推出。
        if (hasReference) {
            bestDist = 1e30f;
            chosen = false;
            if (referenceCenter.x <= minX && dl < bestDist) {
                bestDist = dl;
                chosenNormal = {-1.0f, 0.0f};
                chosenDepth = radius + dl;
                chosen = true;
            }
            if (referenceCenter.x >= maxX && dr < bestDist) {
                bestDist = dr;
                chosenNormal = {1.0f, 0.0f};
                chosenDepth = radius + dr;
                chosen = true;
            }
            if (referenceCenter.y <= minY && db < bestDist) {
                bestDist = db;
                chosenNormal = {0.0f, -1.0f};
                chosenDepth = radius + db;
                chosen = true;
            }
            if (referenceCenter.y >= maxY && dt < bestDist) {
                bestDist = dt;
                chosenNormal = {0.0f, 1.0f};
                chosenDepth = radius + dt;
                chosen = true;
            }
            if (chosen) {
                outNormal = chosenNormal;
                outDepth = chosenDepth;
                return true;
            }
        }
    }

    // Center is inside the tile: push out through the nearest face.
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

// Distributes a world impulse applied to an actor between root velocity and torso spring.
// `impulseOnActor` is the total impulse normalized by actor total mass (so COM velocity
// changes by impulseOnActor). The opposite impulse must be applied to the other entity.
void ApplyActorSplitImpulse(Actor& actor, Vec2 impulseOnActor, Vec2 contactPoint, uint8_t part,
                            const Tuning& t) {
    const float s = Clamp(t.torsoMassRatio, 0.05f, 0.8f);
    const float torsoShare = Clamp(t.torsoCollisionGain, 0.0f, 0.95f);
    const float limbShare = 0.12f;
    const float alpha = (part == BODY_TORSO || part == BODY_HEAD) ? torsoShare : limbShare;
    const float rootScale = (1.0f - alpha) / (1.0f - s);
    const float torsoScale = alpha / s;
    actor.vel += impulseOnActor * rootScale;
    ApplyTorsoImpulse(actor.pose, t, impulseOnActor * (torsoScale - rootScale), contactPoint);
}

void BuildRagdollStickBody(const World& world, const Actor& actor, StickBody& out) {
    out.count = 0;
    const RagdollState& r = actor.ragdoll;
    if (r.active == 0) {
        return;
    }
    const Tuning& t = world.tune;
    const float headR = std::max(1.5f, t.headRadius);
    const float torsoR = std::max(1.5f, t.torsoLen * 0.17f);
    const float limbR = std::max(1.2f, t.legLen * 0.085f);

    auto P = [&](int id) -> Vec2 { return r.nodes[id].pos; };
    const Vec2 head = P(RAGDOLL_HEAD);
    const Vec2 neck = P(RAGDOLL_NECK);
    const Vec2 hip = P(RAGDOLL_HIP);
    const Vec2 shoulderL = P(RAGDOLL_ARM_ROOT_L);
    const Vec2 shoulderR = P(RAGDOLL_ARM_ROOT_R);
    const Vec2 hipL = P(RAGDOLL_LEG_ROOT_L);
    const Vec2 hipR = P(RAGDOLL_LEG_ROOT_R);
    const Vec2 elbowL = P(RAGDOLL_ELBOW_L);
    const Vec2 handL = P(RAGDOLL_HAND_L);
    const Vec2 elbowR = P(RAGDOLL_ELBOW_R);
    const Vec2 handR = P(RAGDOLL_HAND_R);
    const Vec2 kneeL = P(RAGDOLL_KNEE_L);
    const Vec2 footL = P(RAGDOLL_FOOT_L);
    const Vec2 kneeR = P(RAGDOLL_KNEE_R);
    const Vec2 footR = P(RAGDOLL_FOOT_R);

    AddNode(out, head, headR, BODY_HEAD);
    for (int i = 0; i < 4; ++i) {
        const float k = static_cast<float>(i) / 3.0f;
        AddNode(out, Lerp(hip, neck, k), torsoR, BODY_TORSO, LIMB_NONE, 0, k);
    }

    AddNode(out, Lerp(shoulderL, elbowL, 0.55f), limbR, BODY_ARM, LIMB_ARM_UPPER, 0, 0.55f);
    AddNode(out, elbowL, limbR, BODY_ARM, LIMB_ARM_UPPER, 0, 1.0f);
    AddNode(out, Lerp(elbowL, handL, 0.55f), limbR, BODY_ARM, LIMB_ARM_FORE, 0, 0.55f);
    AddNode(out, handL, limbR, BODY_ARM, LIMB_ARM_FORE, 0, 1.0f);
    AddNode(out, Lerp(shoulderR, elbowR, 0.55f), limbR, BODY_ARM, LIMB_ARM_UPPER, 1, 0.55f);
    AddNode(out, elbowR, limbR, BODY_ARM, LIMB_ARM_UPPER, 1, 1.0f);
    AddNode(out, Lerp(elbowR, handR, 0.55f), limbR, BODY_ARM, LIMB_ARM_FORE, 1, 0.55f);
    AddNode(out, handR, limbR, BODY_ARM, LIMB_ARM_FORE, 1, 1.0f);

    AddNode(out, Lerp(hipL, kneeL, 0.55f), limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 0.55f);
    AddNode(out, kneeL, limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 1.0f);
    AddNode(out, Lerp(kneeL, footL, 0.55f), limbR, BODY_LEG, LIMB_LEG_SHIN, 0, 0.55f);
    AddNode(out, footL, limbR, BODY_LEG, LIMB_LEG_SHIN, 0, 1.0f);
    AddNode(out, Lerp(hipR, kneeR, 0.55f), limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 0.55f);
    AddNode(out, kneeR, limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 1.0f);
    AddNode(out, Lerp(kneeR, footR, 0.55f), limbR, BODY_LEG, LIMB_LEG_SHIN, 1, 0.55f);
    AddNode(out, footR, limbR, BODY_LEG, LIMB_LEG_SHIN, 1, 1.0f);
}

} // namespace

static void BuildAliveStickBodyNodes(const World& world, const Tuning& t, const Actor& actor,
                                     const StickSkeleton& skel, StickBody& out) {
    out.count = 0;
    const float headR = std::max(1.5f, t.headRadius);
    const float torsoR = std::max(1.5f, t.torsoLen * 0.17f);
    const float limbR = std::max(1.2f, t.legLen * 0.085f);

    // Head.
    AddNode(out, skel.head, headR, BODY_HEAD);

    // Torso: a chain of circles from hip to neck.
    for (int i = 0; i < 4; ++i) {
        const float k = static_cast<float>(i) / 3.0f;
        AddNode(out, Lerp(skel.hip, skel.neck, k), torsoR, BODY_TORSO);
    }

    // Arms: upper arm + forearm, ending at the hand (independent physics segments).
    AddNode(out, Lerp(skel.shoulderL, skel.elbowL, 0.55f), limbR, BODY_ARM, LIMB_ARM_UPPER, 0, 0.55f);
    AddNode(out, skel.elbowL, limbR, BODY_ARM, LIMB_ARM_UPPER, 0, 1.0f);
    AddNode(out, Lerp(skel.elbowL, skel.handL, 0.55f), limbR, BODY_ARM, LIMB_ARM_FORE, 0, 0.55f);
    AddNode(out, skel.handL, limbR, BODY_ARM, LIMB_ARM_FORE, 0, 1.0f);
    AddNode(out, Lerp(skel.shoulderR, skel.elbowR, 0.55f), limbR, BODY_ARM, LIMB_ARM_UPPER, 1, 0.55f);
    AddNode(out, skel.elbowR, limbR, BODY_ARM, LIMB_ARM_UPPER, 1, 1.0f);
    AddNode(out, Lerp(skel.elbowR, skel.handR, 0.55f), limbR, BODY_ARM, LIMB_ARM_FORE, 1, 0.55f);
    AddNode(out, skel.handR, limbR, BODY_ARM, LIMB_ARM_FORE, 1, 1.0f);

    // Legs: thigh + shin. Foot nodes rest on the pose foot point, but never above the
    // root foot line (pos.y - ACTOR_HALF_H + limbR) so air tuck does not shift ground contact.
    Vec2 ankleL{};
    Vec2 ankleR{};
    if (actor.pose.slopeWalkActive == 1 && actor.pose.groundNormal.y > 0.45f) {
        // 坡面步态：脚碰撞节点沿支撑面法向偏移一个半径，使圆与斜面刚好相切；
        // 若仍按竖直偏移会在斜面上产生恒定穿透，被碰撞不断沿法向顶起。
        const Vec2 n = actor.pose.groundNormal;
        ankleL = skel.footL + n * limbR;
        ankleR = skel.footR + n * limbR;
    } else {
        const float rootFootY = actor.pos.y - ACTOR_HALF_H;
        bool onGroundFootLine = false;
        if (std::fabs(actor.pose.bodyAngle) > 1e-4f &&
            (skel.footL.y < rootFootY || skel.footR.y < rootFootY)) {
            // 倾斜/回正时旋转后的脚可能低于贴地线。只要身下即将/已经接触地面
            // （留出单帧最大下落距离，避免下落末帧缓存的脚节点扎进地面把根节点顶高），
            // 脚碰撞点统一贴在根节点贴地线上，防止落地后被反复顶起。
            onGroundFootLine = HasGroundSupportAtX(world, actor.pos.x, rootFootY) ||
                               HasGroundSupportAtX(world, actor.pos.x, rootFootY - 12.0f);
        }
        const float footBaseL =
            onGroundFootLine ? rootFootY : std::min(skel.footL.y, rootFootY);
        const float footBaseR =
            onGroundFootLine ? rootFootY : std::min(skel.footR.y, rootFootY);
        ankleL = {skel.footL.x, footBaseL + limbR};
        ankleR = {skel.footR.x, footBaseR + limbR};
    }
    AddNode(out, Lerp(skel.hip, skel.kneeL, 0.55f), limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 0.55f);
    AddNode(out, skel.kneeL, limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 1.0f);
    AddNode(out, Lerp(skel.kneeL, ankleL, 0.55f), limbR, BODY_LEG, LIMB_LEG_SHIN, 0, 0.55f);
    AddNode(out, ankleL, limbR, BODY_LEG, LIMB_LEG_SHIN, 0, 1.0f);
    AddNode(out, Lerp(skel.hip, skel.kneeR, 0.55f), limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 0.55f);
    AddNode(out, skel.kneeR, limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 1.0f);
    AddNode(out, Lerp(skel.kneeR, ankleR, 0.55f), limbR, BODY_LEG, LIMB_LEG_SHIN, 1, 0.55f);
    AddNode(out, ankleR, limbR, BODY_LEG, LIMB_LEG_SHIN, 1, 1.0f);
}

void BuildStickBodyFromSkeleton(const World& world, const Actor& actor, const StickSkeleton& skel,
                                StickBody& out) {
    if (actor.dead != 0) {
        BuildRagdollStickBody(world, actor, out);
        return;
    }
    BuildAliveStickBodyNodes(world, world.tune, actor, skel, out);
}

void BuildStickBody(const World& world, const Actor& actor, Vec2 offset, StickBody& out) {
    if (actor.dead != 0) {
        BuildRagdollStickBody(world, actor, out);
        return;
    }

    const Tuning& t = world.tune;
    StickSkeleton skel{};
    SolveStickSkeletonOffset(t, actor.pose, offset, skel);
    BuildAliveStickBodyNodes(world, t, actor, skel, out);
}

namespace {

void RebuildBodyBounds(StickBodyCache& cache) {
    if (cache.body.count <= 0) {
        cache.minX = cache.maxX = cache.minY = cache.maxY = 0.0f;
        return;
    }
    const BodyNode& first = cache.body.nodes[0];
    cache.minX = first.center.x - first.radius;
    cache.maxX = first.center.x + first.radius;
    cache.minY = first.center.y - first.radius;
    cache.maxY = first.center.y + first.radius;
    for (int i = 1; i < cache.body.count; ++i) {
        const BodyNode& n = cache.body.nodes[i];
        cache.minX = std::min(cache.minX, n.center.x - n.radius);
        cache.maxX = std::max(cache.maxX, n.center.x + n.radius);
        cache.minY = std::min(cache.minY, n.center.y - n.radius);
        cache.maxY = std::max(cache.maxY, n.center.y + n.radius);
    }
}

} // namespace

static void RefreshStickBodyCacheWithOffset(const World& world, const Actor& actor, Vec2 bodyOffset,
                                            StickBodyCache& cache) {
    if (cache.valid && cache.builtDead != actor.dead) {
        cache.valid = false;
    }
    if (cache.valid) {
        if (actor.dead != 0) {
            // 布娃娃节点位置与 actor.pos 同步移动；位置没变则缓存仍有效。
            if (cache.builtPos.x == actor.pos.x && cache.builtPos.y == actor.pos.y) {
                return;
            }
            cache.valid = false;
        } else {
            const Vec2 delta = actor.pos - cache.builtPos;
            if (delta.x != 0.0f || delta.y != 0.0f) {
                for (int i = 0; i < cache.body.count; ++i) {
                    cache.body.nodes[i].center += delta;
                }
                cache.minX += delta.x;
                cache.maxX += delta.x;
                cache.minY += delta.y;
                cache.maxY += delta.y;
                cache.builtPos = actor.pos;
            }
            return;
        }
    }
    BuildStickBody(world, actor, bodyOffset, cache.body);
    RebuildBodyBounds(cache);
    cache.builtPos = actor.pos;
    cache.builtDead = actor.dead;
    cache.valid = true;
}

void RefreshStickBodyCache(const World& world, const Actor& actor, StickBodyCache& cache) {
    RefreshStickBodyCacheWithOffset(world, actor, actor.pos - actor.prevPos, cache);
}

void RefreshStickBodyCacheCurrentPose(const World& world, const Actor& actor,
                                      StickBodyCache& cache) {
    RefreshStickBodyCacheWithOffset(world, actor, Vec2{0.0f, 0.0f}, cache);
}

bool BodyTouchingSolidTiles(const World& world, const StickBody& body, float pad) {
    int platformIndices[MAX_MAP_ENTITIES];
    const int platformCount = GatherActiveEntityIndices(world.map, world.map.movingPlatformMask,
                                                        platformIndices);
    RotatingBoardCollisionFrame boardFrames[MAX_MAP_ENTITIES];
    const int boardCount = GatherRotatingBoardCollisionFrames(world.map, boardFrames);
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& n = body.nodes[i];
        const float r = n.radius + pad;
        const int tx0 = TileFloor((n.center.x - r));
        const int tx1 = TileFloor((n.center.x + r));
        const int ty0 = TileFloor((n.center.y - r));
        const int ty1 = TileFloor((n.center.y + r));
        if (NodeMayHitSolidTile(world.map, tx0, tx1, ty0, ty1)) {
        for (int ty = ty0; ty <= ty1; ++ty) {
            for (int tx = tx0; tx <= tx1; ++tx) {
                if (!IsSolidTile(world, tx, ty)) {
                    continue;
                }
                Vec2 normal{};
                float depth = 0.0f;
                if (CircleTileContact(n.center, r, tx, ty, normal, depth)) {
                    return true;
                }
            }
        }
        }
        // D10：移动平台同样视为可接触实体（用于跳跃蓄力起始条件）。
        for (int pi = 0; pi < platformCount; ++pi) {
            const MapEntity& entity = world.map.entities[platformIndices[pi]];
            if (n.center.x + r < entity.min.x || n.center.x - r > entity.max.x ||
                n.center.y + r < entity.min.y || n.center.y - r > entity.max.y) {
                continue;
            }
            Vec2 platformNormal{};
            float platformDepth = 0.0f;
            if (CircleAABBContact(n.center, r, entity.min, entity.max, platformNormal,
                                  platformDepth)) {
                return true;
            }
        }
        for (int bi = 0; bi < boardCount; ++bi) {
            const RotatingBoardCollisionFrame& frame = boardFrames[bi];
            if (n.center.x + r < frame.aabbMin.x || n.center.x - r > frame.aabbMax.x ||
                n.center.y + r < frame.aabbMin.y || n.center.y - r > frame.aabbMax.y) {
                continue;
            }
            Vec2 boardNormal{};
            float boardDepth = 0.0f;
            if (CircleRotatingBoardContactFrame(frame, n.center, r, Vec2{}, false, boardNormal,
                                                boardDepth)) {
                return true;
            }
        }
    }
    return false;
}

bool CollectActorSupportContactsBody(const World& world, const StickBody& body, float skin,
                                     float& outMinX, float& outMaxX) {
    bool found = false;
    float minX = 0.0f;
    float maxX = 0.0f;
    const float pad = std::max(0.0f, skin);
    float bodyMinX = 0.0f, bodyMaxX = 0.0f, bodyMinY = 0.0f, bodyMaxY = 0.0f;
    if (body.count > 0) {
        const BodyNode& first = body.nodes[0];
        bodyMinX = first.center.x - first.radius - pad;
        bodyMaxX = first.center.x + first.radius + pad;
        bodyMinY = first.center.y - first.radius - pad;
        bodyMaxY = first.center.y + first.radius + pad;
        for (int i = 1; i < body.count; ++i) {
            const BodyNode& n = body.nodes[i];
            bodyMinX = std::min(bodyMinX, n.center.x - n.radius - pad);
            bodyMaxX = std::max(bodyMaxX, n.center.x + n.radius + pad);
            bodyMinY = std::min(bodyMinY, n.center.y - n.radius - pad);
            bodyMaxY = std::max(bodyMaxY, n.center.y + n.radius + pad);
        }
    }
    int platformIndices[MAX_MAP_ENTITIES];
    const int platformCount = GatherActiveEntityIndices(world.map, world.map.movingPlatformMask,
                                                        platformIndices);
    RotatingBoardCollisionFrame boardFrames[MAX_MAP_ENTITIES];
    const int boardCount = GatherRotatingBoardCollisionFrames(world.map, boardFrames);
    int nearPlatforms[MAX_MAP_ENTITIES];
    int nearPlatformCount = 0;
    for (int pi = 0; pi < platformCount; ++pi) {
        const MapEntity& e = world.map.entities[platformIndices[pi]];
        if (bodyMaxX < e.min.x || bodyMinX > e.max.x || bodyMaxY < e.min.y ||
            bodyMinY > e.max.y) {
            continue;
        }
        nearPlatforms[nearPlatformCount++] = platformIndices[pi];
    }
    int nearBoards[MAX_MAP_ENTITIES];
    int nearBoardCount = 0;
    for (int bi = 0; bi < boardCount; ++bi) {
        const RotatingBoardCollisionFrame& f = boardFrames[bi];
        if (bodyMaxX < f.aabbMin.x || bodyMinX > f.aabbMax.x || bodyMaxY < f.aabbMin.y ||
            bodyMinY > f.aabbMax.y) {
            continue;
        }
        nearBoards[nearBoardCount++] = bi;
    }
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& n = body.nodes[i];
        // 手臂不能作为站立支撑（避免挂平台）；其他部位接触顶面均可支撑/恢复。
        if (n.part == BODY_ARM) {
            continue;
        }
        const float r = n.radius + pad;
        const int tx0 = TileFloor((n.center.x - r));
        const int tx1 = TileFloor((n.center.x + r));
        const int ty0 = TileFloor((n.center.y - r));
        const int ty1 = TileFloor((n.center.y + r));
        if (NodeMayHitSolidTile(world.map, tx0, tx1, ty0, ty1)) {
        for (int ty = ty0; ty <= ty1; ++ty) {
            for (int tx = tx0; tx <= tx1; ++tx) {
                if (!IsSolidTile(world, tx, ty)) {
                    continue;
                }
                Vec2 normal{};
                float depth = 0.0f;
                if (!CircleTileContact(n.center, r, tx, ty, normal, depth)) {
                    continue;
                }
                // 只有节点中心位于格子正上方并压在顶面时才算支撑；
                // 侧边/角点擦碰（中心在格子外或低于顶面）不算，避免空中擦边被误判为站立。
                const float tileMinX = static_cast<float>(tx * TILE_SIZE);
                const float tileMaxX = tileMinX + static_cast<float>(TILE_SIZE);
                const float tileMaxY = static_cast<float>((ty + 1) * TILE_SIZE);
                if (n.center.x < tileMinX || n.center.x > tileMaxX || n.center.y < tileMaxY) {
                    continue;
                }
                // 只有顶面法向朝上的接触提供支撑；侧面/底面接触不算。
                if (normal.y <= 0.45f) {
                    continue;
                }
                const float halfPatch = n.radius * 0.85f;
                const float cMin = std::max(n.center.x - halfPatch, tileMinX);
                const float cMax = std::min(n.center.x + halfPatch, tileMaxX);
                const float lo = (cMin <= cMax) ? cMin : n.center.x;
                const float hi = (cMin <= cMax) ? cMax : n.center.x;
                if (!found) {
                    found = true;
                    minX = lo;
                    maxX = hi;
                } else {
                    minX = std::min(minX, lo);
                    maxX = std::max(maxX, hi);
                }
            }
        }
        }
        // D10：移动平台顶面也同样提供站立支撑区间。
        for (int pi = 0; pi < nearPlatformCount; ++pi) {
            const MapEntity& entity = world.map.entities[nearPlatforms[pi]];
            if (n.center.x + r < entity.min.x || n.center.x - r > entity.max.x ||
                n.center.y + r < entity.min.y || n.center.y - r > entity.max.y) {
                continue;
            }
            Vec2 normal{};
            float depth = 0.0f;
            if (!CircleAABBContact(n.center, r, entity.min, entity.max, normal, depth)) {
                continue;
            }
            if (n.center.x < entity.min.x || n.center.x > entity.max.x ||
                n.center.y < entity.max.y) {
                continue;
            }
            if (normal.y <= 0.45f) {
                continue;
            }
            const float halfPatch = n.radius * 0.85f;
            const float cMin = std::max(n.center.x - halfPatch, entity.min.x);
            const float cMax = std::min(n.center.x + halfPatch, entity.max.x);
            const float lo = (cMin <= cMax) ? cMin : n.center.x;
            const float hi = (cMin <= cMax) ? cMax : n.center.x;
            if (!found) {
                found = true;
                minX = lo;
                maxX = hi;
            } else {
                minX = std::min(minX, lo);
                maxX = std::max(maxX, hi);
            }
        }
        // 旋转板表面也提供支撑（板身对角色是完整实体）。
        Vec2 boardNormal{};
        float boardDepth = 0.0f;
        bool boardFound = false;
        for (int bi = 0; bi < nearBoardCount; ++bi) {
            const RotatingBoardCollisionFrame& frame = boardFrames[nearBoards[bi]];
            if (n.center.x + r < frame.aabbMin.x || n.center.x - r > frame.aabbMax.x ||
                n.center.y + r < frame.aabbMin.y || n.center.y - r > frame.aabbMax.y) {
                continue;
            }
            Vec2 normal{};
            float depth = 0.0f;
            if (CircleRotatingBoardContactFrame(frame, n.center, r, Vec2{}, false, normal,
                                                depth) &&
                (!boardFound || depth > boardDepth)) {
                boardFound = true;
                boardDepth = depth;
                boardNormal = normal;
            }
        }
        if (boardFound && boardNormal.y > 0.45f) {
            const float halfPatch = n.radius * 0.85f;
            for (int bi = 0; bi < nearBoardCount; ++bi) {
                const MapEntity& entity = world.map.entities[boardFrames[nearBoards[bi]].index];
                const float cMin = std::max(n.center.x - halfPatch, entity.min.x);
                const float cMax = std::min(n.center.x + halfPatch, entity.max.x);
                const float lo = (cMin <= cMax) ? cMin : n.center.x;
                const float hi = (cMin <= cMax) ? cMax : n.center.x;
                if (!found) {
                    found = true;
                    minX = lo;
                    maxX = hi;
                } else {
                    minX = std::min(minX, lo);
                    maxX = std::max(maxX, hi);
                }
            }
        }
    }
    if (found) {
        outMinX = minX;
        outMaxX = maxX;
    }
    return found;
}

bool CollectActorSupportContacts(const World& world, const Actor& actor, Vec2 offset, float skin,
                                 float& outMinX, float& outMaxX) {
    if (actor.active == 0) {
        return false;
    }
    StickBody body;
    BuildStickBody(world, actor, offset, body);
    return CollectActorSupportContactsBody(world, body, skin, outMinX, outMaxX);
}

bool HasGroundSupportAtX(const World& world, float x, float surfaceY) {
    if (!std::isfinite(x) || !std::isfinite(surfaceY)) {
        return false;
    }
    const int tx = TileFloor(x);
    if (tx < 0 || tx >= world.map.width) {
        return false;
    }
    // 探测脚底表面附近的格子；只接受顶面高度与 surfaceY 相差 6 以内的地面。
    // 脚底表面通常略高于格顶（脚节点半径、落地压缩），所以不能只看 surfaceY 所在的那一行：
    // 例如 surfaceY = 格顶 + 0.6 时所在行已经是上方空格，必须同时检查下面一行。
    const int tyLo = TileFloor((surfaceY - 6.0f));
    const int tyHi = TileFloor((surfaceY + 0.5f));
    for (int ty = tyLo; ty <= tyHi; ++ty) {
        if (ty < 0 || ty >= world.map.height) {
            continue;
        }
        if (world.map.solid[ty][tx] == 0 && world.map.oneWay[ty][tx] == 0) {
            continue;
        }
        const float tileTop = static_cast<float>((ty + 1) * TILE_SIZE);
        if (std::fabs(tileTop - surfaceY) <= 6.0f) {
            return true;
        }
    }
    // D10：移动平台顶面同样是实地。
    uint32_t platformMask = world.map.movingPlatformMask;
    while (platformMask != 0u) {
        const int ei = std::countr_zero(platformMask);
        platformMask &= platformMask - 1u;
        const MapEntity& entity = world.map.entities[ei];
        if (entity.active == 0) {
            continue;
        }
        if (x >= entity.min.x && x <= entity.max.x &&
            std::fabs(entity.max.y - surfaceY) <= 6.0f) {
            return true;
        }
    }
    // 旋转板：把探测点变换到板局部坐标，贴近任意朝上的面时视为实地。
    uint32_t boardMask = world.map.rotatingBoardMask;
    while (boardMask != 0u) {
        const int ei = std::countr_zero(boardMask);
        boardMask &= boardMask - 1u;
        const MapEntity& entity = world.map.entities[ei];
        if (entity.active == 0) {
            continue;
        }
        // 贴合判定在板的局部坐标中按 L∞ 留出 6px，旋转后世界 AABB 最多外扩 6*sqrt(2)。
        constexpr float kBoardSupportPad = 6.0f * 1.4142136f;
        if (x < entity.min.x - kBoardSupportPad || x > entity.max.x + kBoardSupportPad ||
            surfaceY < entity.min.y - kBoardSupportPad ||
            surfaceY > entity.max.y + kBoardSupportPad) {
            continue;
        }
        const RotatingBoardCollisionFrame& frame = world.map.rotatingBoardFrames[ei];
        const Vec2 rel = Vec2{x, surfaceY} - frame.center;
        const float localX = Dot(rel, frame.axisX);
        const float localY = Dot(rel, frame.axisY);
        const float hx = frame.hx;
        const float hy = frame.hy;
        // 板是实体：正面/背面/侧面只要法向朝上且探测点贴近该面，都算实地。
        const float distX = hx - std::fabs(localX);
        const float distY = hy - std::fabs(localY);
        if (std::fabs(localX) <= hx + 6.0f && std::fabs(distY) <= 6.0f) {
            const Vec2 normal = frame.axisY * (localY >= 0.0f ? 1.0f : -1.0f);
            if (normal.y > 0.45f) {
                return true;
            }
        }
        if (std::fabs(localY) <= hy + 6.0f && std::fabs(distX) <= 6.0f) {
            const Vec2 normal = frame.axisX * (localX >= 0.0f ? 1.0f : -1.0f);
            if (normal.y > 0.45f) {
                return true;
            }
        }
    }
    return false;
}

bool NearRotatingBoardSurface(const World& world, float x, float surfaceY, float margin) {
    if (!std::isfinite(x) || !std::isfinite(surfaceY)) {
        return false;
    }
    uint32_t boardMask = world.map.rotatingBoardMask;
    while (boardMask != 0u) {
        const int ei = std::countr_zero(boardMask);
        boardMask &= boardMask - 1u;
        const MapEntity& entity = world.map.entities[ei];
        if (entity.active == 0) {
            continue;
        }
        if (x < entity.min.x - margin || x > entity.max.x + margin ||
            surfaceY < entity.min.y - margin || surfaceY > entity.max.y + margin) {
            continue;
        }
        return true;
    }
    return false;
}

bool ProbeGroundSurface(const World& world, float x, float surfaceY, GroundSurface& out,
                        float tolerance) {
    out.valid = false;
    if (!std::isfinite(x) || !std::isfinite(surfaceY) || tolerance <= 0.0f) {
        return false;
    }
    const float tol = tolerance;
    float bestDist = tol;
    auto Consider = [&](Vec2 normal, Vec2 point, float absDist) {
        if (normal.y <= 0.45f || absDist > tol) {
            return;
        }
        if (!out.valid || absDist < bestDist) {
            out.valid = true;
            out.normal = normal;
            out.point = point;
            bestDist = absDist;
        }
    };

    // 实体格/单向平台顶面（只处理水平顶面，不生成内部墙缝）。
    const int tx = TileFloor(x);
    if (tx >= 0 && tx < world.map.width) {
        const int tyLo = TileFloor(surfaceY - tol);
        const int tyHi = TileFloor(surfaceY + tol);
        for (int ty = std::max(0, tyLo); ty <= std::min(world.map.height - 1, tyHi); ++ty) {
            if (world.map.solid[ty][tx] == 0 && world.map.oneWay[ty][tx] == 0) {
                continue;
            }
            // 上方同为实体的格顶面是墙柱内部接缝，不可站立。
            if (world.map.solid[ty][tx] != 0 && ty + 1 < world.map.height &&
                world.map.solid[ty + 1][tx] != 0) {
                continue;
            }
            const float tileTop = static_cast<float>((ty + 1) * TILE_SIZE);
            Consider(Vec2{0.0f, 1.0f}, Vec2{x, tileTop}, std::fabs(tileTop - surfaceY));
        }
    }

    // 移动平台顶面。
    uint32_t platformMask = world.map.movingPlatformMask;
    while (platformMask != 0u) {
        const int ei = std::countr_zero(platformMask);
        platformMask &= platformMask - 1u;
        const MapEntity& entity = world.map.entities[ei];
        if (entity.active == 0) {
            continue;
        }
        if (x < entity.min.x || x > entity.max.x) {
            continue;
        }
        Consider(Vec2{0.0f, 1.0f}, Vec2{x, entity.max.y}, std::fabs(entity.max.y - surfaceY));
    }

    // 旋转板：尝试四个面中朝上且探测点在面内的那个面，平面点取探测点在该面上的投影。
    uint32_t boardMask = world.map.rotatingBoardMask;
    while (boardMask != 0u) {
        const int ei = std::countr_zero(boardMask);
        boardMask &= boardMask - 1u;
        const MapEntity& entity = world.map.entities[ei];
        if (entity.active == 0) {
            continue;
        }
        if (x < entity.min.x - tol || x > entity.max.x + tol ||
            surfaceY < entity.min.y - tol || surfaceY > entity.max.y + tol) {
            continue;
        }
        const RotatingBoardCollisionFrame& f = world.map.rotatingBoardFrames[ei];
        const Vec2 rel = Vec2{x, surfaceY} - f.center;
        const float lx = Dot(rel, f.axisX);
        const float ly = Dot(rel, f.axisY);
        // +Y / -Y 面
        if (std::fabs(lx) <= f.hx) {
            if (ly - f.hy <= tol && ly - f.hy >= -tol) {
                const Vec2 p = f.center + f.axisY * f.hy + f.axisX * lx;
                Consider(f.axisY, p, std::fabs(ly - f.hy));
            }
            if (-ly - f.hy <= tol && -ly - f.hy >= -tol) {
                const Vec2 p = f.center - f.axisY * f.hy + f.axisX * lx;
                Consider(f.axisY * -1.0f, p, std::fabs(ly + f.hy));
            }
        }
        // +X / -X 面
        if (std::fabs(ly) <= f.hy) {
            if (lx - f.hx <= tol && lx - f.hx >= -tol) {
                const Vec2 p = f.center + f.axisX * f.hx + f.axisY * ly;
                Consider(f.axisX, p, std::fabs(lx - f.hx));
            }
            if (-lx - f.hx <= tol && -lx - f.hx >= -tol) {
                const Vec2 p = f.center - f.axisX * f.hx + f.axisY * ly;
                Consider(f.axisX * -1.0f, p, std::fabs(lx + f.hx));
            }
        }
    }
    return out.valid;
}

bool BodyTouchingBody(const StickBody& a, const StickBody& b, float pad) {
    for (int i = 0; i < a.count; ++i) {
        for (int j = 0; j < b.count; ++j) {
            const Vec2 d = b.nodes[j].center - a.nodes[i].center;
            const float r = a.nodes[i].radius + b.nodes[j].radius + pad;
            if (LengthSq(d) < r * r) {
                return true;
            }
        }
    }
    return false;
}

// 活人身体与地形的解算核心。poseAnchor 是当前 actor.pose 对应的根节点锚点：
// 身体节点 = pose + (actor.pos - poseAnchor)。常规移动阶段 pose 仍在上一位置，
// 锚点为 actor.prevPos；StepStickPose 之后的即时位置修正阶段 pose 与当前位置同步，
// 锚点取修正开始时的 actor.pos。每次推离后 actor.pos 变化，缓存节点会整体跟随。
static BodyTileResult ResolveAliveBodyTilesInternal(World& world, Actor& actor, Vec2 poseAnchor,
                                                    StickBodyCache& cache,
                                                    bool useRootAsPrev = false) {
    BodyTileResult result{};
    int platformIndices[MAX_MAP_ENTITIES];
    const int platformCount = GatherActiveEntityIndices(world.map, world.map.movingPlatformMask,
                                                        platformIndices);
    RotatingBoardCollisionFrame boardFrames[MAX_MAP_ENTITIES];
    const int boardCount = GatherRotatingBoardCollisionFrames(world.map, boardFrames);
    for (int iter = 0; iter < 8; ++iter) {
        RefreshStickBodyCacheWithOffset(world, actor, actor.pos - poseAnchor, cache);
        const StickBody& body = cache.body;
        int nearPlatforms[MAX_MAP_ENTITIES];
        int nearPlatformCount = 0;
        for (int pi = 0; pi < platformCount; ++pi) {
            const MapEntity& entity = world.map.entities[platformIndices[pi]];
            if (cache.maxX < entity.min.x || cache.minX > entity.max.x ||
                cache.maxY < entity.min.y || cache.minY > entity.max.y) {
                continue;
            }
            nearPlatforms[nearPlatformCount++] = platformIndices[pi];
        }
        int nearBoards[MAX_MAP_ENTITIES];
        int nearBoardCount = 0;
        for (int bi = 0; bi < boardCount; ++bi) {
            const RotatingBoardCollisionFrame& frame = boardFrames[bi];
            if (cache.maxX < frame.aabbMin.x || cache.minX > frame.aabbMax.x ||
                cache.maxY < frame.aabbMin.y || cache.minY > frame.aabbMax.y) {
                continue;
            }
            nearBoards[nearBoardCount++] = bi;
        }
        // 身体整体 AABB 宽相：附近既无实体格子/单向平台，也无移动平台/旋转板时，
        // 本轮不可能有任何接触，直接结束（空中角色/开阔处常见）。
        bool nearTiles = false;
        const int bodyTx0 = TileFloor(cache.minX);
        const int bodyTx1 = TileFloor(cache.maxX);
        const int bodyTy0 = TileFloor(cache.minY);
        const int bodyTy1 = TileFloor(cache.maxY);
        if (bodyTx0 < 0 || bodyTx1 >= world.map.width || bodyTy0 < 0) {
            nearTiles = true;
        } else if (bodyTy0 < world.map.height) {
            const int hiTy = std::min(bodyTy1, world.map.height - 1);
            const int rowCount = hiTy - bodyTy0 + 1;
            const uint32_t rowMask =
                (rowCount >= 32) ? 0xFFFFFFFFu : (((1u << rowCount) - 1u) << bodyTy0);
            for (int tx = bodyTx0; tx <= bodyTx1; ++tx) {
                if (((world.map.solidRowsByColumn[tx] | world.map.oneWayRowsByColumn[tx]) &
                     rowMask) != 0u) {
                    nearTiles = true;
                    break;
                }
            }
        }
        if (!nearTiles && nearPlatformCount == 0 && nearBoardCount == 0) {
            result.settled = (iter == 0);
            result.clean = true;
            break;
        }
        const Vec2 poseDelta = actor.pos - poseAnchor;

        // 一次收集身体包围盒内的实体格子（按 ty/tx 升序），节点循环中直接测试候选，
        // 避免每个节点重复 floor 与列位图扫描；顺序与原逐格遍历一致，保证最深层平局选择不变。
        struct SolidTileRef {
            int tx;
            int ty;
        };
        SolidTileRef solidTiles[64];
        int solidTileCount = 0;
        bool useSolidTileList = false;
        if (nearTiles) {
            const int btx0 = TileFloor(cache.minX - 2.0f);
            const int btx1 = TileFloor(cache.maxX + 2.0f);
            const int bty0 = TileFloor(cache.minY - 2.0f);
            const int bty1 = TileFloor(cache.maxY + 2.0f);
            if (btx0 >= 0 && btx1 < world.map.width && bty0 >= 0) {
                useSolidTileList = true;
                if (bty0 < world.map.height) {
                    const int hiTy = std::min(bty1, world.map.height - 1);
                    const int colCount = btx1 - btx0 + 1;
                    const uint64_t colRange =
                        (colCount >= 64)
                            ? 0xFFFFFFFFFFFFFFFFull
                            : (((1ull << static_cast<unsigned>(colCount)) - 1ull)
                               << static_cast<unsigned>(btx0));
                    for (int ty = bty0; ty <= hiTy && useSolidTileList; ++ty) {
                        uint64_t colMask = (world.map.solidColsByRow[ty] |
                                            world.map.oneWayColsByRow[ty]) & colRange;
                        while (colMask != 0ull) {
                            const int tx = static_cast<int>(std::countr_zero(colMask));
                            colMask &= colMask - 1ull;
                            if (solidTileCount >= 64) {
                                useSolidTileList = false;
                                break;
                            }
                            solidTiles[solidTileCount++] = {tx, ty};
                        }
                    }
                }
            }
        }

        bool found = false;
        float bestDepth = 0.0f;
        Vec2 bestNormal{};
        Vec2 bestCenter{};
        uint8_t bestPart = BODY_TORSO;
        uint8_t bestLimb = LIMB_NONE;
        int bestSide = 0;
        float bestAlong = 0.0f;
        float bestMinX = 0.0f;
        float bestMaxX = 0.0f;
        for (int i = 0; i < body.count; ++i) {
            const BodyNode& n = body.nodes[i];
            const float r = n.radius;
            if (nearTiles) {
                const Vec2 prevCenter = useRootAsPrev ? poseAnchor : n.center - poseDelta;
                if (useSolidTileList) {
                    const int tx0 = TileFloor((n.center.x - r));
                    const int tx1 = TileFloor((n.center.x + r));
                    const int ty0 = TileFloor((n.center.y - r));
                    const int ty1 = TileFloor((n.center.y + r));
                    for (int ti = 0; ti < solidTileCount; ++ti) {
                        const int tx = solidTiles[ti].tx;
                        const int ty = solidTiles[ti].ty;
                        if (tx < tx0 || tx > tx1 || ty < ty0 || ty > ty1) {
                            continue;
                        }
                        Vec2 normal{};
                        float depth = 0.0f;
                        if (!CircleTileContact(n.center, r, tx, ty, normal, depth, prevCenter,
                                               true, actor.prevPos, true)) {
                            continue;
                        }
                        // 平台/实体对任何身体节点都不可穿透。
                        if (!found || depth > bestDepth) {
                            found = true;
                            bestDepth = depth;
                            bestNormal = normal;
                            bestCenter = n.center;
                            bestPart = n.part;
                            bestLimb = n.limb;
                            bestSide = n.side;
                            bestAlong = n.along;
                            bestMinX = static_cast<float>(tx * TILE_SIZE);
                            bestMaxX = bestMinX + static_cast<float>(TILE_SIZE);
                        }
                    }
                } else {
                    const int tx0 = TileFloor((n.center.x - r));
                    const int tx1 = TileFloor((n.center.x + r));
                    const int ty0 = TileFloor((n.center.y - r));
                    const int ty1 = TileFloor((n.center.y + r));
                    if (NodeMayHitSolidTile(world.map, tx0, tx1, ty0, ty1)) {
                        for (int ty = ty0; ty <= ty1; ++ty) {
                            for (int tx = tx0; tx <= tx1; ++tx) {
                                if (!IsSolidTile(world, tx, ty)) {
                                    continue;
                                }
                                Vec2 normal{};
                                float depth = 0.0f;
                                if (!CircleTileContact(n.center, r, tx, ty, normal, depth,
                                                       prevCenter, true, actor.prevPos, true)) {
                                    continue;
                                }
                                // 平台/实体对任何身体节点都不可穿透。
                                if (!found || depth > bestDepth) {
                                    found = true;
                                    bestDepth = depth;
                                    bestNormal = normal;
                                    bestCenter = n.center;
                                    bestPart = n.part;
                                    bestLimb = n.limb;
                                    bestSide = n.side;
                                    bestAlong = n.along;
                                    bestMinX = static_cast<float>(tx * TILE_SIZE);
                                    bestMaxX = bestMinX + static_cast<float>(TILE_SIZE);
                                }
                            }
                        }
                    }
                }
            }
            // D10：移动平台按完整实体 AABB 与身体节点碰撞。
            for (int pi = 0; pi < nearPlatformCount; ++pi) {
                const MapEntity& entity = world.map.entities[nearPlatforms[pi]];
                if (n.center.x + r < entity.min.x || n.center.x - r > entity.max.x ||
                    n.center.y + r < entity.min.y || n.center.y - r > entity.max.y) {
                    continue;
                }
                Vec2 entityNormal{};
                float entityDepth = 0.0f;
                if (!CircleAABBContact(n.center, r, entity.min, entity.max, entityNormal,
                                       entityDepth)) {
                    continue;
                }
                if (!found || entityDepth > bestDepth) {
                    found = true;
                    bestDepth = entityDepth;
                    bestNormal = entityNormal;
                    bestCenter = n.center;
                    bestPart = n.part;
                    bestLimb = n.limb;
                    bestSide = n.side;
                    bestAlong = n.along;
                    bestMinX = entity.min.x;
                    bestMaxX = entity.max.x;
                }
            }
            // 旋转板：对角色按完整实体处理，不可穿过。
            for (int bi = 0; bi < nearBoardCount; ++bi) {
                const RotatingBoardCollisionFrame& frame = boardFrames[nearBoards[bi]];
                if (n.center.x + r < frame.aabbMin.x || n.center.x - r > frame.aabbMax.x ||
                    n.center.y + r < frame.aabbMin.y || n.center.y - r > frame.aabbMax.y) {
                    continue;
                }
                Vec2 boardNormal{};
                float boardDepth = 0.0f;
                if (!CircleRotatingBoardContactFrame(frame, n.center, r, actor.vel * DT, false,
                                                     boardNormal, boardDepth)) {
                    continue;
                }
                if (!found || boardDepth > bestDepth) {
                    found = true;
                    bestDepth = boardDepth;
                    bestNormal = boardNormal;
                    bestCenter = n.center;
                    bestPart = n.part;
                    bestLimb = n.limb;
                    bestSide = n.side;
                    bestAlong = n.along;
                    bestMinX = frame.aabbMin.x;
                    bestMaxX = frame.aabbMax.x;
                }
            }
        }
        if (!found) {
            // 本轮已无穿透：记录首轮是否干净以及迭代是否已完全解算。
            result.settled = (iter == 0);
            result.clean = true;
            break;
        }
        const float impactVn = Dot(actor.vel, bestNormal);

        // 躯干/头部撞击平台等实体：把反作用冲量转入躯干弹簧与倾斜摆动。
        if (bestPart == BODY_TORSO || bestPart == BODY_HEAD) {
            const float vn = Dot(actor.vel, bestNormal);
            if (vn < 0.0f) {
                const float gain = Clamp(world.tune.torsoCollisionGain, 0.0f, 1.0f);
                ApplyTorsoImpulse(actor.pose, world.tune, bestNormal * (-vn * gain), bestCenter);
            }
        }
        // 手臂撞击实体：用动量定理/双摆广义冲量把反作用转成上臂/小臂角速度反弹，
        // 并用双摆广义坐标做位置修正（手臂被实体顶弯/推开，外力可直接压过基础姿态）。
        if (bestPart == BODY_ARM && (bestLimb == LIMB_ARM_UPPER || bestLimb == LIMB_ARM_FORE)) {
            const Tuning& t = world.tune;
            const ArmContactInfo info =
                ComputeArmContact(t, actor.pose, bestSide, bestLimb, bestAlong, bestNormal);
            const bool topSupport = (bestNormal.y > 0.45f);
            bool corrected = false;
            if (info.effInv > 1e-6f) {
                // 侧面/底面也优先用手臂角度修正消除穿透；只折手不推根节点，
                // 避免在窄墙边持续朝墙瞄准时每帧把整个人反向挤开（粘滞漂移）。
                CorrectArmAngle(actor.pose, bestSide, info, bestDepth);
                cache.valid = false;
                if (info.rotNormal < 0.0f) {
                    const float restitution = Clamp(t.limbRestitution, 0.0f, 1.0f);
                    const float impulse = -(1.0f + restitution) * info.rotNormal / info.effInv;
                    AddArmImpulse(actor.pose, bestSide, info, impulse);
                }
                corrected = true;
            }
            if (topSupport) {
                // 手臂搭在平台顶面：顶弯手臂、不置地、不清零竖直速度；
                // 同时向最近的平台边缘滑动，模拟人体从平台边缘滑落（不能被手臂挂住）。
                if (actor.onGround == 0) {
                    const float dLeft = std::max(0.0f, bestCenter.x - bestMinX);
                    const float dRight = std::max(0.0f, bestMaxX - bestCenter.x);
                    const float slideDir = (dLeft <= dRight) ? -1.0f : 1.0f;
                    actor.pos.x += slideDir * 45.0f * DT * MotionScale(t);
                }
                if (corrected) {
                    // 手臂角度修正已负责消除穿透，根节点保持自由下落/滑动。
                    continue;
                }
                // 极端径向卡住无法旋转修正时，退回根节点推出，保证绝不穿过平台。
            }
        }
        // 腿部撞击墙壁/天花板等非地面实体：脚获得冲量反弹/滑动（落地脚也响应外力），
        // 腿角度由脚位置 IK 自然被压弯/甩动。
        if (bestPart == BODY_LEG && (bestNormal.y < -0.45f || std::fabs(bestNormal.x) > 0.45f)) {
            const Tuning& t = world.tune;
            const float restitution = Clamp(t.limbRestitution, 0.0f, 1.0f);
            Vec2& foot = (bestSide == 0) ? actor.pose.footL : actor.pose.footR;
            Vec2& footVel = (bestSide == 0) ? actor.pose.footVelL : actor.pose.footVelR;
            foot += bestNormal * (bestDepth * 0.35f);
            cache.valid = false;
            const float vn = Dot(footVel, bestNormal);
            if (vn < 0.0f) {
                footVel -= bestNormal * ((1.0f + restitution) * vn);
            }
            // 根节点撞入实体的速度也通过腿部接触传给脚，使腿被实体顶开。
            const float avn = Dot(actor.vel, bestNormal);
            if (avn < 0.0f) {
                footVel -= bestNormal * (avn * 0.6f);
            }
        }

        // 手臂撞击实体已由角度修正负责消除穿透，只有无法旋转修正时才推根节点；
        // 否则贴墙持续朝墙瞄准时每帧都会把整个身体反向挤开，出现粘滞漂移。
        float rootPush = 1.0f;
        if (bestPart == BODY_ARM && bestNormal.y <= 0.45f) {
            const Tuning& t = world.tune;
            const ArmContactInfo info =
                ComputeArmContact(t, actor.pose, bestSide, bestLimb, bestAlong, bestNormal);
            rootPush = (info.effInv > 1e-6f) ? 0.0f : 1.0f;
        }
        actor.pos += bestNormal * (bestDepth * rootPush);

        // 空中翻滚中的身体撞击实体（墙面/侧面/天花板）：接触点相对髋部的力矩改变全身翻滚角速度。
        // 落在水平顶面（支撑法向朝上）不给全身翻滚加旋，否则落地单脚/偏心接触会让
        // 身体倾斜、支撑区缩小并被误判为倾覆，表现为落地左右晃荡滑动。
        if (bestPart != BODY_ARM && bestNormal.y <= 0.45f && actor.pose.bodyTipping == 0 &&
            actor.pose.groundedLast == 0 && impactVn < -60.0f) {
            const Tuning& t = world.tune;
            const float gain = Clamp(t.bodyCollisionSpin, 0.0f, 2.0f);
            if (gain > 0.0f) {
                const Vec2 hipWorld = actor.pose.hip + (actor.pos - actor.prevPos);
                const Vec2 lever = bestCenter - hipWorld;
                const Vec2 dv = bestNormal * (-impactVn);
                const float height = std::max(12.0f, std::max(4.0f, t.legLen) + std::max(4.0f, t.torsoLen));
                const float k2 = std::max(64.0f, height * height * 0.32f);
                const float torqueImpulse = lever.y * dv.x - lever.x * dv.y;
                actor.pose.bodyAngVel = Clamp(actor.pose.bodyAngVel + torqueImpulse * gain / k2, -10.0f, 10.0f);
            }
        }

        if (bestNormal.y > 0.45f) {
            result.grounded = true;
            // 沿接触法向消去压入地面的速度分量（水平地面时与清零 vel.y 等价；
            // 斜面时只去掉法向分量，保留沿坡切向速度，避免下坡每帧被清零发粘）。
            const float vn = Dot(actor.vel, bestNormal);
            if (vn < 0.0f) {
                const float impact = -vn;
                if (impact > result.landImpact) {
                    result.landImpact = impact;
                }
                actor.vel -= bestNormal * vn;
            }
        } else if (bestNormal.y < -0.45f) {
            if (actor.vel.y > 0.0f) {
                actor.vel.y = 0.0f;
            }
        } else {
            const float vn = Dot(actor.vel, bestNormal);
            if (vn < 0.0f) {
                actor.vel -= bestNormal * vn;
            }
        }
    }
    return result;
}

BodyTileResult ResolveActorBodyTilesWithCache(World& world, Actor& actor, StickBodyCache& cache) {
    BodyTileResult result{};
    if (actor.active == 0) {
        result.settled = true;
        return result;
    }
    if (actor.dead != 0) {
        ResolveRagdollTiles(world, actor);
        cache.valid = false;
        result.grounded = (actor.onGround != 0);
        return result;
    }
    return ResolveAliveBodyTilesInternal(world, actor, actor.prevPos, cache);
}

BodyTileResult ResolveActorBodyTiles(World& world, Actor& actor) {
    StickBodyCache cache;
    cache.valid = false;
    return ResolveActorBodyTilesWithCache(world, actor, cache);
}

// StepStickPose 之后姿态已经是当前世界坐标：把被躯干弹簧/四肢甩进地形的
// 活人身体推回可行走区域，并同步平移姿态（不能只改 actor.pos，否则下一 tick
// 的 pose 与根节点会错位，且嵌入格内的节点会被按“最近面”从墙另一侧弹出）。
Vec2 ResolveActorBodyTilesCurrentPose(World& world, Actor& actor) {
    if (actor.active == 0 || actor.dead != 0) {
        return {};
    }
    const Vec2 startPos = actor.pos;
    StickBodyCache cache;
    cache.valid = false;
    const BodyTileResult result =
        ResolveAliveBodyTilesInternal(world, actor, startPos, cache, true);
    if (result.grounded) {
        actor.onGround = 1;
    }
    if (result.landImpact > actor.landingImpact) {
        actor.landingImpact = result.landImpact;
    }
    const Vec2 applied = actor.pos - startPos;
    if (applied.x != 0.0f || applied.y != 0.0f) {
        actor.pose.hip += applied;
        actor.pose.footL += applied;
        actor.pose.footR += applied;
        actor.pose.stepFrom += applied;
        actor.pose.stepTarget += applied;
        actor.weaponPose.grip += applied;
    }
    return applied;
}

Vec2 TranslateActorWithBodyCache(World& world, Actor& actor, StickBodyCache& cache, Vec2 delta) {
    if (actor.active == 0 || actor.dead != 0) {
        return {};
    }
    const float maxComp = std::max(std::fabs(delta.x), std::fabs(delta.y));
    if (maxComp <= 1e-6f) {
        return {};
    }
    RefreshStickBodyCache(world, actor, cache);
    constexpr float kMaxStep = 4.0f;
    const int steps = std::max(1, CeilToInt(maxComp / kMaxStep));
    const Vec2 step = delta / static_cast<float>(steps);
    const Vec2 startPos = actor.pos;
    int platformIndices[MAX_MAP_ENTITIES];
    const int platformCount = GatherActiveEntityIndices(world.map, world.map.movingPlatformMask,
                                                        platformIndices);
    RotatingBoardCollisionFrame boardFrames[MAX_MAP_ENTITIES];
    const int boardCount = GatherRotatingBoardCollisionFrames(world.map, boardFrames);

    auto shiftBody = [&](Vec2 d) {
        for (int i = 0; i < cache.body.count; ++i) {
            cache.body.nodes[i].center += d;
        }
        cache.minX += d.x;
        cache.maxX += d.x;
        cache.minY += d.y;
        cache.maxY += d.y;
        cache.builtPos += d;
    };

    for (int si = 0; si < steps; ++si) {
        const Vec2 subStartPos = actor.pos;
        shiftBody(step);
        actor.pos += step;
        for (int iter = 0; iter < 8; ++iter) {
            bool found = false;
            float bestDepth = 0.0f;
            Vec2 bestNormal{};
            for (int i = 0; i < cache.body.count; ++i) {
                const BodyNode& n = cache.body.nodes[i];
                const float r = n.radius;
                const int tx0 = TileFloor((n.center.x - r));
                const int tx1 = TileFloor((n.center.x + r));
                const int ty0 = TileFloor((n.center.y - r));
                const int ty1 = TileFloor((n.center.y + r));
                if (NodeMayHitSolidTile(world.map, tx0, tx1, ty0, ty1)) {
                for (int ty = ty0; ty <= ty1; ++ty) {
                    for (int tx = tx0; tx <= tx1; ++tx) {
                        if (!IsSolidTile(world, tx, ty)) {
                            continue;
                        }
                        Vec2 normal{};
                        float depth = 0.0f;
                        const Vec2 prevCenter = n.center - (actor.pos - subStartPos);
                        if (!CircleTileContact(n.center, r, tx, ty, normal, depth, prevCenter,
                                               true, subStartPos, true)) {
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
                for (int pi = 0; pi < platformCount; ++pi) {
                    const MapEntity& entity = world.map.entities[platformIndices[pi]];
                    if (n.center.x + r < entity.min.x || n.center.x - r > entity.max.x ||
                        n.center.y + r < entity.min.y || n.center.y - r > entity.max.y) {
                        continue;
                    }
                    Vec2 platformNormal{};
                    float platformDepth = 0.0f;
                    if (!CircleAABBContact(n.center, r, entity.min, entity.max, platformNormal,
                                           platformDepth)) {
                        continue;
                    }
                    if (!found || platformDepth > bestDepth) {
                        found = true;
                        bestDepth = platformDepth;
                        bestNormal = platformNormal;
                    }
                }
                for (int bi = 0; bi < boardCount; ++bi) {
                    const RotatingBoardCollisionFrame& frame = boardFrames[bi];
                    if (n.center.x + r < frame.aabbMin.x || n.center.x - r > frame.aabbMax.x ||
                        n.center.y + r < frame.aabbMin.y || n.center.y - r > frame.aabbMax.y) {
                        continue;
                    }
                    Vec2 boardNormal{};
                    float boardDepth = 0.0f;
                    if (!CircleRotatingBoardContactFrame(frame, n.center, r, actor.vel * DT, false,
                                                         boardNormal, boardDepth)) {
                        continue;
                    }
                    if (!found || boardDepth > bestDepth) {
                        found = true;
                        bestDepth = boardDepth;
                        bestNormal = boardNormal;
                    }
                }
            }
            if (!found) {
                break;
            }
            const Vec2 push = bestNormal * bestDepth;
            shiftBody(push);
            actor.pos += push;
            const float vn = Dot(actor.vel, bestNormal);
            if (vn < 0.0f) {
                actor.vel -= bestNormal * vn;
            }
        }
    }
    cache.builtPos = actor.pos;
    return actor.pos - startPos;
}

// StepStickPose 之后（技能实体结算阶段）的即时位移：pose 已位于当前位置，
// 直接平移 pose 会破坏渲染/后续 tick 的一致性。这里按小步平移根节点并同步
// 解算身体与地形，撞墙时只保留切向滑动分量；结束后把实际生效的位移同步到
// 当前姿态坐标，供下一 tick 的骨架与碰撞使用。
static Vec2 TranslateAliveActorCurrentPose(World& world, Actor& actor, Vec2 delta) {
    if (actor.dead != 0 || actor.active == 0) {
        return {};
    }
    const float maxComp = std::max(std::fabs(delta.x), std::fabs(delta.y));
    if (maxComp <= 1e-6f) {
        return {};
    }
    constexpr float kMaxStep = 4.0f;
    const int steps = std::max(1, CeilToInt(maxComp / kMaxStep));
    const Vec2 step = delta / static_cast<float>(steps);
    const Vec2 startPos = actor.pos;
    const Vec2 poseAnchor = actor.pos;
    for (int i = 0; i < steps; ++i) {
        actor.pos += step;
        StickBodyCache stepCache;
        stepCache.valid = false;
        ResolveAliveBodyTilesInternal(world, actor, poseAnchor, stepCache);
    }
    const Vec2 applied = actor.pos - startPos;
    if (applied.x != 0.0f || applied.y != 0.0f) {
        actor.pose.hip += applied;
        actor.pose.footL += applied;
        actor.pose.footR += applied;
        actor.pose.stepFrom += applied;
        actor.pose.stepTarget += applied;
        actor.weaponPose.grip += applied;
    }
    return applied;
}

void ResolveActorBodyCollisions(World& world, bool* needsTile) {
    constexpr int kIterations = 6;
    StickBodyCache bodyCache[MAX_ACTORS];
    for (int i = 0; i < MAX_ACTORS; ++i) {
        bodyCache[i].valid = false;
    }
    for (int iter = 0; iter < kIterations; ++iter) {
        bool anyContact = false;
        for (int i = 0; i < MAX_ACTORS; ++i) {
            Actor& a = world.actors[i];
            if (a.active == 0) {
                continue;
            }
            for (int j = i + 1; j < MAX_ACTORS; ++j) {
                Actor& b = world.actors[j];
                if (b.active == 0) {
                    continue;
                }
                // 身体节点相对 actor.pos 的保守包围半径 96px：相距超过 192px 时
                // 无需构建/比较身体节点缓存。
                const float relX = b.pos.x - a.pos.x;
                const float relY = b.pos.y - a.pos.y;
                if (relX > 192.0f || relX < -192.0f || relY > 192.0f || relY < -192.0f) {
                    continue;
                }

                RefreshStickBodyCache(world, a, bodyCache[i]);
                RefreshStickBodyCache(world, b, bodyCache[j]);
                const StickBody& bodyA = bodyCache[i].body;
                const StickBody& bodyB = bodyCache[j].body;
                const StickBodyCache& ca = bodyCache[i];
                const StickBodyCache& cb = bodyCache[j];
                if (ca.maxX < cb.minX || cb.maxX < ca.minX || ca.maxY < cb.minY ||
                    cb.maxY < ca.minY) {
                    continue;
                }

                bool found = false;
                float bestDepth = 0.0f;
                Vec2 bestNormal{};
                Vec2 contactA{};
                Vec2 contactB{};
                uint8_t partA = BODY_TORSO;
                uint8_t partB = BODY_TORSO;
                uint8_t limbA = LIMB_NONE;
                uint8_t limbB = LIMB_NONE;
                int sideA = 0;
                int sideB = 0;
                float alongA = 0.0f;
                float alongB = 0.0f;
                for (int ni = 0; ni < bodyA.count; ++ni) {
                    for (int nj = 0; nj < bodyB.count; ++nj) {
                        const BodyNode& na = bodyA.nodes[ni];
                        const BodyNode& nb = bodyB.nodes[nj];
                        const Vec2 delta = nb.center - na.center;
                        const float rSum = na.radius + nb.radius;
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
                            bestNormal = normal;
                            contactA = na.center;
                            contactB = nb.center;
                            partA = na.part;
                            partB = nb.part;
                            limbA = na.limb;
                            limbB = nb.limb;
                            sideA = na.side;
                            sideB = nb.side;
                            alongA = na.along;
                            alongB = nb.along;
                        }
                    }
                }
                if (!found) {
                    continue;
                }

                anyContact = true;
                if (needsTile != nullptr) {
                    needsTile[i] = true;
                    needsTile[j] = true;
                }

                // D9 打刀高速冲击：记录本次角色碰撞中的冲击目标，稍后在 StepSkillEntities
                // 中按“同一连续接触每目标只结算一次伤害、断开后可再次命中”结算。
                // 实际扣血放在姿态更新之后，便于致命时用当前姿态正确初始化布娃娃。
                if (a.katanaRushTicks > 0) {
                    skill::RecordKatanaRushContact(world, i, j, contactB, bestNormal);
                }
                if (b.katanaRushTicks > 0) {
                    skill::RecordKatanaRushContact(world, j, i, contactA, bestNormal * -1.0f);
                }

                const float half = bestDepth * 0.5f;
                if (a.dead != 0) {
                    RagdollTranslateSafely(world, a, -bestNormal * half);
                    bodyCache[i].valid = false;
                } else {
                    TranslateActorWithBodyCache(world, a, bodyCache[i], -bestNormal * half);
                }
                if (b.dead != 0) {
                    RagdollTranslateSafely(world, b, bestNormal * half);
                    bodyCache[j].valid = false;
                } else {
                    TranslateActorWithBodyCache(world, b, bodyCache[j], bestNormal * half);
                }

                // 用质心速度 + 肢体旋转速度做等质量弹性碰撞；冲量按质量比例分配到根节点、
                // 躯干弹簧和手臂双摆角速度，双方受到等大反向冲量，总动量守恒。
                const Tuning& t = world.tune;
                const float s = Clamp(t.torsoMassRatio, 0.05f, 0.8f);
                const Vec2 comA =
                    (a.dead != 0)
                        ? RagdollBodyPointVelocity(a, partA, limbA, sideA, alongA, contactA)
                        : (a.vel + a.pose.hipVel * s);
                const Vec2 comB =
                    (b.dead != 0)
                        ? RagdollBodyPointVelocity(b, partB, limbB, sideB, alongB, contactB)
                        : (b.vel + b.pose.hipVel * s);
                ArmContactInfo armA{};
                ArmContactInfo armB{};
                if (a.dead == 0 && partA == BODY_ARM) {
                    armA = ComputeArmContact(t, a.pose, sideA, limbA, alongA, bestNormal);
                }
                if (b.dead == 0 && partB == BODY_ARM) {
                    armB = ComputeArmContact(t, b.pose, sideB, limbB, alongB, bestNormal);
                }
                const float invA = 1.0f + armA.effInv;
                const float invB = 1.0f + armB.effInv;
                const float va = Dot(comA, bestNormal) + armA.rotNormal;
                const float vb = Dot(comB, bestNormal) + armB.rotNormal;
                if (vb - va < 0.0f) {
                    const float impulseMag = -(1.0f + 1.0f) * (vb - va) / (invA + invB);
                    const Vec2 impulseA = bestNormal * (-impulseMag);
                    const Vec2 impulseB = bestNormal * impulseMag;
                    if (a.dead != 0) {
                        ApplyRagdollImpulse(a, impulseA, contactA, partA, limbA, sideA, alongA,
                                            bestNormal);
                    } else {
                        ApplyActorSplitImpulse(a, impulseA, contactA, partA, t);
                        if (partA == BODY_ARM) {
                            AddArmImpulse(a.pose, sideA, armA, -impulseMag);
                        } else if (partA == BODY_LEG) {
                            Vec2& fv = (sideA == 0) ? a.pose.footVelL : a.pose.footVelR;
                            fv -= bestNormal * (impulseMag * (0.5f + 0.5f * alongA));
                            Vec2& foot = (sideA == 0) ? a.pose.footL : a.pose.footR;
                            foot -= bestNormal * (half * 0.35f);
                            bodyCache[i].valid = false;
                        }
                    }
                    if (b.dead != 0) {
                        ApplyRagdollImpulse(b, impulseB, contactB, partB, limbB, sideB, alongB,
                                            bestNormal);
                    } else {
                        ApplyActorSplitImpulse(b, impulseB, contactB, partB, t);
                        if (partB == BODY_ARM) {
                            AddArmImpulse(b.pose, sideB, armB, impulseMag);
                        } else if (partB == BODY_LEG) {
                            Vec2& fv = (sideB == 0) ? b.pose.footVelL : b.pose.footVelR;
                            fv += bestNormal * (impulseMag * (0.5f + 0.5f * alongB));
                            Vec2& foot = (sideB == 0) ? b.pose.footL : b.pose.footR;
                            foot += bestNormal * (half * 0.35f);
                            bodyCache[j].valid = false;
                        }
                    }
                }
            }
        }
        if (!anyContact) {
            break;
        }
    }

    // Actor-actor separation must not push anyone into level geometry.
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        if (a.active == 0) {
            continue;
        }
        if (needsTile != nullptr && !needsTile[i]) {
            continue;
        }
        const BodyTileResult r = ResolveActorBodyTiles(world, a);
        if (r.grounded) {
            a.onGround = 1;
        }
        if (r.landImpact > a.landingImpact) {
            a.landingImpact = r.landImpact;
        }
    }
}

void ApplyActorBodyImpulse(World& world, int actorIndex, Vec2 impulseOnActor, Vec2 contactPoint,
                           uint8_t part, uint8_t limb, int side, float along, Vec2 normal) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0) {
        return;
    }
    if (actor.dead != 0) {
        ApplyRagdollImpulse(actor, impulseOnActor, contactPoint, part, limb, side, along, normal);
        return;
    }
    const Tuning& t = world.tune;
    ApplyActorSplitImpulse(actor, impulseOnActor, contactPoint, part, t);
    const float impulseAlongNormal = Dot(impulseOnActor, normal);
    if (part == BODY_ARM && (limb == LIMB_ARM_UPPER || limb == LIMB_ARM_FORE)) {
        const ArmContactInfo info = ComputeArmContact(t, actor.pose, side, limb, along, normal);
        AddArmImpulse(actor.pose, side, info, impulseAlongNormal);
    } else if (part == BODY_LEG) {
        Vec2& footVel = (side == 0) ? actor.pose.footVelL : actor.pose.footVelR;
        footVel += impulseOnActor * (0.5f + 0.5f * Clamp(along, 0.0f, 1.0f));
    }
}

bool ResolveActorVsCircleEntity(World& world, int actorIndex, Vec2& entityPos, float entityRadius,
                                Vec2& entityVel, float entityMass, float knockbackScale,
                                StickBodyCache* bodyCache) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0) {
        return false;
    }

    StickBody localBody{};
    const StickBody* bodyPtr = &localBody;
    if (bodyCache != nullptr) {
        RefreshStickBodyCacheCurrentPose(world, actor, *bodyCache);
        bodyPtr = &bodyCache->body;
    } else {
        BuildStickBody(world, actor, {0.0f, 0.0f}, localBody);
    }
    const StickBody& body = *bodyPtr;

    bool found = false;
    float bestDepth = 0.0f;
    Vec2 bestNormal{};
    Vec2 bestContact{};
    uint8_t bestPart = BODY_TORSO;
    uint8_t bestLimb = LIMB_NONE;
    int bestSide = 0;
    float bestAlong = 0.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& n = body.nodes[i];
        const Vec2 delta = entityPos - n.center;
        const float rSum = n.radius + entityRadius;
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
            bestNormal = normal; // from actor toward entity
            bestContact = n.center;
            bestPart = n.part;
            bestLimb = n.limb;
            bestSide = n.side;
            bestAlong = n.along;
        }
    }
    if (!found) {
        return false;
    }

    const Tuning& t = world.tune;
    const bool finiteMass = entityMass > 1e-4f;
    const float invEntityMass = finiteMass ? (1.0f / entityMass) : 0.0f;
    // Positional separation weighted by inverse mass (actor total mass = 1).
    const float invActorMass = 1.0f;
    const float totalInv = invActorMass + invEntityMass;
    const float actorShare = invActorMass / totalInv;
    const float entityShare = invEntityMass / totalInv;
    const Vec2 actorPush = -bestNormal * (bestDepth * actorShare);
    if (actor.dead != 0) {
        // 死亡布娃娃被冲击波等无限质量实体推开时同样分段推进并约束到地形，
        // 避免瞬间位移直接穿过 1 格厚的墙。
        RagdollTranslateSafely(world, actor, actorPush);
    } else {
        TranslateAliveActorCurrentPose(world, actor, actorPush);
    }
    entityPos += bestNormal * (bestDepth * entityShare);

    const float s = Clamp(t.torsoMassRatio, 0.05f, 0.8f);
    const Vec2 comActor =
        (actor.dead != 0)
            ? RagdollBodyPointVelocity(actor, bestPart, bestLimb, bestSide, bestAlong, bestContact)
            : (actor.vel + actor.pose.hipVel * s);
    ArmContactInfo armInfo{};
    if (actor.dead == 0 && bestPart == BODY_ARM) {
        armInfo = ComputeArmContact(t, actor.pose, bestSide, bestLimb, bestAlong, bestNormal);
    }
    const float relVel = Dot(entityVel - comActor, bestNormal) - armInfo.rotNormal;
    if (relVel < 0.0f) {
        const float invActor = 1.0f + armInfo.effInv;
        const float impulseMag = -(1.0f + 1.0f) * relVel / (invActor + invEntityMass);
        const float scale = std::max(0.0f, knockbackScale);
        const Vec2 impulseOnActor = bestNormal * (-impulseMag * scale);
        if (actor.dead != 0) {
            ApplyRagdollImpulse(actor, impulseOnActor, bestContact, bestPart, bestLimb, bestSide,
                                bestAlong, bestNormal);
        } else {
            ApplyActorSplitImpulse(actor, impulseOnActor, bestContact, bestPart, t);
            if (bestPart == BODY_ARM) {
                AddArmImpulse(actor.pose, bestSide, armInfo, -impulseMag * scale);
            } else if (bestPart == BODY_LEG) {
                // 腿部被动态实体撞击：脚获得冲量（落地脚会滑步/压弯，空中脚会甩动）。
                Vec2& footVel = (bestSide == 0) ? actor.pose.footVelL : actor.pose.footVelR;
                footVel += impulseOnActor * (0.5f + 0.5f * bestAlong);
                Vec2& foot = (bestSide == 0) ? actor.pose.footL : actor.pose.footR;
                foot += bestNormal * (-bestDepth * 0.35f);
            }
        }
        if (finiteMass) {
            entityVel += bestNormal * (impulseMag * invEntityMass);
        }
    }
    return true;
}

} // namespace sf
