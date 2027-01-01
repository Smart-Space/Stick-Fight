#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 弓箭命中特效：暖木色/白色箭矢冲击火星 + 少量红色血丝，区别于激光枪的蓝黄电火花。
void SpawnBow(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x7F4A7C15u);
    constexpr Color kSparkColors[3] = {
        Color{255, 255, 255, 255}, // 白色箭头高光
        Color{246, 214, 154, 240}, // 浅木色亮部
        Color{202, 150, 88, 235},  // 木色碎屑
    };
    constexpr Color kThreadColors[2] = {
        Color{196, 22, 34, 255},
        Color{150, 14, 26, 230},
    };
    const HitFxBurstSpec sparks{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, 1.0f},
        .count = 8, // 弓箭命中溅射火星数量
        .style = HIT_FX_SPARK,
        .angleHalfRange = 1.55f,
        .speedMin = 80.0f,
        .speedMax = 235.0f,
        .posSpread = 1.2f,
        .lifeMin = 0.10f,
        .lifeMax = 0.22f,
        .gravityRandom = true,
        .gravityMin = 40.0f,
        .gravityMax = 160.0f,
        .drag = 2.6f,
        .widthMin = 0.9f,
        .widthMax = 1.5f,
        .tailMin = 4.0f,
        .tailMax = 8.5f,
        .palette = kSparkColors,
        .paletteCount = 3,
    };
    SpawnFxBurst(rng, sparks);

    const HitFxBurstSpec threads{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, 1.0f},
        .count = 2, // 弓箭命中短血丝数量
        .style = HIT_FX_THREAD,
        .angleHalfRange = 1.05f,
        .speedMin = 58.0f,
        .speedMax = 120.0f,
        .yMode = HIT_FX_Y_CONSTANT,
        .yConst = 20.0f,
        .lifeMin = 0.18f,
        .lifeMax = 0.28f,
        .gravityRandom = true,
        .gravityMin = 340.0f,
        .gravityMax = 460.0f,
        .drag = 2.0f,
        .widthMin = 0.9f,
        .widthMax = 1.25f,
        .tailMin = 5.0f,
        .tailMax = 8.0f,
        .randomCurve = true,
        .palette = kThreadColors,
        .paletteCount = 2,
    };
    SpawnFxBurst(rng, threads);
}

} // namespace sf::front::hit_effect
