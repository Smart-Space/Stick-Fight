#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 打刀命中特效：少量红色丝线状血液（4 条细血丝，从命中点向外飞散并受重力下坠）。
void SpawnKatana(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x51ED270Bu);
    const Vec2 inward = (LengthSq(event.normal) > 1e-4f) ? Normalize(event.normal) : Vec2{0.0f, 1.0f};
    // 接触法向从武器指向身体内部，特效向外（朝向武器一侧）喷出。
    const Vec2 away = -inward;
    const float baseAngle = std::atan2(away.y, away.x);
    constexpr int kThreadCount = 4;
    for (int i = 0; i < kThreadCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.55f, 1.55f);
        const float speed = rng.Range(70.0f, 165.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.2f, 1.2f), rng.Range(-1.2f, 1.2f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed + rng.Range(25.0f, 70.0f)};
        p.life = rng.Range(0.20f, 0.36f);
        p.gravity = rng.Range(380.0f, 560.0f);
        p.drag = 2.2f;
        p.width = rng.Range(1.0f, 1.5f);
        p.tail = rng.Range(7.0f, 12.0f);
        p.curve = rng.Range(0.0f, 6.2831853f);
        p.color = (i % 2 == 0) ? Color{196, 22, 34, 255} : Color{150, 14, 26, 235};
        p.style = HIT_FX_THREAD;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
