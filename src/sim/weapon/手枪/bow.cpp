#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 弓箭：木制弯弓质量集中在弓臂两端，转动惯量略低于均匀长条；
// 作为枪械类不参与普通接触伤害，只在与投射物/飞回武器碰撞时提供格挡反作用。
WeaponPhysicsProfile BowPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.92f;
    profile.impactScale = 0.90f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 弓箭普通攻击：与手枪类一致不造成普通接触伤害，但手持碰撞体必须匹配竖立的弯弓：
// 采样点沿握点局部 +Y/-Y 弓臂展开（半长 = 长度 * 0.48，约对应设计基准 ±18.4），
// 使其他近战武器/投射物能像撞到实体弓身一样被格挡，而不是撞到朝向敌人的隐形长条。
WeaponStrikeProfile BowStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = false;
    profile.bladeStart = 0.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    profile.bodyShape = WeaponBodyShape::PerpendicularLine;
    profile.bodyRadiusScale = 0.48f; // 弓臂半高 / 武器长度
    return profile;
}

} // namespace sf::weapon_combat
