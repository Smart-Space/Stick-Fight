#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 盾牌命中特效：蓝/银/红盾面配色的短促金属火花 + 少量灰白烟尘，突出钝击感。
void SpawnShield(const HitEvent& event) {
    Rng rng(event.serial * 0x85EBCA6Bu + 0x27D4EB2Fu);
    const Vec2 inward =
        (LengthSq(event.normal) > 1e-4f) ? Normalize(event.normal) : Vec2{0.0f, 1.0f};
    const Vec2 away = -inward;
    const float baseAngle = std::atan2(away.y, away.x);

    constexpr Color kShieldColors[3] = {
        Color{70, 138, 236, 255},  // 盾心蓝
        Color{214, 221, 230, 255}, // 盾环银
        Color{226, 58, 66, 255},   // 盾缘红
    };
    constexpr int kSparkCount = 7;
    for (int i = 0; i < kSparkCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.5f, 1.5f);
        const float speed = rng.Range(80.0f, 220.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.0f, 1.0f), rng.Range(-1.0f, 1.0f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
        p.life = rng.Range(0.08f, 0.18f);
        p.gravity = rng.Range(40.0f, 160.0f);
        p.drag = 3.2f;
        p.width = rng.Range(0.9f, 1.5f);
        p.tail = rng.Range(3.5f, 7.0f);
        p.color = kShieldColors[i % 3];
        p.style = HIT_FX_SPARK;
        AddHitEffectParticle(p);
    }

    constexpr int kPuffCount = 2;
    for (int i = 0; i < kPuffCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.0f, 1.0f);
        const float speed = rng.Range(18.0f, 46.0f);
        HitEffectParticle p{};
        p.pos = event.point;
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed + 8.0f};
        p.life = rng.Range(0.14f, 0.22f);
        p.drag = 3.5f;
        p.width = rng.Range(1.6f, 2.4f);
        p.tail = rng.Range(4.0f, 7.0f);
        p.color = Color{225, 229, 235, 180};
        p.style = HIT_FX_SMOKE;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
