#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 流星锤命中特效：从命中点向外喷出多条弯曲血丝，突出链锤钝击后的血丝飞溅。
void SpawnMeteorHammer(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x6C078965u);
    const Vec2 inward =
        (LengthSq(event.normal) > 1e-4f) ? Normalize(event.normal) : Vec2{0.0f, 1.0f};
    const Vec2 away = -inward;
    const float baseAngle = std::atan2(away.y, away.x);

    constexpr int kThreadCount = 5; // 弯曲血丝数量
    for (int i = 0; i < kThreadCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.7f, 1.7f);
        const float speed = rng.Range(65.0f, 185.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.4f, 1.4f), rng.Range(-1.4f, 1.4f)};
        p.vel = {std::cos(angle) * speed,
                 std::sin(angle) * speed + rng.Range(18.0f, 64.0f)};
        p.life = rng.Range(0.18f, 0.34f);
        p.gravity = rng.Range(360.0f, 580.0f);
        p.drag = 2.2f;
        p.width = rng.Range(0.95f, 1.45f);
        p.tail = rng.Range(7.0f, 13.0f);
        p.curve = rng.Range(0.0f, kTwoPi);
        if (i % 3 == 0) {
            p.color = Color{202, 24, 36, 255};
        } else if (i % 3 == 1) {
            p.color = Color{156, 15, 28, 240};
        } else {
            p.color = Color{178, 19, 32, 235};
        }
        p.style = HIT_FX_THREAD;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
