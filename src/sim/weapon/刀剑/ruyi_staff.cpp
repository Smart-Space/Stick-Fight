#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

WeaponPhysicsProfile RuyiStaffPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.12f;
    profile.impactScale = 1.15f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

WeaponStrikeProfile RuyiStaffStrike(const WeaponTuning& tuning) {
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
