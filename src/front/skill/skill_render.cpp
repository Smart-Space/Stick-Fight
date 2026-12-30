#include <algorithm>
#include <cmath>

#include <raylib.h>

#include "front/render.h"
#include "front/shapes.h"
#include "front/skill/skill_render.h"
#include "front/stickman/stickman_render.h"
#include "front/weapon/weapon_render.h"
#include "sim/math.h"
#include "sim/ragdoll.h"
#include "sim/stickman/stickman.h"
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

Color ActorBaseColor(const World& world, int actorIndex, const WorldRenderStyle* style) {
    if (actorIndex >= 0 && actorIndex < MAX_ACTORS) {
        if (style != nullptr && style->overrideActorColor[actorIndex]) {
            return style->actorColors[actorIndex];
        }
        return MatchStickmanLook(world, actorIndex).body;
    }
    return Color{255, 255, 255, 255};
}

void DrawOrb(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
             const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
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
                      const Camera& cam, const WorldRenderStyle* style) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle = WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * a);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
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

// 旋转激光棍：虚化光影效果，无描边、无实体柄/端帽；多层半透明柔光叠加并带旋转残影。
void DrawThrownLaserBaton(const World& world, const SkillEntity& entity, Vec2 pos, float alpha,
                          const Camera& cam, const WorldRenderStyle* style) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle = WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * a);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const Color deep = LerpColor(base, Color{8, 10, 18, 255}, 0.30f); // 加深主体色，增强光影存在感
    const Color core = LerpColor(base, Color{255, 255, 255, 255}, 0.28f); // 偏色亮芯，避免发白
    const float length = std::max(kWeaponRenderMinLength, entity.length);
    const float halfLen = length * 0.5f;
    const float coreW = std::max(1.6f, 2.2f * cam.zoom);
    const float pulse = 0.92f + 0.08f * std::sin(static_cast<float>(entity.ageTicks) * 0.42f);
    auto alphaByte = [&](float v) -> unsigned char {
        return static_cast<unsigned char>(Clamp(v * pulse, 0.0f, 255.0f));
    };
    auto drawBar = [&](float drawAngle, float width, float drawHalfLen, Color color) {
        const Vec2 d{std::cos(drawAngle), std::sin(drawAngle)};
        const Vec2 h = d * drawHalfLen;
        DrawLineEx(cam.ToScreen(pos - h), cam.ToScreen(pos + h), width, color);
    };

    // 旋转残影：沿角速度反方向铺开数层半透明虚影，表现能量拖影而不是实体剑身。
    const float spinSign = (entity.angularVel >= 0.0f) ? 1.0f : -1.0f;
    for (int i = 3; i >= 1; --i) {
        const float trailAngle = angle - spinSign * static_cast<float>(i) * 0.11f;
        const float trailW = coreW * (1.5f - 0.15f * static_cast<float>(i));
        drawBar(trailAngle, trailW, halfLen * (1.0f - 0.04f * static_cast<float>(i)),
                Color{deep.r, deep.g, deep.b, alphaByte(42.0f)});
    }

    // 外层柔光：多层半透明叠加，保持虚化透明感，不做实心填充或深色轮廓。
    drawBar(angle, coreW * 6.0f, halfLen, Color{deep.r, deep.g, deep.b, alphaByte(32.0f)});
    drawBar(angle, coreW * 3.4f, halfLen, Color{deep.r, deep.g, deep.b, alphaByte(76.0f)});
    drawBar(angle, coreW * 1.8f, halfLen, Color{deep.r, deep.g, deep.b, alphaByte(140.0f)});
    drawBar(angle, coreW * 0.9f, halfLen, Color{base.r, base.g, base.b, alphaByte(210.0f)});
    // 中心偏色亮芯，模拟光影核心而非实体高光。
    drawBar(angle, std::max(1.0f, coreW * 0.34f), halfLen * 0.92f,
            Color{core.r, core.g, core.b, alphaByte(225.0f)});

    // 两端仅保留淡光扩散，不绘制实心端帽。
    const Vec2 d{std::cos(angle), std::sin(angle)};
    const Vec2 ends[2] = {pos - d * halfLen, pos + d * halfLen};
    for (const Vec2& e : ends) {
        DrawFilledCircle(cam.ToScreen(e), coreW * 1.4f,
                         Color{deep.r, deep.g, deep.b, alphaByte(38.0f)});
        DrawFilledCircle(cam.ToScreen(e), coreW * 0.55f,
                         Color{core.r, core.g, core.b, alphaByte(130.0f)});
    }
}

// 抛掷中的盾牌/锤子：圆形武器中心与实体位置重合；锤子按长条武器绕自身中点滚动。
void DrawThrownShield(const World& world, const SkillEntity& entity, Vec2 pos, float alpha,
                      const Camera& cam, const WorldRenderStyle* style) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle = WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * a);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);

    WeaponRenderContext ctx{};
    ctx.world = &world;
    ctx.actor = (entity.ownerIndex < MAX_ACTORS) ? &world.actors[entity.ownerIndex] : nullptr;
    ctx.cam = &cam;
    ctx.angle = angle;
    ctx.dir = {std::cos(angle), std::sin(angle)};
    ctx.perp = {-ctx.dir.y, ctx.dir.x};
    ctx.length = std::max(kWeaponRenderMinLength, entity.length);
    ctx.alpha = a;
    ctx.actorColor = base;
    if (static_cast<WeaponKind>(entity.weaponKind) == WeaponKind::Hammer) {
        // 锤子：实体位置为锤身中点，握点后移半个长度，使锤子绕自身中点滚动。
        ctx.grip = pos - ctx.dir * (ctx.length * 0.5f);
        weapon::DrawHammer(ctx);
        return;
    }
    ctx.grip = pos;
    weapon::DrawShield(ctx);
}

// 盾牌大招隔离光圈：从小到大扩张的亮色光圈，外/内叠加持有者颜色。
void DrawShieldRing(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                    const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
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

void DrawCrescentWave(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                      const WorldRenderStyle* style) {
    const Vec2 dir = Normalize(entity.dir);
    if (LengthSq(dir) < 1e-6f) {
        return;
    }
    const Vec2 forward = dir;
    const Vec2 side = {-dir.y, dir.x};
    const Color color = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);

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
                      const Camera& cam, const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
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
void DrawKnifeFan(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                  const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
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
                         const Camera& cam, const WorldRenderStyle* style) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle = WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * a);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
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
                            const Camera& cam, const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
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
void DrawBoomerangFan(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                      const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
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

// 激光枪技能统一配色：持有者颜色叠加白色（whiteMix）并带半透明 alpha。
Color LaserEffectColor(const World& world, const SkillEntity& entity, float whiteMix,
                       unsigned char alpha, const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    Color color = LerpColor(base, Color{255, 255, 255, 255}, whiteMix);
    color.a = alpha;
    return color;
}

Vec2 LaserNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

void DrawScreenPolyline(const Vector2* pts, int count, float thickness, Color color) {
    if (pts == nullptr || count < 2) {
        return;
    }
    for (int i = 0; i + 1 < count; ++i) {
        DrawLineEx(pts[i], pts[i + 1], thickness, color);
    }
    const float radius = std::max(0.5f, thickness * 0.5f);
    for (int i = 0; i < count; ++i) {
        DrawFilledCircle(pts[i], radius, color);
    }
}

// 闪电：短距离锯齿电弧 + 分叉 + 白色芯线，随存活时间淡出；位置和分叉由实体种子确定。
void DrawLaserLightning(const World& world, const SkillEntity& entity, const Camera& cam,
                        const WorldRenderStyle* style) {
    const int life = std::max(1, entity.lifeTicks);
    const float t = Clamp(static_cast<float>(entity.ageTicks) / static_cast<float>(life), 0.0f, 1.0f);
    const float fade = 1.0f - t;
    if (fade <= 0.001f) {
        return;
    }
    const Vec2 start = entity.origin;
    const Vec2 end = entity.pos;
    const Vec2 delta = end - start;
    const float boltLength = Length(delta);
    if (boltLength < 1e-3f) {
        return;
    }
    const Vec2 dir = delta / boltLength;
    const Vec2 side{-dir.y, dir.x};
    constexpr int kSegments = 10;
    constexpr float kJitter = 5.2f;
    uint32_t seed = static_cast<uint32_t>(entity.spawnTick) * 0x9E3779B9u ^
                    (static_cast<uint32_t>(entity.ownerIndex) * 0x85EBCA6Bu) ^ 0xA341316Cu;
    if (seed == 0u) {
        seed = 1u;
    }
    auto next01 = [&seed]() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return static_cast<float>(seed >> 8) * (1.0f / 16777216.0f);
    };

    Vec2 worldPts[kSegments + 1];
    for (int i = 0; i <= kSegments; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kSegments);
        const float taper = std::sin(kPi * u);
        const float zig = ((i & 1) != 0 ? 1.0f : -1.0f) * 2.2f * taper;
        const float jitter = (next01() * 2.0f - 1.0f) * kJitter * taper;
        worldPts[i] = start + delta * u + side * (zig + jitter);
    }
    worldPts[0] = start;
    worldPts[kSegments] = end;

    Vector2 screenPts[kSegments + 1];
    for (int i = 0; i <= kSegments; ++i) {
        screenPts[i] = cam.ToScreen(worldPts[i]);
    }
    const float zoom = cam.zoom;
    const Color glow = LaserEffectColor(
        world, entity, 0.15f, static_cast<unsigned char>(Clamp(85.0f * fade, 0.0f, 255.0f)), style);
    const Color main = LaserEffectColor(
        world, entity, 0.58f, static_cast<unsigned char>(Clamp(230.0f * fade, 0.0f, 255.0f)), style);
    const Color core{255, 255, 255, static_cast<unsigned char>(Clamp(215.0f * fade, 0.0f, 255.0f))};

    // 两段分叉电弧（先画光晕再画主线）。
    for (int b = 0; b < 2; ++b) {
        const int baseIndex = (b == 0) ? 3 : 6;
        const Vec2 branchStart = worldPts[baseIndex];
        const float sideBias = (b == 0) ? -0.72f : 0.72f;
        Vec2 branchDir = LaserNormalizeOr(side * sideBias + dir * 0.55f +
                                              side * ((next01() * 2.0f - 1.0f) * 0.35f),
                                          side);
        const float branchLen = boltLength * (0.14f + 0.06f * next01());
        const Vec2 branchMid = branchStart + branchDir * (branchLen * 0.55f) +
                               side * ((next01() * 2.0f - 1.0f) * 2.4f);
        const Vec2 branchEnd = branchStart + branchDir * branchLen + dir * (branchLen * 0.15f);
        const Vector2 branchPts[3] = {cam.ToScreen(branchStart), cam.ToScreen(branchMid),
                                      cam.ToScreen(branchEnd)};
        DrawScreenPolyline(branchPts, 3, std::max(1.6f, 3.6f * zoom), glow);
        DrawScreenPolyline(branchPts, 3, std::max(1.0f, 1.3f * zoom), main);
    }

    DrawScreenPolyline(screenPts, kSegments + 1, std::max(2.2f, 6.4f * zoom), glow);
    DrawScreenPolyline(screenPts, kSegments + 1, std::max(1.3f, 2.3f * zoom), main);
    DrawScreenPolyline(screenPts, kSegments + 1, std::max(0.8f, 0.95f * zoom), core);
    // 起点（发射水晶侧）与终点的亮点。
    const float endR = std::max(1.2f, 2.3f * zoom);
    DrawFilledCircle(cam.ToScreen(start), endR * 1.7f, glow);
    DrawFilledCircle(cam.ToScreen(start), endR, main);
    DrawFilledCircle(cam.ToScreen(end), endR * 1.5f, glow);
    DrawFilledCircle(cam.ToScreen(end), endR * 0.85f, core);
}

