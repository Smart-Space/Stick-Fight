#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

void SpawnPistol(const HitEvent& event) {
    if (event.effectKind == HIT_EVENT_PISTOL_GRENADE) {
        Rng rng(event.serial * 0x9E3779B9u + 0xA341316Cu);
        constexpr int kExplosionSparkCount = 10; // 榴弹专属爆炸火星数量
        constexpr int kExplosionSmokeCount = 7; // 榴弹专属爆炸烟团数量
        for (int i = 0; i < kExplosionSparkCount; ++i) {
            const float angle = rng.Range(0.0f, 6.2831853f);
            const float speed = rng.Range(90.0f, 230.0f);
            HitEffectParticle p{};
            p.pos = event.point;
            p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
            p.life = rng.Range(0.18f, 0.32f);
            p.gravity = 180.0f;
            p.drag = 1.5f;
            p.width = rng.Range(1.2f, 2.0f);
            p.tail = rng.Range(8.0f, 15.0f);
            p.color = (i % 2 == 0) ? Color{255, 190, 75, 255} : Color{245, 235, 205, 255};
            p.style = HIT_FX_SPARK;
            AddHitEffectParticle(p);
        }
        for (int i = 0; i < kExplosionSmokeCount; ++i) {
            const float angle = rng.Range(0.0f, 6.2831853f);
            const float speed = rng.Range(18.0f, 64.0f);
            HitEffectParticle p{};
            p.pos = event.point + Vec2{rng.Range(-3.0f, 3.0f), rng.Range(-3.0f, 3.0f)};
            p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
            p.life = rng.Range(0.28f, 0.48f);
            p.drag = 2.0f;
            p.width = rng.Range(3.0f, 5.0f);
            p.tail = rng.Range(12.0f, 20.0f);
            p.color = Color{116, 113, 108, 225};
            p.style = HIT_FX_SMOKE;
            AddHitEffectParticle(p);
        }
        return;
    }

    Rng rng(event.serial * 0x27D4EB2Du + 0x165667B1u);
    const Vec2 away = (LengthSq(event.normal) > 1e-4f) ? -Normalize(event.normal)
                                                       : Vec2{0.0f, 1.0f};
    const float baseAngle = std::atan2(away.y, away.x);
    constexpr int kPistolBloodThreadCount = 3; // 手枪子弹命中产生的通用血丝数量
    for (int i = 0; i < kPistolBloodThreadCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.2f, 1.2f);
        const float speed = rng.Range(65.0f, 145.0f);
        HitEffectParticle p{};
        p.pos = event.point;
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed + 24.0f};
        p.life = rng.Range(0.18f, 0.30f);
        p.gravity = rng.Range(360.0f, 500.0f);
        p.drag = 2.0f;
        p.width = rng.Range(1.0f, 1.4f);
        p.tail = rng.Range(6.0f, 10.0f);
        p.curve = rng.Range(0.0f, 6.2831853f);
        p.color = (i % 2 == 0) ? Color{196, 22, 34, 255} : Color{150, 14, 26, 235};
        p.style = HIT_FX_THREAD;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
