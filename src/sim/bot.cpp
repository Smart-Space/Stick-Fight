#include "sim/sim.h"

namespace sf {

// TODO(D11): state machine bot (approach / retreat / attack / dodge / jump),
// 10 Hz staggered decisions, 8-14 tick reaction delay + aim noise.
// Output goes through InputCmd exactly like a human player.
InputCmd ThinkBot(const World& world, int actorIndex) {
    (void)world;
    (void)actorIndex;
    return InputCmd{};
}

} // namespace sf
