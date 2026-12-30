#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 炸弹：黑色球形弹体，质量集中在球心附近，挥动惯量略小于同长度杆状武器；
// 手枪类不造成普通接触伤害，物理碰撞用于手持时格挡/推开其他武器与投射物。
WeaponPhysicsProfile BombPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.85f; // 球形弹体质量集中，转动惯量偏小
    profile.impactScale = 0.95f;                         // 球形弹体打击冲量略低于长条武器
    profile.gravityTorque = 0.95f;                       // 球形配重自然下垂趋势
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 炸弹普通攻击：手枪类不造成普通接触伤害；整颗球形弹体（含握持处）按圆盘参与物理碰撞。
WeaponStrikeProfile BombStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = false;
    profile.bladeStart = 0.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    profile.bodyShape = WeaponBodyShape::Disc;
    profile.bodyRadiusScale = 10.0f / 24.0f; // 球形弹体半径 = 武器长度 * 该比例
    return profile;
}

} // namespace sf::weapon_combat
