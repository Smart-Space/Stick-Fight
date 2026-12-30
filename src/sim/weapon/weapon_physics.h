#pragma once

#include "sim/weapon/weapons.h"

namespace sf {

// 单把武器的物理剖面（POD）：由 sim/weapon/<武器类型>/<武器名>.cpp 根据
// 基础调参计算，供基础武器物理直接使用。
// - inertia：转动惯量（质量分布），决定追随/受击后的角响应；
// - impactScale：打击冲量倍率，叠加在 WeaponTuning::force 上；
// - gravityTorque：重力力矩倍率，影响武器自然下垂趋势。
struct WeaponPhysicsProfile {
    float inertia = 1.0f;
    float impactScale = 1.0f;
    float gravityTorque = 1.0f;
};

// 基础长条武器转动惯量：质量沿长度按 1/3 分布（weight * L^2 / 3）。
// 各武器实现可在此基础上按自身质量分布缩放。
float WeaponBaseInertia(const WeaponTuning& tuning);

// 按武器类型解析物理剖面；Generic/未知武器使用基础实现。
WeaponPhysicsProfile ResolveWeaponPhysics(WeaponKind kind, const WeaponTuning& tuning);

// 各武器在 <武器类型>/<武器名>.cpp 中实现自己的质量分布与打击响应。
namespace weapon_physics {

WeaponPhysicsProfile KatanaPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile LightsaberPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile RuyiStaffPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile MagicWandPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile ThrowingKnifePhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile BoomerangPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile PistolPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile ShieldPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile Ak47Physics(const WeaponTuning& tuning);
WeaponPhysicsProfile LaserPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile HammerPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile MeteorHammerPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile PoisonJarPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile IceConePhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile BowPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile PlayingCardPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile BrushPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile MagnetPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile ShurikenPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile BombPhysics(const WeaponTuning& tuning);
WeaponPhysicsProfile TridentPhysics(const WeaponTuning& tuning);

} // namespace weapon_physics

} // namespace sf