// 细小激光：持续激光线，沿反射折线路径绘制持有者颜色叠加白色半透明的光束，随持续时间淡出。
void DrawLaserThin(const World& world, const SkillEntity& entity, const Camera& cam,
                   const WorldRenderStyle* style) {
    const int count =
        ClampInt(static_cast<int>(entity.pathPointCount), 0, MAX_SKILL_ENTITY_PATH_POINTS);
    if (count < 2) {
        return;
    }
    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float t = Clamp(static_cast<float>(entity.ageTicks) / life, 0.0f, 1.0f);
    const float fade = Clamp(1.0f - t * t, 0.0f, 1.0f);
    if (fade <= 0.001f) {
        return;
    }
    const float zoom = cam.zoom;
    Vector2 screenPts[MAX_SKILL_ENTITY_PATH_POINTS];
    for (int i = 0; i < count; ++i) {
        screenPts[i] = cam.ToScreen(entity.pathPoints[i]);
    }

    const Color glow = LaserEffectColor(
        world, entity, 0.12f, static_cast<unsigned char>(Clamp(72.0f * fade, 0.0f, 255.0f)), style);
    const Color outer = LaserEffectColor(
        world, entity, 0.42f, static_cast<unsigned char>(Clamp(205.0f * fade, 0.0f, 255.0f)), style);
    const Color inner = LaserEffectColor(
        world, entity, 0.78f, static_cast<unsigned char>(Clamp(240.0f * fade, 0.0f, 255.0f)), style);
    const Color core{255, 255, 255,
                     static_cast<unsigned char>(Clamp(235.0f * fade, 0.0f, 255.0f))};

    // 光束本体：外层光晕 + 持有者色 + 白色芯线，沿着包含反射点的整条折线绘制。
    DrawScreenPolyline(screenPts, count, std::max(2.2f, 5.0f * zoom), glow);
    DrawScreenPolyline(screenPts, count, std::max(1.2f, 2.1f * zoom), outer);
    DrawScreenPolyline(screenPts, count, std::max(0.8f, 1.05f * zoom), inner);
    DrawScreenPolyline(screenPts, count, std::max(0.6f, 0.52f * zoom), core);

    // 枪口端水晶亮点与光束末端亮点。
    const float startR = std::max(1.8f, 3.2f * zoom);
    DrawFilledCircle(screenPts[0], startR * 1.6f, glow);
    DrawFilledCircle(screenPts[0], startR, outer);
    DrawFilledCircle(screenPts[0], startR * 0.55f, core);
    const Vector2 endScreen = screenPts[count - 1];
    DrawFilledCircle(endScreen, std::max(1.4f, 2.4f * zoom), glow);
    DrawFilledCircle(endScreen, std::max(1.0f, 1.6f * zoom), outer);
    DrawFilledCircle(endScreen, std::max(0.7f, 0.9f * zoom), core);
}

// 大招三箭头 >>> 预警：沿 dir 从 origin 前方依次排开，随预警进度出现并滑动。
// 激光枪与锤子大招共用（颜色取持有者颜色）。
void DrawUltimateWarningArrows(const World& world, const SkillEntity& entity, const Camera& cam,
                               const WorldRenderStyle* style) {
    const Vec2 dir = LaserNormalizeOr(entity.dir, {1.0f, 0.0f});
    const Vec2 side{-dir.y, dir.x};
    const float zoom = cam.zoom;

    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float progress = Clamp(static_cast<float>(entity.ageTicks) / life, 0.0f, 1.0f);
    const float appear = Clamp(progress * 6.0f, 0.0f, 1.0f);
    const float pulse = 0.78f + 0.22f * std::sin(static_cast<float>(entity.ageTicks) * 1.05f);
    const float alphaMul = appear * pulse;
    const float slide = progress * 5.0f;

    constexpr int kArrowCount = 3;           // 标准三箭头数量
    constexpr float kArrowStart = 14.0f;     // 第一个箭头中心距 origin（世界单位）
    constexpr float kArrowSpacing = 18.0f;   // 相邻箭头间距（世界单位）
    constexpr float kArrowForward = 7.0f;    // 箭头尖端到中心的前向距离
    constexpr float kArrowHalfHeight = 7.0f; // 箭头上下两臂的半高

    Vector2 arrowPts[kArrowCount][3]; // [backUp, tip, backDown]
    for (int i = 0; i < kArrowCount; ++i) {
        const Vec2 center =
            entity.origin + dir * (kArrowStart + static_cast<float>(i) * kArrowSpacing + slide);
        const Vec2 tip = center + dir * kArrowForward;
        const Vec2 backUp = center - dir * kArrowForward + side * kArrowHalfHeight;
        const Vec2 backDown = center - dir * kArrowForward - side * kArrowHalfHeight;
        arrowPts[i][0] = cam.ToScreen(backUp);
        arrowPts[i][1] = cam.ToScreen(tip);
        arrowPts[i][2] = cam.ToScreen(backDown);
    }

    const Color glow = LaserEffectColor(
        world, entity, 0.12f,
        static_cast<unsigned char>(Clamp(80.0f * alphaMul, 0.0f, 255.0f)), style);
    const Color main = LaserEffectColor(
        world, entity, 0.55f,
        static_cast<unsigned char>(Clamp(230.0f * alphaMul, 0.0f, 255.0f)), style);
    const Color core{255, 255, 255,
                     static_cast<unsigned char>(Clamp(190.0f * alphaMul, 0.0f, 255.0f))};
    const float glowW = std::max(2.4f, 5.2f * zoom);
    const float mainW = std::max(1.4f, 2.2f * zoom);
    const float coreW = std::max(0.8f, 0.85f * zoom);
    for (int i = 0; i < kArrowCount; ++i) {
        DrawScreenPolyline(arrowPts[i], 3, glowW, glow);
        DrawScreenPolyline(arrowPts[i], 3, mainW, main);
        DrawScreenPolyline(arrowPts[i], 3, coreW, core);
    }
}

// 激光枪大招：预警阶段画标准三箭头 >>>；发射阶段画贯穿性粗光束（持有者色叠加白半透明）。
void DrawLaserUltimate(const World& world, const SkillEntity& entity, const Camera& cam,
                       const WorldRenderStyle* style) {
    const Vec2 dir = LaserNormalizeOr(entity.dir, {1.0f, 0.0f});
    const float zoom = cam.zoom;

    if (entity.phase == 0) {
        DrawUltimateWarningArrows(world, entity, cam, style);
        return;
    }

    // 发射阶段：从枪口 origin 到地形阻挡/最大射程终点 pos 的粗光束。
    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float t = Clamp(static_cast<float>(entity.ageTicks) / life, 0.0f, 1.0f);
    const float fade = Clamp(1.0f - t * t, 0.0f, 1.0f);
    if (fade <= 0.001f) {
        return;
    }
    const Vec2 start = entity.origin;
    const Vec2 end = entity.pos;
    const float radius = std::max(1.0f, entity.radius);
    const float widthFactor = 0.80f + 0.20f * (1.0f - t);

    const Color glow = LaserEffectColor(
        world, entity, 0.10f, static_cast<unsigned char>(Clamp(65.0f * fade, 0.0f, 255.0f)), style);
    const Color outer = LaserEffectColor(
        world, entity, 0.35f, static_cast<unsigned char>(Clamp(175.0f * fade, 0.0f, 255.0f)), style);
    const Color inner = LaserEffectColor(
        world, entity, 0.74f, static_cast<unsigned char>(Clamp(228.0f * fade, 0.0f, 255.0f)), style);
    const Color coreColor{255, 255, 255,
                          static_cast<unsigned char>(Clamp(232.0f * fade, 0.0f, 255.0f))};

    const Vector2 sStart = cam.ToScreen(start);
    const Vector2 sEnd = cam.ToScreen(end);
    auto drawBeamLayer = [&](float thicknessWorld, float endFlare, Color color) {
        const float thickness = std::max(1.2f, thicknessWorld * widthFactor * zoom);
        DrawLineEx(sStart, sEnd, thickness, color);
        const float capR = thickness * 0.5f;
        DrawFilledCircle(sStart, capR, color);
        DrawFilledCircle(sEnd, capR * endFlare, color);
    };
    drawBeamLayer(radius * 2.0f * 2.55f, 1.35f, glow); // 外层半透明光晕
    drawBeamLayer(radius * 2.0f * 1.18f, 1.12f, outer); // 持有者色光束
    drawBeamLayer(radius * 2.0f * 0.64f, 1.0f, inner);  // 亮色内束
    drawBeamLayer(radius * 2.0f * 0.27f, 1.0f, coreColor); // 白热芯线
    // 枪口与终点爆发光点。
    const float muzzleR = std::max(2.0f, radius * 1.25f * widthFactor * zoom);
    DrawFilledCircle(sStart, muzzleR * 1.55f, glow);
    DrawFilledCircle(sEnd, std::max(2.0f, radius * 1.35f * widthFactor * zoom), outer);
    DrawFilledCircle(sEnd, std::max(1.5f, radius * 0.72f * widthFactor * zoom), coreColor);
}

// 锤子大招：预警阶段与激光枪一致的三箭头 >>>；发射阶段画持有者颜色的大激光闪电流。
void DrawHammerUltimate(const World& world, const SkillEntity& entity, const Camera& cam,
                        const WorldRenderStyle* style) {
    if (entity.phase == 0) {
        DrawUltimateWarningArrows(world, entity, cam, style);
        return;
    }

    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float t = Clamp(static_cast<float>(entity.ageTicks) / life, 0.0f, 1.0f);
    const float fade = Clamp(1.0f - t * t, 0.0f, 1.0f);
    if (fade <= 0.001f) {
        return;
    }
    const Vec2 start = entity.origin;
    const Vec2 end = entity.pos;
    const Vec2 delta = end - start;
    const float beamLen = Length(delta);
    if (beamLen < 1e-3f) {
        return;
    }
    const Vec2 dir = delta / beamLen;
    const Vec2 side{-dir.y, dir.x};
    const float zoom = cam.zoom;
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const Color glow{base.r, base.g, base.b,
                     static_cast<unsigned char>(Clamp(85.0f * fade, 0.0f, 255.0f))};
    const Color main{base.r, base.g, base.b,
                     static_cast<unsigned char>(Clamp(220.0f * fade, 0.0f, 255.0f))};
    Color core = LerpColor(base, Color{255, 255, 255, 255}, 0.70f);
    core.a = static_cast<unsigned char>(Clamp(240.0f * fade, 0.0f, 255.0f));

    // 位置抖动由实体种子确定，保证同一帧内稳定可复现。
    uint32_t seed = static_cast<uint32_t>(entity.spawnTick) * 0x9E3779B9u ^
                    (static_cast<uint32_t>(entity.ownerIndex) * 0x85EBCA6Bu) ^ 0xA341316Cu;
    if (seed == 0u) {
        seed = 1u;
    }
    auto next01 = [&seed]() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return static_cast<float>(seed >> 8) * (1.0f / 16777216.0f);
    };

    constexpr int kSegments = 72; // 沿光束的分段数（足够覆盖可视范围）
    constexpr int kStrands = 3;   // 叠加的电弧股数
    Vector2 pts[kSegments + 1];
    for (int strand = 0; strand < kStrands; ++strand) {
        for (int i = 0; i <= kSegments; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(kSegments);
            const float taper = Clamp(u * 8.0f, 0.0f, 1.0f); // 起点处收拢，之后保持抖动
            const float zig = ((i & 1) != 0 ? 1.0f : -1.0f) * 5.0f * taper;
            const float jitter = (next01() * 2.0f - 1.0f) * 10.0f * taper;
            const Vec2 worldPos =
                start + delta * u + side * (zig + jitter + static_cast<float>(strand - 1) * 2.2f);
            pts[i] = cam.ToScreen(worldPos);
        }
        DrawScreenPolyline(pts, kSegments + 1, std::max(2.6f, (7.0f - strand * 1.4f) * zoom), glow);
        DrawScreenPolyline(pts, kSegments + 1, std::max(1.4f, (3.0f - strand * 0.6f) * zoom), main);
        DrawScreenPolyline(pts, kSegments + 1, std::max(0.8f, (1.1f - strand * 0.2f) * zoom), core);
    }

    // 自身发射口的爆发光点。
    const Vector2 sStart = cam.ToScreen(start);
    DrawFilledCircle(sStart, std::max(3.0f, 9.0f * zoom), glow);
    DrawFilledCircle(sStart, std::max(2.0f, 5.0f * zoom), main);
    DrawFilledCircle(sStart, std::max(1.2f, 2.4f * zoom), core);
}

// 流星锤白线起点：持有者当前持武器手的手心；持有者失效时退回出手位置。
Vec2 MeteorTetherAnchorPoint(const World& world, const SkillEntity& entity) {
    Vec2 point = entity.origin;
    if (entity.ownerIndex < MAX_ACTORS) {
        const Actor& owner = world.actors[entity.ownerIndex];
        if (owner.active != 0) {
            StickSkeleton skel{};
            if (owner.dead != 0) {
                SolveRagdollSkeleton(owner.ragdoll, 1.0f, skel);
            } else {
                SolveStickSkeleton(world.tune, owner.pose, skel);
            }
            point = (owner.weaponHand != 0) ? skel.handR : skel.handL;
        }
    }
    return point;
}

// 流星锤小技能抛掷：白线从持有者手心连到锤头，锤头保持淡黄球体 + 白刺 + 持有者色花纹。
void DrawMeteorHammerThrown(const World& world, const SkillEntity& entity, Vec2 pos, float alpha,
                            const Camera& cam, const WorldRenderStyle* style) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle =
        WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * a);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const Vec2 hand = MeteorTetherAnchorPoint(world, entity);
    const Vector2 handScreen = cam.ToScreen(hand);
    const Vector2 ballScreen = cam.ToScreen(pos);
    const float zoom = cam.zoom;

    // 白线：柔和半透明外光 + 清晰纯白主线。
    DrawLineEx(handScreen, ballScreen, std::max(2.0f, 4.6f * zoom), Color{255, 255, 255, 80});
    DrawLineEx(handScreen, ballScreen, std::max(1.2f, 1.8f * zoom), Color{255, 255, 255, 235});

    const float ballR = std::max(4.0f, entity.radius * 0.90f);
    weapon::DrawMeteorHammerBall(cam, pos, ballR, angle, base, false);
}

