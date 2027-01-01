#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

void SpawnPistol(const HitEvent& event) {
    if (event.effectKind == HIT_EVENT_PISTOL_GRENADE) {
        Rng rng(event.serial * 0x9E3779B9u + 0xA341316Cu);
        constexpr Color kSparkColors[2] = {
            Color{255, 190, 75, 255},
            Color{245, 235, 205, 255},
        };
        constexpr Color kSmokeColor{116, 113, 108, 225};
        const HitFxBurstSpec sparks{
            .point = event.point,
            .normal = event.normal,
            .count = 10, // 榴弹专属爆炸火星数量
            .style = HIT_FX_SPARK,
            .fullCircle = true,
            .speedMin = 90.0f,
            .speedMax = 230.0f,
            .lifeMin = 0.18f,
            .lifeMax = 0.32f,
            .gravityConst = 180.0f,
            .drag = 1.5f,
            .widthMin = 1.2f,
            .widthMax = 2.0f,
            .tailMin = 8.0f,
            .tailMax = 15.0f,
            .palette = kSparkColors,
            .paletteCount = 2,
        };
        SpawnFxBurst(rng, sparks);

        const HitFxBurstSpec smoke{
            .point = event.point,
            .normal = event.normal,
            .count = 7, // 榴弹专属爆炸烟团数量
            .style = HIT_FX_SMOKE,
            .fullCircle = true,
            .speedMin = 18.0f,
            .speedMax = 64.0f,
            .posSpread = 3.0f,
            .lifeMin = 0.28f,
            .lifeMax = 0.48f,
            .drag = 2.0f,
            .widthMin = 3.0f,
            .widthMax = 5.0f,
            .tailMin = 12.0f,
            .tailMax = 20.0f,
            .palette = &kSmokeColor,
            .paletteCount = 1,
        };
        SpawnFxBurst(rng, smoke);
        return;
    }

    Rng rng(event.serial * 0x27D4EB2Du + 0x165667B1u);
    constexpr Color kThreadColors[2] = {
        Color{196, 22, 34, 255},
        Color{150, 14, 26, 235},
    };
    const HitFxBurstSpec spec{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, 1.0f},
        .count = 3, // 手枪子弹命中产生的通用血丝数量
        .style = HIT_FX_THREAD,
        .angleHalfRange = 1.2f,
        .speedMin = 65.0f,
        .speedMax = 145.0f,
        .yMode = HIT_FX_Y_CONSTANT,
        .yConst = 24.0f,
        .lifeMin = 0.18f,
        .lifeMax = 0.30f,
        .gravityRandom = true,
        .gravityMin = 360.0f,
        .gravityMax = 500.0f,
        .drag = 2.0f,
        .widthMin = 1.0f,
        .widthMax = 1.4f,
        .tailMin = 6.0f,
        .tailMax = 10.0f,
        .randomCurve = true,
        .palette = kThreadColors,
        .paletteCount = 2,
    };
    SpawnFxBurst(rng, spec);
}

} // namespace sf::front::hit_effect
