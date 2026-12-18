#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 飞刀：小型轻刃，质量低、挥动惯量小，打击较弱；
// 重量与力道仍由该武器 JSON 的 pendulum 调参微调。
WeaponPhysicsProfile ThrowingKnifePhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.90f;
    profile.impactScale = 0.85f;
    profile.gravityTorque = 0.90f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 飞刀普通攻击：握点前方的刃部接触造成普通伤害；握点后方的短柄与尾环不参与采样。
WeaponStrikeProfile ThrowingKnifeStrike(const WeaponTuning& tuning) {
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
