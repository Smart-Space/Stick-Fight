#pragma once

#include <cstdint>

#include "sim/types.h"

namespace sf {

inline Tuning DefaultTuning() {
    return Tuning{};
}

// Deterministic xorshift32 PRNG.
inline uint32_t NextRandom(uint32_t& state) {
    uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

// Reset the whole world (map + actors + tick counters) for a fresh run.
// `tune` is copied into the world; the map is loaded from `mapPath`
// (.tmj Tiled map or .txt ASCII map) when available, otherwise a built-in
// fallback map is used.
void WorldInit(World& world, uint32_t seed, const Tuning& tune, const char* mapPath,
               const MatchSetup* setup = nullptr);

// Advance the simulation by exactly one fixed tick.
void SimStep(World& world, const InputCmd (&cmds)[MAX_ACTORS]);
void SimStep(World& world, const InputCmd (&cmds)[MAX_ACTORS],
             const AimInput (&aims)[MAX_ACTORS]);

} // namespace sf
