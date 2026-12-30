#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 手里剑：中心对称的四角轻刃，质量集中在中心，转动惯量小于同长度长条武器；
// 重量与力道仍由该武器 JSON 的 pendulum 调参微调。
WeaponPhysicsProfile ShurikenPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.85f;
    profile.impactScale = 0.90f;
    profile.gravityTorque = 0.90f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 手里剑普通攻击：星形刃体接触造成普通伤害（JSON dmg = 9）。
WeaponStrikeProfile ShurikenStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 0.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    return profile;
}

} // namespace sf::weapon_combat
