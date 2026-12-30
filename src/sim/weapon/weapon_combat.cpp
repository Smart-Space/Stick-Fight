#include "sim/weapon/weapon_combat.h"

namespace sf {

namespace {

WeaponStrikeProfile DefaultStrike() {
    WeaponStrikeProfile profile{};
    profile.enabled = false;
    profile.bladeStart = 0.25f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    return profile;
}

} // namespace

WeaponStrikeProfile ResolveWeaponStrike(WeaponKind kind, const WeaponTuning& tuning) {
    switch (kind) {
    case WeaponKind::Katana:
        return weapon_combat::KatanaStrike(tuning);
    case WeaponKind::Lightsaber:
        return weapon_combat::LightsaberStrike(tuning);
    case WeaponKind::RuyiStaff:
        return weapon_combat::RuyiStaffStrike(tuning);
    case WeaponKind::MagicWand:
        return weapon_combat::MagicWandStrike(tuning);
    case WeaponKind::ThrowingKnife:
        return weapon_combat::ThrowingKnifeStrike(tuning);
    case WeaponKind::Boomerang:
        return weapon_combat::BoomerangStrike(tuning);
    case WeaponKind::Shield:
        return weapon_combat::ShieldStrike(tuning);
    case WeaponKind::Hammer:
        return weapon_combat::HammerStrike(tuning);
    case WeaponKind::MeteorHammer:
        return weapon_combat::MeteorHammerStrike(tuning);
    case WeaponKind::IceCone:
        return weapon_combat::IceConeStrike(tuning);
    case WeaponKind::Bow:
        return weapon_combat::BowStrike(tuning);
    case WeaponKind::PlayingCard:
        return weapon_combat::PlayingCardStrike(tuning);
    case WeaponKind::Brush:
        return weapon_combat::BrushStrike(tuning);
    case WeaponKind::Magnet:
        return weapon_combat::MagnetStrike(tuning);
    case WeaponKind::Shuriken:
        return weapon_combat::ShurikenStrike(tuning);
    case WeaponKind::Bomb:
        return weapon_combat::BombStrike(tuning);
    case WeaponKind::Trident:
        return weapon_combat::TridentStrike(tuning);
    case WeaponKind::Pistol:
    case WeaponKind::AK47:
    case WeaponKind::Laser:
    case WeaponKind::PoisonJar:
    case WeaponKind::Generic:
    default:
        return DefaultStrike();
    }
}

} // namespace sf
