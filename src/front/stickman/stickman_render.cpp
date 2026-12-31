#include <algorithm>
#include <cmath>
#include <utility>

#include <raylib.h>

#include "front/shapes.h"
#include "front/stickman/stickman_render.h"
#include "front/weapon/weapon_render.h"
#include "sim/math.h"
#include "sim/stickman/stickman.h"

namespace sf::front {

namespace {

constexpr float kBodyThickness = 4.2f;
constexpr float kArmThickness = 3.4f;

Color LerpColor(Color from, Color to, float t) {
    const float k = Clamp(t, 0.0f, 1.0f);
    auto Mix = [k](unsigned char a, unsigned char b) -> unsigned char {
        const float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * k;
        return static_cast<unsigned char>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return {Mix(from.r, to.r), Mix(from.g, to.g), Mix(from.b, to.b), Mix(from.a, to.a)};
}

// Rounded-cap segment: the end caps blend into the line (no visible joint dots).
void DrawBone(const Camera& cam, Vec2 a, Vec2 b, float thickness, Color color) {
    const Vector2 sa = cam.ToScreen(a);
    const Vector2 sb = cam.ToScreen(b);
    DrawLineEx(sa, sb, thickness, color);
    const float r = thickness * 0.5f;
    DrawFilledCircle(sa, r, color);
    DrawFilledCircle(sb, r, color);
}

// Headgear overlay is drawn in screen pixels so in-match stickmen, menu previews
// and HUD busts all share the same lightweight vector primitives (no textures).
void DrawHeadgearWorld(const Camera& cam, const StickmanLook& look, Vec2 headCenter,
                       float headRadius, float facing) {
    DrawStickmanHeadgear(cam.ToScreen(headCenter), std::max(1.0f, headRadius * cam.zoom), facing,
                         look);
}

} // namespace

void DrawStickmanHeadgear(Vector2 c, float r, float facing, const StickmanLook& look) {
    if (look.headgear == StickHeadgear::None) {
        return;
    }
    r = std::max(1.5f, r);
    const float f = (facing >= 0.0f) ? 1.0f : -1.0f;
    const Color body = look.body;
    auto Thick = [r](float ratio) { return std::max(1.0f, r * ratio); };
    // Local coordinates: +X is forward (facing direction), +Y is screen-down.
    auto F = [&](float x, float y) -> Vector2 { return {c.x + f * x * r, c.y + y * r}; };
    // Screen/world coordinates independent of facing (for symmetric or backdrop shapes).
    auto P = [&](float x, float y) -> Vector2 { return {c.x + x * r, c.y + y * r}; };
    auto Tri = [](Vector2 a, Vector2 b, Vector2 d, Color color) {
        const float area = (b.x - a.x) * (d.y - a.y) - (b.y - a.y) * (d.x - a.x);
        if (area > 0.0f) {
            std::swap(b, d);
        }
        DrawTriangle(a, b, d, color);
    };

    switch (look.headgear) {
    case StickHeadgear::Goatee: {
        const Color beard{62, 38, 26, 255};
        const Color beardHi{96, 62, 42, 255};
        // Bold symmetric moustache arms meeting at the center below the nose.
        DrawLineEx(P(-0.56f, 0.30f), P(-0.04f, 0.44f), Thick(0.14f), beard);
        DrawLineEx(P(0.56f, 0.30f), P(0.04f, 0.44f), Thick(0.14f), beard);
        // Large centered chin tuft extending below the chin.
        const Vector2 tuftCenter = P(0.0f, 0.66f);
        Vector2 tuft[7] = {
            P(0.50f, 0.54f),  P(0.42f, 0.88f),  P(0.22f, 1.20f), P(0.0f, 1.58f),
            P(-0.22f, 1.20f), P(-0.42f, 0.88f), P(-0.50f, 0.54f),
        };
        for (int i = 0; i < 6; ++i) {
            Tri(tuftCenter, tuft[i], tuft[i + 1], beard);
        }
        DrawLineEx(P(0.0f, 0.76f), P(0.0f, 1.22f), Thick(0.07f), beardHi);
        break;
    }
    case StickHeadgear::SantaHat: {
        constexpr Color red{218, 48, 58, 255};
        constexpr Color white{250, 250, 250, 255};
        constexpr Color whiteShade{212, 220, 232, 255};
        // Cone base is wider than the head and sits low enough that the head
        // never pokes through the hat sides.
        const Vector2 a = P(-1.08f, -0.34f);
        const Vector2 b = P(1.08f, -0.34f);
        const Vector2 peak = P(0.0f, -1.52f);
        Tri(a, b, peak, red);
        // Fluffy brim covers the seam across the forehead, with rounded ends.
        const Vector2 brimL = P(-1.08f, -0.24f);
        const Vector2 brimR = P(1.08f, -0.24f);
        const float brimW = Thick(0.34f);
        DrawLineEx(brimL, brimR, brimW, white);
        DrawFilledCircle(brimL, brimW * 0.5f, white);
        DrawFilledCircle(brimR, brimW * 0.5f, white);
        // Centered pom-pom at the peak.
        const Vector2 pom = P(0.0f, -1.62f);
        DrawFilledCircle(pom, r * 0.28f, whiteShade);
        DrawFilledCircle(pom, r * 0.22f, white);
        break;
    }
    case StickHeadgear::MedievalHelmet: {
        constexpr Color steelDark{58, 66, 80, 255};
        constexpr Color steel{152, 164, 180, 255};
        constexpr Color steelHi{196, 206, 220, 255};
        constexpr Color visorPlate{82, 94, 110, 255};
        // Outer rim + steel dome (slightly wider than the head).
        DrawFilledCircle(c, r * 1.14f, steelDark);
        DrawFilledCircle(c, r * 1.05f, steel);
        DrawFilledCircle(P(0.0f, -0.52f), r * 0.20f, steelHi);
        // Rounded visor plate across the middle of the face.
        DrawRectangleRounded({c.x - r * 0.88f, c.y - r * 0.25f, r * 1.76f, r * 0.80f}, 0.30f, 6,
                             steelDark);
        DrawRectangleRounded({c.x - r * 0.84f, c.y - r * 0.20f, r * 1.68f, r * 0.70f}, 0.28f, 6,
                             visorPlate);
        // Three vertical rounded-rectangle cutouts in a horizontal row; their
        // fill is the character body color so the face color shows through.
        constexpr float kSlotPitch = 0.40f;
        constexpr float kSlotW = 0.24f;
        constexpr float kSlotH = 0.46f;
        constexpr float kRimPad = 0.07f;
        const float slotCenterY = c.y + r * 0.15f;
        for (int i = -1; i <= 1; ++i) {
            const float sx = c.x + static_cast<float>(i) * kSlotPitch * r;
            const float rimW = (kSlotW + kRimPad) * r;
            const float rimH = (kSlotH + kRimPad) * r;
            DrawRectangleRounded({sx - rimW * 0.5f, slotCenterY - rimH * 0.5f, rimW, rimH}, 1.0f,
                                 8, steelDark);
            const float sw = kSlotW * r;
            const float sh = kSlotH * r;
            DrawRectangleRounded({sx - sw * 0.5f, slotCenterY - sh * 0.5f, sw, sh}, 1.0f, 8, body);
        }
        break;
    }
    case StickHeadgear::Sunglasses: {
        constexpr Color frame{20, 22, 28, 255};
        constexpr Color glint{255, 255, 255, 170};
        constexpr float kLensW = 0.56f;
        constexpr float kLensH = 0.38f;
        constexpr float kLensX = 0.36f;
        constexpr float kLensY = -0.03f;
        // Symmetric temple arms on both sides.
        DrawLineEx(P(-0.60f, -0.06f), P(-0.84f, -0.04f), Thick(0.11f), frame);
        DrawLineEx(P(0.60f, -0.06f), P(0.84f, -0.04f), Thick(0.11f), frame);
        auto Lens = [&](float side) {
            const Vector2 p = P(side * kLensX, kLensY);
            DrawRectangleRounded({p.x - kLensW * r * 0.5f, p.y - kLensH * r * 0.5f, kLensW * r,
                                  kLensH * r},
                                 0.55f, 6, frame);
            DrawLineEx(P(side * (kLensX + 0.12f), kLensY - kLensH * 0.10f),
                       P(side * (kLensX + 0.04f), kLensY - kLensH * 0.30f), Thick(0.055f), glint);
        };
        Lens(-1.0f);
        Lens(1.0f);
        DrawLineEx(P(-0.08f, -0.05f), P(0.08f, -0.05f), Thick(0.10f), frame);
        break;
    }
    case StickHeadgear::SpikyHair: {
        constexpr Color hair{42, 44, 58, 255};
        constexpr Color hairHi{68, 72, 94, 255};
        // Five symmetric spikes around the upper arc.
        constexpr float kSpikeAngles[5] = {198.0f, 234.0f, 270.0f, 306.0f, 342.0f};
        constexpr float kHalfSpan = 0.19f;
        for (float deg : kSpikeAngles) {
            const float a = deg * DEG2RAD;
            const Vector2 baseL = P(std::cos(a - kHalfSpan) * 0.88f, std::sin(a - kHalfSpan) * 0.88f);
            const Vector2 baseR = P(std::cos(a + kHalfSpan) * 0.88f, std::sin(a + kHalfSpan) * 0.88f);
            const Vector2 tip = P(std::cos(a) * 1.62f, std::sin(a) * 1.62f);
            Tri(baseL, baseR, tip, hair);
        }
        // Hair cap covers the top/back of the head and hides the spike roots.
        constexpr int kArcSegments = 8;
        constexpr float kStartDeg = 180.0f;
        constexpr float kEndDeg = 360.0f;
        Vector2 cap[kArcSegments + 2];
        cap[0] = P(0.0f, -0.12f);
        for (int i = 0; i <= kArcSegments; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kArcSegments);
            const float a = (kStartDeg + (kEndDeg - kStartDeg) * t) * DEG2RAD;
            cap[i + 1] = P(std::cos(a) * 0.99f, std::sin(a) * 0.99f);
        }
        DrawTriangleFan(cap, kArcSegments + 2, hair);
        DrawLineEx(P(-0.32f, -0.64f), P(-0.14f, -0.86f), Thick(0.08f), hairHi);
        DrawLineEx(P(0.32f, -0.64f), P(0.14f, -0.86f), Thick(0.08f), hairHi);
        break;
    }
    case StickHeadgear::PumpkinHead: {
        constexpr Color rindDark{154, 74, 16, 255};
        constexpr Color rind{238, 132, 32, 255};
        constexpr Color stem{72, 104, 44, 255};
        // Squat pumpkin shell wider than the head, with symmetric ridges.
        DrawEllipse(static_cast<int>(std::lround(c.x)), static_cast<int>(std::lround(c.y)),
                    r * 1.18f, r * 1.06f, rindDark);
        DrawEllipse(static_cast<int>(std::lround(c.x)), static_cast<int>(std::lround(c.y)),
                    r * 1.10f, r * 0.98f, rind);
        DrawLineEx(P(-0.42f, -0.78f), P(-0.42f, 0.78f), Thick(0.065f), rindDark);
        DrawLineEx(P(0.42f, -0.78f), P(0.42f, 0.78f), Thick(0.065f), rindDark);
        DrawLineEx(P(0.0f, -1.00f), P(0.0f, -1.34f), Thick(0.14f), stem);
        // Evil eye cutouts: dark rim plus body-color opening.
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            Tri(P(side * 0.80f, -0.40f), P(side * 0.14f, -0.12f), P(side * 0.32f, 0.24f),
                rindDark);
            Tri(P(side * 0.72f, -0.34f), P(side * 0.18f, -0.10f), P(side * 0.30f, 0.18f),
                body);
        }
        break;
    }
    case StickHeadgear::SoldierHelmet: {
        constexpr Color oliveDark{58, 72, 46, 255};
        constexpr Color olive{96, 116, 74, 255};
        // Steel pot dome covers the top half of the head; brim sits below it.
        DrawCircleSector(c, r * 1.14f, 180.0f, 360.0f, 20, oliveDark);
        DrawCircleSector(c, r * 1.06f, 180.0f, 360.0f, 20, olive);
        const Vector2 brimL = P(-1.14f, 0.02f);
        const Vector2 brimR = P(1.14f, 0.02f);
        const float brimW = Thick(0.22f);
        DrawLineEx(brimL, brimR, brimW, oliveDark);
        DrawFilledCircle(brimL, brimW * 0.5f, oliveDark);
        DrawFilledCircle(brimR, brimW * 0.5f, oliveDark);
        DrawLineEx(P(-0.86f, -0.62f), P(0.86f, -0.62f), Thick(0.055f), oliveDark);
        break;
    }
    case StickHeadgear::GoddessCrown: {
        constexpr Color gold{244, 198, 76, 255};
        constexpr Color goldHi{255, 232, 146, 255};
        constexpr Color goldDark{174, 122, 34, 255};
        constexpr Color gem{186, 240, 255, 255};
        constexpr Color feather{242, 238, 220, 255};
        constexpr Color featherShade{214, 206, 180, 255};
        // Gold circlet with a centered tiara peak and gem.
        DrawLineEx(P(-0.92f, -0.24f), P(0.92f, -0.24f), Thick(0.16f), goldDark);
        DrawLineEx(P(-0.84f, -0.26f), P(0.84f, -0.26f), Thick(0.095f), gold);
        Tri(P(-0.24f, -0.32f), P(0.24f, -0.32f), P(0.0f, -0.94f), gold);
        DrawFilledCircle(P(0.0f, -0.44f), r * 0.105f, gem);
        // One upright elegant feather on each side (two triangles + quill each).
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            const Vector2 baseIn = P(side * 0.62f, -0.20f);
            const Vector2 baseOut = P(side * 0.86f, -0.22f);
            const Vector2 midOut = P(side * 1.02f, -0.78f);
            const Vector2 tip = P(side * 0.98f, -1.50f);
            Tri(baseIn, baseOut, midOut, featherShade);
            Tri(baseIn, midOut, tip, feather);
            DrawLineEx(P(side * 0.76f, -0.26f), P(side * 0.96f, -1.42f), Thick(0.04f), gold);
            DrawFilledCircle(P(side * 0.74f, -0.22f), r * 0.075f, goldHi);
        }
        break;
    }
    case StickHeadgear::CowboyHat: {
        constexpr Color straw{156, 108, 62, 255};
        constexpr Color strawDark{98, 62, 34, 255};
        // Wide rounded brim.
        const Vector2 brimL = P(-1.34f, -0.22f);
        const Vector2 brimR = P(1.34f, -0.22f);
        const float brimW = Thick(0.20f);
        DrawLineEx(brimL, brimR, brimW, strawDark);
        DrawFilledCircle(brimL, brimW * 0.5f, strawDark);
        DrawFilledCircle(brimR, brimW * 0.5f, strawDark);
        // Crown wide enough to cover the head, with a band and top crease.
        DrawRectangleRounded({c.x - r * 0.95f, c.y - r * 1.22f, r * 1.90f, r * 0.98f}, 0.42f, 10,
                             straw);
        DrawLineEx(P(-0.95f, -0.38f), P(0.95f, -0.38f), Thick(0.16f), strawDark);
        DrawEllipse(static_cast<int>(std::lround(c.x)),
                    static_cast<int>(std::lround(c.y - r * 1.06f)), r * 0.26f, r * 0.09f,
                    strawDark);
        break;
    }
    case StickHeadgear::AstronautHelmet: {
        constexpr Color shellShade{164, 178, 196, 255};
        constexpr Color shell{238, 244, 250, 255};
        constexpr Color visor{16, 22, 32, 255};
        constexpr Color glint{220, 238, 255, 170};
        // White frame ring around black glossy visor.
        DrawFilledCircle(c, r * 1.26f, shellShade);
        DrawFilledCircle(c, r * 1.20f, shell);
        DrawFilledCircle(P(0.0f, 0.04f), r * 0.90f, visor);
        DrawLineEx(P(-0.60f, -0.30f), P(-0.34f, -0.56f), Thick(0.11f), glint);
        DrawLineEx(P(0.60f, -0.30f), P(0.34f, -0.56f), Thick(0.11f), glint);
        break;
    }
    case StickHeadgear::Clown: {
        constexpr Color hair{238, 92, 42, 255};
        constexpr Color nose{222, 44, 48, 255};
        constexpr Color noseHi{255, 132, 120, 255};
        // Symmetric puffs of clown hair framing the top and sides.
        const Vector2 puffs[7] = {
            P(0.0f, -1.04f),  P(-0.62f, -0.86f), P(0.62f, -0.86f), P(-1.06f, -0.44f),
            P(1.06f, -0.44f), P(-1.10f, 0.04f),  P(1.10f, 0.04f),
        };
        for (const Vector2& p : puffs) {
            DrawFilledCircle(p, r * 0.36f, hair);
        }
        DrawFilledCircle(P(0.0f, 0.14f), r * 0.28f, nose);
        DrawFilledCircle(P(0.0f, 0.14f), r * 0.11f, noseHi);
        break;
    }
    case StickHeadgear::ThiefMask: {
        constexpr Color cloth{26, 30, 42, 255};
        constexpr Color clothHi{44, 50, 66, 255};
        // Upper-face cloth cowl with an eye band and symmetric side ties.
        DrawCircleSector(c, r * 1.04f, 180.0f, 360.0f, 20, cloth);
        DrawRectangleRounded({c.x - r * 1.04f, c.y - r * 0.06f, r * 2.08f, r * 0.58f}, 0.35f, 8,
                             cloth);
        Tri(P(-0.92f, -0.10f), P(-0.98f, 0.22f), P(-1.38f, 0.02f), cloth);
        Tri(P(0.92f, -0.10f), P(0.98f, 0.22f), P(1.38f, 0.02f), cloth);
        DrawLineEx(P(-0.82f, -0.60f), P(0.82f, -0.60f), Thick(0.05f), clothHi);
        // Evil eye cutouts reveal the character color.
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            Tri(P(side * 0.68f, -0.16f), P(side * 0.18f, -0.02f), P(side * 0.24f, 0.18f), body);
        }
        break;
    }
    case StickHeadgear::SpiderMan: {
        constexpr Color redDark{124, 20, 28, 255};
        constexpr Color red{208, 36, 44, 255};
        constexpr Color web{86, 14, 22, 255};
        constexpr Color eyeRim{18, 16, 20, 255};
        constexpr Color eyeWhite{244, 248, 252, 255};
        DrawFilledCircle(c, r * 1.05f, redDark);
        DrawFilledCircle(c, r * 1.00f, red);
        // Sparse symmetric web grid (4 lines) keeps the mask readable at icon size.
        DrawLineEx(P(0.0f, -0.98f), P(0.0f, 0.94f), Thick(0.045f), web);
        DrawLineEx(P(-0.84f, -0.52f), P(0.84f, -0.52f), Thick(0.045f), web);
        DrawLineEx(P(-0.98f, -0.03f), P(0.98f, -0.03f), Thick(0.045f), web);
        DrawLineEx(P(-0.86f, 0.48f), P(0.86f, 0.48f), Thick(0.045f), web);
        // Angular black-rimmed white lenses.
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            Tri(P(side * 0.76f, -0.34f), P(side * 0.20f, -0.14f), P(side * 0.34f, 0.20f),
                eyeRim);
            Tri(P(side * 0.64f, -0.27f), P(side * 0.29f, -0.12f), P(side * 0.38f, 0.09f),
                eyeWhite);
        }
        break;
    }
    case StickHeadgear::IronMan: {
        constexpr Color redDark{116, 16, 22, 255};
        constexpr Color red{196, 32, 38, 255};
        constexpr Color goldDark{156, 104, 24, 255};
        constexpr Color gold{238, 184, 52, 255};
        constexpr Color goldHi{255, 220, 126, 255};
        constexpr Color eyeGlow{222, 246, 255, 255};
        DrawFilledCircle(c, r * 1.07f, redDark);
        DrawFilledCircle(c, r * 1.02f, red);
        DrawRectangleRounded({c.x - r * 0.74f, c.y - r * 0.50f, r * 1.48f, r * 1.42f}, 0.32f,
                             8, goldDark);
        DrawRectangleRounded({c.x - r * 0.70f, c.y - r * 0.46f, r * 1.40f, r * 1.34f}, 0.30f,
                             8, gold);
        DrawLineEx(P(-0.40f, -0.34f), P(0.40f, -0.34f), Thick(0.06f), goldHi);
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            DrawLineEx(P(side * 0.54f, -0.16f), P(side * 0.20f, -0.08f), Thick(0.11f),
                       eyeGlow);
            DrawLineEx(P(side * 0.46f, 0.12f), P(side * 0.36f, 0.58f), Thick(0.045f), goldDark);
        }
        DrawLineEx(P(-0.30f, 0.46f), P(0.30f, 0.46f), Thick(0.075f), goldDark);
        break;
    }
    case StickHeadgear::CaptainAmerica: {
        constexpr Color blueDark{24, 50, 112, 255};
        constexpr Color blue{38, 78, 164, 255};
        constexpr Color white{244, 248, 252, 255};
        DrawCircleSector(c, r * 1.06f, 180.0f, 360.0f, 20, blueDark);
        DrawCircleSector(c, r * 1.00f, 180.0f, 360.0f, 20, blue);
        DrawRectangleRounded({c.x - r * 1.04f, c.y - r * 0.08f, r * 2.08f, r * 0.50f}, 0.35f,
                             8, blue);
        // Small white temple wings.
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            Tri(P(side * 0.88f, -0.26f), P(side * 1.34f, -0.62f), P(side * 1.04f, -0.18f),
                white);
            Tri(P(side * 0.94f, -0.16f), P(side * 1.36f, -0.34f), P(side * 1.02f, -0.02f),
                white);
            Tri(P(side * 0.62f, -0.06f), P(side * 0.20f, 0.00f), P(side * 0.34f, 0.20f), white);
        }
        // Forehead "A".
        DrawLineEx(P(0.0f, -0.86f), P(-0.22f, -0.40f), Thick(0.095f), white);
        DrawLineEx(P(0.0f, -0.86f), P(0.22f, -0.40f), Thick(0.095f), white);
        DrawLineEx(P(-0.15f, -0.57f), P(0.15f, -0.57f), Thick(0.085f), white);
        break;
    }
    case StickHeadgear::Batman: {
        constexpr Color cowl{30, 34, 46, 255};
        constexpr Color cowlHi{52, 58, 76, 255};
        constexpr Color white{238, 242, 248, 255};
        // Tall symmetric bat ears behind the cowl dome.
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            Tri(P(side * 0.76f, -0.66f), P(side * 0.28f, -0.92f), P(side * 0.70f, -1.68f),
                cowl);
        }
        DrawFilledCircle(c, r * 1.06f, cowl);
        DrawLineEx(P(-0.50f, -0.62f), P(0.50f, -0.62f), Thick(0.055f), cowlHi);
        // Exposed mouth/chin opening and narrow white eye slits.
        DrawEllipse(static_cast<int>(std::lround(c.x)),
                    static_cast<int>(std::lround(c.y + r * 0.56f)), r * 0.55f, r * 0.40f, body);
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            DrawLineEx(P(side * 0.58f, -0.10f), P(side * 0.22f, -0.02f), Thick(0.115f), white);
        }
        break;
    }
    case StickHeadgear::Catwoman: {
        constexpr Color cowl{36, 28, 48, 255};
        constexpr Color cowlHi{64, 50, 84, 255};
        constexpr Color earInner{150, 64, 110, 255};
        constexpr Color eye{232, 242, 255, 255};
        // Pointed cat ears with magenta inner accents.
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            Tri(P(side * 0.86f, -0.62f), P(side * 0.34f, -0.94f), P(side * 0.86f, -1.62f),
                cowl);
            Tri(P(side * 0.80f, -0.72f), P(side * 0.48f, -0.92f), P(side * 0.80f, -1.38f),
                earInner);
        }
        DrawFilledCircle(c, r * 1.05f, cowl);
        DrawLineEx(P(-0.48f, -0.58f), P(0.48f, -0.58f), Thick(0.05f), cowlHi);
        // Exposed lower face and upturned feline eye slits.
        DrawEllipse(static_cast<int>(std::lround(c.x)),
                    static_cast<int>(std::lround(c.y + r * 0.60f)), r * 0.52f, r * 0.36f, body);
        for (int s = -1; s <= 1; s += 2) {
            const float side = static_cast<float>(s);
            DrawLineEx(P(side * 0.24f, 0.00f), P(side * 0.62f, -0.18f), Thick(0.115f), eye);
        }
        break;
    }
    case StickHeadgear::Band: {
        const float rBand = r * 1.02f;
        const float y = c.y + r * 0.25f;
        const Color accent = look.accent;
        DrawLineEx({c.x - rBand, y}, {c.x + rBand, y}, Thick(0.225f), accent);
        // Small tails behind the head, opposite to facing.
        const Vector2 knot{c.x - f * rBand, y};
        const Vector2 tailA{c.x - f * (rBand + r * 0.44f), y + r * 0.25f};
        const Vector2 tailB{c.x - f * (rBand + r * 0.52f), y - r * 0.20f};
        DrawLineEx(knot, tailA, Thick(0.19f), accent);
        DrawLineEx(knot, tailB, Thick(0.19f), accent);
        break;
    }
    case StickHeadgear::None:
    default:
        break;
    }
}

