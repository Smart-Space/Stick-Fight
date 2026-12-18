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
