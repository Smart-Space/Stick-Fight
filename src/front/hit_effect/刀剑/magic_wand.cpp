#include <cmath>

#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 魔法棒命中特效：银白色星点（四角星光）从命中点向四周飘散并闪烁，
// 普通攻击与小技能命中共用同一套特效。
void SpawnMagicWand(const HitEvent& event) {
    Rng rng(event.serial * 0x9E3779B9u + 0x7F4A7C15u);
    const Vec2 inward =
        (LengthSq(event.normal) > 1e-4f) ? Normalize(event.normal) : Vec2{0.0f, 1.0f};
    const Vec2 away = -inward;
    const float baseAngle = std::atan2(away.y, away.x);

    constexpr Color kStarColors[3] = {
        Color{255, 255, 255, 255}, // 亮白星核
        Color{232, 240, 252, 245}, // 银白
        Color{205, 220, 240, 235}, // 淡银蓝
    };
    constexpr int kStarCount = 14; // 银白星点粒子数量
    for (int i = 0; i < kStarCount; ++i) {
        const float angle = baseAngle + rng.Range(-2.55f, 2.55f);
        const float speed = rng.Range(24.0f, 138.0f); // 星点飞散初速度（世界单位/秒）
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.4f, 1.4f), rng.Range(-1.4f, 1.4f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed + rng.Range(8.0f, 34.0f)};
        p.life = rng.Range(0.22f, 0.46f);     // 星点寿命（秒）
        p.gravity = rng.Range(24.0f, 78.0f);  // 轻微下坠（世界单位/秒²）
        p.drag = 2.4f;                        // 速度衰减（每秒比例）
        p.width = rng.Range(0.9f, 1.5f);      // 星芒线宽（世界单位）
        p.tail = rng.Range(4.2f, 8.0f);       // 星芒臂长（世界单位）
        p.curve = rng.Range(0.0f, 6.2831853f); // 星芒旋转初始相位
        p.color = kStarColors[i % 3];
        p.style = HIT_FX_STAR;
        AddHitEffectParticle(p);
    }
}

} // namespace sf::front::hit_effect
