#include <algorithm>

#include "sim/weapon/weapon_physics.h"

namespace sf {

namespace {

WeaponPhysicsProfile GenericPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning);
    profile.impactScale = 1.0f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace

float WeaponBaseInertia(const WeaponTuning& tuning) {
    const float length = std::max(4.0f, tuning.length);
    const float weight = std::max(0.05f, tuning.weight);
    return std::max(1.0f, weight * length * length / 3.0f);
}

WeaponPhysicsProfile ResolveWeaponPhysics(WeaponKind kind, const WeaponTuning& tuning) {
    switch (kind) {
    case WeaponKind::Katana:
        return weapon_physics::KatanaPhysics(tuning);
    case WeaponKind::Lightsaber:
        return weapon_physics::LightsaberPhysics(tuning);
    case WeaponKind::RuyiStaff:
        return weapon_physics::RuyiStaffPhysics(tuning);
    case WeaponKind::MagicWand:
        return weapon_physics::MagicWandPhysics(tuning);
    case WeaponKind::ThrowingKnife:
        return weapon_physics::ThrowingKnifePhysics(tuning);
    case WeaponKind::Boomerang:
        return weapon_physics::BoomerangPhysics(tuning);
    case WeaponKind::Pistol:
        return weapon_physics::PistolPhysics(tuning);
    case WeaponKind::Shield:
        return weapon_physics::ShieldPhysics(tuning);
    case WeaponKind::AK47:
        return weapon_physics::Ak47Physics(tuning);
    case WeaponKind::Laser:
        return weapon_physics::LaserPhysics(tuning);
    case WeaponKind::Hammer:
        return weapon_physics::HammerPhysics(tuning);
    case WeaponKind::MeteorHammer:
        return weapon_physics::MeteorHammerPhysics(tuning);
    case WeaponKind::PoisonJar:
        return weapon_physics::PoisonJarPhysics(tuning);
    case WeaponKind::IceCone:
        return weapon_physics::IceConePhysics(tuning);
    case WeaponKind::Bow:
        return weapon_physics::BowPhysics(tuning);
    case WeaponKind::PlayingCard:
        return weapon_physics::PlayingCardPhysics(tuning);
    case WeaponKind::Brush:
        return weapon_physics::BrushPhysics(tuning);
    case WeaponKind::Magnet:
        return weapon_physics::MagnetPhysics(tuning);
    case WeaponKind::Shuriken:
        return weapon_physics::ShurikenPhysics(tuning);
    case WeaponKind::Bomb:
        return weapon_physics::BombPhysics(tuning);
    case WeaponKind::Trident:
        return weapon_physics::TridentPhysics(tuning);
    case WeaponKind::Generic:
    default:
        return GenericPhysics(tuning);
    }
}

} // namespace sf
