#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 激光枪命中特效：蓝白/亮黄电火花，贴合黄蓝配色激光武器。
void SpawnLaser(const HitEvent& event) {
    Rng rng(event.serial * 0x85EBCA6Bu + 0x9E3779B9u);
    constexpr Color kSparkColors[3] = {
        Color{255, 255, 255, 255}, // 白色核心
        Color{96, 165, 250, 240},  // 激光蓝
        Color{253, 224, 71, 240},  // 亮黄
    };
    const HitFxBurstSpec spec{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 12,
        .style = HIT_FX_SPARK,
        .angleHalfRange = 1.85f,
        .speedMin = 95.0f,
        .speedMax = 270.0f,
        .posSpread = 1.4f,
        .lifeMin = 0.09f,
        .lifeMax = 0.22f,
        .gravityRandom = true,
        .gravityMin = 0.0f,
        .gravityMax = 120.0f,
        .drag = 3.0f,
        .widthMin = 0.9f,
        .widthMax = 1.6f,
        .tailMin = 4.0f,
        .tailMax = 9.0f,
        .palette = kSparkColors,
        .paletteCount = 3,
    };
    SpawnFxBurst(rng, spec);
}

} // namespace sf::front::hit_effect
