#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include <raylib.h>
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
#include <imgui.h>
#include "rlImGui.h"
#endif

#include "front/app.h"
#include "front/audio.h"
#include "front/camera.h"
#include "front/hit_effect/hit_effect.h"
#include "front/input.h"
#include "front/render.h"
#include "front/tuning_io.h"
#include "front/ui.h"
#include "sim/ability.h"
#include "sim/skill/skill.h"
#include "sim/types.h"
#include "sim/weapon/weapons.h"
#include "sim/world.h"

namespace sf {

namespace {

constexpr double DT_D = 1.0 / static_cast<double>(TICK_RATE);
constexpr uint32_t kDefaultSeed = 1337u;

namespace fs = std::filesystem;

std::string EnsureTrailingSlash(std::string s) {
    if (!s.empty() && s.back() != '/' && s.back() != '\\') {
        s.push_back('/');
    }
    return s;
}

std::string BaseName(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string MapLabel(const std::string& path) {
    return path.empty() ? std::string("Built-in fallback") : BaseName(path);
}

// Windows 下 filesystem 生成反斜杠、拼接的默认路径用正斜杠；比较前统一。
std::string NormalizeSlashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

auto IsDir = [](const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec) && !ec;
};

#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
std::string Utf8FromPath(const fs::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path PathFromUtf8(const std::string& s) {
    const std::u8string u8(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u8);
}

auto PathExists = [](const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec) && !ec;
};

// 从起点向上找真正的项目根目录（带 .git，且有 config/ 与 assets/）。
// 仅 Debug 构建使用：调参面板保存时必须写回项目内的配置文件，
// 而不是 exe 旁由 CMake 复制的副本。
fs::path FindProjectRoot(const fs::path& start) {
    fs::path cur = start;
    for (int i = 0; i < 12; ++i) {
        if (PathExists(cur / ".git") && IsDir(cur / "assets/data/weapons") &&
            PathExists(cur / "config/default/tuning.json")) {
            return cur;
        }
        if (!cur.has_parent_path()) {
            break;
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) {
            break;
        }
        cur = parent;
    }
    return {};
}

// 枚举 assets/maps 下的可切换地图；第一项固定为内置回退地图。
// 编辑器另存的新地图只要放进该目录，下次启动即可在 Debug 面板中选中。
std::vector<front::MapEntry> DiscoverMaps(const fs::path& dir) {
    std::vector<front::MapEntry> entries;
    entries.push_back(front::MapEntry{"Built-in (fallback)", ""});
    std::error_code ec;
    if (!IsDir(dir)) {
        return entries;
    }
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        if (!fs::is_regular_file(p, ec) || ec) {
            continue;
        }
        std::string ext = p.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (ext != ".tmj" && ext != ".json" && ext != ".txt") {
            continue;
        }
        entries.push_back(front::MapEntry{Utf8FromPath(p.filename()), Utf8FromPath(p)});
    }
    std::sort(entries.begin() + 1, entries.end(),
              [](const front::MapEntry& a, const front::MapEntry& b) { return a.name < b.name; });
    return entries;
}
#endif

// Debug：优先定位源码仓库根目录，让 F1 面板保存写回项目文件；
// Release：始终以文件所在目录为准（当前工作目录优先，其次 exe 旁的副本）。
std::string ResolveRoot() {
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    std::error_code ec;
    const fs::path fromCwd = FindProjectRoot(fs::current_path(ec));
    if (!fromCwd.empty()) {
        return Utf8FromPath(fromCwd) + "/";
    }
    const char* debugAppDir = GetApplicationDirectory();
    if (debugAppDir != nullptr) {
        const fs::path fromExe = FindProjectRoot(PathFromUtf8(debugAppDir));
        if (!fromExe.empty()) {
            return Utf8FromPath(fromExe) + "/";
        }
    }
#endif

    if (IsDir("assets/data/weapons")) {
        return "";
    }
    const char* appDir = GetApplicationDirectory();
    if (appDir != nullptr) {
        std::string dir = EnsureTrailingSlash(appDir);
        if (IsDir(dir + "assets/data/weapons")) {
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
    const std::string defaultMapPath = root + "assets/maps/arena.tmj";
    std::string currentMapPath = defaultMapPath;
    const std::string weaponDirPath = root + "assets/data/weapons";
    const std::string abilityPath = root + "assets/data/abilities.json";
    const std::string tunePath = root + "config/default/tuning.json";

    std::string statusMessage;
    std::string err;

    WeaponDB weapons;
    if (!LoadWeaponsDir(weaponDirPath.c_str(), weapons, &err)) {
        statusMessage = "weapons dir: " + err;
        TraceLog(LOG_WARNING, "weapons dir: %s", err.c_str());
    } else {
        TraceLog(LOG_INFO, "Loaded %d weapons from %s", static_cast<int>(weapons.weapons.size()),
                 weaponDirPath.c_str());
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
    if (!front::LoadTuningFile(liveTune, tunePath, &err)) {
        statusMessage = "tuning: " + err;
        TraceLog(LOG_WARNING, "tuning: %s", err.c_str());
    }

    // --- Runtime state ---
    World world{};

    const uint32_t liveSeed = kDefaultSeed;
    double acc = 0.0;
    double prevTime = GetTime();

    // 渲染层已处理的最后一个命中事件序号；只消费模拟层写入的 HitEvent 环形缓冲。
    uint32_t processedHitSerial = 0;

    front::UiState uiState{};
    uiState.showDebug = false;
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    uiState.showDebug = true;
    uiState.maps = DiscoverMaps(fs::path(PathFromUtf8(root)) / "assets/maps");
    for (size_t i = 0; i < uiState.maps.size(); ++i) {
        if (NormalizeSlashes(uiState.maps[i].path) == NormalizeSlashes(currentMapPath)) {
            uiState.selectedMap = static_cast<int>(i);
            break;
        }
    }
    TraceLog(LOG_INFO, "Discovered %d switchable maps; initial: %s",
             static_cast<int>(uiState.maps.size()),
             uiState.maps[static_cast<size_t>(uiState.selectedMap)].name.c_str());
#endif
    // 默认预览刀剑类的 katana；找不到时用列表第一把。
    for (size_t i = 0; i < weapons.weapons.size(); ++i) {
        if (weapons.weapons[i].id == "katana") {
            uiState.selectedWeapon = static_cast<int>(i);
            break;
        }
    }

    auto applyPreviewWeapon = [&]() {
        if (weapons.weapons.empty()) {
            return;
        }
        const int count = static_cast<int>(weapons.weapons.size());
        if (uiState.selectedWeapon < 0) {
            uiState.selectedWeapon = 0;
        } else if (uiState.selectedWeapon >= count) {
            uiState.selectedWeapon = count - 1;
        }
        const WeaponDef& def = weapons.weapons[static_cast<size_t>(uiState.selectedWeapon)];
        const WeaponTuning& wt = def.pendulum;
        for (Actor& actor : world.actors) {
            if (actor.active != 0) {
                const bool weaponChanged = (actor.weaponKind != def.kind);
                if (weaponChanged) {
                    actor.weaponContactMask = 0;
                    actor.weaponHitMask = 0;
                    for (int i = 0; i < MAX_ACTORS; ++i) {
                        actor.weaponContacts[i] = WeaponContact{};
                    }
                }
                actor.weaponKind = def.kind;
                actor.weaponTuning = wt;
                actor.weaponDmg = def.dmg;
                actor.weaponSkills = def.weaponSkills;
                if (weaponChanged) {
                    // 先复制新武器的技能冷却配置，再重置技能运行状态与开局冷却。
                    ResetActorSkillState(actor);
                }
            }
        }
    };

    // 用指定地图重置世界（角色重生、tick 归零、特效清空）。
    auto loadWorld = [&](const char* path) {
        WorldInit(world, liveSeed, liveTune, path);
        applyPreviewWeapon();
        acc = 0.0;
        prevTime = GetTime();
        processedHitSerial = world.hitSerial;
        front::ClearHitEffects();
    };

    auto resetToLive = [&]() {
        loadWorld(currentMapPath.c_str());
        statusMessage = "Live run (seed " + std::to_string(liveSeed) + ")";
    };

    auto applyActions = [&](const front::UiActions& a) {
        if (a.reset) {
            resetToLive();
        }
        if (a.loadMap) {
            currentMapPath = a.mapPath;
            loadWorld(currentMapPath.c_str());
            uiState.currentMapName = MapLabel(currentMapPath);
            statusMessage = "Loaded map: " + uiState.currentMapName;
        }

        if (a.saveTuning) {
            std::string tuneErr;
            const bool tuneOk = front::SaveTuningFile(liveTune, tunePath, &tuneErr);
            bool weaponsOk = true;
            std::string weaponErr;
            for (const WeaponDef& w : weapons.weapons) {
                if (!SaveWeaponPendulumFile(w, &weaponErr)) {
                    weaponsOk = false;
                    break;
                }
            }
            if (tuneOk && weaponsOk) {
                statusMessage = "Saved tuning -> " + root + "config/default/tuning.json ; all weapon files";
            } else if (!tuneOk) {
                statusMessage = "Failed to save tuning: " + tuneErr;
            } else {
                statusMessage = "Failed to save weapon pendulum: " + weaponErr;
            }
        }
        if (a.reloadTuning) {
            std::string tuneErr;
            std::string weaponErr;
            const bool tuneOk = front::LoadTuningFile(liveTune, tunePath, &tuneErr);
            WeaponDB reloadedWeapons;
            const bool weaponsOk = LoadWeaponsDir(weaponDirPath.c_str(), reloadedWeapons, &weaponErr);
            if (tuneOk && weaponsOk) {
                weapons = reloadedWeapons;
                applyPreviewWeapon();
                statusMessage = "Reloaded tuning and weapon files";
            } else if (!tuneOk) {
                statusMessage = "Failed to reload tuning: " + tuneErr;
            } else {
                statusMessage = "Failed to reload weapon files: " + weaponErr;
            }
        }
    };

    uiState.currentMapName = MapLabel(currentMapPath);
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
        // R 只属于 Debug 构建的调参/重开快捷操作，Release 不响应。
        if (IsKeyPressed(KEY_R)) {
            actions.reset = true;
        }
#endif

        const InputCmd liveCmd = front::SampleInput();
        applyPreviewWeapon();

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

        // 消费模拟层新增的命中事件，按武器类型生成渲染层打击特效。
        if (world.hitSerial > processedHitSerial) {
            uint32_t startSerial = processedHitSerial + 1u;
            if (world.hitSerial - processedHitSerial > static_cast<uint32_t>(MAX_HIT_EVENTS)) {
                startSerial = world.hitSerial - static_cast<uint32_t>(MAX_HIT_EVENTS) + 1u;
            }
            for (uint32_t serial = startSerial; serial <= world.hitSerial; ++serial) {
                const HitEvent& event =
                    world.hitEvents[(serial - 1u) % static_cast<uint32_t>(MAX_HIT_EVENTS)];
                if (event.valid != 0 && event.serial == serial) {
                    front::SpawnHitEffect(event);
                }
            }
            processedHitSerial = world.hitSerial;
        }
        front::UpdateHitEffects(static_cast<float>(frameDt));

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
        // 游戏端地图展示区域固定为最大尺寸 40x22 的世界框（地图 UI 尺寸不随地图缩小而放大）；
        // 小地图始终锚定在左下角，只绘制其自身的 width x height 范围。
        cam.FitWorld(static_cast<float>(MAP_MAX_W * TILE_SIZE),
                     static_cast<float>(MAP_MAX_H * TILE_SIZE), 1.0f);

        front::HudInfo hud{};
        hud.fps = GetFPS();
        hud.tick = world.tick;
        {
            // D9 技能 HUD 只读取玩家角色（Actor 0）的技能状态，不反向影响模拟。
            const Actor& player = world.actors[0];
            const bool playerAlive = (player.active != 0 && player.dead == 0);
            const bool smallSupported = skill::HasSmallSkill(player.weaponKind);
            const bool ultSupported = skill::HasUltimate(player.weaponKind);
            const bool smallBusy = player.weaponThrown != 0 ||
                                   (player.weaponKind == WeaponKind::Katana &&
                                    player.katanaRushTicks > 0);
            hud.playerAlive = playerAlive;
            hud.smallSkillSupported = smallSupported;
            hud.ultimateSupported = ultSupported;
            hud.smallSkillReady = playerAlive && smallSupported &&
                                  player.skillCooldown == 0 && !smallBusy;
            hud.ultimateReady = playerAlive && ultSupported && player.ultimateCooldown == 0;
            hud.smallCooldown = std::max(0, player.skillCooldown);
            hud.smallCooldownTotal = std::max(1, player.weaponSkills.skillCooldownTicks);
            hud.ultimateCooldown = std::max(0, player.ultimateCooldown);
            hud.ultimateCooldownTotal = std::max(1, player.weaponSkills.ultimateCooldownTicks);
        }

        uiState.fps = hud.fps;
        uiState.tick = hud.tick;
        uiState.alpha = alpha;
        uiState.weaponCount = static_cast<int>(weapons.weapons.size());
        uiState.abilityCount = static_cast<int>(abilities.abilities.size());
        uiState.statusMessage = statusMessage;

        BeginDrawing();
        ClearBackground(Color{236, 244, 252, 255}); // 明亮的浅蓝背景
        front::DrawWorld(world, alpha, cam);
        front::DrawHitEffects(cam);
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
