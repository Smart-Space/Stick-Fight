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
