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
#include "front/bot_host.h"
#include "front/camera.h"
#include "front/hit_effect/hit_effect.h"
#include "front/input.h"
#include "front/release/release_app.h"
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

std::string LowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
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
// 编辑器另存的新地图只要放进该目录树，下次启动即可在 Debug 面板中选中。
std::vector<front::MapEntry> DiscoverMaps(const fs::path& dir) {
    std::vector<front::MapEntry> entries;
    entries.push_back(front::MapEntry{"Built-in (fallback)", ""});
    std::error_code ec;
    if (!IsDir(dir)) {
        return entries;
    }
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec),
         end;
         !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        if (!fs::is_regular_file(p, ec) || ec) {
            continue;
        }
        std::string ext = Utf8FromPath(p.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (ext != ".tmj" && ext != ".json" && ext != ".txt") {
            continue;
        }
        std::error_code relEc;
        const fs::path rel = fs::relative(p, dir, relEc);
        std::string label = (!relEc && !rel.empty()) ? Utf8FromPath(rel) : Utf8FromPath(p.filename());
        std::replace(label.begin(), label.end(), '\\', '/');
        entries.push_back(front::MapEntry{label, Utf8FromPath(p)});
    }
    std::sort(entries.begin() + 1, entries.end(),
              [](const front::MapEntry& a, const front::MapEntry& b) { return a.name < b.name; });
    return entries;
}

// Debug CLI `map <name>`：按路径/文件名/相对路径（忽略大小写）在已发现地图中查找。
std::string ResolveDebugMapArg(const std::string& root, const std::string& name,
                               const std::vector<front::MapEntry>& maps) {
    if (name.empty()) {
        return {};
    }
    std::error_code ec;
    const fs::path raw = PathFromUtf8(name);
    if (fs::is_regular_file(raw, ec) && !ec) {
        return Utf8FromPath(fs::absolute(raw, ec));
    }
    if (raw.is_relative()) {
        const fs::path underRoot = PathFromUtf8(root) / raw;
        ec.clear();
        if (fs::is_regular_file(underRoot, ec) && !ec) {
            return Utf8FromPath(fs::absolute(underRoot, ec));
        }
    }
    const std::string target = LowerAscii(NormalizeSlashes(name));
    for (const front::MapEntry& entry : maps) {
        if (entry.path.empty()) {
            continue;
        }
        const fs::path p = PathFromUtf8(entry.path);
        const std::string rel = LowerAscii(NormalizeSlashes(entry.name));
        const std::string filename = LowerAscii(Utf8FromPath(p.filename()));
        const std::string stem = LowerAscii(Utf8FromPath(p.stem()));
        if (rel == target || filename == target || stem == target) {
            return entry.path;
        }
        const size_t dot = rel.rfind('.');
        if (dot != std::string::npos && rel.substr(0, dot) == target) {
            return entry.path;
        }
        const size_t fdot = filename.rfind('.');
        if (fdot != std::string::npos && filename.substr(0, fdot) == target) {
            return entry.path;
        }
    }
    return {};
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

// 设置标题栏 / 任务栏图标。必须在 InitWindow 之后调用（SetWindowIcon 需要有效窗口句柄），
// 但要在窗口显示之前，避免默认图标一闪而过。
void ApplyWindowIcon(const std::string& root) {
    const std::string path = root + "assets/icon.png";
    if (!FileExists(path.c_str())) {
        TraceLog(LOG_WARNING, "StickFight: window icon not found: %s", path.c_str());
        return;
    }
    Image icon = LoadImage(path.c_str());
    if (icon.data != nullptr) {
        SetWindowIcon(icon); // raylib 内部会复制像素数据，可立即释放
        UnloadImage(icon);
    }
}

} // namespace

