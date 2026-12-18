#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 打刀：刀身质量沿刃长均匀分布，采用标准长条转动惯量；
// 打击强弱由该武器 JSON 的 pendulum.force 调参决定。
WeaponPhysicsProfile KatanaPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.0f;
    profile.impactScale = 1.0f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 打刀普通攻击：整段刀身（握点/护手处 x=0 到刀尖 x=length）接触造成普通伤害；
// 握点后方的刀柄不参与刃部采样，因此不会造成伤害。
WeaponStrikeProfile KatanaStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 0.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    profile.hitstopTicks = 3;
    return profile;
}

} // namespace sf::weapon_combat
