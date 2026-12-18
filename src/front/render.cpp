#include <algorithm>
#include <cmath>
#include <cstdio>

#include <raylib.h>

#include "front/render.h"
#include "front/skill/skill_render.h"
#include "front/stickman/stickman_render.h"
#include "sim/math.h"
#include "sim/types.h"

namespace sf::front {

namespace {

Rectangle WorldRectToScreen(const Camera& cam, sf::Vec2 center, float w, float h) {
    const Vector2 tl = cam.ToScreen({center.x - w * 0.5f, center.y + h * 0.5f});
    return {tl.x, tl.y, w * cam.zoom, h * cam.zoom};
}

// 当前仅使用明亮配色
constexpr Color kBackdrop{228, 239, 250, 255};
constexpr Color kBorder{150, 190, 230, 255};
constexpr Color kSolidTile{144, 182, 228, 255};
constexpr Color kPlatformTile{92, 201, 176, 255};
constexpr Color kTextPrimary{36, 48, 68, 255};
constexpr Color kTextSecondary{90, 106, 132, 255};

// D7 血条：红色为底，绿色为当前血量线条；满血时绿色完全覆盖红色。
constexpr Color kHealthRed{222, 72, 82, 255};
constexpr Color kHealthGreen{64, 190, 108, 255};
constexpr float kHealthBarWidth = 42.0f; // 世界单位
constexpr float kHealthBarHeight = 4.0f;
constexpr float kOverheadBaseOffset = 12.0f; // 头顶基准位置（与既有蓄力条一致）
constexpr float kOverheadStackGap = 12.0f;   // 血条显示时，把蓄力条再往上错开

} // namespace

void DrawWorld(const World& world, float alpha, const Camera& cam) {
    // 背景铺满整个窗口，使边框贴着窗口边缘，而不是在地图范围周围留白。
    const float screenW = static_cast<float>(cam.screenW);
    const float screenH = static_cast<float>(cam.screenH);
    DrawRectangleRec({0.0f, 0.0f, screenW, screenH}, kBackdrop);

    // 实心块与平台都画成完整、无描边的方块。
    for (int ty = 0; ty < MAP_H; ++ty) {
        for (int tx = 0; tx < MAP_W; ++tx) {
            const sf::Vec2 center = {
                (static_cast<float>(tx) + 0.5f) * static_cast<float>(TILE_SIZE),
                (static_cast<float>(ty) + 0.5f) * static_cast<float>(TILE_SIZE),
            };

            const bool solid = world.map.solid[ty][tx] != 0;
            const bool platform = world.map.oneWay[ty][tx] != 0;
            if (!solid && !platform) {
                continue;
            }

            const Rectangle r = WorldRectToScreen(cam, center, static_cast<float>(TILE_SIZE),
                                                  static_cast<float>(TILE_SIZE));
            DrawRectangleRec(r, solid ? kSolidTile : kPlatformTile);
        }
    }

    const float a = sf::Clamp(alpha, 0.0f, 1.0f);

    for (int i = 0; i < MAX_ACTORS; ++i) {
        const sf::Actor& actor = world.actors[i];
        if (actor.active == 0) {
            continue;
        }

        // Stickman body (IK legs / ragdoll after death).
        DrawStickman(world, actor, i, a, cam);
    }

    // D9 技能实体绘制在人物之上、头顶状态条之下。
    DrawSkillEntities(world, a, cam);

    // 头顶状态条在人物之后绘制：血条只在最近 1 秒内受过伤时显示；
    // 与起跳蓄力条上下错开（血条贴近头顶，蓄力条在血条上方）。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        const sf::Actor& actor = world.actors[i];
        if (actor.active == 0) {
            continue;
        }

        const sf::Vec2 p = sf::Lerp(actor.prevPos, actor.pos, a);
        const bool showHealth = actor.lastHurtTick >= 0 &&
                                (world.tick - actor.lastHurtTick) <= HP_BAR_VISIBLE_TICKS;

        if (showHealth) {
            sf::Vec2 healthCenterWorld{};
            if (actor.dead != 0) {
                sf::StickSkeleton skel{};
                sf::SolveRagdollSkeleton(actor.ragdoll, a, skel);
                const float top = std::max({skel.head.y + world.tune.headRadius, skel.neck.y,
                                            skel.hip.y, skel.elbowL.y, skel.handL.y, skel.elbowR.y,
                                            skel.handR.y, skel.kneeL.y, skel.footL.y, skel.kneeR.y,
                                            skel.footR.y}) +
                                  8.0f;
                healthCenterWorld = {(skel.head.x + skel.hip.x) * 0.5f, top};
            } else {
                healthCenterWorld = {p.x, p.y + ACTOR_HALF_H + kOverheadBaseOffset};
            }

            const Vector2 center = cam.ToScreen(healthCenterWorld);
            const float barW = kHealthBarWidth * cam.zoom;
            const float barH = kHealthBarHeight * cam.zoom;
            const Rectangle background = {center.x - barW * 0.5f, center.y - barH * 0.5f, barW,
                                          barH};
            DrawRectangleRec(background, kHealthRed);

            const float ratio = (actor.maxHp > 0)
                                    ? sf::Clamp(static_cast<float>(actor.hp) /
                                                    static_cast<float>(actor.maxHp),
                                                0.0f, 1.0f)
                                    : 0.0f;
            if (ratio > 0.0f) {
                const float fillW = (ratio >= 1.0f) ? barW : barW * ratio;
                DrawRectangleRec({background.x, background.y, fillW, barH}, kHealthGreen);
            }
        }

        // 蓄力时在头顶显示白色进度条；血条显示时抬高一层避免重叠。
        if (actor.dead == 0 && actor.jumpCharge > 0) {
            const float ratio = static_cast<float>(actor.jumpCharge) / static_cast<float>(JUMP_CHARGE_TICKS);
            const float chargeOffset =
                kOverheadBaseOffset + (showHealth ? kOverheadStackGap : 0.0f);
            const Vector2 barCenter = cam.ToScreen({p.x, p.y + ACTOR_HALF_H + chargeOffset});
            const float barW = 48.0f * cam.zoom;
            const float barH = 6.0f * cam.zoom;
            const Rectangle track = {barCenter.x - barW * 0.5f, barCenter.y - barH * 0.5f, barW, barH};
            DrawRectangleRec(track, Color{210, 220, 235, 255});
            DrawRectangleRec({track.x, track.y, track.width * ratio, track.height}, Color{255, 255, 255, 255});
        }
    }

