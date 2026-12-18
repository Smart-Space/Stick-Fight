#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 光剑命中特效：白色火花（短亮线向四周飞溅，略带浅冷白层次）。
void SpawnLightsaber(const HitEvent& event) {
    Rng rng(event.serial * 0x85EBCA6Bu + 0xC2B2AE35u);
    const Vec2 inward = (LengthSq(event.normal) > 1e-4f) ? Normalize(event.normal) : Vec2{0.0f, 1.0f};
    const Vec2 away = -inward;
    const float baseAngle = std::atan2(away.y, away.x);
    constexpr int kSparkCount = 14;
    for (int i = 0; i < kSparkCount; ++i) {
        const float angle = baseAngle + rng.Range(-2.35f, 2.35f);
        const float speed = rng.Range(110.0f, 300.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.8f, 1.8f), rng.Range(-1.8f, 1.8f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
        p.life = rng.Range(0.10f, 0.24f);
        p.gravity = rng.Range(0.0f, 100.0f);
        p.drag = 3.0f;
        p.width = rng.Range(1.0f, 1.7f);
        p.tail = rng.Range(3.5f, 8.0f);
        p.color = (i % 3 == 0) ? Color{255, 255, 255, 255} : Color{226, 243, 255, 235};
        p.style = HIT_FX_SPARK;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
