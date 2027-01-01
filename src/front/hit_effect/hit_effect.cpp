#include <algorithm>
#include <cmath>

#include "front/hit_effect/hit_effect.h"
#include "front/shapes.h"

namespace sf::front {

namespace {

constexpr int kMaxHitEffectParticles = 512;
// 紧凑活动池：[0, gActiveCount) 全部有效；过期时用末尾元素补齐，避免每帧扫描 512 个槽位。
HitEffectParticle gParticles[kMaxHitEffectParticles] = {};
int gActiveCount = 0;
int gOverwriteCursor = 0;

float InvLengthOrZero(Vec2 v) {
    const float len = Length(v);
    return (len > 1e-4f) ? (1.0f / len) : 0.0f;
}

} // namespace

void AddHitEffectParticle(const HitEffectParticle& particle) {
    HitEffectParticle p = particle;
    p.active = 1;
    if (gActiveCount < kMaxHitEffectParticles) {
        gParticles[gActiveCount++] = p;
        return;
    }
    // 池满时覆盖最旧槽位（确定性循环游标），单次生成 O(1)。
    gParticles[gOverwriteCursor] = p;
    gOverwriteCursor = (gOverwriteCursor + 1) % kMaxHitEffectParticles;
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
    case WeaponKind::MagicWand:
        hit_effect::SpawnMagicWand(event); // 魔法棒银白色星点特效（普通攻击与小技能共用）
        break;
    case WeaponKind::IceCone:
        hit_effect::SpawnKatana(event); // 冰锥复用打刀红色血丝特效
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
    case WeaponKind::PoisonJar:
        hit_effect::SpawnPoisonJar(event); // 毒药罐绿色毒液飞溅与毒雾
        break;
    case WeaponKind::Bow:
        hit_effect::SpawnBow(event); // 弓箭暖木色/白色冲击火星与短血丝
        break;
    case WeaponKind::Shield:
        hit_effect::SpawnShield(event);
        break;
    case WeaponKind::Hammer:
        hit_effect::SpawnShield(event); // 锤子打击特效参考盾牌
        break;
    case WeaponKind::MeteorHammer:
        hit_effect::SpawnMeteorHammer(event); // 流星锤专属弯曲血丝
        break;
    case WeaponKind::PlayingCard:
        hit_effect::SpawnKatana(event); // 扑克牌所有命中复用打刀血丝特效
        break;
    case WeaponKind::Brush:
        hit_effect::SpawnBrush(event); // 毛笔普通攻击与小技能使用涂鸦打击特效
        break;
    case WeaponKind::Magnet:
        hit_effect::SpawnKatana(event); // U型磁铁所有技能命中复用血丝特效
        break;
    case WeaponKind::Shuriken:
        hit_effect::SpawnKatana(event); // 手里剑普通攻击与所有技能命中复用血丝特效
        break;
    case WeaponKind::Bomb:
        hit_effect::SpawnKatana(event); // 炸弹所有技能命中复用血丝特效
        break;
    case WeaponKind::Trident:
        hit_effect::SpawnKatana(event); // 三叉戟普通攻击与所有技能命中复用血丝特效
        break;
    case WeaponKind::Generic:
    default:
        break;
    }
}

