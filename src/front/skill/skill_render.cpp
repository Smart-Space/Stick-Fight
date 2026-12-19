#include <algorithm>
#include <cmath>

#include <raylib.h>

#include "front/shapes.h"
#include "front/skill/skill_render.h"
#include "front/stickman/stickman_render.h"
#include "front/weapon/weapon_render.h"
#include "sim/math.h"
#include "sim/types.h"

namespace sf::front {

namespace {

// D9 技能渲染参数（全部为世界单位或 0..255 颜色分量）。
constexpr int kOrbAlpha = 128;                    // 大光球填充透明度（0..255，约 50%）
constexpr float kCrescentOuterRadius = 32.0f;     // 新月形冲击波外弧半径（世界单位）
constexpr float kCrescentInnerRadius = 24.0f;     // 新月中部内弧半径（世界单位，尖端收窄）
constexpr float kCrescentHalfAngle = 1.08f;       // 新月半张角（rad，约 62°）
constexpr int kCrescentArcSegments = 10;          // 新月弧线分段数
constexpr int kCrescentPointCount = (kCrescentArcSegments + 1) * 2; // 三角带顶点数量
constexpr float kWeaponRenderMinLength = 4.0f;    // 投掷武器渲染长度下限（世界单位）

Color ActorBaseColor(const World& world, int actorIndex) {
    if (actorIndex >= 0 && actorIndex < MAX_ACTORS && world.actors[actorIndex].active != 0) {
        return DefaultStickmanLook(actorIndex).body;
    }
    if (actorIndex >= 0 && actorIndex < MAX_ACTORS) {
        return DefaultStickmanLook(actorIndex).body;
    }
    return Color{255, 255, 255, 255};
}

void DrawOrb(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));
    const float radius = std::max(0.5f, entity.radius * cam.zoom);
    if (static_cast<WeaponKind>(entity.weaponKind) == WeaponKind::RuyiStaff) {
        DrawFilledCircle(cam.ToScreen(pos), radius, Color{255, 188, 35, 185});
        DrawFilledCircle(cam.ToScreen(pos - entity.dir * (entity.radius * 0.22f)),
                    std::max(0.8f, radius * 0.38f), Color{255, 244, 176, 230});
        return;
    }
    const Color color{base.r, base.g, base.b, static_cast<unsigned char>(kOrbAlpha)};
    DrawFilledCircle(cam.ToScreen(pos), radius, color);
}

void DrawThrownWeapon(const World& world, const SkillEntity& entity, Vec2 pos, float alpha,
                      const Camera& cam) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle = WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * a);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));
    const float length = std::max(kWeaponRenderMinLength, entity.length);

    WeaponRenderContext ctx{};
    ctx.world = &world;
    ctx.actor = (entity.ownerIndex < MAX_ACTORS) ? &world.actors[entity.ownerIndex] : nullptr;
    ctx.cam = &cam;
    ctx.angle = angle;
    ctx.dir = {std::cos(angle), std::sin(angle)};
    ctx.perp = {-ctx.dir.y, ctx.dir.x};
    ctx.length = length;
    // 实体 pos 表示滚动旋转中心，而武器渲染原点在握点：把握点后移半个长度，
    // 使光剑绕自身中点滚动。
    ctx.grip = pos - ctx.dir * (length * 0.5f);
    ctx.alpha = a;
    ctx.actorColor = base;

    switch (static_cast<WeaponKind>(entity.weaponKind)) {
    case WeaponKind::Lightsaber:
        weapon::DrawLightsaber(ctx);
        break;
    case WeaponKind::Katana:
        weapon::DrawKatana(ctx);
        break;
    case WeaponKind::ThrowingKnife:
        weapon::DrawThrowingKnife(ctx);
        break;
    case WeaponKind::Boomerang:
        weapon::DrawBoomerang(ctx);
        break;
    case WeaponKind::Pistol:
        weapon::DrawPistol(ctx);
        break;
    case WeaponKind::Generic:
    default:
        weapon::DrawGeneric(ctx);
        break;
    }
}

