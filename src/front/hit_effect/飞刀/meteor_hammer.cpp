#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 流星锤命中特效：从命中点向外喷出多条弯曲血丝，突出链锤钝击后的血丝飞溅。
void SpawnMeteorHammer(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x6C078965u);
    constexpr Color kThreadColors[3] = {
        Color{202, 24, 36, 255},
        Color{156, 15, 28, 240},
        Color{178, 19, 32, 235},
    };
    const HitFxBurstSpec spec{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 5,
        .style = HIT_FX_THREAD,
        .angleHalfRange = 1.7f,
        .speedMin = 65.0f,
        .speedMax = 185.0f,
        .posSpread = 1.4f,
        .yMode = HIT_FX_Y_RANDOM,
        .yMin = 18.0f,
        .yMax = 64.0f,
        .lifeMin = 0.18f,
        .lifeMax = 0.34f,
        .gravityRandom = true,
        .gravityMin = 360.0f,
        .gravityMax = 580.0f,
        .drag = 2.2f,
        .widthMin = 0.95f,
        .widthMax = 1.45f,
        .tailMin = 7.0f,
        .tailMax = 13.0f,
        .randomCurve = true,
        .palette = kThreadColors,
        .paletteCount = 3,
    };
    SpawnFxBurst(rng, spec);
}

} // namespace sf::front::hit_effect
