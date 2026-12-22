#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 毛笔命中特效（涂鸦打击）：以命中点为中心溅开彩色涂鸦墨团与短促喷溅笔触，
// 配合黑墨/白漆/高饱和颜料颜色，普通攻击与两个小技能命中共用（大招不使用）。
void SpawnBrush(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x517CC1B7u);
    const Vec2 away =
        (LengthSq(event.normal) > 1e-4f) ? -Normalize(event.normal) : Vec2{0.0f, 1.0f};
    const float baseAngle = std::atan2(away.y, away.x);

    constexpr Color kGraffitiColors[5] = {
        Color{20, 20, 24, 245},    // 黑墨
        Color{255, 255, 255, 240}, // 白漆
        Color{255, 205, 40, 240},  // 明黄涂鸦
        Color{46, 205, 255, 235},  // 青蓝涂鸦
        Color{255, 78, 152, 235},  // 品红涂鸦
    };

    // 1) 彩色墨团：主体 + 四散飞溅的小墨滴。
    constexpr int kBlobCount = 11; // 涂鸦墨团粒子数量
    for (int i = 0; i < kBlobCount; ++i) {
        const float angle = baseAngle + rng.Range(-2.8f, 2.8f);
        const float speed = rng.Range(28.0f, 150.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-2.2f, 2.2f), rng.Range(-2.2f, 2.2f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed + rng.Range(8.0f, 36.0f)};
        p.life = rng.Range(0.22f, 0.48f);
        p.gravity = rng.Range(120.0f, 280.0f);
        p.drag = 2.6f;
        p.width = rng.Range(1.6f, 3.4f);
        p.tail = rng.Range(1.2f, 2.8f);
        p.curve = rng.Range(0.0f, 6.2831853f);
        p.color = kGraffitiColors[i % 5];
        p.style = HIT_FX_INK_BLOB;
        AddHitEffectParticle(p);
    }

    // 2) 喷溅笔触：短促彩色亮线，强化“甩笔涂鸦”的动势。
    constexpr int kStreakCount = 8; // 涂鸦喷溅笔触数量
    for (int i = 0; i < kStreakCount; ++i) {
        const float angle = baseAngle + rng.Range(-1.75f, 1.75f);
        const float speed = rng.Range(90.0f, 230.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.2f, 1.2f), rng.Range(-1.2f, 1.2f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
        p.life = rng.Range(0.12f, 0.26f);
        p.gravity = rng.Range(60.0f, 180.0f);
        p.drag = 2.4f;
        p.width = rng.Range(1.2f, 2.1f);
        p.tail = rng.Range(5.0f, 10.0f);
        p.color = kGraffitiColors[(i + 2) % 5];
        p.style = HIT_FX_SPARK;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
