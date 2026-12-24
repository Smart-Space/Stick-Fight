#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 毛笔：质量主要分布在笔杆与柔软笔头，转动惯量略低于均匀长条；
// 打击冲量柔和，自然下垂接近普通长条武器。
WeaponPhysicsProfile BrushPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.90f;
    profile.impactScale = 0.95f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 毛笔普通攻击：黑色笔杆不参与伤害，只有前端白色毫毛/墨尖（约后 38%）造成接触伤害；
// 基准长度 48 时刃部约从 x=30 开始。
WeaponStrikeProfile BrushStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 0.62f; // 毫毛起点 / 武器长度
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    profile.fullLengthBodyCollision = true; // 笔杆全程参与物理碰撞，仅毫毛造成伤害
    return profile;
}

} // namespace sf::weapon_combat
