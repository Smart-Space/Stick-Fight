#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 毛笔命中特效（涂鸦打击）：以命中点为中心溅开彩色涂鸦墨团与短促喷溅笔触，
// 配合黑墨/白漆/高饱和颜料颜色，普通攻击与两个小技能命中共用（大招不使用）。
void SpawnBrush(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x517CC1B7u);
    constexpr Color kGraffitiColors[5] = {
        Color{20, 20, 24, 245},    // 黑墨
        Color{255, 255, 255, 240}, // 白漆
        Color{255, 205, 40, 240},  // 明黄涂鸦
        Color{46, 205, 255, 235},  // 青蓝涂鸦
        Color{255, 78, 152, 235},  // 品红涂鸦
    };

    // 彩色墨团：主墨团 + 四散飞溅的小墨滴。
    const HitFxBurstSpec blobs{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, 1.0f},
        .count = 11,
        .style = HIT_FX_INK_BLOB,
        .angleHalfRange = 2.8f,
        .speedMin = 28.0f,
        .speedMax = 150.0f,
        .posSpread = 2.2f,
        .yMode = HIT_FX_Y_RANDOM,
        .yMin = 8.0f,
        .yMax = 36.0f,
        .lifeMin = 0.22f,
        .lifeMax = 0.48f,
        .gravityRandom = true,
        .gravityMin = 120.0f,
        .gravityMax = 280.0f,
        .drag = 2.6f,
        .widthMin = 1.6f,
        .widthMax = 3.4f,
        .tailMin = 1.2f,
        .tailMax = 2.8f,
        .randomCurve = true,
        .palette = kGraffitiColors,
        .paletteCount = 5,
    };
    SpawnFxBurst(rng, blobs);

    // 喷溅笔触：短促彩色亮线，强化“甩笔涂鸦”的动势。
    const HitFxBurstSpec streaks{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, 1.0f},
        .count = 8,
        .style = HIT_FX_SPARK,
        .angleHalfRange = 1.75f,
        .speedMin = 90.0f,
        .speedMax = 230.0f,
        .posSpread = 1.2f,
        .lifeMin = 0.12f,
        .lifeMax = 0.26f,
        .gravityRandom = true,
        .gravityMin = 60.0f,
        .gravityMax = 180.0f,
        .drag = 2.4f,
        .widthMin = 1.2f,
        .widthMax = 2.1f,
        .tailMin = 5.0f,
        .tailMax = 10.0f,
        .palette = kGraffitiColors,
        .paletteCount = 5,
        .paletteOffset = 2,
    };
    SpawnFxBurst(rng, streaks);
}

} // namespace sf::front::hit_effect