int RunApp(int argc, char** argv) {
    std::vector<std::string> cliArgs;
    for (int i = 1; i < argc && argv != nullptr; ++i) {
        if (argv[i] != nullptr) {
            cliArgs.emplace_back(argv[i]);
        }
    }
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT | FLAG_MSAA_4X_HINT | FLAG_WINDOW_HIDDEN);
    InitWindow(1280, 800, "StickFight");
    if (!IsWindowReady()) {
        TraceLog(LOG_ERROR, "StickFight: failed to create window");
        return 1;
    }

    const std::string root = ResolveRoot();
    ApplyWindowIcon(root);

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
    // D11 Bot 动态模块：扫描 exe 旁 / 项目根 / cwd 下的 bots/ 目录。
    front::BotHost botHost;
    std::vector<std::string> botDirs;
    {
        const char* appDir = GetApplicationDirectory();
        if (appDir != nullptr) {
            botDirs.push_back(EnsureTrailingSlash(appDir) + "bots");
        }
        if (!root.empty()) {
            botDirs.push_back(EnsureTrailingSlash(root) + "bots");
        }
        botDirs.push_back("bots");
    }
    auto refreshBotModules = [&](bool initial, std::string* outErr) {
        std::string botErr;
        const int loaded = botHost.Discover(botDirs, &botErr);
        uiState.botModules.clear();
        for (int i = 0; i < loaded; ++i) {
            uiState.botModules.push_back(botHost.ModuleName(i));
        }
        const int previous = uiState.selectedBotModule;
        int selected = 0;
        if (!initial) {
            selected = (previous > 0 && previous <= loaded) ? previous : 0;
        }
        uiState.selectedBotModule = selected;
        if (outErr != nullptr) {
            *outErr = botErr;
        }
        return loaded;
    };
    {
        std::string botErr;
        refreshBotModules(true, &botErr);
        if (!botErr.empty()) {
            TraceLog(LOG_WARNING, "bot modules: %s", botErr.c_str());
        }
        TraceLog(LOG_INFO, "Loaded %d bot module(s)", botHost.ModuleCount());
    }

#if !defined(SF_DEBUG_UI) || !SF_DEBUG_UI
    // D13：Release 走完整菜单/对局流程；Debug 继续使用下方 F1 调参直开流程。
    {
        const int releaseCode = front::RunReleaseApp(root, weapons, liveTune, botHost, cliArgs);
        botHost.Shutdown();
        front::audio::Shutdown();
        CloseWindow();
        return releaseCode;
    }
