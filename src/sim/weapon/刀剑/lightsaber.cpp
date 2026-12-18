#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 光剑：能量剑身几乎无质量，主要质量集中在剑柄，转动惯量较低、挥舞更快；
// 灼热剑刃的打击略强，同时重力下垂力矩较小。
WeaponPhysicsProfile LightsaberPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.62f;
    profile.impactScale = 1.25f;
    profile.gravityTorque = 0.80f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 光剑普通攻击：草图基准长度 48，剑柄 0.5..8.5、金色护手 8.5..10、
// 剑身 10..48；只有护手之后的整段剑身接触造成普通伤害，手柄与护手不参与伤害。
WeaponStrikeProfile LightsaberStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 10.0f / 48.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    profile.hitstopTicks = 3;
    return profile;
}

} // namespace sf::weapon_combat
