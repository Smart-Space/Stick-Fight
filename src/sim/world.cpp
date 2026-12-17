#include "sim/sim.h"
#include "sim/world.h"

namespace sf {

void WorldInit(World& world, uint32_t seed, const Tuning& tune, const char* asciiMapPath) {
    world = World{};
    world.seed = seed;
    world.rngState = (seed != 0u) ? seed : 0x9E3779B9u; // xorshift32 must not be zero
    world.tune = tune;
    world.tick = 0;
    world.freezeTicks = 0;

    if (!(asciiMapPath != nullptr && asciiMapPath[0] != '\0' && LoadMapAscii(world.map, asciiMapPath))) {
        world.map = TileMap{};
        BuildFallbackMap(world.map);
    }

    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        a = Actor{};
        a.active = 1;
        if (world.map.spawnValid[i] != 0) {
            a.pos = world.map.spawns[i];
        } else {
            a.pos.x = 4.0f * static_cast<float>(TILE_SIZE) + static_cast<float>(i) * 3.0f * static_cast<float>(TILE_SIZE);
            a.pos.y = 5.0f * static_cast<float>(TILE_SIZE) + ACTOR_HALF_H;
        }
        a.prevPos = a.pos;
        a.facing = 1;
        a.armAngle = -kPi * 0.5f;
        InitStickPose(world, a);
    }
}

void SimStep(World& world, const InputCmd (&cmds)[MAX_ACTORS]) {
    // Hitstop: sim time stops, render time keeps going (camera/particles later).
    if (world.freezeTicks > 0) {
        --world.freezeTicks;
        for (Actor& a : world.actors) {
            if (a.active != 0) {
                a.prevPos = a.pos;
                HoldStickPose(a);
            }
        }
        ++world.tick;
        return;
    }

    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        if (a.active == 0) {
            continue;
        }
        a.prevPos = a.pos;
        StepController(world, i, cmds[i]);
    }

    ResolveActorCollisions(world);
    for (int i = 0; i < MAX_ACTORS; ++i) {
        StepStickPose(world, i);
    }
    StepCombat(world);
    ++world.tick;
}

} // namespace sf