#else
    // --- Runtime state (Debug harness only) ---
    World world{};

    const uint32_t liveSeed = kDefaultSeed;
    uint32_t matchRoll = 0;
    double acc = 0.0;
    double prevTime = GetTime();

    // 渲染层已处理的最后一个命中事件序号；只消费模拟层写入的 HitEvent 环形缓冲。
    uint32_t processedHitSerial = 0;

    // 默认预览刀剑类的 katana；找不到时用列表第一把。
    for (size_t i = 0; i < weapons.weapons.size(); ++i) {
        if (weapons.weapons[i].id == "katana") {
            uiState.selectedWeapon = static_cast<int>(i);
            break;
        }
    }

    auto assignWeaponDef = [&](Actor& actor, const WeaponDef& def, bool forceReset) {
        const bool weaponChanged = (actor.weaponKind != def.kind);
        if (weaponChanged) {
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
        if (weaponChanged || forceReset) {
            // 先复制新武器的技能冷却配置，再重置技能运行状态与开局冷却。
            ResetActorSkillState(actor);
        }
    };

    // 开局分配武器：人机 1v3 玩家使用预览武器（蓝），红色敌人随机武器；多人统一预览武器。
    auto applyMatchWeapons = [&]() {
        if (weapons.weapons.empty()) {
            return;
        }
        const int count = static_cast<int>(weapons.weapons.size());
        if (uiState.selectedWeapon < 0) {
            uiState.selectedWeapon = 0;
        } else if (uiState.selectedWeapon >= count) {
            uiState.selectedWeapon = count - 1;
        }
        const int selectedIndex = uiState.selectedWeapon;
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
            int weaponIndex = selectedIndex;
            if (world.match.mode == MATCH_BOT_1V3 && world.match.actorTeam[i] != 0) {
                weaponIndex = static_cast<int>(NextRandom(rng) % static_cast<uint32_t>(count));
            }
            assignWeaponDef(actor, weapons.weapons[static_cast<size_t>(weaponIndex)], true);
        }
    };

    // 每帧同步武器调参预览：玩家/多人角色跟随预览武器；人机敌人保持随机到的武器，
    // 只从数据表同步该武器最新的 pendulum / 伤害 / 技能参数。
    auto applyWeaponsLive = [&]() {
        if (weapons.weapons.empty()) {
            return;
        }
        const int count = static_cast<int>(weapons.weapons.size());
        if (uiState.selectedWeapon < 0) {
            uiState.selectedWeapon = 0;
        } else if (uiState.selectedWeapon >= count) {
            uiState.selectedWeapon = count - 1;
        }
        const WeaponDef& selectedDef = weapons.weapons[static_cast<size_t>(uiState.selectedWeapon)];
        for (int i = 0; i < MAX_ACTORS; ++i) {
            Actor& actor = world.actors[i];
            if (actor.active == 0) {
                continue;
            }
            const bool useSelected =
                (world.match.mode == MATCH_MULTIPLAYER) || (i == 0);
            if (useSelected) {
                assignWeaponDef(actor, selectedDef, false);
            } else {
                for (const WeaponDef& def : weapons.weapons) {
                    if (def.kind == actor.weaponKind) {
                        actor.weaponTuning = def.pendulum;
                        actor.weaponDmg = def.dmg;
                        actor.weaponSkills = def.weaponSkills;
                        break;
                    }
                }
            }
        }
    };

    auto buildBotParams = [&]() {
        SfBotParams params{};
        params.structSize = static_cast<uint32_t>(sizeof(SfBotParams));
        params.reactionTicks = uiState.botReactionTicks;
        params.aimNoiseRadians = uiState.botAimNoiseRad;
        params.decisionTicks = uiState.botDecisionTicks;
        params.useSkills = uiState.botUseSkills ? 1 : 0;
        return params;
    };

    auto effectiveControl = [&](int actorIndex) -> int {
        if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
            return ACTOR_CONTROL_IDLE;
        }
        if (world.match.actorActive[actorIndex] == 0) {
            return ACTOR_CONTROL_IDLE;
        }
        if (world.match.mode == MATCH_BOT_1V3 && actorIndex == 0) {
            return ACTOR_CONTROL_HUMAN; // 人机模式固定用户操控蓝色角色
        }
        return uiState.actorControl[actorIndex];
    };

    auto rebuildBots = [&]() {
        botHost.DestroyAll();
        const int choice = uiState.selectedBotModule;
        const int moduleCount = botHost.ModuleCount();
        if (choice < 1 || choice > moduleCount) {
            return; // Idle / 模块不可用：Bot 槽位输出空 InputCmd（不动）
        }
        for (int i = 0; i < MAX_ACTORS; ++i) {
            if (effectiveControl(i) != ACTOR_CONTROL_BOT) {
                continue;
            }
            uint32_t botSeed =
                world.seed ^ world.match.rollSeed ^ (0x9E3779B9u * static_cast<uint32_t>(i + 1));
            if (botSeed == 0u) {
                botSeed = 0x9E3779B9u;
            }
            std::string botErr;
            if (!botHost.CreateInstance(choice - 1, i, botSeed, &botErr)) {
                statusMessage = "Bot init failed: " + botErr;
            }
        }
    };

    int lastControl[MAX_ACTORS] = {-1, -1, -1, -1};
    int lastBotSelection = -1;
    auto rememberBotConfig = [&]() {
        for (int i = 0; i < MAX_ACTORS; ++i) {
            lastControl[i] = effectiveControl(i);
        }
        lastBotSelection = uiState.selectedBotModule;
    };
    auto syncBotsLive = [&]() {
        bool changed = (uiState.selectedBotModule != lastBotSelection);
        for (int i = 0; i < MAX_ACTORS; ++i) {
            if (effectiveControl(i) != lastControl[i]) {
                changed = true;
            }
        }
        if (changed) {
            rebuildBots();
            rememberBotConfig();
        }
    };

    auto nextShuffleSeed = [&]() -> uint32_t {
        ++matchRoll;
        uint32_t h = liveSeed ^ (matchRoll * 0x9E3779B1u);
        if (h == 0u) {
            h = 0x9E3779B9u;
        }
        return h;
    };

    // 用指定地图重置世界（角色重生、tick 归零、特效清空），按当前面板对局设置解析出生点。
    auto loadWorld = [&](const char* path) {
        MatchSetup setup{};
        setup.mode = (uiState.matchMode == MATCH_MULTIPLAYER) ? MATCH_MULTIPLAYER : MATCH_BOT_1V3;
        const int multiPlayers = std::clamp(uiState.multiPlayerCount, 2, MAX_ACTORS);
        uiState.multiPlayerCount = multiPlayers;
        setup.playerCount = static_cast<uint8_t>(multiPlayers);
        setup.shuffleSeed = nextShuffleSeed();
        WorldInit(world, liveSeed, liveTune, path, &setup);
        applyMatchWeapons();
        rebuildBots();
        rememberBotConfig();
        acc = 0.0;
        prevTime = GetTime();
        processedHitSerial = world.hitSerial;
        front::ClearHitEffects();
        front::ResetInputState();
    };

    auto resetToLive = [&]() {
        loadWorld(currentMapPath.c_str());
        statusMessage = "Live run (seed " + std::to_string(liveSeed) + ", roll " +
                        std::to_string(matchRoll) + ", mode " +
                        ((world.match.mode == MATCH_MULTIPLAYER) ? "multiplayer" : "bot 1v3") + ")";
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
        if (a.applyMatch) {
            resetToLive();
            statusMessage = "Applied match settings (roll " + std::to_string(matchRoll) + ")";
        }
        if (a.reloadBots) {
            std::string botErr;
            const int loaded = refreshBotModules(false, &botErr);
            rebuildBots();
            rememberBotConfig();
            statusMessage = "Loaded " + std::to_string(loaded) + " bot module(s)";
            if (!botErr.empty()) {
                statusMessage += " | " + botErr;
            }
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
                applyWeaponsLive();
                statusMessage = "Reloaded tuning and weapon files";
            } else if (!tuneOk) {
                statusMessage = "Failed to reload tuning: " + tuneErr;
            } else {
                statusMessage = "Failed to reload weapon files: " + weaponErr;
            }
        }
    };

    // Debug CLI `map <name>`：直接以 3 Bot 模式载入指定地图（Bot 静止，仅玩家操控）。
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    {
        std::string cliMapName;
        for (size_t i = 0; i + 1 < cliArgs.size(); ++i) {
            if (cliArgs[i] == "map") {
                cliMapName = cliArgs[i + 1];
                break;
            }
        }
        if (!cliMapName.empty()) {
            const std::string resolved = ResolveDebugMapArg(root, cliMapName, uiState.maps);
            if (!resolved.empty()) {
                currentMapPath = resolved;
                uiState.selectedBotModule = 0; // Idle：Bot 不行动
                for (size_t i = 0; i < uiState.maps.size(); ++i) {
                    if (NormalizeSlashes(uiState.maps[i].path) == NormalizeSlashes(currentMapPath)) {
                        uiState.selectedMap = static_cast<int>(i);
                        break;
                    }
                }
                TraceLog(LOG_INFO, "CLI map test mode on %s", currentMapPath.c_str());
            } else {
                statusMessage = "Map not found: " + cliMapName;
                TraceLog(LOG_WARNING, "CLI map not found: %s", cliMapName.c_str());
            }
        }
    }
