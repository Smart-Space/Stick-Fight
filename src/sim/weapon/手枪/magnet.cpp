#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// U 型磁铁：较长的金属磁条，质量沿两条磁臂均匀分布，转动惯量接近标准长条。
// 手枪类不造成普通接触伤害，物理碰撞主要用于格挡/推开其他武器与投射物。
WeaponPhysicsProfile MagnetPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.0f;
    profile.impactScale = 1.0f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// U 型磁铁普通攻击：手枪类不造成普通接触伤害；整条磁铁本体（含握持端）都参与物理碰撞。
WeaponStrikeProfile MagnetStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = false;
    profile.bladeStart = 0.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    return profile;
}

} // namespace sf::weapon_combat
