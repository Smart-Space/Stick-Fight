#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// AK47：较长的枪身，质量沿枪管与枪托分布，转动惯量在长条近似上略作提高；
// 单手武器的追随与挥舞手感仍由该武器 JSON 的 pendulum 参数调校。
WeaponPhysicsProfile Ak47Physics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.05f;
    profile.impactScale = 1.0f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace sf::weapon_physics
