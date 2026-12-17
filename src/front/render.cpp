#include <algorithm>
#include <cmath>
#include <cstdio>

#include <raylib.h>

#include "front/render.h"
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

        const sf::Vec2 p = sf::Lerp(actor.prevPos, actor.pos, a);

        // Stickman body (IK legs, hip spring pose, reserved colors/headgear).
        DrawStickman(world, actor, i, a, cam);

        // 蓄力时在头顶显示白色进度条。
        if (actor.jumpCharge > 0) {
            const float ratio = static_cast<float>(actor.jumpCharge) / static_cast<float>(JUMP_CHARGE_TICKS);
            const Vector2 barCenter = cam.ToScreen({p.x, p.y + ACTOR_HALF_H + 12.0f});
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
                  "A/D move  W charge jump  S fast fall  E dash  Space ult");
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    std::snprintf(line3, sizeof(line3), "R reset  F1 show/hide ImGui debug panel");
#else
    std::snprintf(line3, sizeof(line3), "R reset");
#endif

    const int fontSize = std::max(1, static_cast<int>(std::lround(18.0f * s)));
    const int lineH = static_cast<int>(std::lround(23.0f * s));

    const int x = static_cast<int>(std::lround(20.0f * s));
    const int y = static_cast<int>(std::lround(16.0f * s));

    // 无边框/无底框的 HUD 文字，在明亮背景上使用深色。
    DrawText(line1, x, y, fontSize, kTextPrimary);
    DrawText(line2, x, y + lineH, fontSize, kTextSecondary);
    DrawText(line3, x, y + lineH * 2, fontSize, kTextSecondary);

    // Bottom-right tiny marker so screenshots keep context.
    (void)cam;
}

} // namespace sf::front