// 盾牌飞盾：盾面中心与实体位置重合，不按长条武器把握点后移半长。
void DrawThrownShield(const World& world, const SkillEntity& entity, Vec2 pos, float alpha,
                      const Camera& cam) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle = WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * a);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));

    WeaponRenderContext ctx{};
    ctx.world = &world;
    ctx.actor = (entity.ownerIndex < MAX_ACTORS) ? &world.actors[entity.ownerIndex] : nullptr;
    ctx.cam = &cam;
    ctx.angle = angle;
    ctx.dir = {std::cos(angle), std::sin(angle)};
    ctx.perp = {-ctx.dir.y, ctx.dir.x};
    ctx.length = std::max(kWeaponRenderMinLength, entity.length);
    ctx.grip = pos;
    ctx.alpha = a;
    ctx.actorColor = base;
    weapon::DrawShield(ctx);
}

// 盾牌大招隔离光圈：从小到大扩张的亮色光圈，外/内叠加持有者颜色。
void DrawShieldRing(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));
    const Color bright = LerpColor(base, Color{255, 255, 255, 255}, 0.55f);
    const Color core = LerpColor(base, Color{255, 255, 255, 255}, 0.82f);
    const float zoom = cam.zoom;
    const float outerR = std::max(1.0f, entity.radius) * zoom;
    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float ageT = Clamp(static_cast<float>(entity.ageTicks) / life, 0.0f, 1.0f);
    const float fade = Clamp(1.0f - ageT * ageT, 0.0f, 1.0f);
    if (fade <= 0.001f) {
        return;
    }
    const Vector2 center = cam.ToScreen(pos);
    const float glowW = std::max(2.0f, 7.0f * zoom);
    const float mainW = std::max(1.4f, 3.6f * zoom);

    // 外发光：持有者颜色半透明宽环。
    DrawRing(center, std::max(0.0f, outerR - glowW), outerR, 0.0f, 360.0f, 64,
             Color{base.r, base.g, base.b, static_cast<unsigned char>(125.0f * fade)});
    // 主环：亮色叠加持有者颜色。
    DrawRing(center, std::max(0.0f, outerR - mainW), outerR, 0.0f, 360.0f, 64,
             Color{bright.r, bright.g, bright.b, static_cast<unsigned char>(245.0f * fade)});
    // 内侧细高光，增强光圈层次。
    if (outerR > mainW * 2.2f) {
        DrawRing(center, outerR - mainW * 2.0f, outerR - mainW * 1.25f, 0.0f, 360.0f, 64,
                 Color{core.r, core.g, core.b, static_cast<unsigned char>(190.0f * fade)});
    }
}

void DrawCrescentWave(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam) {
    const Vec2 dir = Normalize(entity.dir);
    if (LengthSq(dir) < 1e-6f) {
        return;
    }
    const Vec2 forward = dir;
    const Vec2 side = {-dir.y, dir.x};
    const Color color = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));

    Vector2 strip[kCrescentPointCount];
    for (int i = 0; i <= kCrescentArcSegments; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kCrescentArcSegments);
        const float theta = -kCrescentHalfAngle + 2.0f * kCrescentHalfAngle * u;
        const Vec2 radial = forward * std::cos(theta) + side * std::sin(theta);
        // 两端内弧半径收到外弧半径形成尖角，中部保留厚度，得到新月形状。
        const float innerRadius =
            kCrescentOuterRadius -
            (kCrescentOuterRadius - kCrescentInnerRadius) * std::sin(kPi * u);
        const Vec2 outerWorld = pos + radial * kCrescentOuterRadius;
        const Vec2 innerWorld = pos + radial * innerRadius;
        strip[i * 2] = cam.ToScreen(innerWorld);
        strip[i * 2 + 1] = cam.ToScreen(outerWorld);
    }
    DrawTriangleStrip(strip, kCrescentPointCount, color);
}

void DrawOutlinedDot(Vector2 center, float radius, Color fill) {
    DrawFilledCircle(center, radius + std::max(1.0f, radius * 0.55f), Color{18, 20, 24, 235});
    DrawFilledCircle(center, radius, fill);
}