// 流星锤大招：三枚纯拟色（持有者颜色）流星锤扇形掷出，附带同色短拖尾。
void DrawMeteorHammerFan(const World& world, const SkillEntity& entity, Vec2 pos, float alpha,
                         const Camera& cam, const WorldRenderStyle* style) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const Vec2 dir =
        (LengthSq(entity.dir) > 1e-6f) ? Normalize(entity.dir) : Vec2{1.0f, 0.0f};
    const float zoom = cam.zoom;

    constexpr int kTrailSegments = 3;      // 拖尾分段数
    constexpr float kTrailLength = 28.0f;  // 拖尾长度（世界单位）
    for (int i = 0; i < kTrailSegments; ++i) {
        const float u0 = static_cast<float>(i) / static_cast<float>(kTrailSegments);
        const float u1 = static_cast<float>(i + 1) / static_cast<float>(kTrailSegments);
        const float fade = 1.0f - u0;
        const Color trail{base.r, base.g, base.b,
                          static_cast<unsigned char>(Clamp(135.0f * fade * a, 0.0f, 255.0f))};
        DrawLineEx(cam.ToScreen(pos - dir * (kTrailLength * u0)),
                   cam.ToScreen(pos - dir * (kTrailLength * u1)),
                   std::max(1.2f, (4.6f - 1.0f * static_cast<float>(i)) * zoom), trail);
    }

    const float spinAngle = WrapAngle(entity.angle + static_cast<float>(entity.ageTicks) * 0.30f);
    const float ballR = std::max(4.0f, entity.radius * 0.90f);
    weapon::DrawMeteorHammerBall(cam, pos, ballR, spinAngle, base, true);
}

// 毒药罐技能统一配色：毒液绿与持有者颜色混合（绿色为主），再按需叠加白色高光与透明度。
Color PoisonMixColor(Color holder, float greenWeight, float whiteMix, float alpha) {
    constexpr Color kPoisonGreen{64, 198, 96, 255}; // 毒液主绿色
    Color color = LerpColor(holder, kPoisonGreen, greenWeight);
    color = LerpColor(color, Color{255, 255, 255, 255}, whiteMix);
    color.a = static_cast<unsigned char>(Clamp(alpha, 0.0f, 255.0f));
    return color;
}

Vec2 PoisonNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

// 抛物线毒液滴：绿色+持有者色混合的液滴与短拖尾。
void DrawPoisonDrop(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                    const WorldRenderStyle* style) {
    const Color holder = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const float zoom = cam.zoom;
    const Vec2 dir = PoisonNormalizeOr(entity.vel, PoisonNormalizeOr(entity.dir, {1.0f, 0.0f}));
    const float r = std::max(2.8f, entity.radius);

    DrawFilledCircle(cam.ToScreen(pos), std::max(2.4f, r * 1.7f * zoom),
                     PoisonMixColor(holder, 0.58f, 0.05f, 62.0f));
    DrawLineEx(cam.ToScreen(pos - dir * (r * 2.9f)), cam.ToScreen(pos),
               std::max(2.0f, r * 1.35f * zoom), PoisonMixColor(holder, 0.56f, 0.12f, 170.0f));
    DrawFilledCircle(cam.ToScreen(pos), std::max(1.8f, r * zoom),
                     PoisonMixColor(holder, 0.52f, 0.10f, 245.0f));
    DrawFilledCircle(cam.ToScreen(pos - dir * (r * 0.20f)), std::max(1.0f, r * 0.42f * zoom),
                     PoisonMixColor(holder, 0.22f, 0.72f, 238.0f));
}

// 射线毒液：绿色+持有者色混合的细长光束，带短拖尾与前端亮点。
void DrawPoisonRay(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                   const WorldRenderStyle* style) {
    const Color holder = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const float zoom = cam.zoom;
    const Vector2 from = cam.ToScreen(entity.prevPos);
    const Vector2 to = cam.ToScreen(pos);
    const float width = std::max(2.0f, entity.radius * 2.0f * zoom);

    DrawLineEx(from, to, width * 2.35f, PoisonMixColor(holder, 0.60f, 0.06f, 82.0f));
    DrawLineEx(from, to, width * 1.12f, PoisonMixColor(holder, 0.48f, 0.16f, 225.0f));
    DrawLineEx(from, to, width * 0.55f, PoisonMixColor(holder, 0.26f, 0.56f, 246.0f));
    DrawLineEx(from, to, std::max(1.0f, width * 0.22f),
                PoisonMixColor(holder, 0.10f, 0.86f, 242.0f));
    DrawFilledCircle(to, std::max(2.0f, entity.radius * 1.55f * zoom),
                     PoisonMixColor(holder, 0.56f, 0.08f, 95.0f));
    DrawFilledCircle(to, std::max(1.4f, entity.radius * zoom),
                     PoisonMixColor(holder, 0.46f, 0.20f, 240.0f));
    DrawFilledCircle(to, std::max(0.9f, entity.radius * 0.48f * zoom),
                     PoisonMixColor(holder, 0.12f, 0.84f, 245.0f));
}

// 毒液滩：不规则的绿色+持有者色毒液团，带外层光晕、表面高光与气泡，存续期间逐渐淡出。
void DrawPoisonPuddle(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                      const WorldRenderStyle* style) {
    const Color holder = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const float zoom = cam.zoom;
    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float t = Clamp(static_cast<float>(entity.ageTicks) / life, 0.0f, 1.0f);
    const float fadeOut = Clamp(1.0f - t * t * t, 0.0f, 1.0f);
    const float fadeIn = Clamp(0.35f + static_cast<float>(entity.ageTicks) * 0.12f, 0.35f, 1.0f);
    const float opacity = fadeOut * fadeIn;
    if (opacity <= 0.002f) {
        return;
    }
    const float radius = std::max(10.0f, entity.radius);
    const float seed = static_cast<float>(entity.spawnTick) * 0.37f +
                       static_cast<float>(entity.ownerIndex) * 1.71f;
    constexpr int kBlobSegments = 18; // 毒液滩边缘分段数
    // 固定 18 等分单位圆：每帧不再对每个顶点重复 sin/cos；
    // 摆动项用三倍角/五倍角恒等式从基础正余弦推出。
    struct BlobUnit {
        float cosA[kBlobSegments];
        float sinA[kBlobSegments];
        float cos3[kBlobSegments];
        float sin3[kBlobSegments];
        float cos5[kBlobSegments];
        float sin5[kBlobSegments];
        BlobUnit() {
            for (int i = 0; i < kBlobSegments; ++i) {
                const float angle =
                    kTwoPi * static_cast<float>(i) / static_cast<float>(kBlobSegments);
                const float c = std::cos(angle);
                const float s = std::sin(angle);
                const float c2 = c * c;
                const float s2 = s * s;
                cosA[i] = c;
                sinA[i] = s;
                cos3[i] = c * (4.0f * c2 - 3.0f);
                sin3[i] = s * (3.0f - 4.0f * s2);
                cos5[i] = c * (16.0f * c2 * c2 - 20.0f * c2 + 5.0f);
                sin5[i] = s * (16.0f * s2 * s2 - 20.0f * s2 + 5.0f);
            }
        }
    };
    static const BlobUnit kBlobUnit;
    float seedSin = 0.0f, seedCos = 1.0f, seed5Sin = 0.0f, seed5Cos = 1.0f;
    CachedSinCos(seed, seedSin, seedCos);
    CachedSinCos(seed * 0.7f, seed5Sin, seed5Cos);

    auto buildBlob = [&](Vec2* points, float scale) {
        for (int i = 0; i < kBlobSegments; ++i) {
            const float wobble =
                1.0f + 0.09f * (kBlobUnit.sin3[i] * seedCos + kBlobUnit.cos3[i] * seedSin) +
                0.055f * (kBlobUnit.sin5[i] * seed5Cos - kBlobUnit.cos5[i] * seed5Sin);
            points[i] = {pos.x + kBlobUnit.cosA[i] * radius * wobble * scale,
                         pos.y + kBlobUnit.sinA[i] * radius * wobble * scale * 0.80f};
        }
    };

    Vec2 outer[kBlobSegments];
    Vec2 mainBlob[kBlobSegments];
    Vec2 inner[kBlobSegments];
    buildBlob(outer, 1.14f);
    buildBlob(mainBlob, 1.0f);
    buildBlob(inner, 0.62f);
    weapon::DrawPolygon(cam, outer, kBlobSegments, PoisonMixColor(holder, 0.62f, 0.04f, 48.0f * opacity));
    weapon::DrawPolygon(cam, mainBlob, kBlobSegments,
                        PoisonMixColor(holder, 0.52f, 0.06f, 188.0f * opacity));
    weapon::DrawPolygon(cam, inner, kBlobSegments,
                        PoisonMixColor(holder, 0.34f, 0.30f, 72.0f * opacity));

    // 表面气泡与亮斑（位置/大小由实体种子与存活 tick 决定）。
    constexpr int kBubbleCount = 5; // 毒液滩气泡数量
    for (int i = 0; i < kBubbleCount; ++i) {
        const float angle = seed * 1.3f + kTwoPi * static_cast<float>(i) /
                                             static_cast<float>(kBubbleCount);
        const float radial = radius * (0.22f + 0.09f * static_cast<float>(i % 3));
        const float wave = 0.5f + 0.5f * std::sin(static_cast<float>(entity.ageTicks) * 0.11f +
                                                   static_cast<float>(i) * 1.9f);
        const float bubbleR = (0.8f + 0.9f * wave) * 1.6f;
        const Vec2 bubblePos{pos.x + std::cos(angle) * radial,
                             pos.y + std::sin(angle) * radial * 0.68f};
        DrawFilledCircle(cam.ToScreen(bubblePos), std::max(1.0f, bubbleR * zoom),
                         PoisonMixColor(holder, 0.20f, 0.68f, 195.0f * opacity));
    }
    const Vec2 shinePos{pos.x - radius * 0.34f, pos.y + radius * 0.28f};
    DrawFilledCircle(cam.ToScreen(shinePos), std::max(1.2f, radius * 0.16f * zoom),
                     PoisonMixColor(holder, 0.16f, 0.76f, 120.0f * opacity));
}

// 毒气罐投掷物：复用毒药罐小瓶造型，飞行中轻微翻滚并带淡绿色+持有者色拖尾。
void DrawPoisonJarProjectile(const World& world, const SkillEntity& entity, Vec2 pos, float alpha,
                             const Camera& cam, const WorldRenderStyle* style) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float angle = WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * a);
    const Color holder = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const float zoom = cam.zoom;
    const Vec2 velDir =
        PoisonNormalizeOr(entity.vel, PoisonNormalizeOr(entity.dir, {1.0f, 0.0f}));
    constexpr int kTrailDots = 3; // 毒气罐拖尾圆点数量
    for (int i = 0; i < kTrailDots; ++i) {
        const Vec2 trailPos = pos - velDir * (11.0f + static_cast<float>(i) * 7.0f);
        const float trailR = std::max(1.2f, (3.8f - static_cast<float>(i) * 0.9f) * zoom);
        DrawFilledCircle(cam.ToScreen(trailPos), trailR,
                         PoisonMixColor(holder, 0.56f, 0.10f, 78.0f / static_cast<float>(i + 1)));
    }
    weapon::DrawPoisonJarBottle(cam, pos, 9.0f, angle, holder, 1.0f);
}

