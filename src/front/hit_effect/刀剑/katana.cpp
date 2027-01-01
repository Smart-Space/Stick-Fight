#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 打刀命中特效：少量红色丝线状血液（4 条细血丝，从命中点向外飞散并受重力下坠）。
void SpawnKatana(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x51ED270Bu);
    constexpr Color kThreadColors[2] = {
        Color{196, 22, 34, 255},
        Color{150, 14, 26, 235},
    };
    const HitFxBurstSpec spec{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 4,
        .style = HIT_FX_THREAD,
        .angleHalfRange = 1.55f,
        .speedMin = 70.0f,
        .speedMax = 165.0f,
        .posSpread = 1.2f,
        .yMode = HIT_FX_Y_RANDOM,
        .yMin = 25.0f,
        .yMax = 70.0f,
        .lifeMin = 0.20f,
        .lifeMax = 0.36f,
        .gravityRandom = true,
        .gravityMin = 380.0f,
        .gravityMax = 560.0f,
        .drag = 2.2f,
        .widthMin = 1.0f,
        .widthMax = 1.5f,
        .tailMin = 7.0f,
        .tailMax = 12.0f,
        .randomCurve = true,
        .palette = kThreadColors,
        .paletteCount = 2,
    };
    SpawnFxBurst(rng, spec);
}

} // namespace sf::front::hit_effect
