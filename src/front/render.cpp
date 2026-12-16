#include <algorithm>
#include <cmath>
#include <cstdio>

#include <raylib.h>

#include "front/render.h"
#include "sim/math.h"
#include "sim/types.h"

namespace sf::front {

namespace {

Rectangle WorldRectToScreen(const Camera& cam, sf::Vec2 center, float w, float h) {
    const Vector2 tl = cam.ToScreen({center.x - w * 0.5f, center.y + h * 0.5f});
    return {tl.x, tl.y, w * cam.zoom, h * cam.zoom};
}

Color ActorColor(int index) {
    switch (index) {
    case 0:
        return {255, 168, 76, 255}; // player
    case 1:
        return {214, 96, 110, 255};
    case 2:
        return {124, 168, 255, 255};
    default:
        return {142, 206, 132, 255};
    }
}

} // namespace

void DrawWorld(const World& world, float alpha, const Camera& cam, bool debugDraw) {
    const float worldW = static_cast<float>(MAP_W * TILE_SIZE);
    const float worldH = static_cast<float>(MAP_H * TILE_SIZE);

    // Backdrop inside the map bounds.
    const Rectangle bg = WorldRectToScreen(cam, {worldW * 0.5f, worldH * 0.5f}, worldW, worldH);
    DrawRectangleRec(bg, Color{24, 27, 38, 255});

    // Subtle 1-tile grid so motion is readable even on flat maps.
    for (int tx = 0; tx <= MAP_W; ++tx) {
        const float x = cam.ToScreenX(static_cast<float>(tx * TILE_SIZE));
        DrawLine(static_cast<int>(x), static_cast<int>(bg.y), static_cast<int>(x),
                 static_cast<int>(bg.y + bg.height), Color{31, 35, 49, 255});
    }
    for (int ty = 0; ty <= MAP_H; ++ty) {
        const float y = cam.ToScreenY(static_cast<float>(ty * TILE_SIZE));
        DrawLine(static_cast<int>(bg.x), static_cast<int>(y), static_cast<int>(bg.x + bg.width),
                 static_cast<int>(y), Color{31, 35, 49, 255});
    }

    // Tiles: solid blocks + one-way platforms.
    for (int ty = 0; ty < MAP_H; ++ty) {
        for (int tx = 0; tx < MAP_W; ++tx) {
            const sf::Vec2 center = {
                (static_cast<float>(tx) + 0.5f) * static_cast<float>(TILE_SIZE),
                (static_cast<float>(ty) + 0.5f) * static_cast<float>(TILE_SIZE),
            };

            if (world.map.solid[ty][tx] != 0) {
                const Rectangle r = WorldRectToScreen(cam, center, static_cast<float>(TILE_SIZE),
                                                      static_cast<float>(TILE_SIZE));
                DrawRectangleRec(r, Color{52, 59, 78, 255});
                const bool openAbove = (ty + 1 >= MAP_H) || (world.map.solid[ty + 1][tx] == 0);
                if (openAbove) {
                    DrawRectangleRec({r.x, r.y, r.width, std::max(2.0f, 3.0f * cam.zoom)},
                                     Color{108, 122, 156, 255});
                }
            } else if (world.map.oneWay[ty][tx] != 0) {
                // Draw only the top lip of the tile: you can jump up through it.
                const float topY = static_cast<float>((ty + 1) * TILE_SIZE);
                const sf::Vec2 barCenter = {
                    center.x,
                    topY - 4.0f,
                };
                const Rectangle r = WorldRectToScreen(cam, barCenter, static_cast<float>(TILE_SIZE), 8.0f);
                DrawRectangleRec(r, Color{86, 168, 176, 255});
                DrawRectangleRec({r.x, r.y, r.width, std::max(1.0f, 2.0f * cam.zoom)},
                                 Color{150, 228, 232, 255});
            }
        }
    }

    const float a = sf::Clamp(alpha, 0.0f, 1.0f);

    for (int i = 0; i < MAX_ACTORS; ++i) {
        const sf::Actor& actor = world.actors[i];
        if (actor.active == 0) {
            continue;
        }

        const sf::Vec2 p = sf::Lerp(actor.prevPos, actor.pos, a);
        const Rectangle body = WorldRectToScreen(cam, p, ACTOR_HALF_W * 2.0f, ACTOR_HALF_H * 2.0f);
        const Color color = ActorColor(i);

        // Simple placeholder body until the procedural stick figure lands (D3-D5).
        DrawRectangleRec(body, color);
        DrawRectangleLinesEx(body, std::max(1.0f, 1.5f * cam.zoom), Color{18, 20, 28, 255});

        // Facing eyes so direction is obvious.
        const float eyeOffsetX = static_cast<float>(actor.facing) * 5.0f;
        const sf::Vec2 eye = {p.x + eyeOffsetX, p.y + 10.0f};
        const Vector2 eyeScreen = cam.ToScreen(eye);
        DrawCircleV(eyeScreen, std::max(1.5f, 2.6f * cam.zoom), Color{20, 22, 30, 255});

        if (debugDraw) {
            DrawRectangleLinesEx(body, std::max(1.0f, 1.0f * cam.zoom), Color{120, 255, 150, 200});
            const Vector2 foot = cam.ToScreen({p.x, p.y - ACTOR_HALF_H});
            DrawCircleV(foot, std::max(1.5f, 2.0f * cam.zoom), Color{120, 255, 150, 200});
            const Vector2 velEnd = cam.ToScreen({p.x + actor.vel.x * 0.12f, p.y + actor.vel.y * 0.12f});
            const Vector2 center = cam.ToScreen(p);
            DrawLineEx(center, velEnd, 2.0f, Color{255, 230, 120, 220});
        }
    }
}

void DrawHud(const HudInfo& hud, const Camera& cam, float uiScale) {
    const float s = (uiScale > 0.1f) ? uiScale : 1.0f;
    char line1[160];
    char line2[200];
    char line3[200];

    std::snprintf(line1, sizeof(line1), "StickFight - D1 skeleton | FPS %d | tick %d", hud.fps, hud.tick);
    std::snprintf(line2, sizeof(line2),
                  "A/D move  W jump (hold = higher)  S down  E dash  Space ult  Shift dodge");
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    std::snprintf(line3, sizeof(line3), "R reset  F1 show/hide ImGui debug panel");
#else
    std::snprintf(line3, sizeof(line3), "R reset");
#endif

    const int fontSize = std::max(1, static_cast<int>(std::lround(18.0f * s)));
    const int lineH = static_cast<int>(std::lround(23.0f * s));
    int maxW = 0;
    maxW = std::max(maxW, MeasureText(line1, fontSize));
    maxW = std::max(maxW, MeasureText(line2, fontSize));
    maxW = std::max(maxW, MeasureText(line3, fontSize));

    const int x = static_cast<int>(std::lround(20.0f * s));
    const int y = static_cast<int>(std::lround(16.0f * s));
    const int pad = static_cast<int>(std::lround(12.0f * s));
    DrawRectangleRounded(Rectangle{static_cast<float>(x - pad), static_cast<float>(y - pad),
                                   static_cast<float>(maxW + pad * 2), static_cast<float>(lineH * 3 + pad * 2)},
                         0.12f, 6, Color{8, 10, 16, 190});

    DrawText(line1, x, y, fontSize, Color{236, 240, 250, 255});
    DrawText(line2, x, y + lineH, fontSize, Color{176, 186, 208, 255});
    DrawText(line3, x, y + lineH * 2, fontSize, Color{176, 186, 208, 255});

    // Bottom-right tiny marker so screenshots keep context.
    (void)cam;
}

} // namespace sf::front