StickmanLook DefaultStickmanLook(int actorIndex) {
    StickmanLook look{};
    switch (actorIndex) {
    case 0:
        look.body = {255, 150, 60, 255}; // player - vivid orange
        break;
    case 1:
        look.body = {232, 92, 108, 255}; // vivid red
        break;
    case 2:
        look.body = {86, 142, 240, 255}; // vivid blue
        break;
    default:
        look.body = {86, 196, 112, 255}; // vivid green
        break;
    }
    look.accent = {255, 255, 255, 255};
    look.headgear = StickHeadgear::None;
    return look;
}

// D11 阵营/玩家配色：
// - 人机 1v3：用户固定蓝色，敌人固定红色；
// - 正常多人：按角色槽位使用蓝/橙/绿/紫区分（占位，后续由选人/用户配置接管）。
StickmanLook MatchStickmanLook(const World& world, int actorIndex) {
    StickmanLook look = DefaultStickmanLook(actorIndex);
    if (world.match.mode == MATCH_BOT_1V3) {
        if (world.match.actorTeam[actorIndex] == 0) {
            look.body = {64, 132, 240, 255}; // user blue
        } else {
            look.body = {228, 72, 86, 255}; // enemy red
        }
    } else {
        constexpr Color kPlayerPalette[MAX_ACTORS] = {
            {64, 132, 240, 255},  // P1 blue
            {255, 150, 60, 255},  // P2 orange
            {86, 196, 112, 255},  // P3 green
            {174, 112, 232, 255}, // P4 purple
        };
        look.body = kPlayerPalette[actorIndex & (MAX_ACTORS - 1)];
    }
    return look;
}

