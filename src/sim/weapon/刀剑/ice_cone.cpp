#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 冰锥：细长冰晶，质量较轻且集中在前端，转动惯量略低于标准长条武器，
// 挥舞轻快；冰体仍有一定重量感，重力下垂力矩略低于普通刀剑。
WeaponPhysicsProfile IceConePhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.92f;
    profile.impactScale = 1.0f;
    profile.gravityTorque = 0.90f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 冰锥普通攻击：设计基准长度 46；握柄（x < 4）不造成伤害，
// 握柄前端的淡蓝色冰锥主体（x 4..46）接触其他角色时结算普通伤害。
WeaponStrikeProfile IceConeStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 4.0f / 46.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    return profile;
}

} // namespace sf::weapon_combat
