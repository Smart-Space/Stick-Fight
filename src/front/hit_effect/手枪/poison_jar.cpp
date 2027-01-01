#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 毒药罐命中特效：绿色毒液飞溅（短亮线液滴）+ 浅绿色毒雾小烟团。
void SpawnPoisonJar(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x7F4A7C15u);
    constexpr Color kSplashColors[3] = {
        Color{118, 226, 104, 245}, // 鲜绿毒液
        Color{74, 196, 92, 235},   // 深绿毒液
        Color{208, 250, 152, 235}, // 亮黄绿高光
    };
    constexpr Color kMistColors[2] = {
        Color{96, 206, 108, 205},
        Color{154, 234, 138, 175},
    };
    const HitFxBurstSpec splash{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, -1.0f},
        .count = 9, // 毒液飞溅液滴数量
        .style = HIT_FX_SPARK,
        .angleHalfRange = 1.75f,
        .speedMin = 70.0f,
        .speedMax = 225.0f,
        .posSpread = 1.2f,
        .lifeMin = 0.14f,
        .lifeMax = 0.30f,
        .gravityRandom = true,
        .gravityMin = 210.0f,
        .gravityMax = 360.0f,
        .drag = 2.4f,
        .widthMin = 1.0f,
        .widthMax = 1.8f,
        .tailMin = 4.0f,
        .tailMax = 9.0f,
        .palette = kSplashColors,
        .paletteCount = 3,
    };
    SpawnFxBurst(rng, splash);

    const HitFxBurstSpec mist{
        .point = event.point,
        .normal = event.normal,
        .count = 4, // 毒雾小烟团数量
        .style = HIT_FX_SMOKE,
        .fullCircle = true,
        .speedMin = 14.0f,
        .speedMax = 48.0f,
        .posSpread = 2.4f,
        .yMode = HIT_FX_Y_CONSTANT,
        .yConst = 8.0f,
        .lifeMin = 0.22f,
        .lifeMax = 0.40f,
        .drag = 2.6f,
        .widthMin = 2.4f,
        .widthMax = 4.2f,
        .tailMin = 7.0f,
        .tailMax = 13.0f,
        .palette = kMistColors,
        .paletteCount = 2,
    };
    SpawnFxBurst(rng, mist);
}

} // namespace sf::front::hit_effect