void SolveInterpolatedStickSkeleton(const World& world, const Actor& actor, float alpha,
                                    StickSkeleton& out) {
    out = StickSkeleton{};
    if (actor.active == 0) {
        return;
    }
    const float a = Clamp(alpha, 0.0f, 1.0f);
    if (actor.dead != 0) {
        SolveRagdollSkeleton(actor.ragdoll, a, out);
        return;
    }
    const Tuning& t = world.tune;
    const StickPose& pose = actor.pose;
    const Vec2 hipPos = Lerp(pose.prevHip, pose.hip, a);
    const Vec2 footL = Lerp(pose.prevFootL, pose.footL, a);
    const Vec2 footR = Lerp(pose.prevFootR, pose.footR, a);
    const float lean = pose.prevTorsoLean + (pose.torsoLean - pose.prevTorsoLean) * a;
    const float bodyAngle = pose.prevBodyAngle + WrapAngle(pose.bodyAngle - pose.prevBodyAngle) * a;

    StickPose view = pose;
    view.hip = hipPos;
    view.footL = footL;
    view.footR = footR;
    view.torsoLean = lean;
    view.bodyAngle = bodyAngle;
    for (int s = 0; s < 2; ++s) {
        view.armUpperAngle[s] = WrapAngle(
            pose.prevArmUpperAngle[s] + WrapAngle(pose.armUpperAngle[s] - pose.prevArmUpperAngle[s]) * a);
        view.armForeAngle[s] = WrapAngle(
            pose.prevArmForeAngle[s] + WrapAngle(pose.armForeAngle[s] - pose.prevArmForeAngle[s]) * a);
    }
    SolveStickSkeleton(t, view, out);
}

