#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 飞刀命中特效：钢色细小火花 + 少量红色血丝，体现轻刃割伤。
void SpawnThrowingKnife(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x7F4A7C15u);
    constexpr Color kSparkColors[2] = {
        Color{215, 222, 230, 255},
        Color{232, 238, 245, 235},
    };
    constexpr Color kThreadColors[2] = {
        Color{186, 24, 34, 255},
        Color{142, 14, 24, 225},
    };
    const HitFxBurstSpec sparks{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 6,
        .style = HIT_FX_SPARK,
        .angleHalfRange = 1.8f,
        .speedMin = 70.0f,
        .speedMax = 190.0f,
        .posSpread = 1.2f,
        .lifeMin = 0.08f,
        .lifeMax = 0.18f,
        .gravityRandom = true,
        .gravityMin = 0.0f,
        .gravityMax = 90.0f,
        .drag = 3.0f,
        .widthMin = 0.8f,
        .widthMax = 1.3f,
        .tailMin = 3.0f,
        .tailMax = 6.0f,
        .palette = kSparkColors,
        .paletteCount = 2,
    };
    SpawnFxBurst(rng, sparks);

    const HitFxBurstSpec threads{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 2,
        .style = HIT_FX_THREAD,
        .angleHalfRange = 1.0f,
        .speedMin = 40.0f,
        .speedMax = 95.0f,
        .yMode = HIT_FX_Y_CONSTANT,
        .yConst = 18.0f,
        .lifeMin = 0.14f,
        .lifeMax = 0.24f,
        .gravityRandom = true,
        .gravityMin = 320.0f,
        .gravityMax = 460.0f,
        .drag = 2.5f,
        .widthMin = 0.8f,
        .widthMax = 1.1f,
        .tailMin = 4.0f,
        .tailMax = 7.0f,
        .randomCurve = true,
        .palette = kThreadColors,
        .paletteCount = 2,
    };
    SpawnFxBurst(rng, threads);
}

} // namespace sf::front::hit_effect
