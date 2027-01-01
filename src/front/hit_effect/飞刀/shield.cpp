#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 盾牌命中特效：蓝/银/红盾面配色的短促金属火花 + 少量灰白烟尘，突出钝击感。
void SpawnShield(const HitEvent& event) {
    Rng rng(event.serial * 0x85EBCA6Bu + 0x27D4EB2Fu);
    constexpr Color kShieldColors[3] = {
        Color{70, 138, 236, 255},  // 盾心蓝
        Color{214, 221, 230, 255}, // 盾环银
        Color{226, 58, 66, 255},   // 盾缘红
    };
    constexpr Color kPuffColor{225, 229, 235, 180};
    const HitFxBurstSpec sparks{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 7,
        .style = HIT_FX_SPARK,
        .angleHalfRange = 1.5f,
        .speedMin = 80.0f,
        .speedMax = 220.0f,
        .posSpread = 1.0f,
        .lifeMin = 0.08f,
        .lifeMax = 0.18f,
        .gravityRandom = true,
        .gravityMin = 40.0f,
        .gravityMax = 160.0f,
        .drag = 3.2f,
        .widthMin = 0.9f,
        .widthMax = 1.5f,
        .tailMin = 3.5f,
        .tailMax = 7.0f,
        .palette = kShieldColors,
        .paletteCount = 3,
    };
    SpawnFxBurst(rng, sparks);

    const HitFxBurstSpec puffs{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 2,
        .style = HIT_FX_SMOKE,
        .angleHalfRange = 1.0f,
        .speedMin = 18.0f,
        .speedMax = 46.0f,
        .yMode = HIT_FX_Y_CONSTANT,
        .yConst = 8.0f,
        .lifeMin = 0.14f,
        .lifeMax = 0.22f,
        .drag = 3.5f,
        .widthMin = 1.6f,
        .widthMax = 2.4f,
        .tailMin = 4.0f,
        .tailMax = 7.0f,
        .palette = &kPuffColor,
        .paletteCount = 1,
    };
    SpawnFxBurst(rng, puffs);
}

} // namespace sf::front::hit_effect
