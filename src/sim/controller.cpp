#include <algorithm>
#include <cmath>
#include <cfloat>
#include <cstdint>

#include "sim/sim.h"
#include "sim/types.h"

namespace sf {

namespace {

constexpr float COLLIDE_EPS = 0.001f;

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
    return w.map.solid[ty][tx] != 0;
}

bool OverlapSolid(const World& w, Vec2 center) {
    const float left = center.x - ACTOR_HALF_W + COLLIDE_EPS;
    const float right = center.x + ACTOR_HALF_W - COLLIDE_EPS;
    const float bottom = center.y - ACTOR_HALF_H + COLLIDE_EPS;
    const float top = center.y + ACTOR_HALF_H - COLLIDE_EPS;

    const int tx0 = static_cast<int>(std::floor(left / TILE_SIZE));
    const int tx1 = static_cast<int>(std::floor(right / TILE_SIZE));
    const int ty0 = static_cast<int>(std::floor(bottom / TILE_SIZE));
    const int ty1 = static_cast<int>(std::floor(top / TILE_SIZE));

    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            if (IsSolidTile(w, tx, ty)) {
                return true;
            }
        }
    }
    return false;
}

void MoveActorX(World& w, Actor& a) {
    a.pos.x += a.vel.x * DT;
    if (!OverlapSolid(w, a.pos)) {
        return;
    }

    if (a.vel.x > 0.0f) {
        const int tx = static_cast<int>(std::floor((a.pos.x + ACTOR_HALF_W - COLLIDE_EPS) / TILE_SIZE));
        a.pos.x = static_cast<float>(tx * TILE_SIZE) - ACTOR_HALF_W;
    } else if (a.vel.x < 0.0f) {
        const int tx = static_cast<int>(std::floor((a.pos.x - ACTOR_HALF_W + COLLIDE_EPS) / TILE_SIZE));
        a.pos.x = static_cast<float>((tx + 1) * TILE_SIZE) + ACTOR_HALF_W;
    }
    a.vel.x = 0.0f;
}

void MoveActorY(World& w, Actor& a) {
    const float prevFoot = a.prevPos.y - ACTOR_HALF_H;
    a.pos.y += a.vel.y * DT;

    bool landed = false;

    if (OverlapSolid(w, a.pos)) {
        if (a.vel.y <= 0.0f) {
            const int ty = static_cast<int>(std::floor((a.pos.y - ACTOR_HALF_H + COLLIDE_EPS) / TILE_SIZE));
            a.pos.y = static_cast<float>((ty + 1) * TILE_SIZE) + ACTOR_HALF_H;
            landed = true;
        } else {
            const int ty = static_cast<int>(std::floor((a.pos.y + ACTOR_HALF_H - COLLIDE_EPS) / TILE_SIZE));
            a.pos.y = static_cast<float>(ty * TILE_SIZE) - ACTOR_HALF_H;
        }
        a.vel.y = 0.0f;
    }

    // One-way platforms: only collide while falling (or resting) and only if
    // the feet were at/above the platform top on the previous tick.
    if (!landed && a.vel.y <= 0.0f) {
        const float newFoot = a.pos.y - ACTOR_HALF_H;
        float bestTop = -FLT_MAX;

        const int tx0 = static_cast<int>(std::floor((a.pos.x - ACTOR_HALF_W + COLLIDE_EPS) / TILE_SIZE));
        const int tx1 = static_cast<int>(std::floor((a.pos.x + ACTOR_HALF_W - COLLIDE_EPS) / TILE_SIZE));
        const int tyLo = std::max(0, static_cast<int>(std::floor(newFoot / TILE_SIZE)) - 1);
        const int tyHi = std::min(MAP_H - 1, static_cast<int>(std::floor(prevFoot / TILE_SIZE)));

        for (int ty = tyLo; ty <= tyHi; ++ty) {
            const float top = static_cast<float>((ty + 1) * TILE_SIZE);
            if (top > prevFoot + COLLIDE_EPS || top < newFoot - COLLIDE_EPS) {
                continue;
            }
            for (int tx = std::max(0, tx0); tx <= std::min(MAP_W - 1, tx1); ++tx) {
                if (w.map.oneWay[ty][tx] == 0) {
                    continue;
                }
                const float tileLeft = static_cast<float>(tx * TILE_SIZE);
                const float tileRight = tileLeft + static_cast<float>(TILE_SIZE);
                const bool overlapX = (a.pos.x - ACTOR_HALF_W) < tileRight && (a.pos.x + ACTOR_HALF_W) > tileLeft;
                if (overlapX && top > bestTop) {
                    bestTop = top;
                }
            }
        }

        if (bestTop > -FLT_MAX * 0.5f) {
            a.pos.y = bestTop + ACTOR_HALF_H;
            a.vel.y = 0.0f;
            landed = true;
        }
    }

    a.onGround = landed ? 1 : 0;
}

} // namespace

void StepController(World& world, int actorIndex, InputCmd cmd) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }

    Actor& a = world.actors[actorIndex];
    if (a.active == 0) {
        return;
    }

    const Tuning& t = world.tune;

    const bool left = Held(cmd.buttons, BTN_LEFT);
    const bool right = Held(cmd.buttons, BTN_RIGHT);
    const bool up = Held(cmd.buttons, BTN_UP);
    const bool prevUp = Held(a.prevButtons, BTN_UP);
    const int axis = (right ? 1 : 0) - (left ? 1 : 0);

    if (axis != 0) {
        a.facing = static_cast<int8_t>(axis);
    }

    // Coyote time: keep the ability to jump for a few ticks after leaving ground.
    if (a.onGround != 0) {
        a.coyoteTicks = t.coyoteTicks;
    } else if (a.coyoteTicks > 0) {
        --a.coyoteTicks;
    }

    // Jump buffer: remember a jump press for a few ticks before landing.
    if (up && !prevUp) {
        a.jumpBufferTicks = t.jumpBufferTicks;
    }

    // Horizontal acceleration / friction.
    bool grounded = a.onGround != 0;
    if (axis != 0) {
        const float target = static_cast<float>(axis) * t.moveSpeed;
        const float accel = grounded ? t.groundAccel : t.airAccel;
        a.vel.x = MoveToward(a.vel.x, target, accel * DT);
    } else if (grounded) {
        a.vel.x = MoveToward(a.vel.x, 0.0f, t.groundFriction * DT);
    }

    // Jump if buffered and within coyote window.
    if (a.jumpBufferTicks > 0 && a.coyoteTicks > 0) {
        a.vel.y = t.jumpVel;
        a.onGround = 0;
        a.coyoteTicks = 0;
        a.jumpBufferTicks = 0;
        grounded = false;
    } else if (a.jumpBufferTicks > 0) {
        --a.jumpBufferTicks;
    }

    // Gravity. Holding W while rising lowers gravity -> variable jump height.
    const float gMul = (up && a.vel.y > 0.0f) ? t.jumpHoldGravityMul : 1.0f;
    a.vel.y -= t.gravity * gMul * DT;
    if (a.vel.y < -t.maxFallSpeed) {
        a.vel.y = -t.maxFallSpeed;
    }

    (void)grounded;

    MoveActorX(world, a);
    MoveActorY(world, a);

    a.prevButtons = cmd.buttons;
}

} // namespace sf