// AK47 黄铜弹头：沿飞行方向的尖头弹形，比其它小技能子弹大一圈，带深色描边。
void DrawAk47BrassBullet(const SkillEntity& entity, Vec2 pos, const Camera& cam) {
    Vec2 dir = (LengthSq(entity.vel) > 1e-6f) ? Normalize(entity.vel) : entity.dir;
    if (LengthSq(dir) < 1e-6f) {
        dir = {1.0f, 0.0f};
    }
    const Vec2 side{-dir.y, dir.x};
    const float r = std::max(2.2f, entity.radius * cam.zoom * 1.5f); // 视觉半径比普通子弹大一圈
    auto drawBullet = [&](float scale, Color color) {
        const Vec2 pts[] = {
            pos + dir * (r * 2.4f * scale),
            pos + dir * (r * 1.7f * scale) + side * (r * 0.55f * scale),
            pos + dir * (r * 1.0f * scale) + side * (r * 0.95f * scale),
            pos - dir * (r * 1.4f * scale) + side * (r * 0.9f * scale),
            pos - dir * (r * 1.4f * scale) - side * (r * 0.9f * scale),
            pos + dir * (r * 1.0f * scale) - side * (r * 0.95f * scale),
            pos + dir * (r * 1.7f * scale) - side * (r * 0.55f * scale),
        };
        weapon::DrawPolygon(cam, pts, 7, color);
    };
    drawBullet(1.42f, Color{18, 20, 24, 235});  // 深色描边
    drawBullet(1.0f, Color{212, 175, 55, 255}); // 黄铜弹头
    // 弹头上缘高光。
    DrawLineEx(cam.ToScreen(pos + dir * (r * 1.9f) + side * (r * 0.2f)),
               cam.ToScreen(pos - dir * (r * 0.8f) + side * (r * 0.45f)),
               std::max(1.0f, r * 0.22f), Color{255, 232, 160, 220});
}

void DrawPistolProjectile(const SkillEntity& entity, Vec2 pos, const Camera& cam) {
    if (entity.kind == SKILL_ENTITY_PISTOL_RAY) {
        const Vector2 from = cam.ToScreen(entity.prevPos);
        const Vector2 to = cam.ToScreen(pos);
        const float outlineWidth = std::max(1.0f, cam.zoom);
        const float coreWidth = std::max(2.0f, 2.0f * entity.radius * cam.zoom);
        const float coreRadius = std::max(1.5f, entity.radius * cam.zoom);
        DrawLineEx(from, to, coreWidth + outlineWidth * 2.0f, BLACK);
        DrawFilledCircle(to, coreRadius + outlineWidth, BLACK);
        DrawLineEx(from, to, coreWidth, Color{255, 255, 255, 255});
        DrawFilledCircle(to, coreRadius, Color{255, 255, 255, 255});
    } else if (entity.kind == SKILL_ENTITY_PISTOL_GRENADE) {
        DrawFilledCircle(cam.ToScreen(pos), std::max(2.0f, entity.radius * cam.zoom),
                    Color{67, 73, 78, 255});
        DrawFilledCircle(cam.ToScreen(pos), std::max(1.0f, entity.radius * 0.45f * cam.zoom),
                    Color{147, 153, 157, 255});
    } else if (entity.kind == SKILL_ENTITY_AK47_BURST) {
        // AK47 三连发：暖白色短弹道 + 弹头，深色描边提高对比度。
        const Vector2 from = cam.ToScreen(entity.prevPos);
        const Vector2 to = cam.ToScreen(pos);
        const float head = std::max(1.4f, entity.radius * cam.zoom);
        DrawLineEx(from, to, head * 2.0f + std::max(1.5f, cam.zoom), Color{18, 20, 24, 210});
        DrawLineEx(from, to, head * 2.0f, Color{255, 236, 190, 230});
        DrawOutlinedDot(to, head, Color{255, 248, 220, 255});
    } else if (entity.kind == SKILL_ENTITY_AK47_BULLET) {
        // AK47 单发黄铜弹头。
        DrawAk47BrassBullet(entity, pos, cam);
    } else {
        DrawFilledCircle(cam.ToScreen(pos), std::max(1.0f, entity.radius * cam.zoom),
                    Color{224, 194, 139, 255});
    }
}

