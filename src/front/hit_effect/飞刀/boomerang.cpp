#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 回旋镖命中特效：褐色木屑火花 + 少量红色血丝，呼应褐色镖身与普通刃割伤。
void SpawnBoomerang(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x45D9F3Bu);
    const Vec2 inward =
        (LengthSq(event.normal) > 1e-4f) ? Normalize(event.normal) : Vec2{0.0f, 1.0f};
    const Vec2 away = -inward;
    const float baseAngle = std::atan2(away.y, away.x);

    constexpr int kChipCount = 6; // 褐色木屑火花数量
    for (int i = 0; i < kChipCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.8f, 1.8f);
        const float speed = rng.Range(70.0f, 190.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.2f, 1.2f), rng.Range(-1.2f, 1.2f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
        p.life = rng.Range(0.08f, 0.18f);
        p.gravity = rng.Range(0.0f, 90.0f);
        p.drag = 3.0f;
        p.width = rng.Range(0.9f, 1.5f);
        p.tail = rng.Range(3.0f, 6.0f);
        p.color = (i % 2 == 0) ? Color{176, 124, 70, 255} : Color{210, 166, 104, 235};
        p.style = HIT_FX_SPARK;
        AddHitEffectParticle(p);
    }

    constexpr int kThreadCount = 2; // 红色血丝数量
    for (int i = 0; i < kThreadCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.0f, 1.0f);
        const float speed = rng.Range(40.0f, 95.0f);
        HitEffectParticle p{};
        p.pos = event.point;
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed + 18.0f};
        p.life = rng.Range(0.14f, 0.24f);
        p.gravity = rng.Range(320.0f, 460.0f);
        p.drag = 2.5f;
        p.width = rng.Range(0.8f, 1.1f);
        p.tail = rng.Range(4.0f, 7.0f);
        p.curve = rng.Range(0.0f, 6.2831853f);
        p.color = (i == 0) ? Color{186, 24, 34, 255} : Color{142, 14, 24, 225};
        p.style = HIT_FX_THREAD;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
