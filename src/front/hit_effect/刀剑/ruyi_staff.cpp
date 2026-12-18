#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

void SpawnRuyiStaff(const HitEvent& event) {
    Rng rng(event.serial * 0x85EBCA6Bu + 0xC2B2AE35u);
    const Vec2 inward = (LengthSq(event.normal) > 1e-4f) ? Normalize(event.normal) : Vec2{0.0f, 1.0f};
    const float baseAngle = std::atan2(-inward.y, -inward.x);
    constexpr int kSparkCount = 14; // 金黄色火花粒子数量
    for (int i = 0; i < kSparkCount; ++i) {
        const float angle = baseAngle + rng.Range(-2.35f, 2.35f);
        const float speed = rng.Range(110.0f, 300.0f); // 火花初速度（世界单位/秒）
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.8f, 1.8f), rng.Range(-1.8f, 1.8f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
        p.life = rng.Range(0.10f, 0.24f); // 火花寿命（秒）
        p.gravity = rng.Range(0.0f, 100.0f); // 火花重力（世界单位/秒²）
        p.drag = 3.0f; // 火花速度衰减（每秒比例）
        p.width = rng.Range(1.0f, 1.7f); // 火花线宽（世界单位）
        p.tail = rng.Range(3.5f, 8.0f); // 火花拖尾长度（世界单位）
        p.color = (i % 3 == 0) ? Color{255, 255, 218, 255} : Color{255, 191, 55, 245};
        p.style = HIT_FX_SPARK;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
