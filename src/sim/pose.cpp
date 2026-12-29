#include <cmath>
#include <algorithm>
#include <type_traits>

#include "sim/pose.h"
#include "sim/sim.h"

namespace sf {

// Analytic two-bone IK from docs/总规划.md 3.1.
// Note: this is the raw math only; full stick-figure pose/arm spring comes in D3-D5.
Vec2 SolveKnee(Vec2 hip, Vec2 foot, float l1, float l2, float kneeSign, Vec2* outKnee) {
    Vec2 delta = foot - hip;
    const float minReach = std::fabs(l1 - l2) + 1e-4f;
    const float maxReach = std::max(1e-4f, l1 + l2 - 1e-4f);
    const float deltaLen = Length(delta);
    const float d = Clamp(deltaLen, minReach, maxReach);

    Vec2 dir = (deltaLen <= 1e-6f) ? Vec2{0.0f, 0.0f} : (delta / deltaLen);
    if (LengthSq(delta) <= 1e-8f) {
        dir = {0.0f, -1.0f};
    }

    const float a = (l1 * l1 - l2 * l2 + d * d) / (2.0f * d);
    const float h = std::sqrt(std::max(0.0f, l1 * l1 - a * a));
    const Vec2 perp = {-dir.y * kneeSign, dir.x * kneeSign};
    const Vec2 knee = hip + dir * a + perp * h;
    if (outKnee != nullptr) {
        *outKnee = knee;
    }
    return knee;
}

// TODO(D3-D5): hip spring, foot lock + procedural gait, arm gravity pendulum,
// weapon secondary pendulum, pose state machine.

} // namespace sf
