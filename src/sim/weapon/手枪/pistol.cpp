#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 手枪：短而紧凑的金属枪身，质量集中在握把/枪管附近，
// 转动惯量略高于同参数长条近似；打击按常规冲量处理。
WeaponPhysicsProfile PistolPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.10f;
    profile.impactScale = 1.0f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace sf::weapon_physics
