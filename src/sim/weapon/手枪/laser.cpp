#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 激光枪：较短枪身，质量沿枪体与枪口分布，转动惯量在长条近似上略作提高。
WeaponPhysicsProfile LaserPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.05f;
    profile.impactScale = 0.5f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace sf::weapon_physics
