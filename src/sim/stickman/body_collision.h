#pragma once

#include <cstdint>

#include "sim/math.h"

namespace sf {

struct Actor;
struct World;

// Body-part collision nodes sampled along the solved skeleton (head, torso, limbs).
// Circles are cheap, deterministic, and follow the actual drawn stickman instead of a bbox.
constexpr int MAX_BODY_NODES = 24;

enum BodyPart : uint8_t {
    BODY_HEAD = 0,
    BODY_TORSO = 1,
    BODY_ARM = 2,
    BODY_LEG = 3,
};

struct BodyNode {
    Vec2 center{};
    float radius = 0.0f;
    uint8_t part = 0;
};

struct StickBody {
    BodyNode nodes[MAX_BODY_NODES] = {};
    int count = 0;
};

struct BodyTileResult {
    bool grounded = false;
    float landImpact = 0.0f;
};

// Builds body colliders from the actor's current pose shifted by `offset`
// (typically actor.pos - actor.prevPos during movement/collision resolution).
void BuildStickBody(const World& world, const Actor& actor, Vec2 offset, StickBody& out);

bool BodyTouchingSolidTiles(const World& world, const StickBody& body, float pad);
bool BodyTouchingBody(const StickBody& a, const StickBody& b, float pad);

// Pushes the actor's body nodes out of solid tiles and cancels colliding velocity.
BodyTileResult ResolveActorBodyTiles(World& world, Actor& actor);

// Resolves actor-vs-actor collisions using body nodes (head, torso, limbs).
void ResolveActorBodyCollisions(World& world);

} // namespace sf
