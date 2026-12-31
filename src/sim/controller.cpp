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

// 滑冰地形：降低地面摩擦与地面加速度，让角色保持惯性滑行。
constexpr float kIceGroundFrictionScale = 0.06f;
constexpr float kIceGroundAccelScale = 0.30f;
// 蜂蜜粘连地形：限制移动/起跳速度并持续拖拽速度，接触面越滑越黏。
constexpr float kHoneyMoveSpeedScale = 0.42f;
constexpr float kHoneyGroundAccelScale = 0.65f;
constexpr float kHoneyGroundFrictionScale = 2.0f;
constexpr float kHoneyDrag = 520.0f;
constexpr float kHoneyVerticalDrag = 460.0f;
constexpr float kHoneyJumpScale = 0.72f;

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
    uint32_t mask = w.map.accelLaneMask;
    while (mask != 0u) {
        const int i = std::countr_zero(mask);
        mask &= mask - 1u;
        const MapEntity& e = w.map.entities[i];
        if (e.active == 0) {
            continue;
        }
        if (MapEntityOverlapsBox(e, a.pos, Vec2{ACTOR_HALF_W, ACTOR_HALF_H})) {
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

bool StepController(World& world, int actorIndex, InputCmd cmd) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }

    Actor& a = world.actors[actorIndex];
    if (a.active == 0 || a.dead != 0) {
        return false;
    }

    const Tuning& t = world.tune;
    a.landingImpact = 0.0f;

    // worldSpeed 只缩放人物动作（速度、跳跃、落地）的时间积分，模拟本身仍固定 60Hz：
    // 技能冷却、武器摆动等其它系统不随它变慢。mdt 即动作系统的“本地时间步长”。
    const float mdt = DT * MotionScale(t);

    const bool left = Held(cmd.buttons, BTN_LEFT);
    const bool right = Held(cmd.buttons, BTN_RIGHT);
    const bool up = Held(cmd.buttons, BTN_UP);
    const bool down = Held(cmd.buttons, BTN_DOWN);
    const bool prevUp = Held(a.prevButtons, BTN_UP);
    const int axis = (right ? 1 : 0) - (left ? 1 : 0);
    const bool rushing = (a.katanaRushTicks > 0); // D9：打刀高速冲击期间锁定人物指向方向的冲击速度

    if (axis != 0 && !rushing) {
        a.facing = static_cast<int8_t>(axis);
    }

    // Coyote time: keep the ability to start a jump for a few ticks after leaving ground.
    if (a.onGround != 0) {
        a.coyoteTicks = t.coyoteTicks;
    } else if (a.coyoteTicks > 0) {
        --a.coyoteTicks;
    }

    // Horizontal acceleration / friction（高速冲击期间由技能速度接管，不做普通加减速）。
    bool grounded = a.onGround != 0;
    const uint8_t terrainContact =
        QueryTerrainContact(world, a.pos, Vec2{ACTOR_HALF_W, ACTOR_HALF_H});
    const bool onIce = (terrainContact & ACTOR_TERRAIN_ICE) != 0;
    const bool inHoney = (terrainContact & ACTOR_TERRAIN_HONEY) != 0;

    // 用虚拟平面描述脚下斜面；
    // 坡度在 slopeWalkMaxAngle 内时按坡面切向移动/迈步，超过后走普通物理滑落。
    const float maxSlopeAngle = Clamp(t.slopeWalkMaxAngle, 0.05f, 1.2f);
    const float minSlopeNormalY = std::cos(maxSlopeAngle);
    GroundSurface groundSurf{};
    bool slopeWalk = false;
    bool slopeSlip = false;
    if (!rushing && a.onGround != 0 &&
        NearRotatingBoardSurface(world, a.pos.x, a.pos.y - ACTOR_HALF_H, 24.0f) &&
        ProbeGroundSurface(world, a.pos.x, a.pos.y - ACTOR_HALF_H, groundSurf, 16.0f) &&
        std::fabs(groundSurf.normal.x) > 1e-3f && groundSurf.normal.y > 0.45f) {
        if (groundSurf.normal.y >= minSlopeNormalY) {
            slopeWalk = true;
        } else {
            // 超过可步行坡度：不做坡面步态和地面驱动，交给重力+碰撞投影自然滑落。
            slopeSlip = true;
        }
    }
    if (slopeWalk) {
        a.pose.slopeWalkActive = 1;
        a.pose.groundNormal = groundSurf.normal;
    } else if (slopeSlip) {
        a.pose.slopeWalkActive = 2;
        a.pose.groundNormal = groundSurf.normal;
    } else {
        a.pose.slopeWalkActive = 0;
        a.pose.groundNormal = {0.0f, 1.0f};
    }
    bool jumpedThisTick = false;

    if (!rushing && !slopeWalk && !slopeSlip) {
        if (axis != 0) {
            float target = static_cast<float>(axis) * t.moveSpeed;
            float accel = grounded ? t.groundAccel : t.airAccel;
            if (inHoney) {
                target *= kHoneyMoveSpeedScale;
                accel *= kHoneyGroundAccelScale;
            } else if (onIce && grounded) {
                accel *= kIceGroundAccelScale;
            }
            a.vel.x = MoveToward(a.vel.x, target, accel * mdt);
        } else if (grounded) {
            float friction = t.groundFriction;
            if (onIce) {
                friction *= kIceGroundFrictionScale;
            } else if (inHoney) {
                friction *= kHoneyGroundFrictionScale;
            }
            a.vel.x = MoveToward(a.vel.x, 0.0f, friction * mdt);
        }
        if (inHoney) {
            a.vel.x = MoveToward(a.vel.x, 0.0f, kHoneyDrag * mdt);
        }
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
        bool canStartCharge = (a.coyoteTicks > 0);
        if (!canStartCharge && up && a.jumpCharge == 0) {
            canStartCharge = TouchingSolidEntity(world, actorIndex) || InAccelLane(world, actorIndex);
        }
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
            a.vel.y = t.jumpVel * (inHoney ? kHoneyJumpScale : 1.0f);
            a.onGround = 0;
            a.coyoteTicks = 0;
            a.jumpBufferTicks = 0;
            a.jumpCharge = 0;
            a.jumpActive = 1; // 标记为主动起跳：仅本次滞空允许 A/D 空中翻滚
            // 每次新的主动起跳都重新允许一次翻滚（含空中蹬墙/加速通道再次蓄力起跳）。
            a.pose.jumpRollActive = 0;
            a.pose.jumpRollUsed = 0;
            a.pose.jumpRollElbowSign = 0;
            a.pose.slopeWalkActive = 0;
            a.pose.groundNormal = {0.0f, 1.0f};
            grounded = false;
            slopeWalk = false;
            slopeSlip = false;
            jumpedThisTick = true;
        }

        // Gravity. Holding W while rising lowers gravity -> variable jump height.
        const float gMul = (up && a.vel.y > 0.0f) ? t.jumpHoldGravityMul : 1.0f;
        a.vel.y -= t.gravity * gMul * mdt;
        if (down && a.vel.y <= 0.0f) {
            a.vel.y -= kFastFallAccel * mdt; // S：空中加速下坠，可与 A/D 同时使用
        }
        if (a.vel.y < -t.maxFallSpeed) {
            a.vel.y = -t.maxFallSpeed;
        }
        if (inHoney) {
            // 蜂蜜沿任意朝向表面都提供粘滞阻尼：贴墙下滑/跳跃都会被拖慢。
            a.vel.y = MoveToward(a.vel.y, 0.0f, kHoneyVerticalDrag * mdt);
        }
        if (slopeWalk && !jumpedThisTick) {
            // 在坡面切向上处理输入/摩擦：先投影掉重力法向分量（由坡面支撑抵消），
            // 再像平地一样把切向速度推向目标/零。静止时摩擦力按住不动，
            // 冰面摩擦过低则会沿坡滑下。
            const Vec2 tangent{groundSurf.normal.y, -groundSurf.normal.x};
            float vTan = Dot(a.vel, tangent);
            if (axis != 0) {
                float target = static_cast<float>(axis) * t.moveSpeed;
                float accel = t.groundAccel;
                if (inHoney) {
                    target *= kHoneyMoveSpeedScale;
                    accel *= kHoneyGroundAccelScale;
                } else if (onIce) {
                    accel *= kIceGroundAccelScale;
                }
                vTan = MoveToward(vTan, target, accel * mdt);
            } else {
                float friction = t.groundFriction;
                if (onIce) {
                    friction *= kIceGroundFrictionScale;
                } else if (inHoney) {
                    friction *= kHoneyGroundFrictionScale;
                }
                vTan = MoveToward(vTan, 0.0f, friction * mdt);
            }
            if (inHoney) {
                vTan = MoveToward(vTan, 0.0f, kHoneyDrag * mdt);
            }
            a.vel = tangent * vTan;
        }
    }

    (void)grounded;

    // Move using actual body-part colliders (head/torso/limbs) against tiles.
    // 高速冲击/强击退时单 tick 位移可能超过一格墙厚：把整段位移拆成小步逐步
    // 解算，避免人物在一帧内直接穿过 1 格厚的墙体。撞墙时法向速度被清零、
    // 切向速度保留，因此人物会沿墙面滑动而不是嵌入或穿透。
    // 安全上限：异常速度（如极端叠加/状态错误）不能让位移子步循环无限膨胀或
    // 产生非有限坐标；正常机制（跳跃、冲刺、弹簧、击退、加速带）远低于此上限。
    constexpr float kMaxMoveSpeed = 100000.0f;
    constexpr float kMaxMoveStep = 4.0f;
    constexpr int kMaxMoveSteps = 256;
    const float maxVelComp = std::max(std::fabs(a.vel.x), std::fabs(a.vel.y));
    if (!std::isfinite(a.vel.x) || !std::isfinite(a.vel.y)) {
        a.vel = {0.0f, 0.0f};
    } else if (maxVelComp > kMaxMoveSpeed) {
        const float scale = kMaxMoveSpeed / maxVelComp;
        a.vel.x *= scale;
        a.vel.y *= scale;
    }
    a.onGround = 0;
    const float maxDisp = std::max(std::fabs(a.vel.x * mdt), std::fabs(a.vel.y * mdt));
    const int rawMoveSteps =
        std::max(1, CeilToInt(maxDisp / kMaxMoveStep));
    const int moveSteps = std::min(rawMoveSteps, kMaxMoveSteps);
    const float subDt = mdt / static_cast<float>(moveSteps);
    bool groundedAny = false;
    float landImpact = 0.0f;
    bool needsTile = false;
    // 同一 tick 内姿态未变，步进子步/xy 分步共用身体缓存，避免重复解算骨架与构建节点。
    StickBodyCache moveBodyCache{};
    moveBodyCache.valid = false;
    for (int step = 0; step < moveSteps; ++step) {
        a.pos.x += a.vel.x * subDt;
        BodyTileResult res = ResolveActorBodyTilesWithCache(world, a, moveBodyCache);
        groundedAny = groundedAny || res.grounded;
        landImpact = std::max(landImpact, res.landImpact);
        const float yDisp = a.vel.y * subDt;
        if (yDisp != 0.0f || !res.settled) {
            a.pos.y += yDisp;
            res = ResolveActorBodyTilesWithCache(world, a, moveBodyCache);
            groundedAny = groundedAny || res.grounded;
            landImpact = std::max(landImpact, res.landImpact);
        }
        needsTile = !res.clean;
    }

    if (slopeWalk && !jumpedThisTick) {
        GroundSurface post{};
        const float postFootY = a.pos.y - ACTOR_HALF_H;
        if (ProbeGroundSurface(world, a.pos.x, postFootY, post, 16.0f) &&
            std::fabs(post.normal.x) > 1e-3f && post.normal.y >= minSlopeNormalY) {
            const float slope = -post.normal.x / post.normal.y;
            const float planeY = post.point.y + slope * (a.pos.x - post.point.x);
            const float targetY = planeY + ACTOR_HALF_H;
            const float dy = targetY - a.pos.y;
            // 落地/贴坡时脚可能在坡面的另一侧先接触，根节点贴地线尚未落到平面上；
            // 允许把根节点收回到垂直投影处（上限防止异常状态瞬移）。
            if (std::fabs(dy) <= 24.0f) {
                a.pos.y = targetY;
            }
            const Vec2 newTangent{post.normal.y, -post.normal.x};
            const float vTan = Dot(a.vel, newTangent);
            a.vel = newTangent * vTan;
            groundedAny = true;
            a.pose.slopeWalkActive = 1;
            a.pose.groundNormal = post.normal;
        } else {
            slopeWalk = false;
            a.pose.slopeWalkActive = 0;
            a.pose.groundNormal = {0.0f, 1.0f};
        }
    }

    if (groundedAny) {
        a.onGround = 1;
        a.jumpActive = 0; // 落地结束主动起跳状态，后续仅按普通空中模式
    }
    if (landImpact > a.landingImpact) {
        a.landingImpact = landImpact;
    }

    const Vec2 posBeforeClamp = a.pos;
    ClampActorToWorld(world, a);
    if (a.pos.x != posBeforeClamp.x || a.pos.y != posBeforeClamp.y) {
        needsTile = true;
    }

    a.prevButtons = cmd.buttons;
    return needsTile;
}

void ResolveActorCollisions(World& world, bool* needsTile) {
    ResolveActorBodyCollisions(world, needsTile);
}

} // namespace sf
