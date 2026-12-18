#include <algorithm>
#include <cmath>
#include <cstdint>

#include "sim/sim.h"
#include "sim/stickman/body_collision.h"
#include "sim/types.h"

namespace sf {

namespace {

// 功能键参数：各键独立生效，不依赖是否按住方向键。
constexpr float kFastFallAccel = 1200.0f;
constexpr float kDashSpeed = 600.0f;
constexpr int kDashCooldownTicks = 24;

// 检测接触实体格子、其他角色的身体（跳跃蓄力起始条件）。
// 武器/弹药目前尚未进入模拟状态（战斗逻辑待实现），等有了再在此接入接触判定；
// 飞行中的武器和弹药特效不计入。
bool TouchingSolidEntity(const World& w, int self) {
    const Actor& a = w.actors[self];
    StickBody selfBody;
    BuildStickBody(w, a, a.pos - a.prevPos, selfBody);
    if (BodyTouchingSolidTiles(w, selfBody, 2.0f)) {
        return true;
    }
    for (int j = 0; j < MAX_ACTORS; ++j) {
        if (j == self || w.actors[j].active == 0) {
            continue;
        }
        const Actor& b = w.actors[j];
        StickBody otherBody;
        BuildStickBody(w, b, b.pos - b.prevPos, otherBody);
        if (BodyTouchingBody(selfBody, otherBody, 2.0f)) {
            return true;
        }
    }
    return false;
}

// 加速通道相当于风扇：身处区域内即可开始蓄力跳跃，即使脚下没有实体格子
// （横向/竖向通道常悬空放置）。一旦开始蓄力，离开区域后仍会继续累计。
bool InAccelLane(const World& w, int self) {
    const Actor& a = w.actors[self];
    for (int i = 0; i < w.map.entityCount; ++i) {
        const MapEntity& e = w.map.entities[i];
        if (e.active == 0 || e.type != MAP_ENTITY_ACCEL_LANE) {
            continue;
        }
        if (a.pos.x + ACTOR_HALF_W > e.min.x && a.pos.x - ACTOR_HALF_W < e.max.x &&
            a.pos.y + ACTOR_HALF_H > e.min.y && a.pos.y - ACTOR_HALF_H < e.max.y) {
            return true;
        }
    }
    return false;
}

// 角色始终留在当前地图矩形内，防止从顶部/侧边“出框”。
void ClampActorToWorld(const World& world, Actor& a) {
    const float minX = ACTOR_HALF_W;
    const float maxX = static_cast<float>(world.map.width * TILE_SIZE) - ACTOR_HALF_W;
    const float minY = ACTOR_HALF_H;
    const float maxY = static_cast<float>(world.map.height * TILE_SIZE) - ACTOR_HALF_H;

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

} // namespace

void StepController(World& world, int actorIndex, InputCmd cmd) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }

    Actor& a = world.actors[actorIndex];
    if (a.active == 0 || a.dead != 0) {
        return;
    }

    const Tuning& t = world.tune;
    a.landingImpact = 0.0f;

    const bool left = Held(cmd.buttons, BTN_LEFT);
    const bool right = Held(cmd.buttons, BTN_RIGHT);
    const bool up = Held(cmd.buttons, BTN_UP);
    const bool down = Held(cmd.buttons, BTN_DOWN);
    const bool dash = Held(cmd.buttons, BTN_DASH);
    const bool prevUp = Held(a.prevButtons, BTN_UP);
    const bool prevDash = Held(a.prevButtons, BTN_DASH);
    const int axis = (right ? 1 : 0) - (left ? 1 : 0);
    const bool rushing = (a.katanaRushTicks > 0); // D9：打刀高速冲击期间锁定人物指向方向的冲击速度
    const bool hasWeaponSkill =
        (a.weaponKind == WeaponKind::Katana || a.weaponKind == WeaponKind::Lightsaber ||
         a.weaponKind == WeaponKind::Pistol || a.weaponKind == WeaponKind::AK47); // D9：已有武器技能

    if (axis != 0 && !rushing) {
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

    // Horizontal acceleration / friction（高速冲击期间由技能速度接管，不做普通加减速）。
    bool grounded = a.onGround != 0;
    if (!rushing) {
        if (axis != 0) {
            const float target = static_cast<float>(axis) * t.moveSpeed;
            const float accel = grounded ? t.groundAccel : t.airAccel;
            a.vel.x = MoveToward(a.vel.x, target, accel * DT);
        } else if (grounded) {
            a.vel.x = MoveToward(a.vel.x, 0.0f, t.groundFriction * DT);
        }
    }

    // 功能键各自独立触发：按住 A/D/W/S 的同时按 E 也能生效。
    // D9：katana / lightsaber 的 E 已由武器技能处理，只有其他武器保留旧冲刺占位。
    if (!rushing && !hasWeaponSkill && dash && !prevDash && a.dashCooldown == 0) {
        const int dashDir = (axis != 0) ? axis : static_cast<int>(a.facing);
        a.vel.x = static_cast<float>(dashDir) * kDashSpeed;
        a.dashCooldown = kDashCooldownTicks;
    }

    if (!rushing) {
        // Jump buffer: remember a W press shortly before landing/contact so the
        // charge can begin as soon as the actor is supported again.
        if (up && !prevUp) {
            a.jumpBufferTicks = t.jumpBufferTicks;
        } else if (a.jumpBufferTicks > 0) {
            --a.jumpBufferTicks;
        }

        // 蓄力起跳：只要持续按住 W 且满足接触条件（或处于 coyote time 内），就开始蓄力。
        // 一旦开始蓄力，即使离开地面也继续累计，满 40 帧后起跳。
        const bool canStartCharge = (a.coyoteTicks > 0) || TouchingSolidEntity(world, actorIndex) ||
                                    InAccelLane(world, actorIndex);
        if (up && a.jumpCharge == 0 && canStartCharge) {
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
    }

    (void)grounded;

    // Move using actual body-part colliders (head/torso/limbs) against tiles.
    a.onGround = 0;
    a.pos.x += a.vel.x * DT;
    const BodyTileResult resX = ResolveActorBodyTiles(world, a);
    a.pos.y += a.vel.y * DT;
    const BodyTileResult resY = ResolveActorBodyTiles(world, a);

    if (resX.grounded || resY.grounded) {
        a.onGround = 1;
    }
    const float landImpact = std::max(resX.landImpact, resY.landImpact);
    if (landImpact > a.landingImpact) {
        a.landingImpact = landImpact;
    }

    ClampActorToWorld(world, a);

    a.prevButtons = cmd.buttons;
}

void ResolveActorCollisions(World& world) {
    ResolveActorBodyCollisions(world);
}

} // namespace sf
