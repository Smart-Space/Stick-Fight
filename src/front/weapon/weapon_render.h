#pragma once

#include <raylib.h>

#include "front/camera.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"

namespace sf::front {

// 单把武器的渲染上下文：基础渲染层统一计算握点、朝向与单位向量。
// 各武器实现一律用设计坐标绘制：原点为主握点，+X 指向武器尖端，+Y 垂直向上，
// 与 tools/weapon_sketch.py 的草图坐标约定一致（长度单位为模拟单位）。
struct WeaponRenderContext {
    const World* world = nullptr;
    const Actor* actor = nullptr;
    const Camera* cam = nullptr;
    Vec2 grip{};  // 设计坐标原点（主握点）的世界坐标
    Vec2 dir{};   // 设计坐标 +X 的世界方向
    Vec2 perp{};  // 设计坐标 +Y 的世界方向
    float angle = 0.0f;
    float length = 4.0f; // 握点到尖端的长度（模拟单位，已做下限保护）
    float alpha = 0.0f;
    Color actorColor{255, 255, 255, 255}; // 持武器角色的主色（用于光剑剑身等）
};

// 设计坐标 -> 世界坐标。
inline Vec2 WeaponLocalToWorld(const WeaponRenderContext& ctx, float x, float y) {
    return {ctx.grip.x + ctx.dir.x * x + ctx.perp.x * y,
            ctx.grip.y + ctx.dir.y * x + ctx.perp.y * y};
}

namespace weapon {

// --- 基础渲染工具（世界坐标） ---
void DrawBone(const Camera& cam, Vec2 a, Vec2 b, float thickness, Color color);
void DrawPolygon(const Camera& cam, const Vec2* worldPoints, int count, Color color);
void DrawPolyline(const Camera& cam, const Vec2* worldPoints, int count, float thickness,
                  Color color);

// --- 基础渲染工具（武器设计坐标，便于各武器按草图直接落笔） ---
void DrawLocalBone(const WeaponRenderContext& ctx, float x0, float y0, float x1, float y1,
                   float thickness, Color color);
void DrawLocalPolygon(const WeaponRenderContext& ctx, const Vec2* localPoints, int count,
                      Color color);
void DrawLocalPolyline(const WeaponRenderContext& ctx, const Vec2* localPoints, int count,
                       float thickness, Color color);

// 基础回退渲染：未单独实现的武器使用通用长条轮廓。
void DrawGeneric(const WeaponRenderContext& ctx);

// --- 各武器专属渲染实现（位于 front/weapon/<武器类型>/<武器名>.cpp） ---
void DrawKatana(const WeaponRenderContext& ctx);
void DrawLightsaber(const WeaponRenderContext& ctx);
void DrawRuyiStaff(const WeaponRenderContext& ctx);
void DrawMagicWand(const WeaponRenderContext& ctx);
void DrawThrowingKnife(const WeaponRenderContext& ctx);
void DrawBoomerang(const WeaponRenderContext& ctx);
void DrawPistol(const WeaponRenderContext& ctx);
void DrawShield(const WeaponRenderContext& ctx);
void DrawAk47(const WeaponRenderContext& ctx);
void DrawLaser(const WeaponRenderContext& ctx);
void DrawPoisonJar(const WeaponRenderContext& ctx);
void DrawBow(const WeaponRenderContext& ctx);
void DrawHammer(const WeaponRenderContext& ctx);
void DrawMeteorHammer(const WeaponRenderContext& ctx);
void DrawIceCone(const WeaponRenderContext& ctx);
void DrawPlayingCard(const WeaponRenderContext& ctx);
void DrawBrush(const WeaponRenderContext& ctx);
void DrawMagnet(const WeaponRenderContext& ctx);
void DrawShuriken(const WeaponRenderContext& ctx);
void DrawBomb(const WeaponRenderContext& ctx);
void DrawTrident(const WeaponRenderContext& ctx);
// 三叉戟戟刃共用造型（仅戟刃，供手持与虚拟幻影放大绘制共用）。
void DrawTridentHeadShape(const Camera& cam, Vec2 center, float headLength, float angle,
                          Color color);
// 炸弹共用造型（黑色球体 + 黄色引线口 + 灰色引线，供手持与技能投掷共用）。
void DrawBombShape(const Camera& cam, Vec2 center, float bodyRadius, float angle);
// 手里剑四角星形轮廓（供手持、投掷技能与大招拟色共用）。
void DrawShurikenShape(const Camera& cam, Vec2 center, float radius, float angle,
                       Color actorColor, bool pureColor);
// 流星锤球头（供手持、技能抛掷与纯拟色大招共用）。
void DrawMeteorHammerBall(const Camera& cam, Vec2 center, float radius, float angle,
                          Color actorColor, bool pureColor);
// 毒药罐小瓶（供手持预览与技能抛掷毒气罐共用）：球心 bulbCenter、球体视觉半径 bulbRadius。
void DrawPoisonJarBottle(const Camera& cam, Vec2 bulbCenter, float bulbRadius, float angle,
                         Color actorColor, float alpha);

} // namespace weapon

// 绘制角色手中的武器（D5）：握点取插值后的持握手骨架点，武器角度在
// prevAngle/angle 间做最短角插值；按 Actor::weaponKind 分派到对应武器渲染，
// 未实现的武器走基础渲染。
void DrawWeapon(const World& world, const Actor& actor, const StickSkeleton& skeleton, float alpha,
                const Camera& cam, Color actorColor);

// 仅渲染武器外观（不依赖 Actor/World）：把武器真实造型等比缩放并居中绘入
// 逻辑坐标 bounds（uiScale 与界面缩放一致）。用于主菜单与暂停面板的图标/预览。
void DrawWeaponPreview(WeaponKind kind, const WeaponTuning& tuning, Rectangle bounds,
                       Color actorColor, float uiScale);

} // namespace sf::front