    // 整个底图范围的细边框，紧贴窗口边缘。
    const float b = 3.0f;
    DrawRectangleRec({0.0f, 0.0f, screenW, b}, kBorder);
    DrawRectangleRec({0.0f, screenH - b, screenW, b}, kBorder);
    DrawRectangleRec({0.0f, 0.0f, b, screenH}, kBorder);
    DrawRectangleRec({screenW - b, 0.0f, b, screenH}, kBorder);
}

void DrawHud(const HudInfo& hud, const Camera& cam, float uiScale) {
    const float s = (uiScale > 0.1f) ? uiScale : 1.0f;
    char line1[160];
    char line2[200];
    char line3[200];

    std::snprintf(line1, sizeof(line1), "StickFight - D3 stickman | FPS %d | tick %d", hud.fps, hud.tick);
    std::snprintf(line2, sizeof(line2),
                  "A/D move  W charge jump  S fast fall  E weapon skill  Space ult");
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    std::snprintf(line3, sizeof(line3), "R reset  F1 show/hide ImGui debug panel");
#else
    line3[0] = '\0';
#endif

    const int fontSize = std::max(1, static_cast<int>(std::lround(18.0f * s)));
    const int lineH = static_cast<int>(std::lround(23.0f * s));

    const int x = static_cast<int>(std::lround(20.0f * s));
    const int y = static_cast<int>(std::lround(16.0f * s));

    // 无边框/无底框的 HUD 文字，在明亮背景上使用深色。
    DrawText(line1, x, y, fontSize, kTextPrimary);
    DrawText(line2, x, y + lineH, fontSize, kTextSecondary);
    if (line3[0] != '\0') {
        DrawText(line3, x, y + lineH * 2, fontSize, kTextSecondary);
    }

    // Bottom-right tiny marker so screenshots keep context.
    (void)cam;
}

} // namespace sf::front
