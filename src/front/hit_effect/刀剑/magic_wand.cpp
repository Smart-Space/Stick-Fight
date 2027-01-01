#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 魔法棒命中特效：银白色星点（四角星光）从命中点向四周飘散并闪烁，
// 普通攻击与小技能命中共用同一套特效。
void SpawnMagicWand(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x7F4A7C15u);
    constexpr Color kStarColors[3] = {
        Color{255, 255, 255, 255}, // 亮白星核
        Color{232, 240, 252, 245}, // 银白
        Color{205, 220, 240, 235}, // 淡银
    };
    const HitFxBurstSpec spec{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 14,
        .style = HIT_FX_STAR,
        .angleHalfRange = 2.55f,
        .speedMin = 24.0f,
        .speedMax = 138.0f,
        .posSpread = 1.4f,
        .yMode = HIT_FX_Y_RANDOM,
        .yMin = 8.0f,
        .yMax = 34.0f,
        .lifeMin = 0.22f,
        .lifeMax = 0.46f,
        .gravityRandom = true,
        .gravityMin = 24.0f,
        .gravityMax = 78.0f,
        .drag = 2.4f,
        .widthMin = 0.9f,
        .widthMax = 1.5f,
        .tailMin = 4.2f,
        .tailMax = 8.0f,
        .randomCurve = true,
        .palette = kStarColors,
        .paletteCount = 3,
    };
    SpawnFxBurst(rng, spec);
}

} // namespace sf::front::hit_effect
