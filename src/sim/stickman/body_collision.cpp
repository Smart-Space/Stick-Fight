#include <algorithm>
#include <cmath>

#include "sim/math.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"

namespace sf {

namespace {

bool IsSolidTile(const World& w, int tx, int ty) {
    if (tx < 0 || tx >= MAP_W) {
        return true; // side walls
    }
    if (ty < 0) {
        return true; // bottom of the world is solid
    }
    if (ty >= MAP_H) {
        return false; // open sky
    }
    return w.map.solid[ty][tx] != 0 || w.map.oneWay[ty][tx] != 0;
}

void AddNode(StickBody& body, Vec2 center, float radius, BodyPart part) {
    if (body.count >= MAX_BODY_NODES) {
        return;
    }
    BodyNode& n = body.nodes[body.count++];
    n.center = center;
    n.radius = radius;
    n.part = static_cast<uint8_t>(part);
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

} // namespace

void BuildStickBody(const World& world, const Actor& actor, Vec2 offset, StickBody& out) {
    out = StickBody{};

    const Tuning& t = world.tune;
    const StickPose& pose = actor.pose;
    const Vec2 hip = pose.hip + offset;
    const Vec2 footL = pose.footL + offset;
    const Vec2 footR = pose.footR + offset;

    StickSkeleton skel{};
    SolveStickSkeleton(hip, footL, footR, pose.torsoLean, pose.kneeMode, t, skel);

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

    // Arms: upper arm + forearm, ending at the hand.
    AddNode(out, Lerp(skel.shoulder, skel.elbowL, 0.55f), limbR, BODY_ARM);
    AddNode(out, skel.elbowL, limbR, BODY_ARM);
    AddNode(out, Lerp(skel.elbowL, skel.handL, 0.55f), limbR, BODY_ARM);
    AddNode(out, skel.handL, limbR, BODY_ARM);
    AddNode(out, Lerp(skel.shoulder, skel.elbowR, 0.55f), limbR, BODY_ARM);
    AddNode(out, skel.elbowR, limbR, BODY_ARM);
    AddNode(out, Lerp(skel.elbowR, skel.handR, 0.55f), limbR, BODY_ARM);
    AddNode(out, skel.handR, limbR, BODY_ARM);

    // Legs: thigh + shin. Foot nodes rest on the pose foot point, but never above the
    // root foot line (pos.y - ACTOR_HALF_H + limbR) so air tuck does not shift ground contact.
    const float rootFootY = actor.pos.y - ACTOR_HALF_H;
    const Vec2 ankleL = {skel.footL.x, std::min(skel.footL.y, rootFootY) + limbR};
    const Vec2 ankleR = {skel.footR.x, std::min(skel.footR.y, rootFootY) + limbR};
    AddNode(out, Lerp(skel.hip, skel.kneeL, 0.55f), limbR, BODY_LEG);
    AddNode(out, skel.kneeL, limbR, BODY_LEG);
    AddNode(out, Lerp(skel.kneeL, ankleL, 0.55f), limbR, BODY_LEG);
    AddNode(out, ankleL, limbR, BODY_LEG);
    AddNode(out, Lerp(skel.hip, skel.kneeR, 0.55f), limbR, BODY_LEG);
    AddNode(out, skel.kneeR, limbR, BODY_LEG);
    AddNode(out, Lerp(skel.kneeR, ankleR, 0.55f), limbR, BODY_LEG);
    AddNode(out, ankleR, limbR, BODY_LEG);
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

    for (int iter = 0; iter < 8; ++iter) {
        StickBody body;
        BuildStickBody(world, actor, actor.pos - actor.prevPos, body);

        bool found = false;
        float bestDepth = 0.0f;
        Vec2 bestNormal{};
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
                    if (!found || depth > bestDepth) {
                        found = true;
                        bestDepth = depth;
                        bestNormal = normal;
                    }
                }
            }
        }
        if (!found) {
            break;
        }

        actor.pos += bestNormal * bestDepth;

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

                StickBody bodyA;
                StickBody bodyB;
                BuildStickBody(world, a, a.pos - a.prevPos, bodyA);
                BuildStickBody(world, b, b.pos - b.prevPos, bodyB);

                bool found = false;
                float bestDepth = 0.0f;
                Vec2 bestNormal{};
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
                        }
                    }
                }
                if (!found) {
                    continue;
                }

                anyContact = true;
                const float half = bestDepth * 0.5f;
                a.pos -= bestNormal * half;
                b.pos += bestNormal * half;

                // Equal-mass elastic response along the contact normal.
                const float va = Dot(a.vel, bestNormal);
                const float vb = Dot(b.vel, bestNormal);
                if (vb - va < 0.0f) {
                    a.vel += bestNormal * (vb - va);
                    b.vel += bestNormal * (va - vb);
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

} // namespace sf