void hit_effect::SpawnFxBurst(Rng& rng, const HitFxBurstSpec& spec) {
    if (spec.count <= 0 || spec.palette == nullptr || spec.paletteCount <= 0) {
        return;
    }
    float baseAngle = 0.0f;
    if (!spec.fullCircle) {
        const Vec2 away = (LengthSq(spec.normal) > 1e-4f) ? -Normalize(spec.normal)
                                                          : spec.fallbackAway;
        baseAngle = std::atan2(away.y, away.x);
    }
    constexpr float kFullCircleAngle = 6.2831853f;
    for (int i = 0; i < spec.count; ++i) {
        const float angle = spec.fullCircle ? rng.Range(0.0f, kFullCircleAngle)
                            : baseAngle + rng.Range(-spec.angleHalfRange, spec.angleHalfRange);
        const float speed = rng.Range(spec.speedMin, spec.speedMax);
        HitEffectParticle p{};
        if (spec.posSpread > 0.0f) {
            p.pos = spec.point + Vec2{rng.Range(-spec.posSpread, spec.posSpread),
                                      rng.Range(-spec.posSpread, spec.posSpread)};
        } else {
            p.pos = spec.point;
        }
        float velY = std::sin(angle) * speed;
        if (spec.yMode == HIT_FX_Y_RANDOM) {
            velY += rng.Range(spec.yMin, spec.yMax);
        } else if (spec.yMode == HIT_FX_Y_CONSTANT) {
            velY += spec.yConst;
        }
        p.vel = {std::cos(angle) * speed, velY};
        p.life = rng.Range(spec.lifeMin, spec.lifeMax);
        p.gravity = spec.gravityRandom ? rng.Range(spec.gravityMin, spec.gravityMax)
                                       : spec.gravityConst;
        p.drag = spec.drag;
        p.width = rng.Range(spec.widthMin, spec.widthMax);
        p.tail = rng.Range(spec.tailMin, spec.tailMax);
        if (spec.randomCurve) {
            p.curve = rng.Range(0.0f, kFullCircleAngle);
        }
        p.color = spec.palette[(i + spec.paletteOffset) % spec.paletteCount];
        p.style = spec.style;
        AddHitEffectParticle(p);
    }
}

void hit_effect::SpawnGenericSmoke(const HitEvent& event) {
    Rng rng(event.serial * 0x85EBCA6Bu + 0xC2B2AE35u);
    constexpr Color kSmokeColor{235, 239, 242, 220};
    const HitFxBurstSpec spec{
        .point = event.point,
        .normal = event.normal,
        .fallbackAway = {0.0f, 1.0f},
        .count = 5, // 通用消失烟雾粒子数量
        .style = HIT_FX_SMOKE,
        .fullCircle = true,
        .speedMin = 12.0f,
        .speedMax = 38.0f,
        .posSpread = 1.5f,
        .lifeMin = 0.16f,
        .lifeMax = 0.26f,
        .drag = 3.0f,
        .widthMin = 1.5f,
        .widthMax = 2.8f,
        .tailMin = 5.0f,
        .tailMax = 9.0f,
        .palette = &kSmokeColor,
        .paletteCount = 1,
    };
    hit_effect::SpawnFxBurst(rng, spec);
}

void UpdateHitEffects(float dt) {
    const float step = Clamp(dt, 0.0f, 0.05f);
    if (step <= 0.0f || gActiveCount == 0) {
        return;
    }
    for (int i = 0; i < gActiveCount;) {
        HitEffectParticle& p = gParticles[i];
        p.age += step;
        if (p.age >= p.life) {
            p.active = 0;
            gParticles[i] = gParticles[--gActiveCount];
            continue;
        }
        p.vel.y -= p.gravity * step;
        if (p.drag > 0.0f) {
            const float damp = std::max(0.0f, 1.0f - p.drag * step);
            p.vel.x *= damp;
            p.vel.y *= damp;
        }
        p.pos += p.vel * step;
        ++i;
    }
}

