#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 毒药罐：圆底烧杯内装有较重毒液，质量集中在瓶身前端，转动惯量略高于同长度长条；
// 玻璃瓶身较轻巧，打击冲量偏小，自然下垂趋势稍明显。具体数值由 JSON 的 pendulum 微调。
WeaponPhysicsProfile PoisonJarPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.12f; // 圆底瓶身+毒液使惯量偏大
    profile.impactScale = 0.62f;                         // 玻璃瓶身打击冲量较小
    profile.gravityTorque = 1.05f;                       // 液体重量使自然下垂略明显
    return profile;
}

} // namespace sf::weapon_physics