// 毒物气团：绿色+持有者色的多层半透明烟团，持续 4 秒；边缘烟团缓慢漂移、内部亮雾脉动。
void DrawPoisonCloud(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                     const WorldRenderStyle* style) {
    const Color holder = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const float zoom = cam.zoom;
    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float age = static_cast<float>(entity.ageTicks);
    const float t = Clamp(age / life, 0.0f, 1.0f);
    const float fadeIn = Clamp(age / 12.0f, 0.0f, 1.0f);
    const float fadeOut = Clamp((1.0f - t) * 3.0f, 0.0f, 1.0f);
    const float opacity = fadeIn * fadeOut;
    if (opacity <= 0.002f) {
        return;
    }
    const float radius = std::max(24.0f, entity.radius);
    const float grow = 0.84f + 0.16f * Clamp(t * 7.0f, 0.0f, 1.0f);
    const float seed = static_cast<float>(entity.spawnTick) * 0.613f +
                       static_cast<float>(entity.ownerIndex) * 2.17f;

    // 外层薄雾。
    DrawFilledCircle(cam.ToScreen(pos), radius * 1.03f * grow * zoom,
                     PoisonMixColor(holder, 0.64f, 0.03f, 40.0f * opacity));

    // 环状分布的大烟团：缓慢漂移并轻微呼吸。
    constexpr int kRingPuffs = 8; // 外环大烟团数量
    const float ringRadius = radius * 0.43f * grow;
    for (int i = 0; i < kRingPuffs; ++i) {
        const float phase = static_cast<float>(i) * 1.31f;
        const float angle = kTwoPi * static_cast<float>(i) / static_cast<float>(kRingPuffs) +
                            seed + 0.12f * std::sin(age * 0.028f + phase);
        const float breathe = 1.0f + 0.07f * std::sin(age * 0.052f + phase * 1.7f);
        const Vec2 offset{std::cos(angle) * ringRadius * breathe,
                          std::sin(angle) * ringRadius * 0.82f * breathe};
        const float puffR = radius * (0.39f + 0.045f * static_cast<float>(i & 1)) * breathe;
        const Color puffColor = ((i & 1) == 0)
                                    ? PoisonMixColor(holder, 0.58f, 0.02f, 66.0f * opacity)
                                    : PoisonMixColor(holder, 0.46f, 0.10f, 58.0f * opacity);
        DrawFilledCircle(cam.ToScreen(pos + offset), std::max(2.0f, puffR * zoom), puffColor);
    }

    // 内部亮雾：绿色偏白并混入持有者颜色，缓慢反向旋转。
    constexpr int kInnerWisps = 5; // 内部亮雾团数量
    for (int i = 0; i < kInnerWisps; ++i) {
        const float angle = -seed * 1.27f + kTwoPi * static_cast<float>(i) /
                                                static_cast<float>(kInnerWisps) +
                            age * 0.012f * ((i & 1) ? 1.0f : -1.0f);
        const float radial = radius * (0.18f + 0.035f * static_cast<float>(i));
        const Vec2 offset{std::cos(angle) * radial, std::sin(angle) * radial * 0.78f};
        const float breathe = 1.0f + 0.10f * std::sin(age * 0.07f + static_cast<float>(i) * 2.1f);
        const float wispR = radius * (0.115f + 0.022f * static_cast<float>(i % 2)) * breathe;
        DrawFilledCircle(cam.ToScreen(pos + offset), std::max(1.6f, wispR * zoom),
                         PoisonMixColor(holder, 0.30f, 0.42f, 56.0f * opacity));
    }

    // 飘浮的亮色毒泡。
    constexpr int kCloudBubbles = 6; // 毒气团内部亮点数量
    for (int i = 0; i < kCloudBubbles; ++i) {
        const float phase = static_cast<float>(i) * 1.73f;
        const float orbit = seed + phase + age * (0.018f + 0.004f * static_cast<float>(i % 3));
        const float radial = radius * (0.28f + 0.07f * static_cast<float>(i % 4));
        const Vec2 offset{std::cos(orbit) * radial,
                          std::sin(orbit * 1.11f + phase) * radial * 0.76f};
        const float pulse = 0.65f + 0.35f * std::sin(age * 0.09f + phase);
        const float bubbleR = radius * 0.035f * (0.8f + 0.4f * pulse);
        DrawFilledCircle(cam.ToScreen(pos + offset), std::max(1.0f, bubbleR * zoom),
                         PoisonMixColor(holder, 0.16f, 0.76f, 150.0f * opacity));
    }
}

// 魔法棒小技能：若干个“星光点点团”环绕触发时自身一周；每个团保留原来
// 星点散布在圆团内的形态，整体范围更大。星点使用持有者颜色偏白叠加。
void DrawMagicWandStars(const World& world, const SkillEntity& entity, Vec2 pos,
                        const Camera& cam, const WorldRenderStyle* style) {
    const Color holder = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const Color starGlowBase = LerpColor(holder, Color{255, 255, 255, 255}, 0.34f); // 偏白叠加光晕
    const Color starMain = LerpColor(holder, Color{255, 255, 255, 255}, 0.62f);     // 偏白叠加星芒
    const Color starCore = LerpColor(holder, Color{255, 255, 255, 255}, 0.86f);     // 中心亮点更偏白
    const float zoom = cam.zoom;
    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float age = static_cast<float>(entity.ageTicks);
    const float t = Clamp(age / life, 0.0f, 1.0f);
    const float fadeIn = Clamp(age / 5.0f, 0.0f, 1.0f);
    const float fadeOut = Clamp((1.0f - t) * 2.4f, 0.0f, 1.0f);
    const float opacity = fadeIn * fadeOut;
    if (opacity <= 0.002f) {
        return;
    }
    const float radius = std::max(8.0f, entity.radius);

    uint32_t seed = static_cast<uint32_t>(entity.spawnTick) * 0x9E3779B9u ^
                    (static_cast<uint32_t>(entity.ownerIndex) * 0x85EBCA6Bu) ^ 0x6C8E9CF5u;
    if (seed == 0u) {
        seed = 1u;
    }
    auto next01 = [&seed]() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return static_cast<float>(seed >> 8) * (1.0f / 16777216.0f);
    };

    constexpr int kClusterCount = 8;      // 环绕自身一周的星团数量
    constexpr int kStarsPerCluster = 6;   // 每个“星点团”内的星点数量
    const float ringRadius = radius * 0.60f;  // 星团中心所在圆周半径
    const float clusterRadius = radius * 0.33f; // 单个星团内星点散布半径
    const float ringRotation = age * 0.010f; // 整圈星团缓慢绕自身旋转（rad）
    for (int c = 0; c < kClusterCount; ++c) {
        const float clusterAngle = kTwoPi *
                                   (static_cast<float>(c) + next01() * 0.35f) / static_cast<float>(kClusterCount) +
                                   ringRotation; // 星团中心方位角（rad）
        const float clusterRadial = ringRadius * (0.92f + 0.12f * next01()); // 星团中心距自身距离
        const float clusterPhase = next01() * kTwoPi;                        // 星团漂移相位（rad）
        const Vec2 clusterCenter{
            pos.x + std::cos(clusterAngle) * clusterRadial,
            pos.y + std::sin(clusterAngle) * clusterRadial * 0.94f};
        const float localClusterRadius = clusterRadius * (0.78f + 0.35f * next01());

        for (int s = 0; s < kStarsPerCluster; ++s) {
            const float localAngle = next01() * kTwoPi;          // 团内星点初始方位角（rad）
            const float localDist = std::sqrt(next01()) * localClusterRadius; // 团内星点散布距离
            const float phase = next01() * kTwoPi;               // 闪烁/漂移相位（rad）
            const float twinkleSpeed = 0.16f + next01() * 0.16f; // 闪烁角速度（rad/tick）
            const float sizeWorld = 2.0f + next01() * 3.0f;      // 星点基准大小（世界单位）
            const float spinDir = ((c + s) & 1) == 0 ? 1.0f : -1.0f; // 星芒旋转方向

            // 团内星点围绕星团中心缓慢漂移，整体仍保持“一团星光”的形态。
            const float driftAngle = localAngle + 0.12f * std::sin(age * 0.045f + clusterPhase + phase);
            const float driftDist = localDist + 1.4f * std::sin(age * 0.08f + phase * 1.7f);
            const Vec2 starPos{
                clusterCenter.x + std::cos(driftAngle) * driftDist,
                clusterCenter.y + std::sin(driftAngle) * driftDist * 0.90f};

            const float pulse = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(age * twinkleSpeed + phase));
            const float size = sizeWorld * (0.72f + 0.34f * pulse);
            const unsigned char coreAlpha = static_cast<unsigned char>(Clamp(235.0f * opacity * pulse, 0.0f, 255.0f));
            const unsigned char glowAlpha = static_cast<unsigned char>(Clamp(58.0f * opacity * pulse, 0.0f, 255.0f));
            const Vector2 center = cam.ToScreen(starPos);

            // 持有者颜色偏白叠加的光晕 + 四角星芒。
            DrawFilledCircle(center, std::max(1.4f, size * 1.45f * zoom),
                             Color{starGlowBase.r, starGlowBase.g, starGlowBase.b, glowAlpha});
            const float rot = phase + age * 0.055f * spinDir;
            const Vec2 axis{std::cos(rot), std::sin(rot)};
            const Vec2 perp{-axis.y, axis.x};
            const float arm = size * zoom;
            const float armWidth = std::max(0.9f, ((c + s) % 3 == 0 ? 1.25f : 0.9f) * zoom);
            const Color core{starMain.r, starMain.g, starMain.b, coreAlpha};
            DrawLineEx(cam.ToScreen(starPos - axis * arm), cam.ToScreen(starPos + axis * arm), armWidth, core);
            DrawLineEx(cam.ToScreen(starPos - perp * arm), cam.ToScreen(starPos + perp * arm), armWidth, core);
            DrawFilledCircle(center, std::max(0.9f, size * 0.38f * zoom),
                             Color{starCore.r, starCore.g, starCore.b, coreAlpha});
        }
    }
}

// 冰锥技能统一配色：淡蓝冰体 + 白色高光；需要时混入持有者颜色形成碎冰。
Color IceConeWithAlpha(Color color, unsigned char alpha) {
    color.a = alpha;
    return color;
}

Vec2 IceConeRenderDir(const SkillEntity& entity) {
    if (LengthSq(entity.vel) > 1e-6f) {
        return Normalize(entity.vel);
    }
    if (LengthSq(entity.dir) > 1e-6f) {
        return Normalize(entity.dir);
    }
    return {1.0f, 0.0f};
}

// 冰锥小技能 1：细小冰刺带。沿指向拉长的冰刺带，带后掠冰刺与拖尾；
// phase!=0 的冰刺带整体带有持有者颜色，其余为淡蓝色。
void DrawIceConeShard(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                      const WorldRenderStyle* style) {
    const Color holder = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const bool holderTint = entity.phase != 0;
    const Vec2 dir = IceConeRenderDir(entity);
    const Vec2 side{-dir.y, dir.x};
    const float zoom = cam.zoom;
    constexpr Color kIceBlue{150, 214, 246, 255};  // 淡蓝冰体外层
    constexpr Color kIceLight{224, 245, 255, 255}; // 冰体亮面/白芯
    constexpr Color kIceDeep{88, 168, 222, 255};   // 冰体背光面
    const Color main = holderTint ? LerpColor(holder, kIceLight, 0.22f) : kIceBlue;
    const Color light = holderTint ? LerpColor(holder, Color{255, 255, 255, 255}, 0.58f)
                                   : kIceLight;
    const Color deep = holderTint ? LerpColor(holder, kIceDeep, 0.30f) : kIceDeep;

    // 后方速度拖尾：半透明宽拖尾 + 内侧细亮线。
    DrawLineEx(cam.ToScreen(pos - dir * 34.0f), cam.ToScreen(pos - dir * 2.0f),
               std::max(2.2f, 7.0f * zoom), IceConeWithAlpha(main, 46));
    DrawLineEx(cam.ToScreen(pos - dir * 30.0f), cam.ToScreen(pos - dir * 6.0f),
               std::max(1.2f, 2.6f * zoom), IceConeWithAlpha(light, 105));

    // 尾刺：向后收尖的细长尾迹。
    const Vec2 tail[] = {
        pos - dir * 8.0f + side * 2.8f,
        pos - dir * 30.0f,
        pos - dir * 8.0f - side * 2.8f,
    };
    weapon::DrawPolygon(cam, tail, 3, IceConeWithAlpha(deep, 195));

    // 冰刺带主体：前方尖端 + 中段肩部构成的细长五边形。
    const Vec2 body[] = {
        pos + dir * 18.0f,
        pos + dir * 6.0f + side * 3.4f,
        pos - dir * 9.0f + side * 2.8f,
        pos - dir * 9.0f - side * 2.8f,
        pos + dir * 6.0f - side * 3.4f,
    };
    weapon::DrawPolygon(cam, body, 5, IceConeWithAlpha(main, 232));

    // 内部亮面：从尖端向尾部收窄的浅色冰芯。
    const Vec2 inner[] = {
        pos + dir * 15.5f,
        pos + dir * 4.0f + side * 0.95f,
        pos - dir * 6.5f - side * 0.85f,
    };
    weapon::DrawPolygon(cam, inner, 3, IceConeWithAlpha(light, 190));

    // 两侧后掠的小冰刺，强调“细碎冰刺带”。
    const Vec2 barbUpper[] = {
        pos + dir * 2.5f + side * 3.0f,
        pos - dir * 2.0f + side * 3.0f,
        pos - dir * 6.5f + side * 5.4f,
    };
    weapon::DrawPolygon(cam, barbUpper, 3, IceConeWithAlpha(main, 225));
    const Vec2 barbLower[] = {
        pos + dir * 4.5f - side * 2.8f,
        pos + dir * 0.5f - side * 3.0f,
        pos - dir * 4.0f - side * 5.1f,
    };
    weapon::DrawPolygon(cam, barbLower, 3, IceConeWithAlpha(deep, 215));

    // 中心白色反光线与尾随碎冰点。
    DrawLineEx(cam.ToScreen(pos + dir * 16.0f), cam.ToScreen(pos - dir * 8.0f),
               std::max(1.0f, 1.35f * zoom), Color{246, 253, 255, 210});
    const Vec2 chip[] = {
        pos - dir * 20.0f + side * 2.4f,
        pos - dir * 17.0f + side * 4.1f,
        pos - dir * 14.0f + side * 2.4f,
        pos - dir * 17.0f + side * 0.7f,
    };
    weapon::DrawPolygon(cam, chip, 4, IceConeWithAlpha(light, 170));
}

