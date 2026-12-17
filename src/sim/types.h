#pragma once

#include <cstdint>
#include <type_traits>

#include "sim/math.h"
#include "sim/stickman/stickman.h"

namespace sf {

// Fixed simulation rate. The whole game advances on integer ticks at 60 Hz.
constexpr int TICK_RATE = 60;
constexpr float DT = 1.0f / static_cast<float>(TICK_RATE);

// 按住 W 蓄力 40 个模拟帧后起跳。
constexpr int JUMP_CHARGE_TICKS = 40;

// 1v3: four fixed actor slots, no ECS needed.
constexpr int MAX_ACTORS = 4;

// Fixed projectile capacity (used from D8 onward).
constexpr int MAX_PROJECTILES = 256;

// Tile map dimensions (40 x 22 tiles at 32 px = 1280 x 704 world units).
constexpr int MAP_W = 40;
constexpr int MAP_H = 22;
constexpr int TILE_SIZE = 32;

// Actor root reference extent (world units, sim Y axis points up).
// ACTOR_HALF_H is the distance from actor.pos down to the feet; body collisions
// themselves use head/torso/limb body nodes instead of this box.
constexpr float ACTOR_HALF_W = 15.0f;
constexpr float ACTOR_HALF_H = 29.0f;

enum TileType : uint8_t {
    TILE_EMPTY = 0,
    TILE_SOLID = 1,
    TILE_ONE_WAY = 2,
};

// One byte per tick: WASD is both movement and 8-way aim.
enum Button : uint8_t {
    BTN_LEFT = 1u << 0,   // A
    BTN_RIGHT = 1u << 1,  // D
    BTN_UP = 1u << 2,     // W (jump / aim up)
    BTN_DOWN = 1u << 3,   // S (aim down / drop)
    BTN_DASH = 1u << 4,   // E
    BTN_ULT = 1u << 5,    // Space
};

inline bool Held(uint8_t buttons, Button b) {
    return (buttons & static_cast<uint8_t>(b)) != 0;
}

struct InputCmd {
    uint8_t buttons = 0;
};
static_assert(sizeof(InputCmd) == 1, "InputCmd must stay a single byte");

// Tunable movement parameters. Kept in the World so snapshots include them;
// edited live by the debug ImGui panel.
struct Tuning {
    float moveSpeed = 270.0f;
    float groundAccel = 2600.0f;
    float airAccel = 1600.0f;
    float groundFriction = 2800.0f;
    float gravity = 1500.0f;
    float jumpVel = 560.0f;
    float jumpHoldGravityMul = 0.45f;
    float maxFallSpeed = 900.0f;
    int coyoteTicks = 6;
    int jumpBufferTicks = 8;

    // Stickman pose (D3-D5): leg IK + hip spring.
    float legLen = 31.0f;
    float hipHeightRatio = 0.78f;
    float hipSpringK = 900.0f;
    float hipSpringDamping = 34.0f;
    float landSquashImpulse = 0.35f;
    float torsoLen = 22.0f;
    float torsoLeanGain = 0.00045f;
    float maxTorsoLean = 0.28f;
    float footSpread = 12.84f;
    float armLen = 23.0f;
    float headRadius = 6.0f;
};
static_assert(std::is_trivially_copyable_v<Tuning>, "Tuning must be POD-like");

// Tile collision grid. Row 0 is the bottom row in sim space (Y up).
struct TileMap {
    uint8_t solid[MAP_H][MAP_W] = {};
    uint8_t oneWay[MAP_H][MAP_W] = {};
    Vec2 spawns[MAX_ACTORS] = {};
    uint8_t spawnValid[MAX_ACTORS] = {};
};

// Per-actor persistent simulation state.
struct Actor {
    uint8_t active = 0;
    int8_t facing = 1;
    uint8_t onGround = 0;
    uint8_t prevButtons = 0;

    Vec2 pos = {};     // center of the collision box
    Vec2 prevPos = {}; // position at the previous tick (for render interpolation)
    Vec2 vel = {};

    int coyoteTicks = 0;
    int jumpBufferTicks = 0;
    int jumpCharge = 0; // 0..JUMP_CHARGE_TICKS，蓄力进行中

    // 冲刺冷却独立计时，不与方向键状态共用。
    int dashCooldown = 0;

    int hp = 100;
    int maxHp = 100;

    // Stickman pose state (hip spring + legs, see sim/stickman/).
    StickPose pose{};

    // 本帧落地时的竖直速度（由 controller 记录，pose 消费后清零）。
    float landingImpact = 0.0f;

    // Arm pendulum state (D5).
    float armAngle = -kPi * 0.5f; // sim Y up: -kPi/2 points straight down
    float armAngVel = 0.0f;
};
static_assert(std::is_trivially_copyable_v<Actor>, "Actor must stay trivially copyable");

// The entire simulation state is one flat trivially-copyable struct:
// snapshot = memcpy, future rollback/frame-sync needs no rewrite.
struct World {
    int tick = 0;
    int freezeTicks = 0; // hitstop; sim freezes, render keeps going
    uint32_t seed = 1337;
    uint32_t rngState = 0;

    Tuning tune = {};
    TileMap map = {};
    Actor actors[MAX_ACTORS] = {};
};
static_assert(std::is_trivially_copyable_v<World>, "World must stay trivially copyable (no pointers/vectors)");

} // namespace sf