// AK47 大招：黄铜色圆形子弹 + 短彗星拖尾（拖尾为持有者颜色）。
void DrawAk47Ultimate(const World& world, const SkillEntity& entity, Vec2 pos,
                      const Camera& cam) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));
    const Vec2 dir = (LengthSq(entity.vel) > 1e-6f) ? Normalize(entity.vel) : Vec2{1.0f, 0.0f};
    constexpr int kTrailSegments = 6;      // 拖尾分段数
    constexpr float kTrailLength = 30.0f;  // 短彗星拖尾长度（世界单位）
    const float zoom = cam.zoom;
    for (int i = 0; i < kTrailSegments; ++i) {
        const float u0 = static_cast<float>(i) / static_cast<float>(kTrailSegments);
        const float u1 = static_cast<float>(i + 1) / static_cast<float>(kTrailSegments);
        const float fade = 1.0f - u0;
        const Color color{base.r, base.g, base.b,
                          static_cast<unsigned char>(Clamp(190.0f * fade, 0.0f, 255.0f))};
        DrawLineEx(cam.ToScreen(pos - dir * (kTrailLength * u0)),
                   cam.ToScreen(pos - dir * (kTrailLength * u1)),
                   std::max(1.0f, (3.5f - 2.2f * u0) * zoom), color);
    }
    DrawFilledCircle(cam.ToScreen(pos), std::max(1.5f, entity.radius * zoom) + std::max(0.8f, zoom),
                Color{18, 20, 24, 220}); // 深色描边
    DrawFilledCircle(cam.ToScreen(pos), std::max(1.5f, entity.radius * zoom),
                Color{212, 175, 55, 255}); // 黄铜色弹头
    DrawFilledCircle(cam.ToScreen(pos), std::max(0.8f, entity.radius * 0.45f * zoom),
                Color{255, 226, 150, 255});
}

// 飞刀大招：单色飞刀（使用者颜色提亮），刀身多边形 + 短柄，不复制手持飞刀的细节。
void DrawKnifeFan(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));
    const Color color = LerpColor(base, Color{255, 255, 255, 255}, 0.45f); // 偏亮的单色
    const Vec2 dir = (LengthSq(entity.dir) > 1e-6f) ? Normalize(entity.dir) : Vec2{1.0f, 0.0f};
    const Vec2 side{-dir.y, dir.x};

    // 刀身：根宽尖细的三角形；短柄与尾环同色。
    const Vec2 bladePts[] = {
        pos + dir * 13.0f,
        pos + dir * 4.0f + side * 2.4f,
        pos - dir * 1.0f + side * 2.0f,
        pos - dir * 1.0f - side * 2.0f,
        pos + dir * 4.0f - side * 2.4f,
    };
    weapon::DrawPolygon(cam, bladePts, 5, color);
    const Vector2 hiltFrom = cam.ToScreen(pos - dir * 1.0f);
    const Vector2 hiltTo = cam.ToScreen(pos - dir * 6.0f);
    DrawLineEx(hiltFrom, hiltTo, std::max(1.0f, cam.zoom * 2.0f), color);
    DrawFilledCircle(cam.ToScreen(pos - dir * 6.5f), std::max(0.8f, cam.zoom * 1.2f), color);
}

// 抛掷中的回旋镖：与手持外观一致，绕自身中点滚动旋转。
void DrawThrownBoomerang(const World& world, const SkillEntity& entity, Vec2 pos, float alpha,
                         const Camera& cam) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle = WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * a);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));
    const float length = std::max(kWeaponRenderMinLength, entity.length);

    WeaponRenderContext ctx{};
    ctx.world = &world;
    ctx.actor = (entity.ownerIndex < MAX_ACTORS) ? &world.actors[entity.ownerIndex] : nullptr;
    ctx.cam = &cam;
    ctx.angle = angle;
    ctx.dir = {std::cos(angle), std::sin(angle)};
    ctx.perp = {-ctx.dir.y, ctx.dir.x};
    ctx.length = length;
    ctx.grip = pos - ctx.dir * (length * 0.5f); // 绕自身中点滚动
    ctx.alpha = a;
    ctx.actorColor = base;
    weapon::DrawBoomerang(ctx);
}

