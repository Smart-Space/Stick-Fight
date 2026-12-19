#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 激光枪命中特效：蓝白/亮黄电火花，贴合黄蓝配色激光武器。
void SpawnLaser(const HitEvent& event) {
    Rng rng(event.serial * 0x85EBCA6Bu + 0x9E3779B9u);
    const Vec2 inward = (LengthSq(event.normal) > 1e-4f) ? Normalize(event.normal) : Vec2{0.0f, 1.0f};
    const Vec2 away = -inward;
    const float baseAngle = std::atan2(away.y, away.x);
    constexpr Color kLaserSparkColors[3] = {
        Color{255, 255, 255, 255}, // 白色核心
        Color{253, 224, 71, 240},  // 亮黄
        Color{96, 165, 250, 240},  // 激光蓝
    };
    constexpr int kSparkCount = 12;
    for (int i = 0; i < kSparkCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.85f, 1.85f);
        const float speed = rng.Range(95.0f, 270.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.4f, 1.4f), rng.Range(-1.4f, 1.4f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
        p.life = rng.Range(0.09f, 0.22f);
        p.gravity = rng.Range(0.0f, 120.0f);
        p.drag = 3.0f;
        p.width = rng.Range(0.9f, 1.6f);
        p.tail = rng.Range(4.0f, 9.0f);
        p.color = kLaserSparkColors[(i % 3 == 0) ? 0 : ((i % 3 == 1) ? 2 : 1)];
        p.style = HIT_FX_SPARK;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
