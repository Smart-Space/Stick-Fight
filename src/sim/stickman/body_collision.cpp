#include <algorithm>
#include <cmath>

#include "sim/math.h"
#include "sim/sim.h"
#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"

namespace sf {

namespace {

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
    const Vec2 tangA{-std::sin(a), std::cos(a)};
    const Vec2 tangB{-std::sin(b), std::cos(b)};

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
    const float B = m2 * L * L * std::cos(a - b);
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
bool CircleTileContact(Vec2 center, float radius, int tx, int ty, Vec2& outNormal, float& outDepth) {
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

    // Center is inside the tile: push out through the nearest face.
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
    out = StickBody{};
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
    const Vec2 shoulder = P(RAGDOLL_SHOULDER);
    const Vec2 hip = P(RAGDOLL_HIP);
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

    AddNode(out, Lerp(shoulder, elbowL, 0.55f), limbR, BODY_ARM, LIMB_ARM_UPPER, 0, 0.55f);
    AddNode(out, elbowL, limbR, BODY_ARM, LIMB_ARM_UPPER, 0, 1.0f);
    AddNode(out, Lerp(elbowL, handL, 0.55f), limbR, BODY_ARM, LIMB_ARM_FORE, 0, 0.55f);
    AddNode(out, handL, limbR, BODY_ARM, LIMB_ARM_FORE, 0, 1.0f);
    AddNode(out, Lerp(shoulder, elbowR, 0.55f), limbR, BODY_ARM, LIMB_ARM_UPPER, 1, 0.55f);
    AddNode(out, elbowR, limbR, BODY_ARM, LIMB_ARM_UPPER, 1, 1.0f);
    AddNode(out, Lerp(elbowR, handR, 0.55f), limbR, BODY_ARM, LIMB_ARM_FORE, 1, 0.55f);
    AddNode(out, handR, limbR, BODY_ARM, LIMB_ARM_FORE, 1, 1.0f);

    AddNode(out, Lerp(hip, kneeL, 0.55f), limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 0.55f);
    AddNode(out, kneeL, limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 1.0f);
    AddNode(out, Lerp(kneeL, footL, 0.55f), limbR, BODY_LEG, LIMB_LEG_SHIN, 0, 0.55f);
    AddNode(out, footL, limbR, BODY_LEG, LIMB_LEG_SHIN, 0, 1.0f);
    AddNode(out, Lerp(hip, kneeR, 0.55f), limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 0.55f);
    AddNode(out, kneeR, limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 1.0f);
    AddNode(out, Lerp(kneeR, footR, 0.55f), limbR, BODY_LEG, LIMB_LEG_SHIN, 1, 0.55f);
    AddNode(out, footR, limbR, BODY_LEG, LIMB_LEG_SHIN, 1, 1.0f);
}

} // namespace

void BuildStickBody(const World& world, const Actor& actor, Vec2 offset, StickBody& out) {
    out = StickBody{};
    if (actor.dead != 0) {
        BuildRagdollStickBody(world, actor, out);
        return;
    }

    const Tuning& t = world.tune;
    StickPose localPose = actor.pose;
    localPose.hip += offset;
    localPose.footL += offset;
    localPose.footR += offset;

    StickSkeleton skel{};
    SolveStickSkeleton(t, localPose, skel);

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
    const float rootFootY = actor.pos.y - ACTOR_HALF_H;
    const Vec2 ankleL = {skel.footL.x, std::min(skel.footL.y, rootFootY) + limbR};
    const Vec2 ankleR = {skel.footR.x, std::min(skel.footR.y, rootFootY) + limbR};
    AddNode(out, Lerp(skel.hip, skel.kneeL, 0.55f), limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 0.55f);
    AddNode(out, skel.kneeL, limbR, BODY_LEG, LIMB_LEG_THIGH, 0, 1.0f);
    AddNode(out, Lerp(skel.kneeL, ankleL, 0.55f), limbR, BODY_LEG, LIMB_LEG_SHIN, 0, 0.55f);
    AddNode(out, ankleL, limbR, BODY_LEG, LIMB_LEG_SHIN, 0, 1.0f);
    AddNode(out, Lerp(skel.hip, skel.kneeR, 0.55f), limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 0.55f);
    AddNode(out, skel.kneeR, limbR, BODY_LEG, LIMB_LEG_THIGH, 1, 1.0f);
    AddNode(out, Lerp(skel.kneeR, ankleR, 0.55f), limbR, BODY_LEG, LIMB_LEG_SHIN, 1, 0.55f);
    AddNode(out, ankleR, limbR, BODY_LEG, LIMB_LEG_SHIN, 1, 1.0f);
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

void RefreshStickBodyCache(const World& world, const Actor& actor, StickBodyCache& cache) {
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
    BuildStickBody(world, actor, actor.pos - actor.prevPos, cache.body);
    RebuildBodyBounds(cache);
    cache.builtPos = actor.pos;
    cache.valid = true;
}

bool BodyTouchingSolidTiles(const World& world, const StickBody& body, float pad) {
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& n = body.nodes[i];
        const float r = n.radius + pad;
        const int tx0 = static_cast<int>(std::floor((n.center.x - r) / TILE_SIZE));
        const int tx1 = static_cast<int>(std::floor((n.center.x + r) / TILE_SIZE));
        const int ty0 = static_cast<int>(std::floor((n.center.y - r) / TILE_SIZE));
        const int ty1 = static_cast<int>(std::floor((n.center.y + r) / TILE_SIZE));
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
        // D10：移动平台同样视为可接触实体（用于跳跃蓄力起始条件）。
        Vec2 platformNormal{};
        float platformDepth = 0.0f;
        int platformIndex = -1;
        if (CircleMovingPlatformContact(world, n.center, r, platformNormal, platformDepth,
                                        platformIndex)) {
            return true;
        }
    }
    return false;
}

bool CollectActorSupportContacts(const World& world, const Actor& actor, Vec2 offset, float skin,
                                 float& outMinX, float& outMaxX) {
    if (actor.active == 0) {
        return false;
    }
    StickBody body;
    BuildStickBody(world, actor, offset, body);

    bool found = false;
    float minX = 0.0f;
    float maxX = 0.0f;
    const float pad = std::max(0.0f, skin);
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& n = body.nodes[i];
        // 手臂不能作为站立支撑（避免挂平台）；其他部位接触顶面均可支撑/恢复。
        if (n.part == BODY_ARM) {
            continue;
        }
        const float r = n.radius + pad;
        const int tx0 = static_cast<int>(std::floor((n.center.x - r) / TILE_SIZE));
        const int tx1 = static_cast<int>(std::floor((n.center.x + r) / TILE_SIZE));
        const int ty0 = static_cast<int>(std::floor((n.center.y - r) / TILE_SIZE));
        const int ty1 = static_cast<int>(std::floor((n.center.y + r) / TILE_SIZE));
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
        // D10：移动平台顶面也同样提供站立支撑区间。
        for (int ei = 0; ei < world.map.entityCount && ei < MAX_MAP_ENTITIES; ++ei) {
            const MapEntity& entity = world.map.entities[ei];
            if (entity.active == 0 || entity.type != MAP_ENTITY_MOVING_PLATFORM) {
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
    }
    if (found) {
        outMinX = minX;
        outMaxX = maxX;
    }
    return found;
}

bool HasGroundSupportAtX(const World& world, float x, float surfaceY) {
    if (!std::isfinite(x) || !std::isfinite(surfaceY)) {
        return false;
    }
    const int tx = static_cast<int>(std::floor(x / static_cast<float>(TILE_SIZE)));
    if (tx < 0 || tx >= world.map.width) {
        return false;
    }
    // 探测脚底表面附近的格子；只接受顶面高度与 surfaceY 相差 6 以内的地面。
    // 脚底表面通常略高于格顶（脚节点半径、落地压缩），所以不能只看 surfaceY 所在的那一行：
    // 例如 surfaceY = 格顶 + 0.6 时所在行已经是上方空格，必须同时检查下面一行。
    const int tyLo = static_cast<int>(std::floor((surfaceY - 6.0f) / static_cast<float>(TILE_SIZE)));
    const int tyHi = static_cast<int>(std::floor((surfaceY + 0.5f) / static_cast<float>(TILE_SIZE)));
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
    for (int ei = 0; ei < world.map.entityCount && ei < MAX_MAP_ENTITIES; ++ei) {
        const MapEntity& entity = world.map.entities[ei];
        if (entity.active == 0 || entity.type != MAP_ENTITY_MOVING_PLATFORM) {
            continue;
        }
        if (x >= entity.min.x && x <= entity.max.x &&
            std::fabs(entity.max.y - surfaceY) <= 6.0f) {
            return true;
        }
    }
    return false;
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

BodyTileResult ResolveActorBodyTiles(World& world, Actor& actor) {
    BodyTileResult result{};
    if (actor.active == 0) {
        return result;
    }
    if (actor.dead != 0) {
        ResolveRagdollTiles(world, actor);
        result.grounded = (actor.onGround != 0);
        return result;
    }

    StickBodyCache cache;
    for (int iter = 0; iter < 8; ++iter) {
        RefreshStickBodyCache(world, actor, cache);
        const StickBody& body = cache.body;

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
            const int tx0 = static_cast<int>(std::floor((n.center.x - r) / TILE_SIZE));
            const int tx1 = static_cast<int>(std::floor((n.center.x + r) / TILE_SIZE));
            const int ty0 = static_cast<int>(std::floor((n.center.y - r) / TILE_SIZE));
            const int ty1 = static_cast<int>(std::floor((n.center.y + r) / TILE_SIZE));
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
            // D10：移动平台按完整实体 AABB 与身体节点碰撞。
            Vec2 entityNormal{};
            float entityDepth = 0.0f;
            int entityIndex = -1;
            if (CircleMovingPlatformContact(world, n.center, r, entityNormal, entityDepth,
                                            entityIndex) &&
                (!found || entityDepth > bestDepth)) {
                found = true;
                bestDepth = entityDepth;
                bestNormal = entityNormal;
                bestCenter = n.center;
                bestPart = n.part;
                bestLimb = n.limb;
                bestSide = n.side;
                bestAlong = n.along;
                bestMinX = world.map.entities[entityIndex].min.x;
                bestMaxX = world.map.entities[entityIndex].max.x;
            }
        }
        if (!found) {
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
                const float correction = topSupport ? bestDepth : (bestDepth * 0.5f);
                CorrectArmAngle(actor.pose, bestSide, info, correction);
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
                    actor.pos.x += slideDir * 45.0f * DT;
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

        // 手臂侧面/底面接触时一半由角度修正、一半由根节点推出（人物被挤压）。
        float rootPush = 1.0f;
        if (bestPart == BODY_ARM && bestNormal.y <= 0.45f) {
            const Tuning& t = world.tune;
            const ArmContactInfo info =
                ComputeArmContact(t, actor.pose, bestSide, bestLimb, bestAlong, bestNormal);
            rootPush = (info.effInv > 1e-6f) ? 0.5f : 1.0f;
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
            if (actor.vel.y < 0.0f) {
                const float impact = -actor.vel.y;
                if (impact > result.landImpact) {
                    result.landImpact = impact;
                }
                actor.vel.y = 0.0f;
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

void ResolveActorBodyCollisions(World& world) {
    constexpr int kIterations = 6;
    StickBodyCache bodyCache[MAX_ACTORS] = {};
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

                // D9 打刀高速冲击：记录本次角色碰撞中的冲击目标，稍后在 StepSkillEntities
                // 中按“每次冲击每目标只结算一次 10 点伤害”。实际扣血放在姿态更新之后，
                // 便于致命时用当前姿态正确初始化布娃娃。
                if (a.katanaRushTicks > 0) {
                    skill::RecordKatanaRushContact(world, i, j, contactB, bestNormal);
                }
                if (b.katanaRushTicks > 0) {
                    skill::RecordKatanaRushContact(world, j, i, contactA, bestNormal * -1.0f);
                }

                const float half = bestDepth * 0.5f;
                if (a.dead != 0) {
                    RagdollTranslate(a, -bestNormal * half);
                } else {
                    a.pos -= bestNormal * half;
                }
                if (b.dead != 0) {
                    RagdollTranslate(b, bestNormal * half);
                } else {
                    b.pos += bestNormal * half;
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
                                Vec2& entityVel, float entityMass) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0) {
        return false;
    }

    StickBody body;
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);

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
    if (actor.dead != 0) {
        RagdollTranslate(actor, -bestNormal * (bestDepth * actorShare));
    } else {
        actor.pos -= bestNormal * (bestDepth * actorShare);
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
        const Vec2 impulseOnActor = bestNormal * (-impulseMag);
        if (actor.dead != 0) {
            ApplyRagdollImpulse(actor, impulseOnActor, bestContact, bestPart, bestLimb, bestSide,
                                bestAlong, bestNormal);
        } else {
            ApplyActorSplitImpulse(actor, impulseOnActor, bestContact, bestPart, t);
            if (bestPart == BODY_ARM) {
                AddArmImpulse(actor.pose, bestSide, armInfo, -impulseMag);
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