void DrawHitEffects(const Camera& cam) {
    if (gActiveCount == 0) {
        return;
    }
    const float zoom = cam.zoom;
    const float halfW = static_cast<float>(cam.screenW) * 0.5f;
    const float halfH = static_cast<float>(cam.screenH) * 0.5f;
    auto ToScreen = [&](Vec2 world) -> Vector2 {
        return {(world.x - cam.centerX) * zoom + halfW, halfH - (world.y - cam.centerY) * zoom};
    };
    constexpr int kThreadSegments = 4;
    const float threadStep = 2.4f / static_cast<float>(kThreadSegments);
    const float threadStepSin = std::sin(threadStep);
    const float threadStepCos = std::cos(threadStep);

    for (int i = 0; i < gActiveCount; ++i) {
        const HitEffectParticle& p = gParticles[i];
        if (p.life <= 0.0f) {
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
        const float lineW = std::max(1.0f, p.width * zoom);

        if (p.style == HIT_FX_SPARK) {
            const float invLen = InvLengthOrZero(p.vel);
            const Vec2 dir = (invLen > 0.0f) ? (p.vel * invLen) : Vec2{1.0f, 0.0f};
            const float tail = p.tail * (1.0f - 0.35f * t);
            const Vector2 head = ToScreen(p.pos);
            const Vector2 tailScreen = ToScreen(p.pos - dir * tail);
            DrawLineEx(head, tailScreen, lineW, color);
            const float headR = std::max(0.8f, lineW * 0.45f);
            DrawFilledCircle(head, headR, color);
        } else if (p.style == HIT_FX_THREAD) {
            // 红色血丝：沿速度方向拖出一条略带弯曲的细线。
            const float invLen = InvLengthOrZero(p.vel);
            const Vec2 dir = (invLen > 0.0f) ? (p.vel * invLen) : Vec2{1.0f, 0.0f};
            const Vec2 side = {-dir.y, dir.x};
            Vector2 pts[kThreadSegments + 1];
            const float baseAngle = p.curve + p.age * 5.0f;
            float sinA = std::sin(baseAngle);
            float cosA = std::cos(baseAngle);
            for (int s = 0; s <= kThreadSegments; ++s) {
                const float u = static_cast<float>(s) / static_cast<float>(kThreadSegments);
                const float bow = sinA * p.tail * 0.16f * u;
                const Vec2 world = p.pos - dir * (p.tail * u) + side * bow;
                pts[s] = ToScreen(world);
                const float nextSin = sinA * threadStepCos + cosA * threadStepSin;
                const float nextCos = cosA * threadStepCos - sinA * threadStepSin;
                sinA = nextSin;
                cosA = nextCos;
            }
            for (int s = 0; s < kThreadSegments; ++s) {
                DrawLineEx(pts[s], pts[s + 1], lineW, color);
            }
        } else if (p.style == HIT_FX_SMOKE) {
            const float radius = std::max(1.0f, (p.width + t * p.tail) * zoom);
            DrawFilledCircle(ToScreen(p.pos), radius, color);
        } else if (p.style == HIT_FX_STAR) {
            // 银白色星点：两条交叉短星芒 + 中心亮点，随时间淡出并缓慢旋转。
            const float arm = p.tail * (1.0f - 0.25f * t);
            const float angle = p.curve + p.age * 4.2f;
            const Vec2 axis{std::cos(angle), std::sin(angle)};
            const Vec2 perp{-axis.y, axis.x};
            const Vector2 center = ToScreen(p.pos);
            const Vector2 axisA = ToScreen(p.pos - axis * arm);
            const Vector2 axisB = ToScreen(p.pos + axis * arm);
            const Vector2 perpA = ToScreen(p.pos - perp * arm);
            const Vector2 perpB = ToScreen(p.pos + perp * arm);
            DrawLineEx(axisA, axisB, lineW, color);
            DrawLineEx(perpA, perpB, lineW, color);
            DrawFilledCircle(center, std::max(0.8f, lineW * 0.62f), color);
        } else if (p.style == HIT_FX_INK_BLOB) {
            // 涂鸦墨团：圆润主墨团 + 环绕飞溅的三颗小墨滴，随存续时间略扩散并淡出。
            const float baseR = std::max(1.2f, (p.width + p.tail * t) * zoom);
            DrawFilledCircle(ToScreen(p.pos), baseR, color);
            const float spin = p.curve + p.age * 2.4f;
            for (int k = 0; k < 3; ++k) {
                const float angle = spin + static_cast<float>(k) * 2.0943951f;
                const float dist = (p.width * 1.9f + p.tail * 1.4f) * (0.55f + 0.35f * t);
                const Vec2 world = p.pos + Vec2{std::cos(angle), std::sin(angle)} * dist;
                const float dotR = std::max(0.7f, baseR * (k == 0 ? 0.46f : 0.32f));
                DrawFilledCircle(ToScreen(world), dotR, color);
            }
        }
    }
}

void ClearHitEffects() {
    for (int i = 0; i < gActiveCount; ++i) {
        gParticles[i].active = 0;
    }
    gActiveCount = 0;
    gOverwriteCursor = 0;
}

} // namespace sf::front
