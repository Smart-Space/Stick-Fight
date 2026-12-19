#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 回旋镖：小型轻刃，挥动惯量与打击强度参考飞刀；V 形双臂略增转动惯量。
// 重量与力道仍由该武器 JSON 的 pendulum 调参微调。
WeaponPhysicsProfile BoomerangPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.95f;
    profile.impactScale = 0.85f;
    profile.gravityTorque = 0.90f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 回旋镖普通攻击：刃部接触造成普通伤害（与飞刀一致），握点中心不单独参与采样。
WeaponStrikeProfile BoomerangStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 0.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    profile.hitstopTicks = 2;
    return profile;
}

} // namespace sf::weapon_combat