// 冰锥小技能 2：大冰锥。厚实的大号淡蓝三角冰锥，带亮暗棱面、
// 白色冰芯与持有者颜色大块碎冰；随飞行方向旋转，碰到其他技能实体时由 sim 物理碰撞改变朝向。
void DrawIceConeBig(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                    const WorldRenderStyle* style) {
    const Color holder = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const Vec2 dir = IceConeRenderDir(entity);
    const Vec2 side{-dir.y, dir.x};
    const float zoom = cam.zoom;
    const float pulse =
        0.98f + 0.02f * std::sin(static_cast<float>(entity.ageTicks) * 0.32f +
                                static_cast<float>(entity.spawnTick) * 1.7f);
    constexpr Color kIceBlue{150, 214, 246, 255};  // 淡蓝冰体外层
    constexpr Color kIceLight{224, 245, 255, 255}; // 冰体亮面/白芯
    constexpr Color kIceDeep{88, 168, 222, 255};   // 冰体背光面
    const Color main = kIceBlue;
    const Color deep = kIceDeep;
    const Color shard = holder;
    const Color shardLight = LerpColor(holder, Color{255, 255, 255, 255}, 0.30f);

    // 1) 外层冰晕：比主体略大的半透明三角。
    {
        const Vec2 glow[] = {
            pos + dir * (37.0f * pulse),
            pos - dir * (27.0f * pulse) + side * (18.5f * pulse),
            pos - dir * (27.0f * pulse) - side * (18.5f * pulse),
        };
        weapon::DrawPolygon(cam, glow, 3, IceConeWithAlpha(main, 42));
    }

    // 2) 后方寒气拖尾与零散碎冰拖尾。
    for (int i = 0; i < 3; ++i) {
        const float offset = (static_cast<float>(i) - 1.0f) * 6.5f;
        const float length = 30.0f - static_cast<float>(i % 2) * 6.0f;
        DrawLineEx(cam.ToScreen(pos - dir * 22.0f + side * offset),
                   cam.ToScreen(pos - dir * (22.0f + length) + side * (offset * 1.25f)),
                   std::max(1.8f, (5.5f - static_cast<float>(i)) * zoom),
                   IceConeWithAlpha(i == 1 ? shardLight : main, static_cast<unsigned char>(72 - i * 14)));
    }
    const Vec2 chipLow[] = {
        pos - dir * 36.0f - side * 10.0f,
        pos - dir * 31.0f - side * 7.0f,
        pos - dir * 27.0f - side * 10.0f,
        pos - dir * 31.0f - side * 14.0f,
    };
    weapon::DrawPolygon(cam, chipLow, 4, IceConeWithAlpha(shard, 185));

    // 3) 大冰锥主体：从后方宽基座向前收尖的大三角形。
    const Vec2 body[] = {
        pos + dir * (32.0f * pulse),
        pos - dir * (22.0f * pulse) + side * (14.0f * pulse),
        pos - dir * (22.0f * pulse) - side * (14.0f * pulse),
    };
    weapon::DrawPolygon(cam, body, 3, IceConeWithAlpha(main, 236));

    // 4) 上下棱面：上侧浅白亮面、下侧较深蓝背光面。
    const Vec2 upperFacet[] = {
        pos + dir * (28.0f * pulse),
        pos - dir * (20.0f * pulse) + side * (12.0f * pulse),
        pos - dir * (20.0f * pulse) + side * (0.5f * pulse),
    };
    weapon::DrawPolygon(cam, upperFacet, 3, IceConeWithAlpha(kIceLight, 190));
    const Vec2 lowerFacet[] = {
        pos + dir * (26.0f * pulse),
        pos - dir * (20.0f * pulse) - side * (12.5f * pulse),
        pos - dir * (20.0f * pulse) - side * (0.5f * pulse),
    };
    weapon::DrawPolygon(cam, lowerFacet, 3, IceConeWithAlpha(deep, 165));

    // 5) 持有者颜色大块碎冰：附着在锥体两侧与后部，部分提亮。
    const Vec2 upperRear[] = {
        pos - dir * 8.0f + side * 5.5f,
        pos - dir * 20.0f + side * 8.0f,
        pos - dir * 25.0f + side * 18.0f,
    };
    weapon::DrawPolygon(cam, upperRear, 3, shard);
    const Vec2 lowerRear[] = {
        pos - dir * 11.0f - side * 6.0f,
        pos - dir * 20.0f - side * 9.0f,
        pos - dir * 28.0f - side * 18.0f,
    };
    weapon::DrawPolygon(cam, lowerRear, 3, shardLight);
    const Vec2 upperMid[] = {
        pos - dir * 1.0f + side * 3.2f,
        pos - dir * 7.0f + side * 5.4f,
        pos - dir * 11.0f + side * 10.8f,
    };
    weapon::DrawPolygon(cam, upperMid, 3, shardLight);
    const Vec2 lowerMid[] = {
        pos + dir * 3.0f - side * 2.8f,
        pos - dir * 3.0f - side * 4.5f,
        pos - dir * 7.0f - side * 9.8f,
    };
    weapon::DrawPolygon(cam, lowerMid, 3, shard);

    // 6) 冷蓝轮廓与白色冰芯反光线。
    const Vec2 outline[] = {
        pos - dir * (22.0f * pulse) - side * (14.0f * pulse),
        pos + dir * (32.0f * pulse),
        pos - dir * (22.0f * pulse) + side * (14.0f * pulse),
    };
    weapon::DrawPolyline(cam, outline, 3, std::max(1.0f, 0.6f * zoom),
                         IceConeWithAlpha(deep, 225));
    DrawLineEx(cam.ToScreen(pos + dir * 29.0f), cam.ToScreen(pos - dir * 18.0f),
               std::max(1.2f, 1.7f * zoom), Color{246, 253, 255, 205});
}

// 弓箭小技能 1：抛物木箭（木色箭杆 + 铁色箭头 + 持有者颜色箭羽）。
void DrawBowArrow(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                  const WorldRenderStyle* style) {
    const Color fletch = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const Color fletchLight = LaserEffectColor(world, entity, 0.36f, 255, style);
    const Vec2 dir = (LengthSq(entity.vel) > 1e-6f)
                         ? Normalize(entity.vel)
                         : LaserNormalizeOr(entity.dir, {1.0f, 0.0f});
    const Vec2 side{-dir.y, dir.x};
    const float zoom = cam.zoom;

    // 1) 淡木色尾迹：表现抛物线飞行方向，不遮挡箭身。
    DrawLineEx(cam.ToScreen(pos - dir * 30.0f), cam.ToScreen(pos - dir * 14.0f),
               std::max(1.2f, 2.2f * zoom), Color{222, 190, 142, 58});

    // 2) 箭杆：深木色描边 + 浅木色杆身。
    DrawLineEx(cam.ToScreen(pos - dir * 15.0f), cam.ToScreen(pos + dir * 9.0f),
               std::max(1.8f, 3.4f * zoom), Color{62, 40, 22, 230});
    DrawLineEx(cam.ToScreen(pos - dir * 15.0f), cam.ToScreen(pos + dir * 9.0f),
               std::max(1.0f, 1.9f * zoom), Color{208, 162, 98, 255});

    // 3) 铁色三角形箭头与白色刃口高光。
    const Vec2 head[] = {
        pos + dir * 16.0f,
        pos + dir * 8.0f + side * 4.2f,
        pos + dir * 9.6f,
        pos + dir * 8.0f - side * 4.2f,
    };
    weapon::DrawPolygon(cam, head, 4, Color{44, 48, 56, 235});
    const Vec2 headInner[] = {
        pos + dir * 14.2f,
        pos + dir * 8.8f + side * 2.8f,
        pos + dir * 10.2f,
        pos + dir * 8.8f - side * 2.8f,
    };
    weapon::DrawPolygon(cam, headInner, 4, Color{208, 214, 222, 255});
    const Vec2 edge[] = {
        pos + dir * 14.2f,
        pos + dir * 9.0f,
        pos + dir * 8.8f + side * 2.6f,
    };
    weapon::DrawPolygon(cam, edge, 3, Color{246, 249, 253, 235});

    // 4) 持有者颜色箭羽：尾部上下两片，主色 + 偏白高光。
    const Vec2 upperFletch[] = {
        pos - dir * 14.8f + side * 0.8f,
        pos - dir * 8.0f + side * 1.0f,
        pos - dir * 10.0f + side * 5.4f,
        pos - dir * 15.2f + side * 4.2f,
    };
    weapon::DrawPolygon(cam, upperFletch, 4, fletch);
    const Vec2 lowerFletch[] = {
        pos - dir * 14.8f - side * 0.8f,
        pos - dir * 8.0f - side * 1.0f,
        pos - dir * 12.8f - side * 4.8f,
        pos - dir * 16.0f - side * 3.6f,
    };
    weapon::DrawPolygon(cam, lowerFletch, 4, fletch);
    const Vec2 fletchGlint[] = {
        pos - dir * 13.6f + side * 1.5f,
        pos - dir * 9.4f + side * 1.6f,
        pos - dir * 11.0f + side * 4.0f,
    };
    weapon::DrawPolygon(cam, fletchGlint, 3, fletchLight);
}

// 弓箭小技能 2 / 大招：持有者颜色的可反射激光箭。
// 光束形态复用激光枪细小激光（含沿反射折线的持有者色/白芯层），末端叠加箭头强化“激光箭矢”。
void DrawBowLaserArrow(const World& world, const SkillEntity& entity, const Camera& cam,
                       const WorldRenderStyle* style) {
    // 复用激光枪细小激光的折线光束绘制（颜色由 LaserEffectColor 取持有者颜色叠加白色）。
    DrawLaserThin(world, entity, cam, style);

    const int pointCount =
        ClampInt(static_cast<int>(entity.pathPointCount), 0, MAX_SKILL_ENTITY_PATH_POINTS);
    if (pointCount < 2) {
        return;
    }
    // 根据存活时间得到与 DrawLaserThin 相同的淡出系数。
    const int life = std::max(1, entity.lifeTicks);
    const float t = Clamp(static_cast<float>(entity.ageTicks) / static_cast<float>(life), 0.0f, 1.0f);
    const float fade = Clamp(1.0f - t * t, 0.0f, 1.0f);
    if (fade <= 0.001f) {
        return;
    }

    // 以最后一段路径方向绘制箭头（若最后一段退化，向前找最近的有效段）。
    Vec2 tipDir = LaserNormalizeOr(entity.dir, {1.0f, 0.0f});
    for (int i = pointCount - 1; i > 0; --i) {
        const Vec2 delta = entity.pathPoints[i] - entity.pathPoints[i - 1];
        if (LengthSq(delta) > 1e-6f) {
            tipDir = Normalize(delta);
            break;
        }
    }
    const Vec2 tipPos = entity.pathPoints[pointCount - 1];
    const Vec2 side{-tipDir.y, tipDir.x};
    const float size = std::max(1.0f, entity.radius) * (entity.phase != 0 ? 3.6f : 3.1f);
    const Color main = LaserEffectColor(
        world, entity, 0.54f, static_cast<unsigned char>(Clamp(235.0f * fade, 0.0f, 255.0f)), style);
    const Color glow = LaserEffectColor(
        world, entity, 0.18f, static_cast<unsigned char>(Clamp(82.0f * fade, 0.0f, 255.0f)), style);
    const Color core{255, 255, 255,
                     static_cast<unsigned char>(Clamp(225.0f * fade, 0.0f, 255.0f))};

    const Vec2 glowHead[] = {
        tipPos + tipDir * (size * 1.28f),
        tipPos - tipDir * (size * 0.62f) + side * (size * 0.72f),
        tipPos - tipDir * (size * 0.22f),
        tipPos - tipDir * (size * 0.62f) - side * (size * 0.72f),
    };
    weapon::DrawPolygon(cam, glowHead, 4, glow);
    const Vec2 head[] = {
        tipPos + tipDir * size,
        tipPos - tipDir * (size * 0.46f) + side * (size * 0.48f),
        tipPos - tipDir * (size * 0.14f),
        tipPos - tipDir * (size * 0.46f) - side * (size * 0.48f),
    };
    weapon::DrawPolygon(cam, head, 4, main);
    const Vec2 headCore[] = {
        tipPos + tipDir * (size * 0.62f),
        tipPos - tipDir * (size * 0.10f),
        tipPos + tipDir * (size * 0.08f) + side * (size * 0.17f),
        tipPos + tipDir * (size * 0.08f) - side * (size * 0.17f),
    };
    weapon::DrawPolygon(cam, headCore, 4, core);
}

