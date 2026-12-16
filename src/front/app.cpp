#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>

#include <raylib.h>
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
#include <imgui.h>
#include "rlImGui.h"
#endif

#include "front/app.h"
#include "front/audio.h"
#include "front/camera.h"
#include "front/input.h"
#include "front/render.h"
#include "front/tuning_io.h"
#include "front/ui.h"
#include "sim/ability.h"
#include "sim/types.h"
#include "sim/weapons.h"
#include "sim/world.h"

namespace sf {

namespace {

constexpr double DT_D = 1.0 / static_cast<double>(TICK_RATE);
constexpr uint32_t kDefaultSeed = 1337u;

std::string EnsureTrailingSlash(std::string s) {
    if (!s.empty() && s.back() != '/' && s.back() != '\\') {
        s.push_back('/');
    }
    return s;
}

// Prefer the current working directory (repo root), then the executable
// directory (copied assets/config next to the exe by CMake).
std::string ResolveRoot() {
    namespace fs = std::filesystem;
    std::error_code ec;

    if (fs::exists("assets/data/weapons.json", ec) && !ec) {
        return "";
    }

    const char* appDir = GetApplicationDirectory();
    if (appDir != nullptr) {
        std::string dir = EnsureTrailingSlash(appDir);
        ec.clear();
        if (fs::exists(dir + "assets/data/weapons.json", ec) && !ec) {
            return dir;
        }
    }
    return "";
}

} // namespace

int RunApp() {
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT | FLAG_MSAA_4X_HINT | FLAG_WINDOW_HIDDEN);
    InitWindow(1280, 800, "StickFight");
    if (!IsWindowReady()) {
        TraceLog(LOG_ERROR, "StickFight: failed to create window");
        return 1;
    }

    Vector2 initialDpi = GetWindowScaleDPI();
    float uiScale = (initialDpi.y > 0.1f) ? initialDpi.y : 1.0f;
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    const float baseUiScale = uiScale;
#endif

    int desiredW = static_cast<int>(std::lround(1280.0f * uiScale));
    int desiredH = static_cast<int>(std::lround(800.0f * uiScale));
    const int monitor = GetCurrentMonitor();
    const int monitorW = GetMonitorWidth(monitor);
    const int monitorH = GetMonitorHeight(monitor);
    const Vector2 monitorPos = GetMonitorPosition(monitor);
    if (monitorW > 0 && monitorH > 0) {
        const float fitW = static_cast<float>(monitorW) * 0.92f / static_cast<float>(desiredW);
        const float fitH = static_cast<float>(monitorH) * 0.86f / static_cast<float>(desiredH);
        const float fit = std::min(1.0f, std::min(fitW, fitH));
        desiredW = std::max(320, static_cast<int>(std::lround(static_cast<float>(desiredW) * fit)));
        desiredH = std::max(240, static_cast<int>(std::lround(static_cast<float>(desiredH) * fit)));
    }
    SetWindowSize(desiredW, desiredH);
    if (monitorW > 0 && monitorH > 0) {
        SetWindowPosition(static_cast<int>(monitorPos.x) + (monitorW - desiredW) / 2,
                          static_cast<int>(monitorPos.y) + (monitorH - desiredH) / 2);
    }
    const int minW = std::min(desiredW, static_cast<int>(std::lround(800.0f * uiScale)));
    const int minH = std::min(desiredH, static_cast<int>(std::lround(500.0f * uiScale)));
    SetWindowMinSize(minW, minH);
    ClearWindowState(FLAG_WINDOW_HIDDEN);

    TraceLog(LOG_INFO, "DPI scale %.2f | window %dx%d | render %dx%d | monitor %dx%d", uiScale, GetScreenWidth(),
             GetScreenHeight(), GetRenderWidth(), GetRenderHeight(), monitorW, monitorH);

    SetTargetFPS(240);

#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    rlImGuiSetup(true);
    ImGui::StyleColorsLight();
    ImGui::GetStyle().ScaleAllSizes(uiScale);
    ImGui::GetStyle().FontScaleMain = 1.0f;
#endif
    front::audio::Init();

    const std::string root = ResolveRoot();
    const std::string mapPath = root + "assets/maps/arena.txt";
    const std::string weaponPath = root + "assets/data/weapons.json";
    const std::string abilityPath = root + "assets/data/abilities.json";
    const std::string defaultTunePath = root + "config/default/tuning.json";
    const std::string userTunePath = root + "config/user/tuning.json";

    std::string statusMessage;
    std::string err;

    WeaponDB weapons;
    if (!LoadWeaponsJson(weaponPath.c_str(), weapons, &err)) {
        statusMessage = "weapons.json: " + err;
        TraceLog(LOG_WARNING, "weapons.json: %s", err.c_str());
    } else {
        TraceLog(LOG_INFO, "Loaded %d weapons from %s", static_cast<int>(weapons.weapons.size()), weaponPath.c_str());
    }

