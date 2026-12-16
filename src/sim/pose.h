#pragma once

#include "sim/math.h"

namespace sf {

// Analytic two-bone IK (see docs/总规划.md 3.1).
// - hip, foot: solver endpoints in world space
// - l1, l2: upper and lower segment lengths
// - kneeSign: +1 or -1, picks the bend side
//   (for legs in sim Y-up space, use the facing direction so knees bend forward)
// - outKnee: optional output for the joint position
// Returns the knee position. Never produces NaN when the chain is fully straight.
Vec2 SolveKnee(Vec2 hip, Vec2 foot, float l1, float l2, float kneeSign, Vec2* outKnee);

} // namespace sf