// 扑克牌技能：普通纸牌为白底红心牌；魔法牌（含大招）以持有者主题色绘制牌面与光晕。
void DrawPlayingCardEntity(const World& world, const SkillEntity& entity, Vec2 pos,
                           const Camera& cam, const WorldRenderStyle* style) {
    const bool magic = entity.kind == SKILL_ENTITY_PLAYING_CARD_MAGIC;
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const Vec2 dir = (LengthSq(entity.vel) > 1e-6f)
                         ? Normalize(entity.vel)
                         : LaserNormalizeOr(entity.dir, {1.0f, 0.0f});
    const Vec2 side{-dir.y, dir.x};
    const float halfLen = 7.0f;
    const float halfW = 4.6f;

    if (magic) {
        // 主题色光晕：魔法牌整体使用持有者颜色。
        DrawFilledCircle(cam.ToScreen(pos), std::max(2.0f, 6.5f * cam.zoom),
                         Color{base.r, base.g, base.b, 55});
    }

    // 深色描边底牌 + 牌面（普通牌白底，魔法牌持有者色）。
    const Vec2 edge[] = {
        pos + dir * (halfLen + 0.8f) + side * (halfW + 0.8f),
        pos - dir * (halfLen + 0.8f) + side * (halfW + 0.8f),
        pos - dir * (halfLen + 0.8f) - side * (halfW + 0.8f),
        pos + dir * (halfLen + 0.8f) - side * (halfW + 0.8f),
    };
    weapon::DrawPolygon(cam, edge, 4, Color{40, 40, 48, 255});
    const Vec2 face[] = {
        pos + dir * halfLen + side * halfW,
        pos - dir * halfLen + side * halfW,
        pos - dir * halfLen - side * halfW,
        pos + dir * halfLen - side * halfW,
    };
    weapon::DrawPolygon(cam, face, 4, magic ? base : Color{242, 240, 232, 255});

    // 中央花纹：普通牌红色菱形，魔法牌白色菱形。
    const Vec2 pip[] = {
        pos + dir * 2.6f,
        pos + side * 2.1f,
        pos - dir * 2.6f,
        pos - side * 2.1f,
    };
    weapon::DrawPolygon(cam, pip, 4, magic ? Color{255, 255, 255, 235} : Color{188, 28, 40, 255});
}

// 毛笔小技能1：持有者颜色墨水球，主体圆润饱满并带渐隐拖尾。
void DrawBrushInkBall(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                      const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const float zoom = cam.zoom;
    const int count = ClampInt(static_cast<int>(entity.pathPointCount), 0,
                               MAX_SKILL_ENTITY_PATH_POINTS);

    // 拖尾：pathPoints[0] 为最新位置，越旧越淡越小；先画旧点与连接线。
    for (int i = count - 1; i >= 1; --i) {
        const float u =
            (count > 1) ? static_cast<float>(i) / static_cast<float>(count - 1) : 1.0f;
        const unsigned char alpha =
            static_cast<unsigned char>(Clamp((1.0f - u) * 170.0f + 22.0f, 0.0f, 255.0f));
        const Vec2 trailPos = entity.pathPoints[i];
        const float trailR =
            std::max(1.0f, entity.radius * zoom * (0.58f - 0.38f * u));
        if (i + 1 <= count - 1) {
            const Vec2 olderPos = entity.pathPoints[i + 1];
            DrawLineEx(cam.ToScreen(trailPos), cam.ToScreen(olderPos),
                       std::max(1.2f, trailR * 1.35f),
                       Color{base.r, base.g, base.b,
                             static_cast<unsigned char>(alpha * 0.55f)});
        }
        DrawFilledCircle(cam.ToScreen(trailPos), trailR,
                         Color{base.r, base.g, base.b, alpha});
    }

    // 主墨球：深色墨边 + 持有者色主体 + 亮面高光。
    const float radius = std::max(2.0f, entity.radius * zoom);
    const Color edge = LerpColor(base, Color{10, 10, 14, 255}, 0.58f);
    const Color highlight = LerpColor(base, Color{255, 255, 255, 255}, 0.62f);
    const Vector2 center = cam.ToScreen(pos);
    DrawFilledCircle(center, radius + std::max(1.0f, 1.8f * zoom), edge);
    DrawFilledCircle(center, radius, Color{base.r, base.g, base.b, 238});
    const Vec2 dir = LaserNormalizeOr(entity.dir, {1.0f, 0.0f});
    DrawFilledCircle(cam.ToScreen(pos + dir * (entity.radius * 0.20f) -
                                  Vec2{-dir.y, dir.x} * (entity.radius * 0.22f)),
                     std::max(0.8f, radius * 0.34f), Color{highlight.r, highlight.g, highlight.b, 190});
}

// 毛笔小技能2：持有者颜色空心多边形涂鸦轮廓（三角形~六边形），
// 只描边不填充内部；成长阶段由 sim 更新 entity.radius，结束前短暂淡出。
void DrawBrushGraffiti(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                       const WorldRenderStyle* style) {
    const int sides =
        ClampInt(static_cast<int>(entity.pathPointCount), 0, MAX_SKILL_ENTITY_PATH_POINTS);
    if (sides < 3 || entity.radius <= 0.0f) {
        return;
    }
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const int remaining = entity.lifeTicks - entity.ageTicks;
    const float fade = (remaining < 14)
                           ? Clamp(static_cast<float>(remaining) / 14.0f, 0.15f, 1.0f)
                           : 1.0f;
    const float rotC = std::cos(entity.angle);
    const float rotS = std::sin(entity.angle);
    Vec2 outline[MAX_SKILL_ENTITY_PATH_POINTS + 1];
    for (int i = 0; i <= sides; ++i) {
        const Vec2 local = entity.pathPoints[i % sides];
        const Vec2 rotated{local.x * rotC - local.y * rotS, local.x * rotS + local.y * rotC};
        outline[i] = pos + rotated * entity.radius;
    }
    const float thickness =
        std::max(2.0f, std::max(1.0f, entity.bladeRadius) * 2.1f * cam.zoom);
    const unsigned char alpha = static_cast<unsigned char>(Clamp(240.0f * fade, 0.0f, 255.0f));
    // 外层半透明墨晕 + 持有者颜色实体轮廓 + 内侧细亮线，表现湿润墨迹但保持内部空心。
    weapon::DrawPolyline(cam, outline, sides + 1, thickness * 1.75f,
                         Color{base.r, base.g, base.b,
                               static_cast<unsigned char>(alpha * 0.22f)});
    weapon::DrawPolyline(cam, outline, sides + 1, thickness,
                         Color{base.r, base.g, base.b, alpha});
    weapon::DrawPolyline(cam, outline, sides + 1, std::max(1.0f, thickness * 0.30f),
                         Color{255, 255, 255, static_cast<unsigned char>(alpha * 0.28f)});
}

// U型磁铁光球：第一颗/大招使用持有者颜色，小技能第二颗使用持有者反色。
// 追踪光球带短拖尾与内环，反弹光球为圆润实心小光球。
void DrawMagnetOrb(const World& world, const SkillEntity& entity, Vec2 pos, const Camera& cam,
                   const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const bool inverse =
        entity.kind == SKILL_ENTITY_MAGNET_ORB_HOMING && entity.phase == 1;
    Color main = base;
    if (inverse) {
        main = Color{static_cast<unsigned char>(255 - static_cast<int>(base.r)),
                     static_cast<unsigned char>(255 - static_cast<int>(base.g)),
                     static_cast<unsigned char>(255 - static_cast<int>(base.b)), 255};
    }
    const bool homing = entity.kind == SKILL_ENTITY_MAGNET_ORB_HOMING;
    const float zoom = cam.zoom;
    const Vec2 dir = LaserNormalizeOr((LengthSq(entity.vel) > 1e-6f) ? Normalize(entity.vel)
                                                                  : entity.dir,
                                      {1.0f, 0.0f});
    const Vec2 side{-dir.y, dir.x};
    const float radius = std::max(2.0f, entity.radius * zoom);
    const Vector2 center = cam.ToScreen(pos);

    if (homing) {
        // 检索/追踪拖尾：持有者（反）颜色的几段渐隐短线。
        constexpr int kMagnetTrailSegments = 4;
        const float tailLength = entity.radius * 3.4f;
        for (int i = 0; i < kMagnetTrailSegments; ++i) {
            const float u0 = static_cast<float>(i) / static_cast<float>(kMagnetTrailSegments);
            const float u1 = static_cast<float>(i + 1) / static_cast<float>(kMagnetTrailSegments);
            const float fade = 1.0f - u0;
            DrawLineEx(cam.ToScreen(pos - dir * (tailLength * u0)),
                       cam.ToScreen(pos - dir * (tailLength * u1)),
                       std::max(1.0f, (4.5f - 2.8f * u0) * zoom),
                       Color{main.r, main.g, main.b,
                             static_cast<unsigned char>(Clamp(150.0f * fade, 0.0f, 255.0f))});
        }
    }

    const Color glow = LerpColor(main, Color{255, 255, 255, 255}, 0.34f);
    DrawFilledCircle(center, radius * 1.95f,
                     Color{glow.r, glow.g, glow.b, 58});
    const Color edge = LerpColor(main, Color{12, 14, 20, 255}, 0.55f);
    DrawFilledCircle(center, radius + std::max(1.0f, 1.4f * zoom), edge);
    DrawFilledCircle(center, radius, main);
    const Color highlight = LerpColor(main, Color{255, 255, 255, 255}, 0.68f);
    const Vec2 highlightOffset = dir * (entity.radius * 0.20f) - side * (entity.radius * 0.22f);
    DrawFilledCircle(cam.ToScreen(pos + highlightOffset), std::max(0.8f, radius * 0.34f),
                     Color{highlight.r, highlight.g, highlight.b, 205});
    if (homing) {
        // 追踪光球的内环，和普通反弹光球区分开。
        const float innerOuter = std::max(1.2f, radius * 0.70f);
        DrawRing(center, std::max(0.4f, innerOuter - std::max(1.0f, 1.2f * zoom)), innerOuter,
                 0.0f, 360.0f, 20,
                 Color{255, 255, 255, 128});
    }
}

// U型磁铁小技能2：磁感线流。无限射程直线光束 + 多条流动的磁场波纹线，
// 主体为冷蓝/白色磁感线，外发光与点缀使用持有者颜色。
void DrawMagnetField(const World& world, const SkillEntity& entity, const Camera& cam,
                     const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const Color accent = LerpColor(base, Color{255, 255, 255, 255}, 0.24f);
    constexpr Color kFieldCyan{154, 220, 255, 255};
    constexpr Color kFieldDeep{72, 150, 236, 255};
    const Vec2 origin = entity.origin;
    const Vec2 dir = LaserNormalizeOr(entity.dir, {1.0f, 0.0f});
    const Vec2 side{-dir.y, dir.x};
    const float length = std::max(24.0f, entity.length);
    const int life = std::max(1, entity.lifeTicks);
    const float t = Clamp(static_cast<float>(entity.ageTicks) / static_cast<float>(life),
                          0.0f, 1.0f);
    const float fade = Clamp(1.0f - t * t, 0.0f, 1.0f);
    if (fade <= 0.001f) {
        return;
    }
    const float zoom = cam.zoom;
    const Vector2 sOrigin = cam.ToScreen(origin);
    const Vector2 sEnd = cam.ToScreen(origin + dir * length);
    const Vector2 sTiltEnd = cam.ToScreen(origin + dir * (length * 0.62f));

    // 1) 直线主体：持有者色外发光 + 冷蓝磁感层 + 白色亮芯（无限射程贯穿整张地图）。
    DrawLineEx(sOrigin, sEnd, std::max(4.0f, 17.0f * zoom),
               Color{base.r, base.g, base.b,
                     static_cast<unsigned char>(Clamp(38.0f * fade, 0.0f, 255.0f))});
    DrawLineEx(sOrigin, sTiltEnd, std::max(3.0f, 10.0f * zoom),
               Color{accent.r, accent.g, accent.b,
                     static_cast<unsigned char>(Clamp(76.0f * fade, 0.0f, 255.0f))});
    DrawLineEx(sOrigin, sEnd, std::max(2.0f, 4.4f * zoom),
               Color{kFieldCyan.r, kFieldCyan.g, kFieldCyan.b,
                     static_cast<unsigned char>(Clamp(220.0f * fade, 0.0f, 255.0f))});
    DrawLineEx(sOrigin, sEnd, std::max(1.0f, 1.7f * zoom),
               Color{255, 255, 255,
                     static_cast<unsigned char>(Clamp(236.0f * fade, 0.0f, 255.0f))});

    // 2) 磁感线波纹：四条沿光束流动的起伏线，靠外一条使用持有者颜色点缀。
    constexpr int kFieldSegments = 56;
    const float phase = static_cast<float>(entity.ageTicks) * 0.55f +
                        static_cast<float>(entity.spawnTick) * 0.17f;
    for (int line = 0; line < 4; ++line) {
        const float amp = 5.2f + 2.0f * static_cast<float>(line);
        const float freq = 0.052f + 0.011f * static_cast<float>(line);
        const float linePhase =
            phase + static_cast<float>(line) * 1.7f + (((line & 1) != 0) ? kPi : 0.0f);
        Color color{};
        if (line == 0) {
            color = Color{232, 248, 255,
                          static_cast<unsigned char>(Clamp(212.0f * fade, 0.0f, 255.0f))};
        } else if (line == 1) {
            color = Color{kFieldCyan.r, kFieldCyan.g, kFieldCyan.b,
                          static_cast<unsigned char>(Clamp(190.0f * fade, 0.0f, 255.0f))};
        } else if (line == 2) {
            color = Color{kFieldDeep.r, kFieldDeep.g, kFieldDeep.b,
                          static_cast<unsigned char>(Clamp(170.0f * fade, 0.0f, 255.0f))};
        } else {
            color = Color{accent.r, accent.g, accent.b,
                          static_cast<unsigned char>(Clamp(208.0f * fade, 0.0f, 255.0f))};
        }
        const float thickness = std::max(1.0f, (line == 0 ? 2.0f : 1.4f) * zoom);
        Vec2 firstPoint = origin + side * (std::sin(linePhase) * amp);
        Vector2 prev = cam.ToScreen(firstPoint);
        for (int s = 1; s <= kFieldSegments; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(kFieldSegments);
            const float along = u * length;
            const float wave =
                std::sin(along * freq + linePhase) * amp +
                std::sin(along * freq * 0.43f + linePhase * 0.7f) * (amp * 0.35f);
            const float envelope = std::min(1.0f, along / 38.0f);
            const Vec2 point = origin + dir * along + side * (wave * envelope);
            const Vector2 cur = cam.ToScreen(point);
            DrawLineEx(prev, cur, thickness, color);
            prev = cur;
        }
    }

    // 3) 发射口磁极闪环：白色/冷蓝内环 + 持有者颜色外环点缀。
    const float ringOuter = std::max(2.0f, 12.0f * zoom);
    const float ringGlowOuter = std::max(3.0f, 18.0f * zoom);
    DrawRing(sOrigin, std::max(0.5f, ringGlowOuter - std::max(1.5f, 4.0f * zoom)), ringGlowOuter,
             0.0f, 360.0f, 28,
             Color{base.r, base.g, base.b,
                   static_cast<unsigned char>(Clamp(92.0f * fade, 0.0f, 255.0f))});
    DrawRing(sOrigin, std::max(0.4f, ringOuter - std::max(1.0f, 2.6f * zoom)), ringOuter, 0.0f,
             360.0f, 24,
             Color{kFieldCyan.r, kFieldCyan.g, kFieldCyan.b,
                   static_cast<unsigned char>(Clamp(190.0f * fade, 0.0f, 255.0f))});
    DrawFilledCircle(sOrigin, std::max(1.2f, 3.2f * zoom),
                     Color{255, 255, 255,
                           static_cast<unsigned char>(Clamp(220.0f * fade, 0.0f, 255.0f))});
}

