#include "front/release/release_app.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>
#include <raylib.h>

#include "front/camera.h"
#include "front/hit_effect/hit_effect.h"
#include "front/input.h"
#include "front/release/customize_ui.h"
#include "front/render.h"
#include "front/shapes.h"
#include "front/stickman/stickman_render.h"
#include "sim/math.h"
#include "sim/sim.h"
#include "sim/skill/skill.h"
#include "sim/types.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/weapon/weapons.h"
#include "sim/world.h"

namespace sf::front {
namespace release_detail {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr double kTickDt = 1.0 / static_cast<double>(TICK_RATE);
constexpr int kCountdownTicks = 3 * TICK_RATE;
constexpr int kRoundOverTicks = 3 * TICK_RATE;
constexpr int kMaxNameChars = 12;

constexpr int kColorCount = release_ui::kColorCount;
using release_ui::ColorChoice;
using release_ui::PlayerColor;
using release_ui::PlayerColorChoice;

struct ReleaseSettings {
    std::string name = "Player";
    int colorIndex = 0;
    std::string weaponId = "katana";
};

struct ReleaseSessionStats {
    int playerKills = 0;
    int botKills = 0;
    int playerWins = 0;
    int botWins = 0;
};

enum class ReleasePhase : uint8_t {
    Menu,
    Countdown,
    Playing,
    RoundOver,
};

constexpr Color kUiTextPrimary{32, 48, 72, 255};
constexpr Color kUiTextSecondary{84, 104, 134, 255};
constexpr Color kPanelFill{248, 252, 255, 226};
constexpr Color kPanelBorder{160, 196, 234, 255};
constexpr Color kAccentBlue{64, 132, 240, 255};
constexpr Color kAccentBlueHover{92, 158, 255, 255};
constexpr Color kButtonText{255, 255, 255, 255};
constexpr Color kEnemyRed{228, 72, 86, 255};
constexpr Color kGold{255, 205, 72, 255};
constexpr Color kHudPanel{18, 30, 50, 214};
constexpr Color kHudBorder{130, 176, 232, 232};
constexpr Color kHudText{242, 248, 255, 255};

fs::path PathFromUtf8(const std::string& s) {
    const std::u8string u8(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u8);
}

std::string Utf8FromPath(const fs::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string SanitizeName(const std::string& raw) {
    std::string out;
    for (unsigned char ch : raw) {
        if (ch >= 32 && ch <= 126 && out.size() < static_cast<size_t>(kMaxNameChars)) {
            out.push_back(static_cast<char>(ch));
        }
    }
    if (out.empty()) {
        out = "Player";
    }
    return out;
}

bool LoadReleaseSettings(const std::string& path, ReleaseSettings& out) {
    try {
        const fs::path p = PathFromUtf8(path);
        std::error_code ec;
        if (!fs::exists(p, ec) || ec) {
            return false;
        }
        std::ifstream file(p);
        if (!file) {
            return false;
        }
        Json j = Json::parse(file);
        if (!j.is_object()) {
            return false;
        }
        if (j.contains("name") && j["name"].is_string()) {
            out.name = SanitizeName(j["name"].get<std::string>());
        }
        if (j.contains("colorIndex") && j["colorIndex"].is_number_integer()) {
            out.colorIndex = std::clamp(j["colorIndex"].get<int>(), 0, kColorCount - 1);
        }
        if (j.contains("weaponId") && j["weaponId"].is_string()) {
            out.weaponId = j["weaponId"].get<std::string>();
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool SaveReleaseSettings(const std::string& path, const ReleaseSettings& settings) {
    try {
        const fs::path p = PathFromUtf8(path);
        if (p.has_parent_path()) {
            std::error_code ec;
            fs::create_directories(p.parent_path(), ec);
        }
        Json j;
        j["name"] = settings.name;
        j["colorIndex"] = settings.colorIndex;
        j["weaponId"] = settings.weaponId;
        std::ofstream file(p, std::ios::trunc);
        if (!file) {
            return false;
        }
        file << j.dump(2) << '\n';
        return file.good();
    } catch (...) {
        return false;
    }
}

void AppendCodepoint(std::string& s, int cp) {
    if (cp < 32) {
        return;
    }
    if (cp <= 126) {
        if (s.size() < static_cast<size_t>(kMaxNameChars)) {
            s.push_back(static_cast<char>(cp));
        }
        return;
    }
    // 名称输入保留可打印 UTF-8；当前默认字体只显示 ASCII，因此不接收非 ASCII 字符。
    (void)cp;
}

void PopUtf8Codepoint(std::string& s) {
    if (s.empty()) {
        return;
    }
    size_t i = s.size();
    while (i > 0 && (static_cast<unsigned char>(s[i - 1]) & 0xC0u) == 0x80u) {
        --i;
    }
    if (i > 0) {
        --i;
    }
    s.erase(i);
}

struct ReleaseMapPool {
    std::vector<std::string> all;
    std::vector<std::string> queue;
    uint32_t rng = 0x9E3779B9u;

    uint32_t NextRandom32() {
        uint32_t x = rng;
        if (x == 0u) {
            x = 0x9E3779B9u;
        }
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rng = x;
        return x;
    }

    void Discover(const std::string& root) {
        all.clear();
        queue.clear();
        const fs::path dir = PathFromUtf8(root + "assets/maps");
        std::error_code ec;
        if (!fs::is_directory(dir, ec) || ec) {
            return;
        }
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path& p = it->path();
            if (!fs::is_regular_file(p, ec) || ec) {
                continue;
            }
            std::string ext = p.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext != ".tmj" && ext != ".json") {
                continue;
            }
            all.push_back(Utf8FromPath(p));
        }
        std::sort(all.begin(), all.end());
    }

    void ResetQueue() { queue.clear(); }

    void Refill() {
        queue = all;
        for (size_t i = queue.size(); i > 1; --i) {
            const size_t j = static_cast<size_t>(NextRandom32() % static_cast<uint32_t>(i));
            std::swap(queue[i - 1], queue[j]);
        }
    }

    std::string TakeNext() {
        if (all.empty()) {
            return {};
        }
        if (queue.empty()) {
            Refill();
        }
        const std::string path = queue.back();
        queue.pop_back();
        return path;
    }
};

void BuildBlurredBackground(RenderTexture2D& rt, World& bgWorld, const Tuning& tune,
                            const std::string& mapPath) {
    constexpr int kBgW = 160;
    constexpr int kBgH = 100;
    rt = LoadRenderTexture(kBgW, kBgH);
    if (rt.id == 0) {
        return;
    }
    bgWorld = World{};
    WorldInit(bgWorld, 1u, tune, mapPath.empty() ? nullptr : mapPath.c_str(), nullptr);
    for (int i = 0; i < MAX_ACTORS; ++i) {
        bgWorld.actors[i] = Actor{};
        bgWorld.match.actorActive[i] = 0;
    }
    Camera cam{};
    cam.screenW = kBgW;
    cam.screenH = kBgH;
    cam.FitWorld(static_cast<float>(std::max(bgWorld.map.width, 1) * TILE_SIZE),
                 static_cast<float>(std::max(bgWorld.map.height, 1) * TILE_SIZE), 0.98f);
    BeginTextureMode(rt);
    ClearBackground(Color{228, 239, 250, 255});
    DrawWorld(bgWorld, 1.0f, cam);
    EndTextureMode();
    SetTextureFilter(rt.texture, TEXTURE_FILTER_BILINEAR);
}

void ApplyWeaponDef(World& world, Actor& actor, const WeaponDef& def, bool resetPose) {
    const bool changed = actor.weaponKind != def.kind;
    if (changed) {
        actor.weaponContactMask = 0;
        actor.weaponHitMask = 0;
        for (int i = 0; i < MAX_ACTORS; ++i) {
            actor.weaponContacts[i] = WeaponContact{};
        }
    }
    actor.weaponKind = def.kind;
    actor.weaponTuning = def.pendulum;
    actor.weaponDmg = def.dmg;
    actor.weaponSkills = def.weaponSkills;
    if (changed || resetPose) {
        ResetActorSkillState(actor);
        if (resetPose) {
            InitWeaponPose(world, actor);
        }
    }
}

void InitPreviewWorld(World& previewWorld, const Tuning& tune, const WeaponDef* def) {
    MatchSetup setup{};
    setup.mode = MATCH_BOT_1V3;
    setup.playerCount = 4;
    setup.botCount = 1;
    setup.freeForAll = 1;
    WorldInit(previewWorld, 1u, tune, nullptr, &setup);
    for (int i = 1; i < MAX_ACTORS; ++i) {
        previewWorld.actors[i] = Actor{};
        previewWorld.match.actorActive[i] = 0;
    }
    previewWorld.match.actorActive[0] = 1;
    previewWorld.actors[0].active = 1;
    previewWorld.actors[0].facing = 1;
    if (def != nullptr) {
        ApplyWeaponDef(previewWorld, previewWorld.actors[0], *def, true);
    }
    InputCmd zeros[MAX_ACTORS] = {};
    for (int i = 0; i < 90; ++i) {
        previewWorld.tune = tune;
        SimStep(previewWorld, zeros);
    }
}

Rectangle Px(float x, float y, float w, float h, float s) {
    return {x * s, y * s, w * s, h * s};
}

Rectangle Px(Rectangle r, float s) {
    return {r.x * s, r.y * s, r.width * s, r.height * s};
}

bool PointInRect(Vector2 p, Rectangle r) {
    return p.x >= r.x && p.x <= r.x + r.width && p.y >= r.y && p.y <= r.y + r.height;
}

void DrawTextLeft(const char* text, float x, float y, float fontSize, Color color, float s) {
    const int fs = std::max(1, static_cast<int>(std::lround(fontSize * s)));
    DrawText(text, static_cast<int>(std::lround(x * s)), static_cast<int>(std::lround(y * s)), fs,
             color);
}

void DrawTextCentered(const char* text, float cx, float y, float fontSize, Color color, float s) {
    const int fs = std::max(1, static_cast<int>(std::lround(fontSize * s)));
    const int w = MeasureText(text, fs);
    DrawText(text, static_cast<int>(std::lround(cx * s)) - w / 2,
             static_cast<int>(std::lround(y * s)), fs, color);
}

void DrawGlassPanel(Rectangle logical, float s, Color fill, Color border, float roundness,
                    float lineThick) {
    const Rectangle r = Px(logical, s);
    DrawRectangleRounded(r, roundness, 12, fill);
    DrawRectangleRoundedLinesEx(r, roundness, 12, std::max(1.0f, lineThick * s), border);
}

void DrawButton(Rectangle logical, const char* label, bool hover, bool primary, bool disabled,
                float s, float fontSize = 16.0f) {
    const Rectangle r = Px(logical, s);
    Color fill = kPanelFill;
    Color border = kPanelBorder;
    Color text = kUiTextPrimary;
    if (disabled) {
        fill = hover ? Color{214, 224, 238, 235} : Color{204, 214, 230, 230};
        border = Color{176, 190, 210, 255};
        text = Color{108, 124, 148, 255};
    } else if (primary) {
        fill = hover ? kAccentBlueHover : kAccentBlue;
        border = Color{44, 102, 198, 255};
        text = kButtonText;
    } else {
        fill = hover ? Color{224, 238, 255, 248} : kPanelFill;
        border = hover ? Color{110, 158, 228, 255} : kPanelBorder;
        text = kUiTextPrimary;
    }
    DrawRectangleRounded(r, 0.22f, 12, fill);
    DrawRectangleRoundedLinesEx(r, 0.22f, 12, std::max(1.0f, 1.5f * s), border);
    const int fs = std::max(1, static_cast<int>(std::lround(fontSize * s)));
    const int tw = MeasureText(label, fs);
    DrawText(label, static_cast<int>(std::lround(r.x + r.width * 0.5f - static_cast<float>(tw) * 0.5f)),
             static_cast<int>(std::lround(r.y + r.height * 0.5f - static_cast<float>(fs) * 0.52f)), fs,
             text);
}

struct ReleaseMenuLayout {
    float lw = 1280.0f;
    float lh = 800.0f;
    Rectangle leftCard{};
    Rectangle rightCard{};
    Rectangle nameBox{};
    Rectangle preview{};
    float colorLabelY = 0.0f;
    Rectangle colors[kColorCount]{};
    float weaponLabelY = 0.0f;
    Rectangle weaponButton{};
    Rectangle weaponPopup{};
    Rectangle botButtons[3]{};
    Rectangle createLan{};
    Rectangle joinLan{};
};

ReleaseMenuLayout ComputeMenuLayout(float lw, float lh, int weaponCount) {
    ReleaseMenuLayout L{};
    L.lw = lw;
    L.lh = lh;
    constexpr float sideW = 312.0f;
    constexpr float cardY = 54.0f;
    constexpr float pad = 18.0f;
    const float cardH = std::max(420.0f, lh - 108.0f);
    L.leftCard = {28.0f, cardY, sideW, cardH};
    L.rightCard = {lw - 28.0f - sideW, cardY, sideW, cardH};

    const float contentX = L.leftCard.x + pad;
    const float contentW = sideW - 2.0f * pad;
    L.nameBox = {contentX, L.leftCard.y + 40.0f, contentW, 36.0f};

    const float previewY = L.nameBox.y + L.nameBox.height + 14.0f;
    constexpr float colorArea = 118.0f;
    constexpr float weaponArea = 96.0f;
    const float previewAvail =
        L.leftCard.y + L.leftCard.height - pad - colorArea - weaponArea - previewY;
    const float previewH = std::clamp(previewAvail, 170.0f, 356.0f);
    L.preview = {contentX, previewY, contentW, previewH};

    const float colorLabelY = L.preview.y + L.preview.height + 12.0f;
    constexpr float swatchSize = 36.0f;
    constexpr float gapX = 20.0f;
    constexpr float gapY = 12.0f;
    const float swatchY = colorLabelY + 24.0f;
    const Rectangle swatchArea{contentX, swatchY, contentW,
                               2.0f * swatchSize + gapY};
    release_ui::LayoutColorSwatches(swatchArea, L.colors, swatchSize, gapX, gapY);
    const float weaponLabelY = swatchY + 2.0f * swatchSize + gapY + 14.0f;
    L.colorLabelY = colorLabelY;
    L.weaponLabelY = weaponLabelY;
    L.weaponButton = {contentX, weaponLabelY + 22.0f, contentW, 46.0f};
    L.weaponPopup = release_ui::ComputeWeaponPopup(L.weaponButton, weaponCount);

    const float rightX = L.rightCard.x + pad;
    const float rightW = sideW - 2.0f * pad;
    const float botY = L.rightCard.y + 82.0f;
    for (int i = 0; i < 3; ++i) {
        L.botButtons[i] = {rightX, botY + static_cast<float>(i) * 54.0f, rightW, 46.0f};
    }
    const float lanLabelY = botY + 3.0f * 54.0f + 14.0f;
    L.createLan = {rightX, lanLabelY + 24.0f, rightW, 46.0f};
    L.joinLan = {rightX, L.createLan.y + 56.0f, rightW, 46.0f};
    return L;
}

void DrawBlurredBackground(const RenderTexture2D& rt, int screenW, int screenH) {
    if (rt.id != 0) {
        const Rectangle src{0.0f, 0.0f, static_cast<float>(rt.texture.width),
                            -static_cast<float>(rt.texture.height)};
        DrawTexturePro(rt.texture, src, {0.0f, 0.0f, static_cast<float>(screenW),
                                        static_cast<float>(screenH)},
                       {0.0f, 0.0f}, 0.0f, WHITE);
    } else {
        ClearBackground(Color{228, 239, 250, 255});
    }
    // 浅色磨砂遮罩，保证前景控件文字清晰，同时保留地图轮廓。
    DrawRectangle(0, 0, screenW, screenH, Color{236, 245, 255, 158});
    DrawRectangleGradientV(0, 0, screenW, screenH, Color{255, 255, 255, 45},
                           Color{196, 220, 248, 55});
}

void DrawStickmanBust(Vector2 centerPx, float radiusPx, Color color) {
    DrawFilledCircle(centerPx, radiusPx, Color{255, 255, 255, 36});
    const float headR = radiusPx * 0.24f;
    const Vector2 head{centerPx.x, centerPx.y - radiusPx * 0.30f};
    DrawFilledCircle(head, headR, color);
    const Vector2 neck{head.x, head.y + headR * 0.92f};
    const Vector2 hip{centerPx.x, centerPx.y + radiusPx * 0.90f};
    DrawLineEx(neck, hip, radiusPx * 0.16f, color);
    DrawFilledCircle(neck, radiusPx * 0.08f, color);
    const Vector2 shoulder{centerPx.x, neck.y + radiusPx * 0.14f};
    const Vector2 elbowL{centerPx.x - radiusPx * 0.40f, shoulder.y + radiusPx * 0.34f};
    const Vector2 elbowR{centerPx.x + radiusPx * 0.40f, shoulder.y + radiusPx * 0.34f};
    const float armW = radiusPx * 0.13f;
    DrawLineEx(shoulder, elbowL, armW, color);
    DrawLineEx(shoulder, elbowR, armW, color);
    DrawFilledCircle(elbowL, armW * 0.5f, color);
    DrawFilledCircle(elbowR, armW * 0.5f, color);
}

void DrawPreview(const World& previewWorld, const StickmanLook& look, Rectangle previewLogical,
                 float s) {
    const Rectangle px = Px(previewLogical, s);
    DrawRectangleRounded(px, 0.07f, 12, Color{226, 240, 255, 185});
    DrawRectangleRoundedLinesEx(px, 0.07f, 12, std::max(1.0f, 1.5f * s), Color{170, 202, 236, 255});

    BeginScissorMode(static_cast<int>(std::lround(px.x)), static_cast<int>(std::lround(px.y)),
                     static_cast<int>(std::lround(px.width)), static_cast<int>(std::lround(px.height)));
    const Actor& actor = previewWorld.actors[0];
    Camera cam{};
    cam.screenW = GetScreenWidth();
    cam.screenH = GetScreenHeight();
    cam.zoom = std::max(0.5f, px.height / 96.0f);
    const float targetX = px.x + px.width * 0.5f;
    const float targetY = px.y + px.height * 0.58f;
    cam.centerX = actor.pos.x - (targetX - static_cast<float>(cam.screenW) * 0.5f) / cam.zoom;
    cam.centerY = actor.pos.y + (targetY - static_cast<float>(cam.screenH) * 0.5f) / cam.zoom;
    const Vector2 feet = cam.ToScreen({actor.pos.x, actor.pos.y - ACTOR_HALF_H});
    DrawEllipse(static_cast<int>(std::lround(feet.x)), static_cast<int>(std::lround(feet.y)),
                std::max(8.0f, 30.0f * cam.zoom), std::max(3.0f, 7.0f * cam.zoom),
                Color{70, 110, 160, 42});
    DrawStickmanWithLook(previewWorld, actor, 1.0f, cam, look);
    EndScissorMode();
}

void DrawMatchStats(const ReleaseSessionStats& stats, const ReleaseSettings& settings, float lw,
                    float lh, float s) {
    (void)lw;
    // 紧凑版左下角统计：贴近底边，避免大面积遮挡地图。
    const float panelX = 10.0f;
    const float panelW = 280.0f;
    const float panelH = 58.0f;
    const float panelY = lh - 10.0f - panelH;
    DrawGlassPanel({panelX, panelY, panelW, panelH}, s, Color{18, 30, 50, 196},
                   Color{130, 176, 232, 210}, 0.16f, 1.2f);

    const float innerPad = 8.0f;
    const float entryW = (panelW - 2.0f * innerPad - 7.0f) * 0.5f;
    auto DrawEntry = [&](int entry, const char* label, Color color, int kills, int wins) {
        const float ex = panelX + innerPad + static_cast<float>(entry) * (entryW + 7.0f);
        const float ey = panelY;
        if (entry == 1) {
            DrawRectangleRec(Px(ex - 4.0f, ey + 9.0f, 1.0f, panelH - 18.0f, s),
                             Color{130, 160, 198, 95});
        }
        const Vector2 bustCenter{(ex + 19.0f) * s, (ey + panelH * 0.5f) * s};
        DrawStickmanBust(bustCenter, 16.0f * s, color);

        char nameBuf[32] = {};
        std::snprintf(nameBuf, sizeof(nameBuf), "%s", label);
        DrawTextLeft(nameBuf, ex + 39.0f, ey + 5.0f, 11.0f, color, s);
        char line[64];
        std::snprintf(line, sizeof(line), "KILLS %d", kills);
        DrawTextLeft(line, ex + 39.0f, ey + 20.0f, 12.0f, kHudText, s);
        std::snprintf(line, sizeof(line), "WINS %d", wins);
        DrawTextLeft(line, ex + 39.0f, ey + 36.0f, 12.0f, kGold, s);
    };

    DrawEntry(0, settings.name.c_str(), PlayerColor(settings.colorIndex), stats.playerKills,
              stats.playerWins);
    DrawEntry(1, "BOTS", kEnemyRed, stats.botKills, stats.botWins);
}

void DrawCountdownOverlay(int countdownTicks, int screenH, float lw, float lh, float s) {
    if (countdownTicks <= 0) {
        return;
    }
    int number = (countdownTicks + TICK_RATE - 1) / TICK_RATE;
    number = std::clamp(number, 1, 3);
    const float frac =
        static_cast<float>(countdownTicks % TICK_RATE) / static_cast<float>(TICK_RATE);
    const Vector2 center{lw * 0.5f * s, lh * 0.45f * s};
    const float radius = (76.0f + 10.0f * frac) * s;
    DrawFilledCircle(center, radius, Color{18, 32, 58, 138});
    DrawRing(center, radius - 5.0f * s, radius - 1.5f * s, 0.0f, 360.0f, 48,
             Color{122, 196, 255, 235});

    char text[8];
    std::snprintf(text, sizeof(text), "%d", number);
    const float fontSize = 92.0f + 10.0f * frac;
    const float textY = lh * 0.45f - fontSize * 0.52f;
    DrawTextCentered(text, lw * 0.5f + 2.0f, textY + 4.0f, fontSize, Color{6, 14, 28, 165}, s);
    DrawTextCentered(text, lw * 0.5f, textY, fontSize, Color{255, 255, 255, 255}, s);
    DrawTextCentered("GET READY", lw * 0.5f, lh * 0.45f + 92.0f + 2.0f, 17.0f,
                     Color{255, 255, 255, 170}, s);
    DrawTextCentered("GET READY", lw * 0.5f, lh * 0.45f + 92.0f, 17.0f,
                     Color{44, 72, 112, 238}, s);
    (void)screenH;
}

void DrawRoundOverBanner(int roundOverTicks, float lw, float lh, float s) {
    (void)lh;
    if (roundOverTicks <= 0) {
        return;
    }
    const int seconds = (roundOverTicks + TICK_RATE - 1) / TICK_RATE;
    char text[64];
    std::snprintf(text, sizeof(text), "NEXT ROUND IN %d", seconds);
    const float w = 224.0f;
    DrawGlassPanel({lw * 0.5f - w * 0.5f, 24.0f, w, 42.0f}, s, kHudPanel, kHudBorder, 0.24f, 1.5f);
    DrawTextCentered(text, lw * 0.5f, 35.0f, 17.0f, kHudText, s);
}

struct ReleasePauseLayout {
    Rectangle card{};
    Rectangle preview{};
    Rectangle swatches[kColorCount]{};
    float rightX = 0.0f;
    float rightW = 0.0f;
    float colorLabelY = 0.0f;
    float weaponLabelY = 0.0f;
    float hintY = 0.0f;
    Rectangle weaponButton{};
    Rectangle weaponPopup{};
    Rectangle continueBtn{};
    Rectangle exitBtn{};
};

ReleasePauseLayout ComputePauseLayout(float lw, float lh, int weaponCount) {
    ReleasePauseLayout P{};
    constexpr float w = 540.0f;
    constexpr float h = 400.0f;
    P.card = {lw * 0.5f - w * 0.5f, lh * 0.5f - h * 0.5f, w, h};
    P.preview = {P.card.x + 24.0f, P.card.y + 92.0f, 150.0f, 192.0f};
    P.rightX = P.card.x + 196.0f;
    P.rightW = 320.0f;
    P.colorLabelY = P.card.y + 80.0f;
    const Rectangle swatchArea{P.rightX, P.card.y + 100.0f, P.rightW, 72.0f};
    release_ui::LayoutColorSwatches(swatchArea, P.swatches, 30.0f, 18.0f, 10.0f);
    P.weaponLabelY = P.card.y + 214.0f;
    P.weaponButton = {P.rightX, P.card.y + 238.0f, P.rightW, 44.0f};
    P.weaponPopup = release_ui::ComputeWeaponPopup(P.weaponButton, weaponCount);
    P.hintY = P.card.y + 294.0f;
    P.continueBtn = {P.card.x + 36.0f, P.card.y + 332.0f, 226.0f, 44.0f};
    P.exitBtn = {P.card.x + 278.0f, P.card.y + 332.0f, 226.0f, 44.0f};
    return P;
}

void DrawPauseModal(const ReleasePauseLayout& P, const release_ui::CustomizeUiState& customizeUi,
                    const World& previewWorld, const StickmanLook& previewLook,
                    const WeaponDB& weapons, int selectedWeapon, const ReleaseSettings& settings,
                    Vector2 mouse, int screenW, int screenH, float s) {
    DrawRectangle(0, 0, screenW, screenH, Color{8, 16, 30, 156});
    DrawGlassPanel(P.card, s, Color{246, 251, 255, 250}, Color{126, 174, 234, 255}, 0.08f, 2.0f);
    const float cx = P.card.x + P.card.width * 0.5f;
    DrawTextCentered("PAUSED", cx, P.card.y + 14.0f, 30.0f, kUiTextPrimary, s);

    DrawPreview(previewWorld, previewLook, P.preview, s);

    DrawTextLeft("COLOR", P.rightX, P.colorLabelY, 13.0f, kUiTextSecondary, s);
    {
        const ColorChoice& choice = PlayerColorChoice(settings.colorIndex);
        const int fs = std::max(1, static_cast<int>(std::lround(13.0f * s)));
        const int tw = MeasureText(choice.name, fs);
        DrawText(choice.name,
                 static_cast<int>(std::lround((P.rightX + P.rightW) * s)) - tw,
                 static_cast<int>(std::lround(P.colorLabelY * s)), fs, kUiTextSecondary);
    }
    release_ui::DrawColorSwatches(P.swatches, settings.colorIndex, mouse, s);

    DrawTextLeft("WEAPON", P.rightX, P.weaponLabelY, 13.0f, kUiTextSecondary, s);
    const Color actorColor = PlayerColor(settings.colorIndex);
    release_ui::DrawWeaponSelector(P.weaponButton, weapons, selectedWeapon, actorColor,
                                   PointInRect(mouse, P.weaponButton),
                                   customizeUi.weaponPopupOpen, s);
    DrawTextCentered("Changes apply immediately and save automatically", P.rightX + P.rightW * 0.5f,
                     P.hintY, 10.5f, kUiTextSecondary, s);

    DrawButton(P.continueBtn, "CONTINUE", PointInRect(mouse, P.continueBtn), true, false, s, 17.0f);
    DrawButton(P.exitBtn, "EXIT", PointInRect(mouse, P.exitBtn), false, false, s, 17.0f);

    if (customizeUi.weaponPopupOpen && !weapons.weapons.empty()) {
        release_ui::DrawWeaponPopup(customizeUi, P.weaponPopup, weapons, selectedWeapon, actorColor,
                                    mouse, s);
    }
}

SfBotParams MakeReleaseBotParams() {
    SfBotParams params{};
    params.structSize = static_cast<uint32_t>(sizeof(SfBotParams));
    params.reactionTicks = 22;
    params.aimNoiseRadians = 0.5f;
    params.decisionTicks = 10;
    params.useSkills = 1;
    return params;
}

} // namespace release_detail

int RunReleaseApp(const std::string& root, WeaponDB& weapons, const Tuning& tune,
                  BotHost& botHost) {
    using namespace release_detail;

    const std::string settingsPath = root + "config/user/settings.json";
    ReleaseSettings settings{};
    LoadReleaseSettings(settingsPath, settings);
    settings.colorIndex = std::clamp(settings.colorIndex, 0, kColorCount - 1);
    settings.name = SanitizeName(settings.name);

    int selectedWeapon = 0;
    for (size_t i = 0; i < weapons.weapons.size(); ++i) {
        if (weapons.weapons[i].id == settings.weaponId) {
            selectedWeapon = static_cast<int>(i);
            break;
        }
    }
    if (weapons.weapons.empty()) {
        selectedWeapon = 0;
    } else if (selectedWeapon == 0 && settings.weaponId != weapons.weapons[0].id) {
        bool found = false;
        for (size_t i = 0; i < weapons.weapons.size(); ++i) {
            if (weapons.weapons[i].id == "katana") {
                selectedWeapon = static_cast<int>(i);
                found = true;
                break;
            }
        }
        if (!found) {
            selectedWeapon = 0;
        }
        settings.weaponId = weapons.weapons[static_cast<size_t>(selectedWeapon)].id;
    } else if (!weapons.weapons.empty()) {
        settings.weaponId = weapons.weapons[static_cast<size_t>(selectedWeapon)].id;
    }

    auto SaveSettings = [&]() {
        if (!SaveReleaseSettings(settingsPath, settings)) {
            TraceLog(LOG_WARNING, "StickFight: failed to save user settings: %s",
                     settingsPath.c_str());
        }
    };

    ReleaseMapPool mapPool;
    mapPool.Discover(root);
    const uint32_t timeSeed =
        static_cast<uint32_t>(std::chrono::high_resolution_clock::now().time_since_epoch().count());
    mapPool.rng = timeSeed != 0u ? timeSeed : 0x9E3779B9u;

    std::string backgroundMap;
    for (const std::string& p : mapPool.all) {
        if (p.size() >= 9 && p.compare(p.size() - 9, 9, "arena.tmj") == 0) {
            backgroundMap = p;
            break;
        }
    }
    if (backgroundMap.empty() && !mapPool.all.empty()) {
        backgroundMap = mapPool.all.front();
    }

    RenderTexture2D bgTexture{};
    World bgWorld{};
    BuildBlurredBackground(bgTexture, bgWorld, tune, backgroundMap);

    Texture2D iconTexture{};
    const std::string iconPath = root + "assets/icon.png";
    if (FileExists(iconPath.c_str())) {
        iconTexture = LoadTexture(iconPath.c_str());
        if (iconTexture.id != 0) {
            SetTextureFilter(iconTexture, TEXTURE_FILTER_BILINEAR);
        }
    }

    World previewWorld{};
    const WeaponDef* initialDef =
        weapons.weapons.empty() ? nullptr : &weapons.weapons[static_cast<size_t>(selectedWeapon)];
    InitPreviewWorld(previewWorld, tune, initialDef);

    World world{};
    ReleasePhase phase = ReleasePhase::Menu;
    ReleaseSessionStats stats{};
    bool paused = false;
    int currentBotCount = 3;
    std::string currentMapPath;
    uint32_t shuffleCounter = 0;
    int aliveCount = 0;
    bool prevDead[MAX_ACTORS] = {};
    int roundWinner = -1;
    int countdownTicks = 0;
    int roundOverTicks = 0;
    uint32_t processedHitSerial = 0;
    double acc = 0.0;
    double prevTime = GetTime();

    bool nameEdit = false;
    release_ui::CustomizeUiState menuCustomize{};
    release_ui::CustomizeUiState pauseCustomize{};
    float toastTimer = 0.0f;
    std::string toastText;

    // 联机预留：LAN 对局中只有主机可以 ESC 暂停；本地单机始终允许。
    // LAN 功能尚未接入时保持单机语义（online=false）。
    bool sessionOnline = false;
    bool sessionLocalIsHost = true;

    auto NextShuffleSeed = [&]() -> uint32_t {
        ++shuffleCounter;
        uint32_t h = 1337u ^ (shuffleCounter * 0x9E3779B1u);
        if (h == 0u) {
            h = 0x9E3779B9u;
        }
        return h;
    };

    auto RebuildBots = [&]() {
        botHost.DestroyAll();
        if (botHost.ModuleCount() <= 0) {
            return;
        }
        for (int i = 1; i < MAX_ACTORS; ++i) {
            const Actor& actor = world.actors[i];
            if (actor.active == 0) {
                continue;
            }
            uint32_t botSeed =
                world.seed ^ world.match.rollSeed ^ (0x9E3779B9u * static_cast<uint32_t>(i + 1));
            if (botSeed == 0u) {
                botSeed = 0x9E3779B9u;
            }
            std::string botErr;
            if (!botHost.CreateInstance(0, i, botSeed, &botErr)) {
                TraceLog(LOG_WARNING, "StickFight: bot init failed: %s", botErr.c_str());
            }
        }
    };

    auto StartRound = [&]() {
        currentMapPath = mapPool.TakeNext();
        MatchSetup setup{};
        setup.mode = MATCH_BOT_1V3;
        setup.playerCount = static_cast<uint8_t>(1 + currentBotCount);
        setup.botCount = static_cast<uint8_t>(currentBotCount);
        setup.freeForAll = 1;
        setup.shuffleSeed = NextShuffleSeed();
        WorldInit(world, 1337u, tune,
                  currentMapPath.empty() ? nullptr : currentMapPath.c_str(), &setup);

        if (!weapons.weapons.empty()) {
            const int count = static_cast<int>(weapons.weapons.size());
            const int sel = std::clamp(selectedWeapon, 0, count - 1);
            uint32_t rng = (world.match.rollSeed != 0u) ? world.match.rollSeed : 1u;
            rng ^= 0xB5297A4Du;
            if (rng == 0u) {
                rng = 0x9E3779B9u;
            }
            for (int i = 0; i < MAX_ACTORS; ++i) {
                Actor& actor = world.actors[i];
                if (actor.active == 0) {
                    continue;
                }
                int weaponIndex = sel;
                if (i != 0) {
                    weaponIndex = static_cast<int>(NextRandom(rng) % static_cast<uint32_t>(count));
                }
                ApplyWeaponDef(world, actor, weapons.weapons[static_cast<size_t>(weaponIndex)], true);
            }
        }
        RebuildBots();

        aliveCount = 0;
        roundWinner = -1;
        for (int i = 0; i < MAX_ACTORS; ++i) {
            const Actor& actor = world.actors[i];
            prevDead[i] = (actor.dead != 0);
            if (actor.active != 0 && actor.dead == 0) {
                ++aliveCount;
            }
        }
        countdownTicks = kCountdownTicks;
        roundOverTicks = 0;
        phase = ReleasePhase::Countdown;
        processedHitSerial = world.hitSerial;
        ClearHitEffects();
        ResetInputState();
    };

    auto StartSession = [&](int botCount) {
        stats = ReleaseSessionStats{};
        currentBotCount = std::clamp(botCount, 1, 3);
        paused = false;
        pauseCustomize = release_ui::CustomizeUiState{};
        mapPool.ResetQueue();
        StartRound();
        acc = 0.0;
    };

    auto ReturnToMenu = [&]() {
        botHost.DestroyAll();
        paused = false;
        phase = ReleasePhase::Menu;
        roundWinner = -1;
        countdownTicks = 0;
        roundOverTicks = 0;
        acc = 0.0;
        nameEdit = false;
        release_ui::CloseWeaponPopup(menuCustomize);
        release_ui::CloseWeaponPopup(pauseCustomize);
        ClearHitEffects();
        ResetInputState();
        toastTimer = 0.0f;
    };

    auto ApplyPreviewWeapon = [&]() {
        if (weapons.weapons.empty()) {
            return;
        }
        const int count = static_cast<int>(weapons.weapons.size());
        selectedWeapon = std::clamp(selectedWeapon, 0, count - 1);
        ApplyWeaponDef(previewWorld, previewWorld.actors[0],
                       weapons.weapons[static_cast<size_t>(selectedWeapon)], true);
    };

    auto SelectColor = [&](int index) {
        index = std::clamp(index, 0, kColorCount - 1);
        if (settings.colorIndex == index) {
            return;
        }
        settings.colorIndex = index;
        SaveSettings();
    };

    // 菜单和暂停面板共用：更换武器时立即保存设置，并同步预览；
    // 对局中（暂停时）同时把新武器应用到玩家角色。
    auto SelectWeapon = [&](int index, bool applyToMatchActor) {
        if (weapons.weapons.empty()) {
            return;
        }
        const int count = static_cast<int>(weapons.weapons.size());
        index = std::clamp(index, 0, count - 1);
        selectedWeapon = index;
        settings.weaponId = weapons.weapons[static_cast<size_t>(index)].id;
        SaveSettings();
        ApplyPreviewWeapon();
        if (applyToMatchActor && phase != ReleasePhase::Menu &&
            world.actors[0].active != 0) {
            ApplyWeaponDef(world, world.actors[0], weapons.weapons[static_cast<size_t>(index)],
                           true);
        }
    };

    auto StepWorldTick = [&]() {
        InputCmd cmds[MAX_ACTORS] = {};
        cmds[0] = ConsumeInput();
        const SfBotParams botParams = MakeReleaseBotParams();
        for (int i = 1; i < MAX_ACTORS; ++i) {
            if (world.actors[i].active == 0) {
                continue;
            }
            if (botHost.ModuleCount() > 0) {
                cmds[i] = botHost.Think(0, i, world, botParams);
            } else {
                cmds[i] = ThinkBot(world, i);
            }
        }
        world.tune = tune;
        SimStep(world, cmds);
    };

    SetTargetFPS(240);
    SetExitKey(KEY_NULL); // Release 用 ESC 打开暂停弹窗，避免 raylib 默认退出窗口

    while (!WindowShouldClose()) {
        const double now = GetTime();
        double frameDt = now - prevTime;
        prevTime = now;
        if (frameDt < 0.0) {
            frameDt = 0.0;
        }
        if (frameDt > 0.25) {
            frameDt = 0.25;
        }
        PollInput();

        const int screenW = GetScreenWidth();
        const int screenH = GetScreenHeight();
        const float s = std::max(0.1f, std::min(static_cast<float>(screenW) / 1280.0f,
                                                static_cast<float>(screenH) / 800.0f));
        const float lw = static_cast<float>(screenW) / s;
        const float lh = static_cast<float>(screenH) / s;
        const Vector2 mousePx = GetMousePosition();
        const Vector2 mouse{mousePx.x / s, mousePx.y / s};
        const bool leftClick = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
        const bool leftDown = IsMouseButtonDown(MOUSE_BUTTON_LEFT);
        const float wheelMove = GetMouseWheelMove();

        if (toastTimer > 0.0f) {
            toastTimer = std::max(0.0f, toastTimer - static_cast<float>(frameDt));
        }

        const int weaponCount = static_cast<int>(weapons.weapons.size());
        const ReleaseMenuLayout menuLayout = ComputeMenuLayout(lw, lh, weaponCount);

        if (phase == ReleasePhase::Menu) {
            if (IsKeyPressed(KEY_ESCAPE)) {
                if (menuCustomize.weaponPopupOpen) {
                    release_ui::CloseWeaponPopup(menuCustomize);
                } else if (nameEdit) {
                    nameEdit = false;
                    settings.name = SanitizeName(settings.name);
                    SaveSettings();
                }
            }

            if (nameEdit) {
                bool changed = false;
                int cp = 0;
                while ((cp = GetCharPressed()) > 0) {
                    const size_t before = settings.name.size();
                    AppendCodepoint(settings.name, cp);
                    if (settings.name.size() != before) {
                        changed = true;
                    }
                }
                if (IsKeyPressed(KEY_BACKSPACE)) {
                    if (!settings.name.empty()) {
                        PopUtf8Codepoint(settings.name);
                        changed = true;
                    }
                }
                if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)) {
                    nameEdit = false;
                    settings.name = SanitizeName(settings.name);
                    changed = true;
                }
                if (changed) {
                    SaveSettings();
                }
            }

            if (menuCustomize.weaponPopupOpen) {
                const release_ui::WeaponPopupUpdate ev = release_ui::UpdateWeaponPopup(
                    menuCustomize, menuLayout.weaponPopup, weaponCount, mouse, wheelMove,
                    leftClick, leftDown);
                if (leftClick) {
                    if (ev.clickedWeapon >= 0) {
                        if (ev.clickedWeapon != selectedWeapon) {
                            SelectWeapon(ev.clickedWeapon, false);
                        }
                        release_ui::CloseWeaponPopup(menuCustomize);
                    } else if (!ev.keepOpen) {
                        release_ui::CloseWeaponPopup(menuCustomize);
                    }
                }
            } else if (leftClick) {
                if (PointInRect(mouse, menuLayout.nameBox)) {
                    nameEdit = true;
                } else {
                    nameEdit = false;
                    const std::string normalized = SanitizeName(settings.name);
                    if (normalized != settings.name) {
                        settings.name = normalized;
                        SaveSettings();
                    }

                    bool handled = false;
                    const int colorHit = release_ui::HitColorSwatch(menuLayout.colors, mouse);
                    if (colorHit >= 0) {
                        SelectColor(colorHit);
                        handled = true;
                    }
                    if (!handled && PointInRect(mouse, menuLayout.weaponButton)) {
                        release_ui::OpenWeaponPopup(menuCustomize, menuLayout.weaponPopup,
                                                    weaponCount, selectedWeapon);
                        handled = true;
                    }
                    if (!handled && PointInRect(mouse, menuLayout.createLan)) {
                        toastText = "LAN multiplayer is reserved for a future update.";
                        toastTimer = 2.8f;
                        handled = true;
                    }
                    if (!handled && PointInRect(mouse, menuLayout.joinLan)) {
                        toastText = "LAN multiplayer is reserved for a future update.";
                        toastTimer = 2.8f;
                        handled = true;
                    }
                    if (!handled) {
                        for (int i = 0; i < 3; ++i) {
                            if (PointInRect(mouse, menuLayout.botButtons[i])) {
                                StartSession(i + 1);
                                nameEdit = false;
                                release_ui::CloseWeaponPopup(menuCustomize);
                                break;
                            }
                        }
                    }
                }
            }

            if (phase == ReleasePhase::Menu) {
                acc += frameDt;
                int steps = 0;
                InputCmd zeros[MAX_ACTORS] = {};
                while (acc >= kTickDt && steps < 64) {
                    previewWorld.tune = tune;
                    SimStep(previewWorld, zeros);
                    acc -= kTickDt;
                    ++steps;
                }
                if (acc > kTickDt) {
                    acc = 0.0;
                }
            }
        } else {
            const bool canPauseLocally = !sessionOnline || sessionLocalIsHost;
            if (IsKeyPressed(KEY_ESCAPE) && canPauseLocally) {
                if (paused) {
                    if (pauseCustomize.weaponPopupOpen) {
                        release_ui::CloseWeaponPopup(pauseCustomize);
                    } else {
                        paused = false;
                    }
                } else {
                    paused = true;
                    release_ui::CloseWeaponPopup(pauseCustomize);
                }
                ResetInputState();
            }

            if (paused) {
                const ReleasePauseLayout pl = ComputePauseLayout(lw, lh, weaponCount);
                if (pauseCustomize.weaponPopupOpen) {
                    const release_ui::WeaponPopupUpdate ev = release_ui::UpdateWeaponPopup(
                        pauseCustomize, pl.weaponPopup, weaponCount, mouse, wheelMove, leftClick,
                        leftDown);
                    if (leftClick) {
                        if (ev.clickedWeapon >= 0) {
                            if (ev.clickedWeapon != selectedWeapon) {
                                SelectWeapon(ev.clickedWeapon, true);
                            }
                            release_ui::CloseWeaponPopup(pauseCustomize);
                        } else if (!ev.keepOpen) {
                            release_ui::CloseWeaponPopup(pauseCustomize);
                        }
                    }
                } else if (leftClick) {
                    const int colorHit = release_ui::HitColorSwatch(pl.swatches, mouse);
                    if (colorHit >= 0) {
                        SelectColor(colorHit);
                    } else if (PointInRect(mouse, pl.weaponButton)) {
                        release_ui::OpenWeaponPopup(pauseCustomize, pl.weaponPopup, weaponCount,
                                                    selectedWeapon);
                    } else if (PointInRect(mouse, pl.continueBtn)) {
                        paused = false;
                        ResetInputState();
                    } else if (PointInRect(mouse, pl.exitBtn)) {
                        ReturnToMenu();
                    }
                }
            }

            if (phase != ReleasePhase::Menu && !paused) {
                acc += frameDt;
                int steps = 0;
                while (acc >= kTickDt && steps < 64) {
                    acc -= kTickDt;
                    ++steps;
                    if (phase == ReleasePhase::Countdown) {
                        if (--countdownTicks <= 0) {
                            countdownTicks = 0;
                            phase = ReleasePhase::Playing;
                            ResetInputState();
                        }
                    } else if (phase == ReleasePhase::Playing) {
                        StepWorldTick();

                        for (int i = 0; i < MAX_ACTORS; ++i) {
                            const Actor& actor = world.actors[i];
                            if (actor.active == 0 || prevDead[i] || actor.dead == 0) {
                                continue;
                            }
                            prevDead[i] = true;
                            if (aliveCount > 0) {
                                --aliveCount;
                            }
                            const int killer = static_cast<int>(actor.lastAttacker);
                            if (killer >= 0 && killer < MAX_ACTORS && killer != i &&
                                world.actors[killer].active != 0) {
                                if (killer == 0) {
                                    ++stats.playerKills;
                                } else {
                                    ++stats.botKills;
                                }
                            }
                        }

                        const bool playerDead = world.actors[0].active != 0 && world.actors[0].dead != 0;
                        if (phase == ReleasePhase::Playing && aliveCount <= 1) {
                            roundWinner = -1;
                            for (int i = 0; i < MAX_ACTORS; ++i) {
                                const Actor& actor = world.actors[i];
                                if (actor.active != 0 && actor.dead == 0) {
                                    roundWinner = i;
                                    break;
                                }
                            }
                            if (roundWinner == 0) {
                                ++stats.playerWins;
                            } else if (roundWinner > 0) {
                                ++stats.botWins;
                            }
                            roundOverTicks = kRoundOverTicks;
                            phase = ReleasePhase::RoundOver;
                        } else if (phase == ReleasePhase::Playing && playerDead) {
                            // 人机模式：玩家阵亡立即进入本局结算，不再等待剩余机器人互相清场。
                            roundWinner = -1;
                            ++stats.botWins;
                            roundOverTicks = kRoundOverTicks;
                            phase = ReleasePhase::RoundOver;
                        }
                    } else if (phase == ReleasePhase::RoundOver) {
                        // 清场后等待下一局的 3 秒内继续推进模拟（胜者可继续移动、布娃娃/特效不冻结）。
                        StepWorldTick();
                        if (--roundOverTicks <= 0) {
                            roundOverTicks = 0;
                            StartRound();
                        }
                    }
                }
                if (acc < 0.0) {
                    acc = 0.0;
                }

                UpdateHitEffects(static_cast<float>(frameDt));
                if (world.hitSerial > processedHitSerial) {
                    uint32_t startSerial = processedHitSerial + 1u;
                    if (world.hitSerial - processedHitSerial >
                        static_cast<uint32_t>(MAX_HIT_EVENTS)) {
                        startSerial = world.hitSerial -
                                      static_cast<uint32_t>(MAX_HIT_EVENTS) + 1u;
                    }
                    for (uint32_t serial = startSerial; serial <= world.hitSerial; ++serial) {
                        const HitEvent& event =
                            world.hitEvents[(serial - 1u) % static_cast<uint32_t>(MAX_HIT_EVENTS)];
                        if (event.valid != 0 && event.serial == serial) {
                            SpawnHitEffect(event);
                        }
                    }
                    processedHitSerial = world.hitSerial;
                }
            }
        }

        BeginDrawing();
        ClearBackground(Color{228, 239, 250, 255});

        if (phase == ReleasePhase::Menu) {
            DrawBlurredBackground(bgTexture, screenW, screenH);

            // Center: icon + title stacked vertically.
            const float centerX = lw * 0.5f;
            const float iconLogical = std::min(184.0f, std::min(lw, lh) * 0.22f);
            const float iconTop = lh * 0.235f;
            if (iconTexture.id != 0) {
                const float iconPx = iconLogical * s;
                const float scale =
                    iconPx / static_cast<float>(std::max(iconTexture.width, iconTexture.height));
                const float iw = static_cast<float>(iconTexture.width) * scale;
                const float ih = static_cast<float>(iconTexture.height) * scale;
                const float iy = (iconTop + (iconLogical - ih / s) * 0.5f) * s;
                DrawTextureEx(iconTexture, {centerX * s - iw * 0.5f, iy}, 0.0f, scale, WHITE);
            }
            const float titleY = iconTop + iconLogical + 20.0f;
            DrawTextCentered("StickFight", centerX + 3.0f, titleY + 4.0f, 74.0f,
                             Color{255, 255, 255, 190}, s);
            DrawTextCentered("StickFight", centerX, titleY, 74.0f, Color{24, 58, 112, 255}, s);
            DrawTextCentered("LAST STICKMAN STANDING", centerX, titleY + 98.0f, 18.0f,
                             Color{68, 98, 142, 235}, s);

            // Left panel: customization.
            DrawGlassPanel(menuLayout.leftCard, s, kPanelFill, kPanelBorder, 0.06f, 2.0f);
            DrawTextLeft("NAME", menuLayout.leftCard.x + 18.0f, menuLayout.leftCard.y + 16.0f,
                         14.0f, kUiTextSecondary, s);
            DrawGlassPanel(menuLayout.nameBox, s,
                           nameEdit ? Color{238, 247, 255, 250} : Color{255, 255, 255, 225},
                           nameEdit ? kAccentBlue : Color{180, 206, 234, 255}, 0.20f,
                           nameEdit ? 2.4f : 1.4f);
            const int nameFs = std::max(1, static_cast<int>(std::lround(20.0f * s)));
            const float nameTextY = menuLayout.nameBox.y + (menuLayout.nameBox.height - 20.0f) * 0.5f;
            if (settings.name.empty()) {
                DrawTextLeft("Enter name", menuLayout.nameBox.x + 12.0f, nameTextY, 20.0f,
                             Color{150, 166, 188, 255}, s);
            } else {
                DrawTextLeft(settings.name.c_str(), menuLayout.nameBox.x + 12.0f, nameTextY, 20.0f,
                             kUiTextPrimary, s);
            }
            if (nameEdit && std::fmod(static_cast<float>(GetTime()), 1.0f) < 0.5f) {
                const int tw = MeasureText(settings.name.c_str(), nameFs);
                const float caretX = (menuLayout.nameBox.x + 12.0f) * s + static_cast<float>(tw) + 2.0f * s;
                DrawRectangleRec({caretX, (menuLayout.nameBox.y + 8.0f) * s, 2.0f * s,
                                  (menuLayout.nameBox.height - 16.0f) * s},
                                 kUiTextPrimary);
            }

            StickmanLook previewLook{};
            previewLook.body = PlayerColor(settings.colorIndex);
            previewLook.accent = {255, 255, 255, 255};
            previewLook.headgear = StickHeadgear::None;
            DrawPreview(previewWorld, previewLook, menuLayout.preview, s);

            DrawTextLeft("COLOR", menuLayout.leftCard.x + 18.0f, menuLayout.colorLabelY, 14.0f,
                         kUiTextSecondary, s);
            {
                const ColorChoice& choice = PlayerColorChoice(settings.colorIndex);
                const int fs = std::max(1, static_cast<int>(std::lround(14.0f * s)));
                const int tw = MeasureText(choice.name, fs);
                DrawText(choice.name,
                         static_cast<int>(
                             std::lround((menuLayout.leftCard.x + menuLayout.leftCard.width - 18.0f) * s)) -
                             tw,
                         static_cast<int>(std::lround(menuLayout.colorLabelY * s)), fs,
                         kUiTextSecondary);
            }
            release_ui::DrawColorSwatches(menuLayout.colors, settings.colorIndex, mouse, s);

            DrawTextLeft("WEAPON", menuLayout.leftCard.x + 18.0f, menuLayout.weaponLabelY, 14.0f,
                         kUiTextSecondary, s);
            release_ui::DrawWeaponSelector(
                menuLayout.weaponButton, weapons, selectedWeapon, PlayerColor(settings.colorIndex),
                PointInRect(mouse, menuLayout.weaponButton) || menuCustomize.weaponPopupOpen,
                menuCustomize.weaponPopupOpen, s);

            // Right panel: mode selection (vertical).
            DrawGlassPanel(menuLayout.rightCard, s, kPanelFill, kPanelBorder, 0.06f, 2.0f);
            DrawTextLeft("MODE", menuLayout.rightCard.x + 18.0f, menuLayout.rightCard.y + 20.0f,
                         20.0f, kUiTextPrimary, s);
            DrawTextLeft("PLAY AGAINST BOTS", menuLayout.rightCard.x + 18.0f,
                         menuLayout.rightCard.y + 56.0f, 13.0f, kUiTextSecondary, s);
            const char* botLabels[3] = {"1 BOT", "2 BOTS", "3 BOTS"};
            for (int i = 0; i < 3; ++i) {
                DrawButton(menuLayout.botButtons[i], botLabels[i],
                           PointInRect(mouse, menuLayout.botButtons[i]), true, false, s, 18.0f);
            }
            DrawTextLeft("LAN MULTIPLAYER (RESERVED)", menuLayout.rightCard.x + 18.0f,
                         menuLayout.createLan.y - 28.0f, 13.0f, kUiTextSecondary, s);
            DrawButton(menuLayout.createLan, "CREATE LAN",
                       PointInRect(mouse, menuLayout.createLan), false, true, s, 16.0f);
            DrawButton(menuLayout.joinLan, "JOIN LAN", PointInRect(mouse, menuLayout.joinLan),
                       false, true, s, 16.0f);
            DrawTextLeft("LAN play reserved for a future update.",
                         menuLayout.rightCard.x + 18.0f, menuLayout.joinLan.y + 58.0f, 12.0f,
                         kUiTextSecondary, s);

            // Weapon popup panel.
            if (menuCustomize.weaponPopupOpen && weaponCount > 0) {
                release_ui::DrawWeaponPopup(menuCustomize, menuLayout.weaponPopup, weapons,
                                            selectedWeapon, PlayerColor(settings.colorIndex), mouse,
                                            s);
            }

            if (toastTimer > 0.0f && !toastText.empty()) {
                const int fs = std::max(1, static_cast<int>(std::lround(15.0f * s)));
                const float twPx = static_cast<float>(MeasureText(toastText.c_str(), fs)) / s;
                const float boxW = twPx + 42.0f;
                DrawGlassPanel({centerX - boxW * 0.5f, lh - 66.0f, boxW, 40.0f}, s,
                               Color{22, 36, 58, 220}, Color{124, 170, 228, 230}, 0.24f, 1.5f);
                DrawTextCentered(toastText.c_str(), centerX, lh - 55.0f, 15.0f, kHudText, s);
            }
        } else {
            Camera cam{};
            cam.screenW = screenW;
            cam.screenH = screenH;
            cam.FitWorld(static_cast<float>(std::max(world.map.width, 1) * TILE_SIZE),
                         static_cast<float>(std::max(world.map.height, 1) * TILE_SIZE), 1.0f);
            const float alpha =
                (phase == ReleasePhase::Playing || phase == ReleasePhase::RoundOver)
                    ? Clamp(static_cast<float>(acc / kTickDt), 0.0f, 1.0f)
                    : 1.0f;

            WorldRenderStyle style{};
            style.overrideActor0Color = true;
            style.actor0Color = PlayerColor(settings.colorIndex);
            DrawWorld(world, alpha, cam, &style);
            DrawHitEffects(cam);
            if (phase == ReleasePhase::RoundOver && roundWinner >= 0) {
                DrawCrownOverhead(world, roundWinner, alpha, cam);
            }

            HudInfo hud{};
            hud.fps = GetFPS();
            hud.tick = world.tick;
            {
                const Actor& player = world.actors[0];
                const bool playerAlive = (player.active != 0 && player.dead == 0);
                const bool smallBusy =
                    player.weaponThrown != 0 ||
                    (player.weaponKind == WeaponKind::Katana && player.katanaRushTicks > 0);
                hud.playerAlive = playerAlive;
                hud.smallSkillReady = playerAlive && player.skillCooldown == 0 && !smallBusy;
                hud.ultimateReady = playerAlive && player.ultimateCooldown == 0;
                hud.smallCooldown = std::max(0, player.skillCooldown);
                hud.smallCooldownTotal = std::max(1, player.weaponSkills.skillCooldownTicks);
                hud.ultimateCooldown = std::max(0, player.ultimateCooldown);
                hud.ultimateCooldownTotal = std::max(1, player.weaponSkills.ultimateCooldownTicks);
            }
            DrawHud(hud, cam, s);
            DrawMatchStats(stats, settings, lw, lh, s);

            // Compact control hint, top-left.
            DrawTextLeft("A/D move  W charge jump  S drop  M skill  Space ult  Esc pause",
                         22.0f, 18.0f, 14.0f, Color{54, 78, 112, 235}, s);

            if (phase == ReleasePhase::Countdown) {
                DrawCountdownOverlay(countdownTicks, screenH, lw, lh, s);
            } else if (phase == ReleasePhase::RoundOver) {
                DrawRoundOverBanner(roundOverTicks, lw, lh, s);
            }

            if (paused) {
                StickmanLook pauseLook{};
                pauseLook.body = PlayerColor(settings.colorIndex);
                pauseLook.accent = {255, 255, 255, 255};
                pauseLook.headgear = StickHeadgear::None;
                DrawPauseModal(ComputePauseLayout(lw, lh, weaponCount), pauseCustomize,
                               previewWorld, pauseLook, weapons, selectedWeapon, settings, mouse,
                               screenW, screenH, s);
            }
        }

        EndDrawing();
    }

    botHost.DestroyAll();
    if (iconTexture.id != 0) {
        UnloadTexture(iconTexture);
    }
    if (bgTexture.id != 0) {
        UnloadRenderTexture(bgTexture);
    }
    return 0;
}

} // namespace sf::front
