#include <algorithm>
#include <cmath>

#include "front/hit_effect/hit_effect.h"
#include "front/shapes.h"

namespace sf::front {

namespace {

constexpr int kMaxHitEffectParticles = 512;
HitEffectParticle gParticles[kMaxHitEffectParticles] = {};
int gNextWrite = 0;

Vec2 SafeNormalize(Vec2 v, Vec2 fallback) {
    const float len = Length(v);
    if (len <= 1e-4f) {
        return fallback;
    }
    return v / len;
}

} // namespace

void AddHitEffectParticle(const HitEffectParticle& particle) {
    HitEffectParticle p = particle;
    p.active = 1;
    // 优先复用空槽，池满时覆盖最旧槽位，避免渲染层动态分配。
    for (int i = 0; i < kMaxHitEffectParticles; ++i) {
        const int slot = (gNextWrite + i) % kMaxHitEffectParticles;
        if (gParticles[slot].active == 0) {
            gParticles[slot] = p;
            gNextWrite = (slot + 1) % kMaxHitEffectParticles;
            return;
        }
    }
    gParticles[gNextWrite] = p;
    gNextWrite = (gNextWrite + 1) % kMaxHitEffectParticles;
}

void SpawnHitEffect(const HitEvent& event) {
    if (event.valid == 0) {
        return;
    }
    if (event.effectKind == HIT_EVENT_GENERIC_SMOKE) {
        hit_effect::SpawnGenericSmoke(event);
        return;
    }
    if (event.effectKind == HIT_EVENT_PISTOL_GRENADE) {
        hit_effect::SpawnPistol(event);
        return;
    }
    switch (static_cast<WeaponKind>(event.weaponKind)) {
    case WeaponKind::Katana:
        hit_effect::SpawnKatana(event);
        break;
    case WeaponKind::Lightsaber:
        hit_effect::SpawnLightsaber(event);
        break;
    case WeaponKind::RuyiStaff:
        hit_effect::SpawnRuyiStaff(event);
        break;
    case WeaponKind::ThrowingKnife:
        hit_effect::SpawnThrowingKnife(event);
        break;
    case WeaponKind::Boomerang:
        hit_effect::SpawnBoomerang(event);
        break;
    case WeaponKind::Pistol:
        hit_effect::SpawnPistol(event);
        break;
    case WeaponKind::AK47:
        hit_effect::SpawnPistol(event); // AK47 击伤特效与手枪小技能一致
        break;
    case WeaponKind::Laser:
        hit_effect::SpawnLaser(event); // 激光枪蓝白/亮黄电火花
        break;
    case WeaponKind::Shield:
        hit_effect::SpawnShield(event);
        break;
    case WeaponKind::Hammer:
        hit_effect::SpawnShield(event); // 锤子打击特效参考盾牌
        break;
    case WeaponKind::Generic:
    default:
        break;
    }
}

void hit_effect::SpawnGenericSmoke(const HitEvent& event) {
    Rng rng(event.serial * 0x85EBCA6Bu + 0xC2B2AE35u);
    constexpr int kPuffCount = 5; // 通用消失烟雾粒子数量
    for (int i = 0; i < kPuffCount; ++i) {
        const float angle = rng.Range(0.0f, 6.2831853f);
        const float speed = rng.Range(12.0f, 38.0f);
        HitEffectParticle p{};
        p.pos = event.point + Vec2{rng.Range(-1.5f, 1.5f), rng.Range(-1.5f, 1.5f)};
        p.vel = {std::cos(angle) * speed, std::sin(angle) * speed};
        p.life = rng.Range(0.16f, 0.26f);
        p.drag = 3.0f;
        p.width = rng.Range(1.5f, 2.8f);
        p.tail = rng.Range(5.0f, 9.0f);
        p.color = Color{235, 239, 242, 220};
        p.style = HIT_FX_SMOKE;
        AddHitEffectParticle(p);
    }
}

void UpdateHitEffects(float dt) {
    const float step = Clamp(dt, 0.0f, 0.05f);
    if (step <= 0.0f) {
        return;
    }
    for (HitEffectParticle& p : gParticles) {
        if (p.active == 0) {
            continue;
        }
        p.age += step;
        if (p.age >= p.life) {
            p.active = 0;
            continue;
        }
        p.vel.y -= p.gravity * step;
        if (p.drag > 0.0f) {
            const float damp = std::max(0.0f, 1.0f - p.drag * step);
            p.vel.x *= damp;
            p.vel.y *= damp;
        }
        p.pos += p.vel * step;
    }
}

void DrawHitEffects(const Camera& cam) {
    for (const HitEffectParticle& p : gParticles) {
        if (p.active == 0 || p.life <= 0.0f) {
            continue;
        }
        const float t = Clamp(p.age / p.life, 0.0f, 1.0f);
        const float fade = 1.0f - t;
        Color color = p.color;
        color.a = static_cast<unsigned char>(
            Clamp(static_cast<float>(p.color.a) * fade, 0.0f, 255.0f));
        if (color.a == 0) {
            continue;
        }
        const Vec2 dir = SafeNormalize(p.vel, {1.0f, 0.0f});
        const float lineW = std::max(1.0f, p.width * cam.zoom);

        if (p.style == HIT_FX_SPARK) {
            const float tail = p.tail * (1.0f - 0.35f * t);
            const Vec2 tailPoint = p.pos - dir * tail;
            DrawLineEx(cam.ToScreen(p.pos), cam.ToScreen(tailPoint), lineW, color);
            const float headR = std::max(0.8f, lineW * 0.45f);
            DrawFilledCircle(cam.ToScreen(p.pos), headR, color);
        } else if (p.style == HIT_FX_THREAD) {
            // 红色血丝：沿速度方向拖出一条略带弯曲的细线。
            const Vec2 side = {-dir.y, dir.x};
            constexpr int kSegments = 4;
            Vector2 pts[kSegments + 1];
            for (int i = 0; i <= kSegments; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(kSegments);
                const float bow = std::sin(p.curve + u * 2.4f + p.age * 5.0f) * p.tail * 0.16f * u;
                const Vec2 world = p.pos - dir * (p.tail * u) + side * bow;
                pts[i] = cam.ToScreen(world);
            }
            for (int i = 0; i < kSegments; ++i) {
                DrawLineEx(pts[i], pts[i + 1], lineW, color);
            }
        } else if (p.style == HIT_FX_SMOKE) {
            const float radius = std::max(1.0f, (p.width + t * p.tail) * cam.zoom);
            DrawFilledCircle(cam.ToScreen(p.pos), radius, color);
        }
    }
}

void ClearHitEffects() {
    for (HitEffectParticle& p : gParticles) {
        p.active = 0;
    }
    gNextWrite = 0;
}

} // namespace sf::front