// 回旋镖小技能 2 的双轮光波：持有者颜色偏白，两道反向旋转的弧轮，整体比回旋镖大一圈。
void DrawBoomerangLightWave(const World& world, const SkillEntity& entity, Vec2 pos,
                            const Camera& cam) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));
    const Color color = LerpColor(base, Color{255, 255, 255, 255}, 0.35f); // 持有者颜色偏白
    const float zoom = cam.zoom;
    const float outer = std::max(6.0f, (entity.radius + 14.0f) * zoom); // 大一圈的光波外半径
    const float band = std::max(1.6f, 3.0f * zoom);                     // 光波环带厚度
    const float spin =
        entity.angle * (180.0f / kPi) + static_cast<float>(entity.ageTicks) * 9.0f; // 持续旋转
    const Vector2 center = cam.ToScreen(pos);
    const Color ring{color.r, color.g, color.b, 210};

    // 两道反向旋转的 150° 弧轮错开 180°，构成“双轮光波”。
    DrawRing(center, std::max(0.0f, outer - band), outer, spin, spin + 150.0f, 24, ring);
    DrawRing(center, std::max(0.0f, outer - band * 1.7f), outer - band * 0.4f,
             -spin + 30.0f, -spin + 180.0f, 24, ring);
}

// 回旋镖大招飞镖：拟色（持有者颜色偏白）的迷你 V 形回旋镖。
void DrawBoomerangFan(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex));
    const Color color = LerpColor(base, Color{255, 255, 255, 255}, 0.45f); // 拟色飞镖
    const Vec2 dir = (LengthSq(entity.dir) > 1e-6f) ? Normalize(entity.dir) : Vec2{1.0f, 0.0f};
    const Vec2 side{-dir.y, dir.x};
    const float thick = std::max(1.4f, 2.6f * cam.zoom);

    DrawLineEx(cam.ToScreen(pos + dir * 8.0f), cam.ToScreen(pos - dir * 3.0f + side * 5.0f), thick,
               color);
    DrawLineEx(cam.ToScreen(pos + dir * 8.0f), cam.ToScreen(pos - dir * 3.0f - side * 5.0f), thick,
               color);
    // 中心持有者色小圆点，呼应手持回旋镖的圆形。
    DrawFilledCircle(cam.ToScreen(pos + dir * 2.0f), std::max(1.0f, 1.8f * cam.zoom), color);
}

} // namespace

void DrawSkillEntities(const World& world, float alpha, const Camera& cam) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        const SkillEntity& entity = world.skillEntities[i];
        if (entity.active == 0) {
            continue;
        }
        const Vec2 pos = Lerp(entity.prevPos, entity.pos, a);
        switch (entity.kind) {
        case SKILL_ENTITY_LIGHTSABER_ORB:
            DrawOrb(world, entity, pos, cam);
            break;
        case SKILL_ENTITY_THROWN_WEAPON:
            DrawThrownWeapon(world, entity, pos, a, cam);
            break;
        case SKILL_ENTITY_CRESCENT_WAVE:
            DrawCrescentWave(world, entity, pos, cam);
            break;
        case SKILL_ENTITY_PISTOL_BULLET:
        case SKILL_ENTITY_PISTOL_RAY:
        case SKILL_ENTITY_PISTOL_GRENADE:
        case SKILL_ENTITY_AK47_BURST:
        case SKILL_ENTITY_AK47_BULLET:
            DrawPistolProjectile(entity, pos, cam);
            break;
        case SKILL_ENTITY_AK47_ULT_BULLET:
            DrawAk47Ultimate(world, entity, pos, cam);
            break;
        case SKILL_ENTITY_KNIFE_FAN:
            DrawKnifeFan(world, entity, pos, cam);
            break;
        case SKILL_ENTITY_BOOMERANG_THROWN:
            DrawThrownBoomerang(world, entity, pos, a, cam);
            break;
        case SKILL_ENTITY_BOOMERANG_WAVE:
            DrawBoomerangLightWave(world, entity, pos, cam); // 光波在后，镖身在前
            DrawThrownBoomerang(world, entity, pos, a, cam);
            break;
        case SKILL_ENTITY_BOOMERANG_FAN:
            DrawBoomerangFan(world, entity, pos, cam);
            break;
        case SKILL_ENTITY_SHIELD_THROWN:
            DrawThrownShield(world, entity, pos, a, cam);
            break;
        case SKILL_ENTITY_SHIELD_RING:
            DrawShieldRing(world, entity, pos, cam);
            break;
        case SKILL_ENTITY_NONE:
        default:
            break;
        }
    }
}

} // namespace sf::front
