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
