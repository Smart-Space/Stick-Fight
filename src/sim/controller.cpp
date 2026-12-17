#include <algorithm>
#include <cmath>
#include <cstdint>

#include "sim/sim.h"
#include "sim/types.h"

namespace sf {

namespace {

constexpr float COLLIDE_EPS = 0.001f;

// 功能键参数：各键独立生效，不依赖是否按住方向键。
constexpr float kFastFallAccel = 1200.0f;
constexpr float kDashSpeed = 600.0f;
constexpr int kDashCooldownTicks = 24;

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
    // 平台与实心块都参与各方向碰撞：顶面、底面、侧面均不可穿过。
    return w.map.solid[ty][tx] != 0 || w.map.oneWay[ty][tx] != 0;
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

// 检测是否接触实体格子（平台/地面/墙）；留一点余量，擦边也算接触。
bool TouchingSolidTile(const World& w, Vec2 center) {
    constexpr float pad = 2.0f;
    const float left = center.x - ACTOR_HALF_W + COLLIDE_EPS - pad;
    const float right = center.x + ACTOR_HALF_W - COLLIDE_EPS + pad;
    const float bottom = center.y - ACTOR_HALF_H + COLLIDE_EPS - pad;
    const float top = center.y + ACTOR_HALF_H - COLLIDE_EPS + pad;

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

// 检测是否接触其他角色的身体。
bool TouchingActor(const World& w, int self) {
    const Actor& a = w.actors[self];
    constexpr float pad = 2.0f;
    for (int j = 0; j < MAX_ACTORS; ++j) {
        if (j == self || w.actors[j].active == 0) {
            continue;
        }
        const Actor& b = w.actors[j];
        if (std::fabs(b.pos.x - a.pos.x) < 2.0f * ACTOR_HALF_W + pad &&
            std::fabs(b.pos.y - a.pos.y) < 2.0f * ACTOR_HALF_H + pad) {
            return true;
        }
    }
    return false;
}

// 蓄力只能在接触实体（平台、其他角色、武器）时开始。
// 武器/弹药目前尚未进入模拟状态（战斗逻辑待实现），等有了再在此接入接触判定；
// 飞行中的武器和弹药特效不计入。
bool TouchingSolidEntity(const World& w, int self) {
    if (TouchingSolidTile(w, w.actors[self].pos)) {
        return true;
    }
    if (TouchingActor(w, self)) {
        return true;
    }
    return false;
}

// 角色始终留在关卡矩形内，防止从顶部/侧边“出框”。
void ClampActorToWorld(Actor& a) {
    const float minX = ACTOR_HALF_W;
    const float maxX = static_cast<float>(MAP_W * TILE_SIZE) - ACTOR_HALF_W;
    const float minY = ACTOR_HALF_H;
    const float maxY = static_cast<float>(MAP_H * TILE_SIZE) - ACTOR_HALF_H;

    if (a.pos.x < minX) {
        a.pos.x = minX;
        if (a.vel.x < 0.0f) {
            a.vel.x = 0.0f;
        }
    } else if (a.pos.x > maxX) {
        a.pos.x = maxX;
        if (a.vel.x > 0.0f) {
            a.vel.x = 0.0f;
        }
    }
    if (a.pos.y < minY) {
        a.pos.y = minY;
        if (a.vel.y < 0.0f) {
            a.vel.y = 0.0f;
        }
    } else if (a.pos.y > maxY) {
        a.pos.y = maxY;
        if (a.vel.y > 0.0f) {
            a.vel.y = 0.0f;
        }
    }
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
    a.pos.y += a.vel.y * DT;

    bool landed = false;

    // 实心块与平台共用一条碰撞路径：落在顶面、从下方撞头都按实心处理。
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
    const bool down = Held(cmd.buttons, BTN_DOWN);
    const bool dash = Held(cmd.buttons, BTN_DASH);
    const bool prevUp = Held(a.prevButtons, BTN_UP);
    const bool prevDash = Held(a.prevButtons, BTN_DASH);
    const int axis = (right ? 1 : 0) - (left ? 1 : 0);

    if (axis != 0) {
        a.facing = static_cast<int8_t>(axis);
    }

    // Coyote time: keep the ability to start a jump for a few ticks after leaving ground.
    if (a.onGround != 0) {
        a.coyoteTicks = t.coyoteTicks;
    } else if (a.coyoteTicks > 0) {
        --a.coyoteTicks;
    }

    // 功能键冷却独立计时，不与方向键共用状态。
    if (a.dashCooldown > 0) {
        --a.dashCooldown;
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

    // 功能键各自独立触发：按住 A/D/W/S 的同时按 E 也能生效。
    if (dash && !prevDash && a.dashCooldown == 0) {
        const int dashDir = (axis != 0) ? axis : static_cast<int>(a.facing);
        a.vel.x = static_cast<float>(dashDir) * kDashSpeed;
        a.dashCooldown = kDashCooldownTicks;
    }

    // Jump buffer: remember a W press shortly before landing/contact so the
    // charge can begin as soon as the actor is supported again.
    if (up && !prevUp) {
        a.jumpBufferTicks = t.jumpBufferTicks;
    } else if (a.jumpBufferTicks > 0) {
        --a.jumpBufferTicks;
    }

    // 蓄力起跳：按下 W 时若接触实体（或处于 coyote time 内）开始蓄力。
    // 一旦开始蓄力，即使离开地面也继续累计，满 40 帧后起跳。
    const bool canStartCharge = (a.coyoteTicks > 0) || TouchingSolidEntity(world, actorIndex);
    if (up && a.jumpCharge == 0 && a.jumpBufferTicks > 0 && canStartCharge) {
        a.jumpCharge = 1; // 第一帧
        a.jumpBufferTicks = 0;
    } else if (a.jumpCharge > 0 && up) {
        if (a.jumpCharge < JUMP_CHARGE_TICKS) {
            ++a.jumpCharge;
        }
    }
    if (!up) {
        a.jumpCharge = 0; // 提前松开 W，取消蓄力
        a.jumpBufferTicks = 0;
    }
    if (a.jumpCharge >= JUMP_CHARGE_TICKS) {
        a.vel.y = t.jumpVel;
        a.onGround = 0;
        a.coyoteTicks = 0;
        a.jumpBufferTicks = 0;
        a.jumpCharge = 0;
        grounded = false;
    }

    // Gravity. Holding W while rising lowers gravity -> variable jump height.
    const float gMul = (up && a.vel.y > 0.0f) ? t.jumpHoldGravityMul : 1.0f;
    a.vel.y -= t.gravity * gMul * DT;
    if (down && a.vel.y <= 0.0f) {
        a.vel.y -= kFastFallAccel * DT; // S：空中加速下坠，可与 A/D 同时使用
    }
    if (a.vel.y < -t.maxFallSpeed) {
        a.vel.y = -t.maxFallSpeed;
    }

    (void)grounded;

    MoveActorX(world, a);
    MoveActorY(world, a);
    ClampActorToWorld(a);

    a.prevButtons = cmd.buttons;
}

void ResolveActorCollisions(World& world) {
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

            const float dx = b.pos.x - a.pos.x;
            const float dy = b.pos.y - a.pos.y;
            const float overlapX = 2.0f * ACTOR_HALF_W - std::fabs(dx);
            const float overlapY = 2.0f * ACTOR_HALF_H - std::fabs(dy);
            if (overlapX <= 0.0f || overlapY <= 0.0f) {
                continue;
            }

            // 沿穿透最浅的轴分离，双方各承担一半位移（质量相同）。
            const bool horizontal = overlapX <= overlapY;
            const float delta = horizontal ? dx : dy;
            const float dir = (delta >= 0.0f) ? 1.0f : -1.0f;
            const float half = (horizontal ? overlapX : overlapY) * 0.5f;

            const Vec2 aOld = a.pos;
            const Vec2 bOld = b.pos;

            if (horizontal) {
                a.pos.x -= dir * half;
                b.pos.x += dir * half;
            } else {
                a.pos.y -= dir * half;
                b.pos.y += dir * half;
            }

            // 分离时不能把角色推进关卡几何体。
            if (OverlapSolid(world, a.pos)) {
                a.pos = aOld;
                if (horizontal) {
                    b.pos.x = aOld.x + dir * 2.0f * ACTOR_HALF_W;
                } else {
                    b.pos.y = aOld.y + dir * 2.0f * ACTOR_HALF_H;
                }
                if (OverlapSolid(world, b.pos)) {
                    b.pos = bOld;
                }
            } else if (OverlapSolid(world, b.pos)) {
                b.pos = bOld;
                if (horizontal) {
                    a.pos.x = bOld.x - dir * 2.0f * ACTOR_HALF_W;
                } else {
                    a.pos.y = bOld.y - dir * 2.0f * ACTOR_HALF_H;
                }
                if (OverlapSolid(world, a.pos)) {
                    a.pos = aOld;
                }
            }

            // 等质量完全弹性碰撞：互相接近时交换接触法线方向的速度分量，
            // 同时守恒动量与动能。
            if (horizontal) {
                const float va = a.vel.x;
                const float vb = b.vel.x;
                if ((vb - va) * dir < 0.0f) {
                    a.vel.x = vb;
                    b.vel.x = va;
                }
            } else {
                const float va = a.vel.y;
                const float vb = b.vel.y;
                if ((vb - va) * dir < 0.0f) {
                    a.vel.y = vb;
                    b.vel.y = va;
                }
            }
        }
    }

    for (int i = 0; i < MAX_ACTORS; ++i) {
        if (world.actors[i].active != 0) {
            ClampActorToWorld(world.actors[i]);
        }
    }
}

} // namespace sf