// 手里剑技能实体：小技能使用银白蓝四角星配色，大招三枚使用持有者主题色拟色；
// 小技能2高速旋转时额外绘制淡蓝色旋转光晕。
void DrawShurikenEntity(const World& world, const SkillEntity& entity, Vec2 pos, float alpha,
                        const Camera& cam, const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    const bool pureColor = entity.kind == SKILL_ENTITY_SHURIKEN_ULT;
    const float radius = std::max(3.0f, entity.radius);
    // 渲染插值后的旋转角（与投掷武器一致：在 prevAngle 与 angle 间做最短角插值）。
    const float spinAngle =
        WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * alpha);
    if (entity.kind == SKILL_ENTITY_SHURIKEN_SPIN) {
        const float zoom = cam.zoom;
        const float glow = radius * zoom;
        const Color ring = pureColor ? LerpColor(base, Color{255, 255, 255, 255}, 0.35f)
                                     : Color{90, 160, 240, 255};
        const float spinDeg = spinAngle * (180.0f / kPi);
        DrawRing(cam.ToScreen(pos), std::max(0.5f, glow - std::max(1.0f, 2.2f * zoom)),
                 glow * 1.04f, spinDeg, spinDeg + 230.0f, 20,
                 Color{ring.r, ring.g, ring.b, 105});
    }
    weapon::DrawShurikenShape(cam, pos, radius, spinAngle, base, pureColor);
}

// 炸弹技能投掷物：与手持炸弹共用黑色球体 + 黄色引线口 + 灰色引线造型，飞行中缓慢自旋。
void DrawBombProjectile(const SkillEntity& entity, Vec2 pos, float alpha, const Camera& cam) {
    const float spinAngle =
        WrapAngle(entity.prevAngle + WrapAngle(entity.angle - entity.prevAngle) * alpha);
    weapon::DrawBombShape(cam, pos, std::max(4.0f, entity.radius), spinAngle);
}

// 炸弹小技能 2 火花：亮黄白核心 + 橙色拖尾 + 几颗沿路径摆动的火星。
void DrawBombSparkEntity(const SkillEntity& entity, Vec2 pos, const Camera& cam) {
    Vec2 dir = (LengthSq(entity.vel) > 1e-6f) ? Normalize(entity.vel) : entity.dir;
    if (LengthSq(dir) < 1e-6f) {
        dir = {1.0f, 0.0f};
    }
    const Vec2 side{-dir.y, dir.x};
    const float zoom = std::max(0.01f, cam.zoom);
    const float radius = std::max(2.2f, entity.radius * zoom);
    constexpr float kSparkTrailLength = 36.0f; // 火花拖尾长度（世界单位）
    const Vector2 head = cam.ToScreen(pos);
    DrawLineEx(cam.ToScreen(pos - dir * kSparkTrailLength), head,
               std::max(2.0f, radius * 1.9f), Color{255, 108, 22, 92});
    DrawLineEx(cam.ToScreen(pos - dir * (kSparkTrailLength * 0.60f)), head,
               std::max(1.6f, radius * 1.22f), Color{255, 176, 48, 190});
    DrawFilledCircle(head, radius * 2.0f, Color{255, 164, 42, 88});
    DrawFilledCircle(head, radius * 1.35f, Color{255, 210, 88, 220});
    DrawFilledCircle(head, std::max(1.0f, radius * 0.78f), Color{255, 250, 215, 255});
    for (int i = 0; i < 3; ++i) {
        const float phase =
            static_cast<float>(entity.ageTicks) * 0.7f + static_cast<float>(i) * 2.1f;
        const float back = kSparkTrailLength * (0.22f + 0.20f * static_cast<float>(i));
        const float offset = std::sin(phase) * radius * 1.6f;
        DrawFilledCircle(cam.ToScreen(pos - dir * back + side * offset),
                         std::max(0.7f, radius * 0.32f), Color{255, 168, 46, 185});
    }
}

// 炸弹爆炸视觉：普通炸弹为橙黄火球；大招爆炸以持有者颜色为主色绘制外环/光晕/爆裂射线。
void DrawBombExplosion(const World& world, const SkillEntity& entity, Vec2 pos,
                       const Camera& cam, const WorldRenderStyle* style) {
    const float life = static_cast<float>(std::max(1, entity.lifeTicks));
    const float age = static_cast<float>(std::max(0, entity.ageTicks));
    const float t = Clamp(age / life, 0.0f, 1.0f);
    const float fade = 1.0f - t;
    const float eased = 1.0f - (1.0f - t) * (1.0f - t); // 先快后慢地扩张
    const float zoom = std::max(0.01f, cam.zoom);
    const float maxPx = std::max(8.0f, entity.radius) * zoom;
    const float currentPx = maxPx * (0.28f + 0.72f * eased);
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    Color outer{};
    Color mid{};
    Color core{};
    if (entity.isUltimate != 0) {
        // 大招爆炸带持有者颜色：外环使用主题色，内焰向白色提亮。
        outer = Color{base.r, base.g, base.b,
                      static_cast<unsigned char>(Clamp(205.0f * fade, 0.0f, 255.0f))};
        const Color midBase = LerpColor(base, Color{255, 255, 255, 255}, 0.36f);
        mid = Color{midBase.r, midBase.g, midBase.b,
                    static_cast<unsigned char>(Clamp(175.0f * fade, 0.0f, 255.0f))};
        const Color coreBase = LerpColor(base, Color{255, 255, 255, 255}, 0.80f);
        core = Color{coreBase.r, coreBase.g, coreBase.b,
                     static_cast<unsigned char>(Clamp(230.0f * fade, 0.0f, 255.0f))};
    } else {
        outer = Color{255, 112, 28,
                      static_cast<unsigned char>(Clamp(195.0f * fade, 0.0f, 255.0f))};
        mid = Color{255, 184, 58,
                    static_cast<unsigned char>(Clamp(180.0f * fade, 0.0f, 255.0f))};
        core = Color{255, 244, 190,
                     static_cast<unsigned char>(Clamp(225.0f * fade, 0.0f, 255.0f))};
    }

    const Vector2 screen = cam.ToScreen(pos);
    DrawFilledCircle(screen, currentPx, Color{outer.r, outer.g, outer.b,
                                              static_cast<unsigned char>(Clamp(44.0f * fade, 0.0f, 255.0f))});
    const float ringWidth = std::max(1.5f, maxPx * 0.12f * (0.35f + 0.65f * fade));
    DrawRing(screen, std::max(0.1f, currentPx - ringWidth), currentPx, 0.0f, 360.0f, 32, outer);
    const float midPx = currentPx * 0.68f;
    DrawFilledCircle(screen, std::max(0.5f, midPx), mid);
    const float corePx = std::min(midPx, maxPx * (0.18f + 0.34f * (1.0f - t)));
    DrawFilledCircle(screen, std::max(0.5f, corePx), core);

    if (entity.isUltimate != 0) {
        constexpr int kExplosionRayCount = 8; // 大招爆炸向外放射的持有者色爆裂射线数量
        const float rayInner = currentPx * 0.82f;
        const float rayOuter = currentPx * (1.14f + 0.16f * fade);
        const float rayWidth = std::max(1.0f, maxPx * 0.035f);
        for (int i = 0; i < kExplosionRayCount; ++i) {
            const float angle = static_cast<float>(i) * (kTwoPi / static_cast<float>(kExplosionRayCount)) +
                                static_cast<float>(entity.ageTicks) * 0.04f;
            const Vec2 d{std::cos(angle), std::sin(angle)};
            const Vector2 a{screen.x + d.x * rayInner, screen.y + d.y * rayInner};
            const Vector2 b{screen.x + d.x * rayOuter, screen.y + d.y * rayOuter};
            DrawLineEx(a, b, rayWidth, outer);
        }
    }
}

// 三叉戟小技能 1：虚拟戟刃幻影，持有者颜色叠加透明，剑气拖尾，仅放大一号的戟刃。
void DrawTridentPhantom(const World& world, const SkillEntity& entity, Vec2 pos,
                        const Camera& cam, const WorldRenderStyle* style) {
    const Color base = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    Vec2 dir = (LengthSq(entity.vel) > 1e-6f)
                   ? Normalize(entity.vel)
                   : LaserNormalizeOr(entity.dir, {1.0f, 0.0f});
    if (LengthSq(dir) < 1e-6f) {
        dir = {1.0f, 0.0f};
    }
    const Vec2 side{-dir.y, dir.x};
    const float zoom = std::max(0.01f, cam.zoom);
    const float age = static_cast<float>(entity.ageTicks) +
                      static_cast<float>(entity.spawnTick % 97) * 0.37f;
    const float pulse = 0.94f + 0.06f * std::sin(age * 0.55f);
    const float headLen = std::max(12.0f, entity.length) * pulse;
    const float half = headLen * 0.5f;
    constexpr float kTridentPhantomTailLength = 54.0f; // 剑气拖尾长度（世界单位）
    auto withAlpha = [](Color c, float a) {
        c.a = static_cast<unsigned char>(Clamp(a, 0.0f, 255.0f));
        return c;
    };
    const Color qi = withAlpha(base, 170.0f);
    const Color qiSoft = withAlpha(base, 70.0f);
    const Color qiCore = withAlpha(LerpColor(base, Color{255, 255, 255, 255}, 0.5f), 205.0f);

    // 1) 剑气拖尾：从幻影后方拉出的半透明持有者色光带。
    const Vec2 tailStart = pos - dir * (half * 0.35f);
    const Vec2 tailEnd = pos - dir * (half + kTridentPhantomTailLength);
    DrawLineEx(cam.ToScreen(tailEnd), cam.ToScreen(tailStart), std::max(2.4f, 10.0f * zoom), qiSoft);
    DrawLineEx(cam.ToScreen(pos - dir * (half + kTridentPhantomTailLength * 0.55f)),
               cam.ToScreen(tailStart), std::max(1.5f, 4.4f * zoom), qi);
    DrawLineEx(cam.ToScreen(pos - dir * (half + kTridentPhantomTailLength * 0.28f)),
               cam.ToScreen(pos - dir * (half * 0.10f)), std::max(1.0f, 1.8f * zoom), qiCore);

    // 2) 两侧剑气流线与飘散光点。
    for (int s = -1; s <= 1; s += 2) {
        const float sign = static_cast<float>(s);
        const Vec2 off = side * (sign * half * 0.55f);
        const Vec2 a = pos + off - dir * (half + kTridentPhantomTailLength * 0.65f);
        const Vec2 b = pos + off - dir * (half * 0.15f);
        DrawLineEx(cam.ToScreen(a), cam.ToScreen(b), std::max(1.0f, 2.0f * zoom),
                   withAlpha(base, 95.0f));
        const float drift = std::fmod(age * 3.0f, 18.0f);
        const Vec2 spark = pos + side * (sign * half * 0.75f) - dir * (half * 0.30f + drift);
        DrawFilledCircle(cam.ToScreen(spark), std::max(0.8f, 1.8f * zoom), qiCore);
    }

    // 3) 戟刃幻影：外发光层 + 持有者颜色半透明戟刃（仅戟刃，较手持放大一号）。
    const float angle = std::atan2(dir.y, dir.x);
    weapon::DrawTridentHeadShape(cam, pos, headLen * 1.14f, angle, withAlpha(base, 55.0f));
    weapon::DrawTridentHeadShape(cam, pos, headLen, angle, withAlpha(base, 190.0f));
}

