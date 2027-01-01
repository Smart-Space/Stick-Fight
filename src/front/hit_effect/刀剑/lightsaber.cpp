#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 光剑命中特效：白色火花（短亮线向四周飞溅，略带浅冷白层次）。
void SpawnLightsaber(const HitEvent& event) {
    Rng rng(event.serial * 0x85EBCA6Bu + 0xC2B2AE35u);
    constexpr Color kSparkColors[3] = {
        Color{255, 255, 255, 255},
        Color{226, 243, 255, 235},
        Color{226, 243, 255, 235},
    };
    const HitFxBurstSpec spec{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 14,
        .style = HIT_FX_SPARK,
        .angleHalfRange = 2.35f,
        .speedMin = 110.0f,
        .speedMax = 300.0f,
        .posSpread = 1.8f,
        .lifeMin = 0.10f,
        .lifeMax = 0.24f,
        .gravityRandom = true,
        .gravityMin = 0.0f,
        .gravityMax = 100.0f,
        .drag = 3.0f,
        .widthMin = 1.0f,
        .widthMax = 1.7f,
        .tailMin = 3.5f,
        .tailMax = 8.0f,
        .palette = kSparkColors,
        .paletteCount = 3,
    };
    SpawnFxBurst(rng, spec);
}

} // namespace sf::front::hit_effect