    AbilityDB abilities;
    if (!LoadAbilitiesJson(abilityPath.c_str(), abilities, &err)) {
        statusMessage = "abilities.json: " + err;
        TraceLog(LOG_WARNING, "abilities.json: %s", err.c_str());
    } else {
        TraceLog(LOG_INFO, "Loaded %d abilities from %s", static_cast<int>(abilities.abilities.size()),
                 abilityPath.c_str());
    }

    Tuning liveTune = DefaultTuning();
    if (!front::LoadTuningFiles(liveTune, defaultTunePath, userTunePath, &err)) {
        statusMessage = "tuning: " + err;
        TraceLog(LOG_WARNING, "tuning: %s", err.c_str());
    }

    // --- Runtime state ---
    World world{};

    const uint32_t liveSeed = kDefaultSeed;
    double acc = 0.0;
    double prevTime = GetTime();

    front::UiState uiState{};
    uiState.showDebug = false;
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    uiState.showDebug = true;
#endif

    auto resetToLive = [&]() {
        WorldInit(world, liveSeed, liveTune, mapPath.c_str());
        acc = 0.0;
        prevTime = GetTime();
        statusMessage = "Live run (seed " + std::to_string(liveSeed) + ")";
    };

    auto applyActions = [&](const front::UiActions& a) {
        if (a.reset) {
            resetToLive();
        }

        if (a.saveTuning) {
            std::string tuneErr;
            if (front::SaveTuningFile(liveTune, userTunePath, &tuneErr)) {
                statusMessage = "Saved tuning -> " + userTunePath;
            } else {
                statusMessage = "Failed to save tuning: " + tuneErr;
            }
        }
        if (a.reloadTuning) {
            std::string tuneErr;
            if (front::LoadTuningFiles(liveTune, defaultTunePath, userTunePath, &tuneErr)) {
                statusMessage = "Reloaded tuning";
            } else {
                statusMessage = "Failed to reload tuning: " + tuneErr;
            }
        }
    };

    resetToLive();

    front::Camera cam;

    while (!WindowShouldClose()) {
        const double now = GetTime();
        double frameDt = now - prevTime;
        prevTime = now;
        if (frameDt < 0.0) {
            frameDt = 0.0;
        }
        if (frameDt > 0.25) {
            frameDt = 0.25; // after alt-tab / drag, never run hundreds of catch-up ticks
        }
        acc += frameDt;

        front::UiActions actions{};
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
        if (IsKeyPressed(KEY_F1)) {
            uiState.showDebug = !uiState.showDebug;
        }
#endif
        if (IsKeyPressed(KEY_R)) {
            actions.reset = true;
        }

        const InputCmd liveCmd = front::SampleInput();

        int steps = 0;
        while (acc >= DT_D && steps < 64) {
            InputCmd cmds[MAX_ACTORS] = {};
            cmds[0] = liveCmd;

            world.tune = liveTune;
            SimStep(world, cmds);
            acc -= DT_D;
            ++steps;
        }

        const float alpha = Clamp(static_cast<float>(acc / DT_D), 0.0f, 1.0f);

#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
        // Follow host DPI if the window moves to a monitor with a different scale.
        const Vector2 currentDpi = GetWindowScaleDPI();
        const float newScale = (currentDpi.y > 0.1f) ? currentDpi.y : 1.0f;
        if (std::fabs(newScale - uiScale) > 0.01f) {
            ImGui::GetStyle().ScaleAllSizes(newScale / uiScale);
            ImGui::GetStyle().FontScaleMain = newScale / baseUiScale;
            uiScale = newScale;
        }
#endif

        cam.screenW = GetScreenWidth();
        cam.screenH = GetScreenHeight();
        cam.FitWorld(static_cast<float>(MAP_W * TILE_SIZE), static_cast<float>(MAP_H * TILE_SIZE), 1.0f);

        front::HudInfo hud{};
        hud.fps = GetFPS();
        hud.tick = world.tick;

        uiState.fps = hud.fps;
        uiState.tick = hud.tick;
        uiState.alpha = alpha;
        uiState.weaponCount = static_cast<int>(weapons.weapons.size());
        uiState.abilityCount = static_cast<int>(abilities.abilities.size());
        uiState.statusMessage = statusMessage;

        BeginDrawing();
        ClearBackground(Color{236, 244, 252, 255}); // 明亮的浅蓝背景
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
        front::DrawWorld(world, alpha, cam, uiState.showDebug);
#else
        front::DrawWorld(world, alpha, cam, false);
#endif
        front::DrawHud(hud, cam, uiScale);
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
        if (uiState.showDebug) {
            rlImGuiBegin();
            front::DrawUi(world, liveTune, weapons, abilities, uiState, actions, uiScale);
            rlImGuiEnd();
        }
#endif
        EndDrawing();

        applyActions(actions);
    }

    front::audio::Shutdown();
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    rlImGuiShutdown();
#endif
    CloseWindow();
    return 0;
}

} // namespace sf