// 三叉戟小技能 2：水龙卷冲向指向方向，锥形旋流水柱 + 持有者颜色旋涡水纹。
void DrawTridentWaterTornado(const World& world, const SkillEntity& entity, Vec2 pos,
                             const Camera& cam, const WorldRenderStyle* style) {
    const Color holder = ActorBaseColor(world, static_cast<int>(entity.ownerIndex), style);
    Vec2 dir = (LengthSq(entity.vel) > 1e-6f)
                   ? Normalize(entity.vel)
                   : LaserNormalizeOr(entity.dir, {1.0f, 0.0f});
    if (LengthSq(dir) < 1e-6f) {
        dir = {1.0f, 0.0f};
    }
    const Vec2 side{-dir.y, dir.x};
    const float zoom = std::max(0.01f, cam.zoom);
    const float radius = std::max(10.0f, entity.radius);
    const float length = std::max(30.0f, entity.length);
    const float phase = static_cast<float>(entity.ageTicks) * 0.45f +
                        static_cast<float>(entity.spawnTick % 131) * 0.41f;
    auto withAlpha = [](Color c, float a) {
        c.a = static_cast<unsigned char>(Clamp(a, 0.0f, 255.0f));
        return c;
    };
    constexpr Color kWater{72, 176, 236, 255};       // 水龙卷主体蓝
    constexpr Color kWaterLight{206, 244, 255, 255}; // 水龙卷亮部
    constexpr Color kWaterDeep{26, 102, 186, 255};   // 水龙卷暗部

    // 1) 锥形旋流水柱：前端宽、尾部收窄。
    const Vec2 nose = pos + dir * (radius * 0.12f);
    const Vec2 tail = pos - dir * (length * 0.90f);
    const Vec2 body[] = {
        nose + side * (radius * 0.86f), nose - side * (radius * 0.86f),
        tail - side * (radius * 0.26f), tail + side * (radius * 0.26f),
    };
    weapon::DrawPolygon(cam, body, 4, withAlpha(kWaterDeep, 165.0f));
    const Vec2 inner[] = {
        nose + side * (radius * 0.46f), nose - side * (radius * 0.46f),
        tail - side * (radius * 0.10f), tail + side * (radius * 0.10f),
    };
    weapon::DrawPolygon(cam, inner, 4, withAlpha(kWater, 195.0f));

    // 2) 旋涡水纹：沿锥身排列的旋转椭圆环，前大后小；持有者颜色为主。
    constexpr int kTornadoRings = 4;         // 旋涡环数量
    constexpr int kTornadoRingSegments = 12; // 每个旋涡环分段数
    for (int ring = 0; ring < kTornadoRings; ++ring) {
        const float u = static_cast<float>(ring) / static_cast<float>(kTornadoRings - 1);
        const Vec2 center = Lerp(nose, tail, u);
        const float ringR = radius * (0.80f - 0.54f * u);
        const float spin = phase + static_cast<float>(ring) * 1.25f;
        Vec2 pts[kTornadoRingSegments + 1];
        for (int i = 0; i <= kTornadoRingSegments; ++i) {
            const float theta = kTwoPi * static_cast<float>(i) /
                                static_cast<float>(kTornadoRingSegments);
            const float across = std::sin(theta) * ringR;
            const float along = std::cos(theta + spin) * ringR * 0.30f;
            pts[i] = center + side * across + dir * along;
        }
        const Color color = ((ring & 1) == 0) ? holder : kWaterLight;
        const float alpha = 195.0f - 30.0f * static_cast<float>(ring);
        weapon::DrawPolyline(cam, pts, kTornadoRingSegments + 1,
                             std::max(1.1f, (2.4f - 0.25f * static_cast<float>(ring)) * zoom),
                             withAlpha(color, alpha));
    }

    // 3) 前端涡口：两道反向旋转弧 + 白色水心。
    const Vector2 centerScreen = cam.ToScreen(nose);
    const float spinDeg = phase * (180.0f / kPi);
    DrawRing(centerScreen, radius * 0.50f * zoom, radius * 0.86f * zoom, spinDeg,
             spinDeg + 220.0f, 16, withAlpha(holder, 205.0f));
    DrawRing(centerScreen, radius * 0.18f * zoom, radius * 0.48f * zoom, -spinDeg,
             -spinDeg + 210.0f, 16, withAlpha(kWaterLight, 220.0f));
    DrawFilledCircle(centerScreen, std::max(1.5f, radius * 0.18f * zoom),
                     withAlpha(kWaterLight, 235.0f));

    // 4) 尾部飞溅水珠：持有者颜色与水色交替。
    for (int i = 0; i < 4; ++i) {
        const float u = static_cast<float>(i) / 3.0f;
        const float along = length * (0.62f + 0.34f * u);
        const float across =
            std::sin(phase + static_cast<float>(i) * 1.37f) * radius * (0.50f + 0.36f * u);
        const Color color = ((i & 1) == 0) ? holder : kWaterLight;
        DrawFilledCircle(cam.ToScreen(pos - dir * along + side * across),
                         std::max(0.9f, (2.2f - 0.25f * static_cast<float>(i)) * zoom),
                         withAlpha(color, 185.0f - 20.0f * static_cast<float>(i)));
    }
}

} // namespace

void DrawSkillEntities(const World& world, float alpha, const Camera& cam,
                       const WorldRenderStyle* style) {
    const float a = Clamp(alpha, 0.0f, 1.0f);
    // 视图裁剪范围（世界坐标）：镜头拉近时跳过屏幕外技能实体，减少无谓的顶点/三角形生成。
    const float safeZoom = std::max(0.01f, cam.zoom);
    const float viewHalfW = static_cast<float>(cam.screenW) * 0.5f / safeZoom;
    const float viewHalfH = static_cast<float>(cam.screenH) * 0.5f / safeZoom;
    const float viewMinX = cam.centerX - viewHalfW;
    const float viewMaxX = cam.centerX + viewHalfW;
    const float viewMinY = cam.centerY - viewHalfH;
    const float viewMaxY = cam.centerY + viewHalfH;
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        const SkillEntity& entity = world.skillEntities[i];
        if (entity.active == 0) {
            continue;
        }
        if (entity.kind == SKILL_ENTITY_MAGNET_ORB_HOMING && entity.spawnDelayTicks > 0 &&
            entity.ageTicks <= entity.spawnDelayTicks) {
            continue; // 延迟出膛期间隐藏
        }
        // 跨屏长条/折线类技能用完整路径绘制，不按中心点裁剪。
        bool cullByCenter = true;
        switch (entity.kind) {
        case SKILL_ENTITY_LASER_LIGHTNING:
        case SKILL_ENTITY_LASER_THIN:
        case SKILL_ENTITY_LASER_ULT:
        case SKILL_ENTITY_HAMMER_ULT:
        case SKILL_ENTITY_BOW_LASER_ARROW:
        case SKILL_ENTITY_MAGNET_FIELD:
            cullByCenter = false;
            break;
        default:
            break;
        }
        if (cullByCenter) {
            const float extent = std::max(entity.radius, entity.length) + 96.0f;
            if (entity.pos.x + extent < viewMinX || entity.pos.x - extent > viewMaxX ||
                entity.pos.y + extent < viewMinY || entity.pos.y - extent > viewMaxY) {
                continue;
            }
        }
        const Vec2 pos = Lerp(entity.prevPos, entity.pos, a);
        switch (entity.kind) {
        case SKILL_ENTITY_LIGHTSABER_ORB:
            DrawOrb(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_THROWN_WEAPON:
            DrawThrownWeapon(world, entity, pos, a, cam, style);
            break;
        case SKILL_ENTITY_LIGHTSABER_BATON:
            DrawThrownLaserBaton(world, entity, pos, a, cam, style);
            break;
        case SKILL_ENTITY_CRESCENT_WAVE:
            DrawCrescentWave(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_PISTOL_BULLET:
        case SKILL_ENTITY_PISTOL_RAY:
        case SKILL_ENTITY_PISTOL_GRENADE:
        case SKILL_ENTITY_AK47_BURST:
        case SKILL_ENTITY_AK47_BULLET:
            DrawPistolProjectile(entity, pos, cam);
            break;
        case SKILL_ENTITY_AK47_ULT_BULLET:
            DrawAk47Ultimate(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_KNIFE_FAN:
            DrawKnifeFan(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_BOOMERANG_THROWN:
            DrawThrownBoomerang(world, entity, pos, a, cam, style);
            break;
        case SKILL_ENTITY_BOOMERANG_WAVE:
            DrawBoomerangLightWave(world, entity, pos, cam, style); // 光波在后，镖身在前
            DrawThrownBoomerang(world, entity, pos, a, cam, style);
            break;
        case SKILL_ENTITY_BOOMERANG_FAN:
            DrawBoomerangFan(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_SHIELD_THROWN:
            DrawThrownShield(world, entity, pos, a, cam, style);
            break;
        case SKILL_ENTITY_SHIELD_RING:
            DrawShieldRing(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_LASER_LIGHTNING:
            DrawLaserLightning(world, entity, cam, style);
            break;
        case SKILL_ENTITY_LASER_THIN:
            DrawLaserThin(world, entity, cam, style);
            break;
        case SKILL_ENTITY_LASER_ULT:
            DrawLaserUltimate(world, entity, cam, style);
            break;
        case SKILL_ENTITY_HAMMER_ULT:
            DrawHammerUltimate(world, entity, cam, style);
            break;
        case SKILL_ENTITY_METEOR_HAMMER_FAR:
        case SKILL_ENTITY_METEOR_HAMMER_ANCHOR:
            DrawMeteorHammerThrown(world, entity, pos, a, cam, style);
            break;
        case SKILL_ENTITY_METEOR_HAMMER_FAN:
            DrawMeteorHammerFan(world, entity, pos, a, cam, style);
            break;
        case SKILL_ENTITY_POISON_DROP:
            DrawPoisonDrop(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_POISON_RAY:
            DrawPoisonRay(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_POISON_PUDDLE:
            DrawPoisonPuddle(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_POISON_JAR:
            DrawPoisonJarProjectile(world, entity, pos, a, cam, style);
            break;
        case SKILL_ENTITY_POISON_CLOUD:
            DrawPoisonCloud(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_MAGIC_WAND_STARS:
            DrawMagicWandStars(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_ICE_CONE_SHARD:
            DrawIceConeShard(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_ICE_CONE_BIG:
            DrawIceConeBig(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_BOW_ARROW:
            DrawBowArrow(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_BOW_LASER_ARROW:
            DrawBowLaserArrow(world, entity, cam, style);
            break;
        case SKILL_ENTITY_PLAYING_CARD_THROWN:
        case SKILL_ENTITY_PLAYING_CARD_MAGIC:
            DrawPlayingCardEntity(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_BRUSH_INK_BALL:
            DrawBrushInkBall(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_BRUSH_GRAFFITI:
            DrawBrushGraffiti(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_MAGNET_ORB_BOUNCE:
        case SKILL_ENTITY_MAGNET_ORB_HOMING:
            DrawMagnetOrb(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_MAGNET_FIELD:
            DrawMagnetField(world, entity, cam, style);
            break;
        case SKILL_ENTITY_SHURIKEN_THROWN:
        case SKILL_ENTITY_SHURIKEN_SPIN:
        case SKILL_ENTITY_SHURIKEN_ULT:
            DrawShurikenEntity(world, entity, pos, a, cam, style);
            break;
        case SKILL_ENTITY_BOMB:
            DrawBombProjectile(entity, pos, a, cam);
            break;
        case SKILL_ENTITY_BOMB_SPARK:
            DrawBombSparkEntity(entity, pos, cam);
            break;
        case SKILL_ENTITY_BOMB_EXPLOSION:
            DrawBombExplosion(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_TRIDENT_PHANTOM:
            DrawTridentPhantom(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_TRIDENT_WATER_TORNADO:
            DrawTridentWaterTornado(world, entity, pos, cam, style);
            break;
        case SKILL_ENTITY_NONE:
        default:
            break;
        }
    }
}

} // namespace sf::front
