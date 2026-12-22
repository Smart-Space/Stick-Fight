#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 弓箭命中特效：暖木色/白色箭矢冲击火星 + 少量红色血丝，区别于激光枪的蓝黄电火花。
void SpawnBow(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x7F4A7C15u);
    const Vec2 away = (LengthSq(event.normal) > 1e-4f) ? -Normalize(event.normal)
                                                      : Vec2{0.0f, 1.0f};
    const float baseAngle = std::atan2(away.y, away.x);
    constexpr int kBowSparkCount = 8; // 弓箭命中溅射火星数量
    constexpr Color kBowSparkColors[3] = {
        Color{255, 255, 255, 255}, // 白色箭头高光
        Color{246, 214, 154, 240}, // 浅木色亮屑
        Color{202, 150, 88, 235},  // 木色碎屑
    };
    for (int i = 0; i < kBowSparkCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.55f, 1.55f);
        const float speed = rng.Range(80.0f, 235.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.2f, 1.2f), rng.Range(-1.2f, 1.2f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
        p.life = rng.Range(0.10f, 0.22f);
        p.gravity = rng.Range(40.0f, 160.0f);
        p.drag = 2.6f;
        p.width = rng.Range(0.9f, 1.5f);
        p.tail = rng.Range(4.0f, 8.5f);
        p.color = kBowSparkColors[i % 3];
        p.style = HIT_FX_SPARK;
        AddHitEffectParticle(p);
    }

    constexpr int kBowThreadCount = 2; // 弓箭命中短血丝数量
    for (int i = 0; i < kBowThreadCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.05f, 1.05f);
        const float speed = rng.Range(58.0f, 120.0f);
        HitEffectParticle p{};
        p.pos = event.point;
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed + 20.0f};
        p.life = rng.Range(0.18f, 0.28f);
        p.gravity = rng.Range(340.0f, 460.0f);
        p.drag = 2.0f;
        p.width = rng.Range(0.9f, 1.25f);
        p.tail = rng.Range(5.0f, 8.0f);
        p.curve = rng.Range(0.0f, 6.2831853f);
        p.color = (i == 0) ? Color{196, 22, 34, 255} : Color{150, 14, 26, 230};
        p.style = HIT_FX_THREAD;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
