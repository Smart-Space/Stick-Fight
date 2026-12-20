#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 毒药罐命中特效：绿色毒液飞溅（短亮线液滴）+ 浅绿色毒雾小烟团。
void SpawnPoisonJar(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x7F4A7C15u);
    const Vec2 inward =
        (LengthSq(event.normal) > 1e-4f) ? Normalize(event.normal) : Vec2{0.0f, 1.0f};
    const Vec2 away = -inward;
    const float baseAngle = std::atan2(away.y, away.x);

    constexpr int kPoisonSplashCount = 9; // 毒液飞溅液滴数量
    constexpr Color kPoisonSplashColors[3] = {
        Color{118, 226, 104, 245}, // 鲜绿毒液
        Color{74, 196, 92, 235},   // 深绿毒液
        Color{208, 250, 152, 235}, // 亮黄绿高光
    };
    for (int i = 0; i < kPoisonSplashCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.75f, 1.75f);
        const float speed = rng.Range(70.0f, 225.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.2f, 1.2f), rng.Range(-1.2f, 1.2f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
        p.life = rng.Range(0.14f, 0.30f);
        p.gravity = rng.Range(210.0f, 360.0f);
        p.drag = 2.4f;
        p.width = rng.Range(1.0f, 1.8f);
        p.tail = rng.Range(4.0f, 9.0f);
        p.color = kPoisonSplashColors[i % 3];
        p.style = HIT_FX_SPARK;
        AddHitEffectParticle(p);
    }

    constexpr int kPoisonMistCount = 4; // 毒雾小烟团数量
    for (int i = 0; i < kPoisonMistCount; ++i) {
        const float angle = rng.Range(0.0f, 6.2831853f);
        const float speed = rng.Range(14.0f, 48.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-2.4f, 2.4f), rng.Range(-2.4f, 2.4f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed + 8.0f};
        p.life = rng.Range(0.22f, 0.40f);
        p.drag = 2.6f;
        p.width = rng.Range(2.4f, 4.2f);
        p.tail = rng.Range(7.0f, 13.0f);
        p.color = (i % 2 == 0) ? Color{96, 206, 108, 205} : Color{154, 234, 138, 175};
        p.style = HIT_FX_SMOKE;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