void DrawStickmanWithLook(const World& world, const Actor& actor, float alpha, const Camera& cam,
                          StickmanLook look) {
    if (actor.active == 0) {
        return;
    }

    const Tuning& t = world.tune;

    // Render interpolation between the previous and current simulation tick.
    const float a = Clamp(alpha, 0.0f, 1.0f);
    const float facing = (actor.facing >= 0) ? 1.0f : -1.0f;

    // D7 死亡：人物本体快速渐变为白；骨架改由布娃娃插值驱动。
    float deathFade = 0.0f;
    if (actor.dead != 0) {
        const float sinceDeath =
            static_cast<float>(world.tick - actor.deathTick - 1) + a;
        const float fadeT = Clamp(sinceDeath / static_cast<float>(DEATH_FADE_TICKS), 0.0f, 1.0f);
        const float ease = 1.0f - (1.0f - fadeT) * (1.0f - fadeT);
        constexpr Color kDeadWhite{255, 255, 255, 255};
        look.body = LerpColor(look.body, kDeadWhite, ease);
        look.accent = LerpColor(look.accent, kDeadWhite, ease);
        deathFade = ease;
    }

    StickSkeleton skel{};
    SolveInterpolatedStickSkeleton(world, actor, a, skel);

    const float bodyW = std::max(2.0f, kBodyThickness * cam.zoom);
    const float armW = std::max(1.6f, kArmThickness * cam.zoom);
    const float headScreenR = std::max(2.0f, t.headRadius * cam.zoom);

    auto DrawBodyBones = [&](float bodyThickness, float armThickness, Color color) {
        // 线段与关节点分离绘制：每个关节点只画一次圆帽，避免相邻骨骼端点重复叠画。
        auto Line = [&](Vec2 a, Vec2 b, float thickness) {
            DrawLineEx(cam.ToScreen(a), cam.ToScreen(b), thickness, color);
        };
        auto Joint = [&](Vec2 p, float thickness) {
            DrawFilledCircle(cam.ToScreen(p), thickness * 0.5f, color);
        };
        // Legs: outward thighs + vertical-ish shins from symmetric IK.
        // 布娃娃断腿后 hipL/hipR 指向随断腿飞出的根部节点，画成与躯干分离的整条腿。
        Line(skel.hipL, skel.kneeL, bodyThickness);
        Line(skel.kneeL, skel.footL, bodyThickness);
        Line(skel.hipR, skel.kneeR, bodyThickness);
        Line(skel.kneeR, skel.footR, bodyThickness);

        // Torso.
        Line(skel.hip, skel.neck, bodyThickness);

        // Arms: double-pendulum upper arm + forearm segments attached to the torso shoulder.
        Line(skel.shoulderL, skel.elbowL, armThickness);
        Line(skel.elbowL, skel.handL, armThickness);
        Line(skel.shoulderR, skel.elbowR, armThickness);
        Line(skel.elbowR, skel.handR, armThickness);

        Joint(skel.footL, bodyThickness);
        Joint(skel.kneeL, bodyThickness);
        Joint(skel.footR, bodyThickness);
        Joint(skel.kneeR, bodyThickness);
        Joint(skel.hip, bodyThickness);
        Joint(skel.neck, bodyThickness);
        Joint(skel.shoulder, armThickness);
        Joint(skel.elbowL, armThickness);
        Joint(skel.handL, armThickness);
        Joint(skel.elbowR, armThickness);
        Joint(skel.handR, armThickness);
    };

    // 浅蓝背景上的白色尸体对比度很低：只在死亡渐白时加一圈淡灰蓝描边，
    // 让瘫倒的白色人物仍然清晰可见（不改变任何模拟状态）。
    if (actor.dead != 0 && deathFade > 0.0f) {
        const Color outline{112, 132, 158,
                            static_cast<unsigned char>(Clamp(160.0f * deathFade, 0.0f, 255.0f))};
        DrawBodyBones(bodyW + 2.2f * cam.zoom, armW + 1.8f * cam.zoom, outline);
        DrawFilledCircle(cam.ToScreen(skel.head), headScreenR + 1.1f * cam.zoom, outline);
    }

    DrawBodyBones(bodyW, armW, look.body);

    // 武器 secondary pendulum (attached to the holding hand).
    DrawWeapon(world, actor, skel, a, cam, look.body);

    // Head (no eyes).
    DrawFilledCircle(cam.ToScreen(skel.head), headScreenR, look.body);

    DrawHeadgearWorld(cam, look, skel.head, t.headRadius, facing);
}

void DrawStickman(const World& world, const Actor& actor, int actorIndex, float alpha,
                  const Camera& cam) {
    if (actor.active == 0) {
        return;
    }
    DrawStickmanWithLook(world, actor, alpha, cam, MatchStickmanLook(world, actorIndex));
}

} // namespace sf::front
