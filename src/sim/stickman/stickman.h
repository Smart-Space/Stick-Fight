#pragma once

#include <cstdint>
#include <type_traits>

#include "sim/math.h"

namespace sf {

struct Actor;
struct World;
struct Tuning;

// Per-actor stickman pose state. Plain old data so snapshots stay memcpy-able.
// All points are in world space (sim Y up); *_prev values feed render interpolation.
struct StickPose {
    Vec2 hip{};
    Vec2 prevHip{};
    Vec2 hipVel{};

    Vec2 footL{};
    Vec2 footR{};
    Vec2 prevFootL{};
    Vec2 prevFootR{};

    // Airborne foot physics (spring-damper attached to the hips).
    Vec2 footVelL{};
    Vec2 footVelR{};

    // Procedural gait: only one foot swings at a time.
    uint8_t stepActive = 0;
    uint8_t stepFoot = 0; // 0 = left, 1 = right
    int stepElapsed = 0;
    int stepDuration = 0;
    Vec2 stepFrom{};
    Vec2 stepTarget{};

    float torsoLean = 0.0f;
    float prevTorsoLean = 0.0f;

    uint8_t groundedLast = 0;

    // 膝盖弯曲方向：0 = 静止正面对称外张；+1/-1 = 行走侧视平面内双膝朝该方向弯。
    int8_t kneeMode = 0;
};
static_assert(std::is_trivially_copyable_v<StickPose>, "StickPose must stay trivially copyable");

// World-space skeleton points solved from the pose (shared by rendering and body collision).
// Static stance is symmetric: thighs/upper arms slant outward, shins/forearms are vertical.
struct StickSkeleton {
    Vec2 hip{};
    Vec2 neck{};
    Vec2 head{};
    Vec2 shoulder{};
    Vec2 kneeL{};
    Vec2 footL{};
    Vec2 kneeR{};
    Vec2 footR{};
    Vec2 elbowL{};
    Vec2 handL{};
    Vec2 elbowR{};
    Vec2 handR{};
};

void SolveStickSkeleton(Vec2 hip, Vec2 footL, Vec2 footR, float torsoLean, int8_t kneeMode,
                        const Tuning& tune, StickSkeleton& out);

// Place the stickman in a settled standing pose at the actor's current position.
void InitStickPose(const World& world, Actor& actor);

// Advance the stickman physics by one fixed tick (hip spring, foot targets, torso lean).
// Called after controller movement and actor-actor collision resolution.
void StepStickPose(World& world, int actorIndex);

// Keep the pose frozen during hitstop (no interpolation drift).
void HoldStickPose(Actor& actor);

} // namespace sf