#endif

    uiState.currentMapName = MapLabel(currentMapPath);
    resetToLive();

    front::Camera cam;

    while (!WindowShouldClose()) {
        front::SetImeSuppressed(true);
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
        front::PollInput();
        applyWeaponsLive();
        syncBotsLive();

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

        int steps = 0;
        while (acc >= DT_D && steps < 64) {
            InputCmd cmds[MAX_ACTORS] = {};
            const InputCmd humanCmd = front::ConsumeInput();
            world.tune = liveTune;
            const SfBotParams botParams = buildBotParams();
            const int botChoice = uiState.selectedBotModule;
            const int botModuleCount = botHost.ModuleCount();
            for (int i = 0; i < MAX_ACTORS; ++i) {
                const int control = effectiveControl(i);
                if (control == ACTOR_CONTROL_HUMAN) {
                    // 当前仅 Actor 0 接入本地键盘；正常多人其余人类槽位保留待输入映射。
                    if (i == 0) {
                        cmds[i] = humanCmd;
                    }
                } else if (control == ACTOR_CONTROL_BOT) {
                    if (botChoice >= 1 && botChoice <= botModuleCount) {
                        cmds[i] = botHost.Think(botChoice - 1, i, world, botParams);
                    }
                }
            }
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
        cam.FitWorld(static_cast<float>(std::max(world.map.width, 1) * TILE_SIZE),
                     static_cast<float>(std::max(world.map.height, 1) * TILE_SIZE), 1.0f);

        front::HudInfo hud{};
        hud.fps = GetFPS();
        hud.tick = world.tick;
        {
            // D9 技能 HUD 只读取玩家角色（Actor 0）的技能状态，不反向影响模拟。
            const Actor& player = world.actors[0];
            const bool playerAlive = (player.active != 0 && player.dead == 0);
            const bool smallBusy = player.weaponThrown != 0 ||
                                   (player.weaponKind == WeaponKind::Katana &&
                                    player.katanaRushTicks > 0);
            hud.playerAlive = playerAlive;
            hud.smallSkillReady = playerAlive && player.skillCooldown == 0 && !smallBusy;
            hud.ultimateReady = playerAlive && player.ultimateCooldown == 0;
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

    front::SetImeSuppressed(false);
    front::audio::Shutdown();
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    rlImGuiShutdown();
#endif
    CloseWindow();
    return 0;
#endif
}

} // namespace sf
