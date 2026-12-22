// StickFight 无头武器平衡测试工具。
//
// 目标：不依赖 raylib / 窗口 / 音频，直接驱动 deterministic 模拟层与 Bot 动态模块，
// 批量运行 1v1 对局并输出：
//   - 每把武器的综合胜率分数、Wilson 95% 置信区间、Bradley-Terry 相对评分；
//   - 两两武器对位矩阵与最失衡对位；
//   - 平均时长、伤害、命中事件、技能施放次数、平均获胜用时等过程指标；
//   - 可选的 CSV / Markdown / JSON 报告。
//
// 对局设计：对每个无序武器组合 {A, B} 运行若干轮；每轮先让 A 在 actor0、B 在 actor1，
// 再交换位置用同一随机种子和地图再打一局，抵消出生点/朝向偏差。A==B 的镜像对局单独
// 统计，不计入综合胜率与 BT 评分，避免人为把每把武器拉回 50%。

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "front/bot_host.h"
#include "sim/bot_api.h"
#include "sim/skill/skill.h"
#include "sim/types.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/weapon/weapons.h"
#include "sim/world.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

std::string Utf8FromPath(const fs::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path PathFromUtf8(const std::string& s) {
    const std::u8string u8(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u8);
}

std::string LowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

std::string NormalizeSlashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

std::string Trim(std::string s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
        --e;
    }
    return s.substr(b, e - b);
}

std::vector<std::string> SplitCommaList(const std::string& text) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= text.size()) {
        size_t comma = text.find(',', start);
        if (comma == std::string::npos) {
            comma = text.size();
        }
        const std::string item = Trim(text.substr(start, comma - start));
        if (!item.empty()) {
            out.push_back(item);
        }
        if (comma == text.size()) {
            break;
        }
        start = comma + 1;
    }
    return out;
}

template <typename... Args>
std::string Fmt(const char* fmt, Args... args) {
    const int needed = std::snprintf(nullptr, 0, fmt, args...);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    std::snprintf(out.data(), out.size() + 1, fmt, args...);
    return out;
}

uint32_t MixSeed(uint32_t a, uint32_t b) {
    uint32_t x = a ^ (b + 0x9E3779B9u + (a << 6) + (a >> 2));
    if (x == 0u) {
        x = 0x9E3779B9u;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (x == 0u) {
        x = 0x9E3779B9u;
    }
    return x;
}

bool ParseIntStrict(const std::string& s, int& out) {
    if (s.empty()) {
        return false;
    }
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0' || value < std::numeric_limits<int>::min() ||
        value > std::numeric_limits<int>::max()) {
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

bool ParseU32Strict(const std::string& s, uint32_t& out) {
    if (s.empty() || s[0] == '-') {
        return false;
    }
    char* end = nullptr;
    errno = 0;
    const unsigned long long value = std::strtoull(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0' ||
        value > static_cast<unsigned long long>(std::numeric_limits<uint32_t>::max())) {
        return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

bool ParseDoubleStrict(const std::string& s, double& out) {
    if (s.empty()) {
        return false;
    }
    char* end = nullptr;
    errno = 0;
    const double value = std::strtod(s.c_str(), &end);
    if (errno != 0 || end == s.c_str() || *end != '\0' || !std::isfinite(value)) {
        return false;
    }
    out = value;
    return true;
}

fs::path ExecutableDir(const char* argv0) {
#if defined(_WIN32)
    wchar_t buffer[32768];
    const DWORD len = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (len > 0 && len < std::size(buffer)) {
        return fs::path(std::wstring(buffer, len)).parent_path();
    }
#else
    std::error_code ec;
    const fs::path proc = fs::read_symlink("/proc/self/exe", ec);
    if (!ec && !proc.empty()) {
        return proc.parent_path();
    }
#endif
    if (argv0 != nullptr && argv0[0] != '\0') {
        fs::path p = PathFromUtf8(argv0);
        if (!p.is_absolute()) {
            p = fs::current_path() / p;
        }
        return p.parent_path();
    }
    return fs::current_path();
}

fs::path ResolveRoot(const std::string& explicitRoot, const char* argv0) {
    std::vector<fs::path> starts;
    if (!explicitRoot.empty()) {
        fs::path p = PathFromUtf8(explicitRoot);
        if (!p.is_absolute()) {
            p = fs::current_path() / p;
        }
        starts.push_back(p);
    }
    starts.push_back(fs::current_path());
    starts.push_back(ExecutableDir(argv0));

    for (const fs::path& start : starts) {
        std::error_code ec;
        fs::path cur = fs::absolute(start, ec);
        if (ec) {
            cur = start;
        }
        for (int depth = 0; depth < 8; ++depth) {
            if (fs::exists(cur / "assets" / "data" / "weapons", ec) && !ec &&
                fs::exists(cur / "assets" / "maps", ec) && !ec) {
                return cur;
            }
            const fs::path parent = cur.parent_path();
            if (parent == cur || parent.empty()) {
                break;
            }
            cur = parent;
        }
    }
    return {};
}

struct Options {
    bool help = false;
    bool listWeapons = false;
    bool listMaps = false;
    bool quiet = false;
    bool showMatrix = true;
    bool useSkills = true;

    std::string root;
    std::string weaponsArg;
    std::string mapsArg;
    std::string botDir;
    std::string botModule;
    std::string outDir;

    int rounds = 1;
    int maxSeconds = 45;
    uint32_t seed = 1337u;
    int reactionTicks = SF_BOT_DEFAULT_REACTION_TICKS;
    double aimNoise = SF_BOT_DEFAULT_AIM_NOISE_RADIANS;
    int decisionTicks = SF_BOT_DEFAULT_DECISION_TICKS;
    double bandLow = 0.45;
    double bandHigh = 0.55;
};

void PrintUsage() {
    std::printf(
        "StickFightBalance - headless weapon balance benchmark\n"
        "\n"
        "Usage:\n"
        "  StickFightBalance [options]\n"
        "\n"
        "Core options:\n"
        "  --root <dir>             Project root (auto-detected from cwd/exe)\n"
        "  --weapons <list|all>     Comma-separated weapon ids, or all (default all)\n"
        "  --maps <list|all>        Comma-separated map stems/names, or all (default arena)\n"
        "  --rounds <N>             Rounds per unordered weapon pair (default 1; each\n"
        "                           non-mirror round plays both sides on the same seed/map;\n"
        "                           increase for narrower confidence intervals)\n"
        "  --max-seconds <N>        Per-match time limit in seconds (default 45)\n"
        "  --seed <N>               Base deterministic seed (default 1337)\n"
        "  --band <low,high>        Target win-score band in percent (default 45,55)\n"
        "\n"
        "Bot options (passed through SfBotParams):\n"
        "  --reaction <ticks>       Reaction delay ticks (default %d)\n"
        "  --aim-noise <rad>        Aim noise radians (default %.2f)\n"
        "  --decision <ticks>       Decision interval ticks (default %d)\n"
        "  --no-skills              Disable M / Space skills for bots\n"
        "  --bot-dir <dir>          Explicit bots directory (default exe/cwd/root bots/)\n"
        "  --bot-module <name|N>    Bot module name or 1-based index (default first)\n"
        "\n"
        "Output options:\n"
        "  --out <dir>              Write weapons.csv, matchups.csv, matches.csv,\n"
        "                           summary.md and report.json into <dir>\n"
        "  --no-matrix              Do not print the full matchup matrix\n"
        "  --quiet                  Suppress progress output on stderr\n"
        "  --list-weapons           List loaded weapons and exit\n"
        "  --list-maps              List discovered maps and exit\n"
        "  -h, --help               Show this help\n",
        SF_BOT_DEFAULT_REACTION_TICKS, static_cast<double>(SF_BOT_DEFAULT_AIM_NOISE_RADIANS),
        SF_BOT_DEFAULT_DECISION_TICKS);
}

bool ParseArgs(int argc, char** argv, Options& opt, std::string& err) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto requireValue = [&](std::string& out) -> bool {
            if (i + 1 >= argc) {
                err = "missing value for " + arg;
                return false;
            }
            out = argv[++i];
            return true;
        };
        auto requireInt = [&](int& out) -> bool {
            std::string value;
            if (!requireValue(value)) {
                return false;
            }
            if (!ParseIntStrict(value, out)) {
                err = "invalid integer for " + arg + ": " + value;
                return false;
            }
            return true;
        };
        auto requireU32 = [&](uint32_t& out) -> bool {
            std::string value;
            if (!requireValue(value)) {
                return false;
            }
            if (!ParseU32Strict(value, out)) {
                err = "invalid unsigned integer for " + arg + ": " + value;
                return false;
            }
            return true;
        };
        auto requireDouble = [&](double& out) -> bool {
            std::string value;
            if (!requireValue(value)) {
                return false;
            }
            if (!ParseDoubleStrict(value, out)) {
                err = "invalid number for " + arg + ": " + value;
                return false;
            }
            return true;
        };

        if (arg == "-h" || arg == "--help") {
            opt.help = true;
        } else if (arg == "--list-weapons") {
            opt.listWeapons = true;
        } else if (arg == "--list-maps") {
            opt.listMaps = true;
        } else if (arg == "--quiet") {
            opt.quiet = true;
        } else if (arg == "--no-skills") {
            opt.useSkills = false;
        } else if (arg == "--no-matrix") {
            opt.showMatrix = false;
        } else if (arg == "--root") {
            if (!requireValue(opt.root)) return false;
        } else if (arg == "--weapons") {
            if (!requireValue(opt.weaponsArg)) return false;
        } else if (arg == "--maps") {
            if (!requireValue(opt.mapsArg)) return false;
        } else if (arg == "--bot-dir") {
            if (!requireValue(opt.botDir)) return false;
        } else if (arg == "--bot-module") {
            if (!requireValue(opt.botModule)) return false;
        } else if (arg == "--out") {
            if (!requireValue(opt.outDir)) return false;
        } else if (arg == "--rounds") {
            if (!requireInt(opt.rounds)) return false;
        } else if (arg == "--max-seconds") {
            if (!requireInt(opt.maxSeconds)) return false;
        } else if (arg == "--seed") {
            if (!requireU32(opt.seed)) return false;
        } else if (arg == "--reaction") {
            if (!requireInt(opt.reactionTicks)) return false;
        } else if (arg == "--decision") {
            if (!requireInt(opt.decisionTicks)) return false;
        } else if (arg == "--aim-noise") {
            if (!requireDouble(opt.aimNoise)) return false;
        } else if (arg == "--band") {
            std::string value;
            if (!requireValue(value)) return false;
            const size_t comma = value.find(',');
            if (comma == std::string::npos) {
                err = "--band expects low,high (e.g. 45,55)";
                return false;
            }
            double lo = 0.0;
            double hi = 0.0;
            if (!ParseDoubleStrict(Trim(value.substr(0, comma)), lo) ||
                !ParseDoubleStrict(Trim(value.substr(comma + 1)), hi)) {
                err = "invalid --band value: " + value;
                return false;
            }
            if (hi <= 1.0 && lo <= 1.0) {
                lo *= 100.0;
                hi *= 100.0;
            }
            if (lo < 0.0 || hi > 100.0 || lo >= hi) {
                err = "--band range must satisfy 0 <= low < high <= 100";
                return false;
            }
            opt.bandLow = lo / 100.0;
            opt.bandHigh = hi / 100.0;
        } else {
            err = "unknown option: " + arg;
            return false;
        }
    }
    if (opt.rounds < 1) {
        err = "--rounds must be >= 1";
        return false;
    }
    if (opt.maxSeconds < 1) {
        err = "--max-seconds must be >= 1";
        return false;
    }
    if (opt.reactionTicks < 0 || opt.decisionTicks < 0 || opt.aimNoise < 0.0) {
        err = "bot parameters must be non-negative";
        return false;
    }
    return true;
}

struct MapEntry {
    std::string name; // 相对 assets/maps 的路径或 "builtin"
    std::string path; // 空表示内置回退地图
};

std::vector<MapEntry> DiscoverMaps(const fs::path& root) {
    std::vector<MapEntry> entries;
    entries.push_back(MapEntry{"builtin", ""});
    const fs::path mapsDir = root / "assets" / "maps";
    std::error_code ec;
    if (!fs::is_directory(mapsDir, ec) || ec) {
        return entries;
    }
    for (fs::recursive_directory_iterator it(mapsDir, fs::directory_options::skip_permission_denied, ec),
         end;
         !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        std::error_code fileEc;
        if (!fs::is_regular_file(p, fileEc) || fileEc) {
            continue;
        }
        const std::string ext = LowerAscii(Utf8FromPath(p.extension()));
        if (ext != ".tmj" && ext != ".json") {
            continue;
        }
        std::error_code relEc;
        const fs::path rel = fs::relative(p, mapsDir, relEc);
        std::string label = (!relEc && !rel.empty()) ? Utf8FromPath(rel) : Utf8FromPath(p.filename());
        label = NormalizeSlashes(label);
        entries.push_back(MapEntry{label, Utf8FromPath(fs::absolute(p, relEc))});
    }
    std::sort(entries.begin() + 1, entries.end(),
              [](const MapEntry& a, const MapEntry& b) { return a.name < b.name; });
    return entries;
}

bool ResolveMapList(const Options& opt, const std::vector<MapEntry>& all,
                    std::vector<MapEntry>& out, std::string& err) {
    out.clear();
    if (all.empty()) {
        err = "no map entries available";
        return false;
    }
    std::string arg = Trim(opt.mapsArg);
    if (arg.empty()) {
        arg = "arena";
    }
    if (LowerAscii(arg) == "all") {
        for (const MapEntry& entry : all) {
            if (!entry.path.empty()) {
                out.push_back(entry);
            }
        }
        if (out.empty()) {
            out.push_back(all.front());
        }
        return true;
    }
    for (const std::string& raw : SplitCommaList(arg)) {
        const std::string target = LowerAscii(NormalizeSlashes(raw));
        bool found = false;
        // 直接路径（相对当前目录或项目根目录）。
        std::error_code ec;
        std::vector<fs::path> candidates{PathFromUtf8(raw)};
        if (!opt.root.empty()) {
            candidates.push_back(PathFromUtf8(opt.root) / PathFromUtf8(raw));
        }
        for (const fs::path& candidate : candidates) {
            if (fs::is_regular_file(candidate, ec) && !ec) {
                const fs::path abs = fs::absolute(candidate, ec);
                out.push_back(MapEntry{Utf8FromPath(abs.filename()), Utf8FromPath(abs)});
                found = true;
                break;
            }
        }
        if (found) {
            continue;
        }
        for (const MapEntry& entry : all) {
            const fs::path p = PathFromUtf8(entry.path);
            const std::string name = LowerAscii(NormalizeSlashes(entry.name));
            const std::string filename = LowerAscii(Utf8FromPath(p.filename()));
            const std::string stem = LowerAscii(Utf8FromPath(p.stem()));
            if (name == target || filename == target || stem == target) {
                out.push_back(entry);
                found = true;
                break;
            }
        }
        if (!found) {
            err = "map not found: " + raw;
            return false;
        }
    }
    return !out.empty();
}

bool ResolveWeaponList(const Options& opt, const sf::WeaponDB& db,
                       std::vector<const sf::WeaponDef*>& out, std::string& err) {
    out.clear();
    const std::string arg = Trim(opt.weaponsArg);
    if (arg.empty() || LowerAscii(arg) == "all") {
        for (const sf::WeaponDef& w : db.weapons) {
            out.push_back(&w);
        }
        if (out.empty()) {
            err = "weapon database is empty";
            return false;
        }
        return true;
    }
    std::set<std::string> seen;
    for (const std::string& id : SplitCommaList(arg)) {
        const std::string key = LowerAscii(id);
        if (seen.count(key) != 0) {
            continue;
        }
        const sf::WeaponDef* found = nullptr;
        for (const sf::WeaponDef& w : db.weapons) {
            if (LowerAscii(w.id) == key) {
                found = &w;
                break;
            }
        }
        if (found == nullptr) {
            err = "weapon not found: " + id;
            return false;
        }
        seen.insert(key);
        out.push_back(found);
    }
    if (out.empty()) {
        err = "no weapons selected";
        return false;
    }
    return true;
}

void ApplyWeaponDef(sf::World& world, sf::Actor& actor, const sf::WeaponDef& def) {
    // 与前端 release ApplyWeaponDef(..., resetPose=true) 保持一致。
    actor.weaponContactMask = 0;
    actor.weaponHitMask = 0;
    for (int i = 0; i < sf::MAX_ACTORS; ++i) {
        actor.weaponContacts[i] = sf::WeaponContact{};
    }
    actor.weaponKind = def.kind;
    actor.weaponTuning = def.pendulum;
    actor.weaponDmg = def.dmg;
    actor.weaponSkills = def.weaponSkills;
    sf::ResetActorSkillState(actor);
    sf::InitWeaponPose(world, actor);
}

struct MatchResult {
    int index = 0;
    int weaponIndex[2] = {0, 0};
    std::string mapName;
    uint32_t seed = 0;
    bool timedOut = false;
    int winnerActor = -1; // 0/1；-1 表示平局/超时
    int durationTicks = 0;
    int finalHp[2] = {0, 0};
    int damageDealt[2] = {0, 0};
    int envDamage[2] = {0, 0};
    int hits[2] = {0, 0};
    int smallCasts[2] = {0, 0};
    int ultCasts[2] = {0, 0};
};

void ConsumeHitEvents(const sf::World& world, uint32_t& processedSerial, int hits[2]) {
    if (world.hitSerial <= processedSerial) {
        return;
    }
    uint32_t start = processedSerial + 1u;
    if (world.hitSerial - processedSerial > static_cast<uint32_t>(sf::MAX_HIT_EVENTS)) {
        start = world.hitSerial - static_cast<uint32_t>(sf::MAX_HIT_EVENTS) + 1u;
    }
    for (uint32_t serial = start; serial <= world.hitSerial; ++serial) {
        const sf::HitEvent& event =
            world.hitEvents[(serial - 1u) % static_cast<uint32_t>(sf::MAX_HIT_EVENTS)];
        if (event.valid == 0 || event.serial != serial) {
            continue;
        }
        if (event.effectKind != sf::HIT_EVENT_DAMAGE) {
            continue; // 烟雾/消散事件不算命中
        }
        if (event.attackerIndex < 2) {
            ++hits[event.attackerIndex];
        }
    }
    processedSerial = world.hitSerial;
}

class MatchRunner {
public:
    MatchRunner(sf::front::BotHost& host, int moduleIndex, const sf::Tuning& tune,
                const std::vector<const sf::WeaponDef*>& weapons,
                const std::vector<MapEntry>& maps, int maxTicks, const SfBotParams& botParams,
                bool quiet, int totalMatches)
        : host_(host),
          moduleIndex_(moduleIndex),
          tune_(tune),
          weapons_(weapons),
          maps_(maps),
          maxTicks_(maxTicks),
          botParams_(botParams),
          quiet_(quiet),
          totalMatches_(totalMatches) {}

    MatchResult Run(int index, int weaponActor0, int weaponActor1, int mapIndex, uint32_t seed) {
        sf::World world{};
        sf::MatchSetup setup{};
        setup.mode = sf::MATCH_MULTIPLAYER;
        setup.playerCount = 2;
        setup.shuffleSeed = MixSeed(seed, 0x85EBCA6Bu);
        const MapEntry& map = maps_[static_cast<size_t>(mapIndex)];
        sf::WorldInit(world, seed, tune_, map.path.empty() ? nullptr : map.path.c_str(), &setup);

        ApplyWeaponDef(world, world.actors[0], *weapons_[static_cast<size_t>(weaponActor0)]);
        ApplyWeaponDef(world, world.actors[1], *weapons_[static_cast<size_t>(weaponActor1)]);

        std::string botErr;
        host_.DestroyAll();
        uint32_t botSeed0 = world.seed ^ world.match.rollSeed ^ (0x9E3779B9u * 1u);
        uint32_t botSeed1 = world.seed ^ world.match.rollSeed ^ (0x9E3779B9u * 2u);
        if (botSeed0 == 0u) botSeed0 = 0x9E3779B9u;
        if (botSeed1 == 0u) botSeed1 = 0x9E3779B9u;
        if (!host_.CreateInstance(moduleIndex_, 0, botSeed0, &botErr) ||
            !host_.CreateInstance(moduleIndex_, 1, botSeed1, &botErr)) {
            throw std::runtime_error(std::string("bot init failed: ") + botErr);
        }

        MatchResult result{};
        result.index = index;
        result.weaponIndex[0] = weaponActor0;
        result.weaponIndex[1] = weaponActor1;
        result.mapName = map.name;
        result.seed = seed;

        uint32_t processedHitSerial = world.hitSerial;
        int prevHp[2] = {world.actors[0].hp, world.actors[1].hp};
        int prevSmallCd[2] = {world.actors[0].skillCooldown, world.actors[1].skillCooldown};
        int prevUltCd[2] = {world.actors[0].ultimateCooldown, world.actors[1].ultimateCooldown};

        while (world.tick < maxTicks_) {
            sf::InputCmd cmds[sf::MAX_ACTORS] = {};
            cmds[0] = host_.Think(moduleIndex_, 0, world, botParams_);
            cmds[1] = host_.Think(moduleIndex_, 1, world, botParams_);
            sf::SimStep(world, cmds);

            for (int actor = 0; actor < 2; ++actor) {
                const sf::Actor& a = world.actors[actor];
                if (a.skillCooldown > prevSmallCd[actor]) {
                    ++result.smallCasts[actor];
                }
                if (a.ultimateCooldown > prevUltCd[actor]) {
                    ++result.ultCasts[actor];
                }
                prevSmallCd[actor] = a.skillCooldown;
                prevUltCd[actor] = a.ultimateCooldown;
            }

            for (int target = 0; target < 2; ++target) {
                const int hp = world.actors[target].hp;
                if (hp < prevHp[target]) {
                    const int loss = prevHp[target] - hp;
                    const uint8_t attacker = world.actors[target].lastAttacker;
                    if (attacker == static_cast<uint8_t>(1 - target)) {
                        result.damageDealt[1 - target] += loss;
                    } else {
                        result.envDamage[target] += loss;
                    }
                    prevHp[target] = hp;
                }
            }
            ConsumeHitEvents(world, processedHitSerial, result.hits);

            const bool dead0 = world.actors[0].dead != 0;
            const bool dead1 = world.actors[1].dead != 0;
            if (dead0 || dead1) {
                result.durationTicks = world.tick;
                if (dead0 && dead1) {
                    result.winnerActor = -1;
                } else {
                    result.winnerActor = dead0 ? 1 : 0;
                }
                break;
            }
            if (world.tick >= maxTicks_) {
                result.timedOut = true;
                result.winnerActor = -1;
                result.durationTicks = world.tick;
                break;
            }
        }
        if (result.durationTicks <= 0) {
            result.durationTicks = world.tick;
        }
        result.finalHp[0] = world.actors[0].hp;
        result.finalHp[1] = world.actors[1].hp;

        if (!quiet_ && totalMatches_ > 0) {
            const int done = index + 1;
            const int step = std::max(1, totalMatches_ / 20);
            if (done == totalMatches_ || done % step == 0 || done == 1) {
                const sf::WeaponDef& w0 = *weapons_[static_cast<size_t>(weaponActor0)];
                const sf::WeaponDef& w1 = *weapons_[static_cast<size_t>(weaponActor1)];
                std::fprintf(stderr, "[%d/%d] %s vs %s on %s -> ", done, totalMatches_, w0.id.c_str(),
                             w1.id.c_str(), map.name.c_str());
                if (result.timedOut) {
                    std::fprintf(stderr, "timeout\n");
                } else if (result.winnerActor == 0) {
                    std::fprintf(stderr, "%s wins (%.1fs)\n", w0.id.c_str(),
                                 static_cast<double>(result.durationTicks) / sf::TICK_RATE);
                } else if (result.winnerActor == 1) {
                    std::fprintf(stderr, "%s wins (%.1fs)\n", w1.id.c_str(),
                                 static_cast<double>(result.durationTicks) / sf::TICK_RATE);
                } else {
                    std::fprintf(stderr, "draw (%.1fs)\n",
                                 static_cast<double>(result.durationTicks) / sf::TICK_RATE);
                }
            }
        }
        return result;
    }

private:
    sf::front::BotHost& host_;
    int moduleIndex_ = 0;
    sf::Tuning tune_{};
    const std::vector<const sf::WeaponDef*>& weapons_;
    const std::vector<MapEntry>& maps_;
    int maxTicks_ = 0;
    SfBotParams botParams_{};
    bool quiet_ = true;
    int totalMatches_ = 0;
};

struct WeaponStats {
    int mirrorGames = 0;
    int games = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
    double durationTicksSum = 0.0;
    double damageDealtSum = 0.0;
    double damageTakenSum = 0.0;
    double envDamageSum = 0.0;
    long long hitsSum = 0;
    long long smallCastsSum = 0;
    long long ultCastsSum = 0;
    double ttkTicksSum = 0.0;
    int ttkSamples = 0;
    double score = 0.0;
    double ciLow = 0.0;
    double ciHigh = 0.0;
    double btRating = 0.0;

    double AvgDurationSec() const {
        return games > 0 ? (durationTicksSum / games) / sf::TICK_RATE : 0.0;
    }
    double AvgDamageDealt() const { return games > 0 ? damageDealtSum / games : 0.0; }
    double AvgDamageTaken() const { return games > 0 ? damageTakenSum / games : 0.0; }
    double AvgEnvDamage() const { return games > 0 ? envDamageSum / games : 0.0; }
    double AvgHits() const { return games > 0 ? static_cast<double>(hitsSum) / games : 0.0; }
    double AvgSmallCasts() const {
        return games > 0 ? static_cast<double>(smallCastsSum) / games : 0.0;
    }
    double AvgUltCasts() const {
        return games > 0 ? static_cast<double>(ultCastsSum) / games : 0.0;
    }
    double AvgTtkSec() const {
        return ttkSamples > 0 ? (ttkTicksSum / ttkSamples) / sf::TICK_RATE : 0.0;
    }
};

struct PairStats {
    int games = 0;
    int winsLow = 0;
    int winsHigh = 0;
    int draws = 0;
    double durationTicksSum = 0.0;

    double ScoreLow() const {
        return games > 0 ? (winsLow + 0.5 * draws) / games : 0.0;
    }
    double ScoreHigh() const {
        return games > 0 ? (winsHigh + 0.5 * draws) / games : 0.0;
    }
};

void WilsonInterval(double p, int n, double& low, double& high) {
    if (n <= 0) {
        low = 0.0;
        high = 1.0;
        return;
    }
    const double z = 1.96;
    const double nn = static_cast<double>(n);
    const double denom = 1.0 + z * z / nn;
    const double center = (p + z * z / (2.0 * nn)) / denom;
    const double variance = std::max(0.0, p * (1.0 - p) / nn + z * z / (4.0 * nn * nn));
    const double half = z * std::sqrt(variance) / denom;
    low = std::max(0.0, center - half);
    high = std::min(1.0, center + half);
}

void ComputeBradleyTerry(std::vector<WeaponStats>& stats,
                         const std::vector<std::vector<PairStats>>& pairs) {
    const int n = static_cast<int>(stats.size());
    if (n <= 1) {
        for (WeaponStats& s : stats) {
            s.btRating = 0.0;
        }
        return;
    }
    std::vector<double> wins(static_cast<size_t>(n), 0.0);
    auto pairAt = [&](int i, int j) -> const PairStats& {
        return (i <= j) ? pairs[static_cast<size_t>(i)][static_cast<size_t>(j)]
                        : pairs[static_cast<size_t>(j)][static_cast<size_t>(i)];
    };
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            const PairStats& p = pairAt(i, j);
            wins[static_cast<size_t>(i)] += static_cast<double>(p.winsLow) + 0.5 * p.draws;
            wins[static_cast<size_t>(j)] += static_cast<double>(p.winsHigh) + 0.5 * p.draws;
        }
    }

    std::vector<double> strength(static_cast<size_t>(n), 1.0);
    for (int iter = 0; iter < 500; ++iter) {
        std::vector<double> next(static_cast<size_t>(n), 1.0);
        for (int i = 0; i < n; ++i) {
            double denom = 0.0;
            for (int j = 0; j < n; ++j) {
                if (j == i) {
                    continue;
                }
                const PairStats& p = pairAt(i, j);
                if (p.games <= 0) {
                    continue;
                }
                denom += static_cast<double>(p.games) /
                         (strength[static_cast<size_t>(i)] + strength[static_cast<size_t>(j)]);
            }
            if (denom > 1e-12) {
                next[static_cast<size_t>(i)] =
                    std::max(wins[static_cast<size_t>(i)], 1e-4) / denom;
            } else {
                next[static_cast<size_t>(i)] = 1e-4;
            }
        }
        double logSum = 0.0;
        for (double v : next) {
            logSum += std::log(std::max(v, 1e-12));
        }
        const double scale = std::exp(-logSum / static_cast<double>(n));
        double maxChange = 0.0;
        for (int i = 0; i < n; ++i) {
            next[static_cast<size_t>(i)] *= scale;
            maxChange =
                std::max(maxChange, std::fabs(next[static_cast<size_t>(i)] -
                                             strength[static_cast<size_t>(i)]));
        }
        strength = std::move(next);
        if (maxChange < 1e-10) {
            break;
        }
    }
    for (int i = 0; i < n; ++i) {
        stats[static_cast<size_t>(i)].btRating =
            400.0 * std::log10(std::max(strength[static_cast<size_t>(i)], 1e-12));
    }
}

std::string CsvEscape(const std::string& text) {
    if (text.find_first_of(",\"\r\n") == std::string::npos) {
        return text;
    }
    std::string out = "\"";
    for (char c : text) {
        if (c == '"') {
            out += "\"\"";
        } else {
            out += c;
        }
    }
    out += "\"";
    return out;
}

std::string ResultLabel(const MatchResult& r) {
    if (r.timedOut) {
        return "timeout";
    }
    if (r.winnerActor == 0) {
        return "winA";
    }
    if (r.winnerActor == 1) {
        return "winB";
    }
    return "draw";
}

const char* WeaponClassLabel(sf::WeaponClass cls) {
    switch (cls) {
    case sf::WeaponClass::MeleeSwing:
        return "swing";
    case sf::WeaponClass::Projectile:
        return "projectile";
    case sf::WeaponClass::Hitscan:
        return "hitscan";
    }
    return "unknown";
}

} // namespace

int main(int argc, char** argv) {
    Options opt;
    std::string parseErr;
    if (!ParseArgs(argc, argv, opt, parseErr)) {
        std::fprintf(stderr, "error: %s\n\n", parseErr.c_str());
        PrintUsage();
        return 2;
    }
    if (opt.help) {
        PrintUsage();
        return 0;
    }

    const fs::path root = ResolveRoot(opt.root, argc > 0 ? argv[0] : nullptr);
    if (root.empty()) {
        std::fprintf(stderr,
                     "error: cannot locate project root (need assets/data/weapons and assets/maps); "
                     "pass --root <dir>\n");
        return 1;
    }
    if (opt.root.empty()) {
        opt.root = Utf8FromPath(root);
    }

    sf::WeaponDB db;
    std::string loadErr;
    const std::string weaponDir = Utf8FromPath(root / "assets" / "data" / "weapons");
    if (!sf::LoadWeaponsDir(weaponDir.c_str(), db, &loadErr)) {
        std::fprintf(stderr, "error: failed to load weapons from %s: %s\n", weaponDir.c_str(),
                     loadErr.c_str());
        return 1;
    }
    if (opt.listWeapons) {
        for (const sf::WeaponDef& w : db.weapons) {
            std::printf("%s\t%s\t%s\n", w.id.c_str(), w.name.c_str(), w.type.c_str());
        }
        return 0;
    }

    std::vector<MapEntry> allMaps = DiscoverMaps(root);
    if (opt.listMaps) {
        for (const MapEntry& entry : allMaps) {
            std::printf("%s\t%s\n", entry.name.c_str(), entry.path.c_str());
        }
        return 0;
    }

    std::vector<const sf::WeaponDef*> selectedWeapons;
    if (!ResolveWeaponList(opt, db, selectedWeapons, loadErr)) {
        std::fprintf(stderr, "error: %s\n", loadErr.c_str());
        return 1;
    }
    std::vector<MapEntry> selectedMaps;
    if (!ResolveMapList(opt, allMaps, selectedMaps, loadErr)) {
        std::fprintf(stderr, "error: %s\n", loadErr.c_str());
        return 1;
    }

    sf::front::BotHost botHost;
    std::vector<std::string> botDirs;
    const fs::path exeDir = ExecutableDir(argc > 0 ? argv[0] : nullptr);
    if (!opt.botDir.empty()) {
        fs::path dir = PathFromUtf8(opt.botDir);
        if (!dir.is_absolute()) {
            dir = fs::current_path() / dir;
        }
        botDirs.push_back(Utf8FromPath(dir));
    } else {
        botDirs.push_back(Utf8FromPath(exeDir / "bots"));
        botDirs.push_back(Utf8FromPath(root / "bots"));
        botDirs.push_back(Utf8FromPath(fs::current_path() / "bots"));
    }
    std::string botErr;
    const int moduleCount = botHost.Discover(botDirs, &botErr);
    if (moduleCount <= 0) {
        std::fprintf(stderr,
                     "error: no bot module loaded (checked bots/ next to exe, project root and cwd%s). "
                     "Build stickfight_bot_default or pass --bot-dir.\n",
                     botErr.empty() ? "" : (std::string(": ") + botErr).c_str());
        return 1;
    }
    int moduleIndex = 0;
    if (!opt.botModule.empty()) {
        bool matched = false;
        // 先按名称（忽略大小写）匹配，再接受 1-based 序号。
        for (int i = 0; i < moduleCount; ++i) {
            if (LowerAscii(botHost.ModuleName(i)) == LowerAscii(opt.botModule)) {
                moduleIndex = i;
                matched = true;
                break;
            }
        }
        if (!matched) {
            int numeric = 0;
            if (ParseIntStrict(opt.botModule, numeric) && numeric >= 1 && numeric <= moduleCount) {
                moduleIndex = numeric - 1;
                matched = true;
            }
        }
        if (!matched) {
            std::fprintf(stderr, "error: bot module not found: %s (available:", opt.botModule.c_str());
            for (int i = 0; i < moduleCount; ++i) {
                std::fprintf(stderr, " %d=%s", i + 1, botHost.ModuleName(i).c_str());
            }
            std::fprintf(stderr, ")\n");
            return 1;
        }
    }

    sf::Tuning tune = sf::DefaultTuning();
    SfBotParams botParams{};
    botParams.structSize = static_cast<uint32_t>(sizeof(SfBotParams));
    botParams.reactionTicks = opt.reactionTicks;
    botParams.aimNoiseRadians = static_cast<float>(opt.aimNoise);
    botParams.decisionTicks = opt.decisionTicks;
    botParams.useSkills = opt.useSkills ? 1 : 0;

    const int weaponCount = static_cast<int>(selectedWeapons.size());
    const int mapCount = static_cast<int>(selectedMaps.size());
    const int maxTicks = opt.maxSeconds * sf::TICK_RATE;
    const int totalMatches = weaponCount * weaponCount * opt.rounds;

    std::printf("StickFight headless weapon balance\n");
    std::printf("Root: %s\n", Utf8FromPath(root).c_str());
    std::printf("Bot module: %s\n", botHost.ModuleName(moduleIndex).c_str());
    std::printf("Weapons (%d):", weaponCount);
    for (const sf::WeaponDef* w : selectedWeapons) {
        std::printf(" %s", w->id.c_str());
    }
    std::printf("\nMaps (%d):", mapCount);
    for (const MapEntry& entry : selectedMaps) {
        std::printf(" %s", entry.name.c_str());
    }
    std::printf("\nMatches: %d (%d rounds/pair, max %.1fs, seed %u, skills %s, reaction %d, "
                "aimNoise %.2f, decision %d)\n\n",
                totalMatches, opt.rounds, static_cast<double>(opt.maxSeconds), opt.seed,
                opt.useSkills ? "on" : "off", opt.reactionTicks, opt.aimNoise, opt.decisionTicks);

    std::vector<WeaponStats> stats(static_cast<size_t>(weaponCount));
    std::vector<std::vector<PairStats>> pairs(
        static_cast<size_t>(weaponCount),
        std::vector<PairStats>(static_cast<size_t>(weaponCount)));
    std::vector<MatchResult> matches;
    matches.reserve(static_cast<size_t>(totalMatches));

    MatchRunner runner(botHost, moduleIndex, tune, selectedWeapons, selectedMaps, maxTicks,
                       botParams, opt.quiet, totalMatches);

    uint32_t scheduleRng = MixSeed(opt.seed, 0xA5A5A5A5u);
    int matchIndex = 0;
    for (int i = 0; i < weaponCount; ++i) {
        for (int j = i; j < weaponCount; ++j) {
            for (int round = 0; round < opt.rounds; ++round) {
                uint32_t matchSeed = sf::NextRandom(scheduleRng);
                if (matchSeed == 0u) {
                    matchSeed = 0x9E3779B9u;
                }
                const int mapIndex = static_cast<int>(sf::NextRandom(scheduleRng) %
                                                      static_cast<uint32_t>(mapCount));
                auto runOne = [&](int w0, int w1) {
                    MatchResult res = runner.Run(matchIndex, w0, w1, mapIndex, matchSeed);
                    ++matchIndex;
                    matches.push_back(res);
                    const int low = std::min(w0, w1);
                    const int high = std::max(w0, w1);
                    if (low == high) {
                        // 镜像对局：只记录镜像场次，不计入排位统计。
                        ++stats[static_cast<size_t>(low)].mirrorGames;
                        PairStats& p = pairs[static_cast<size_t>(low)][static_cast<size_t>(high)];
                        ++p.games;
                        p.draws += 1;
                        p.durationTicksSum += static_cast<double>(res.durationTicks);
                        return;
                    }
                    for (int actor = 0; actor < 2; ++actor) {
                        const int wi = res.weaponIndex[actor];
                        WeaponStats& s = stats[static_cast<size_t>(wi)];
                        ++s.games;
                        if (res.winnerActor == actor) {
                            ++s.wins;
                            s.ttkTicksSum += static_cast<double>(res.durationTicks);
                            ++s.ttkSamples;
                        } else if (res.winnerActor < 0) {
                            ++s.draws;
                        } else {
                            ++s.losses;
                        }
                        s.durationTicksSum += static_cast<double>(res.durationTicks);
                        s.damageDealtSum += static_cast<double>(res.damageDealt[actor]);
                        s.damageTakenSum += static_cast<double>(res.damageDealt[1 - actor]);
                        s.envDamageSum += static_cast<double>(res.envDamage[actor]);
                        s.hitsSum += res.hits[actor];
                        s.smallCastsSum += res.smallCasts[actor];
                        s.ultCastsSum += res.ultCasts[actor];
                    }
                    PairStats& p = pairs[static_cast<size_t>(low)][static_cast<size_t>(high)];
                    ++p.games;
                    if (res.winnerActor >= 0) {
                        const int winnerWeapon = res.weaponIndex[res.winnerActor];
                        if (winnerWeapon == low) {
                            ++p.winsLow;
                        } else {
                            ++p.winsHigh;
                        }
                    } else {
                        ++p.draws;
                    }
                    p.durationTicksSum += static_cast<double>(res.durationTicks);
                };
                if (i == j) {
                    runOne(i, i);
                } else {
                    // 同一随机种子/地图交换双方武器各打一局，抵消出生点与槽位偏差。
                    runOne(i, j);
                    runOne(j, i);
                }
            }
        }
    }

    // 综合分数与 Wilson 95% 置信区间。
    for (WeaponStats& s : stats) {
        if (s.games > 0) {
            s.score = (static_cast<double>(s.wins) + 0.5 * static_cast<double>(s.draws)) /
                      static_cast<double>(s.games);
            WilsonInterval(s.score, s.games, s.ciLow, s.ciHigh);
        }
    }
    ComputeBradleyTerry(stats, pairs);

    std::vector<int> ranking(static_cast<size_t>(weaponCount));
    for (int i = 0; i < weaponCount; ++i) {
        ranking[static_cast<size_t>(i)] = i;
    }
    std::sort(ranking.begin(), ranking.end(), [&](int a, int b) {
        const WeaponStats& sa = stats[static_cast<size_t>(a)];
        const WeaponStats& sb = stats[static_cast<size_t>(b)];
        if (sa.score != sb.score) {
            return sa.score > sb.score;
        }
        if (sa.btRating != sb.btRating) {
            return sa.btRating > sb.btRating;
        }
        return a < b;
    });

    int maxIdWidth = 4;
    for (const sf::WeaponDef* w : selectedWeapons) {
        maxIdWidth = std::max(maxIdWidth, static_cast<int>(w->id.size()));
    }

    int outcomeAWins = 0;
    int outcomeBWins = 0;
    int outcomeDraws = 0;
    int outcomeTimeouts = 0;
    double totalDurationTicks = 0.0;
    for (const MatchResult& r : matches) {
        if (r.winnerActor == 0) {
            ++outcomeAWins;
        } else if (r.winnerActor == 1) {
            ++outcomeBWins;
        } else {
            ++outcomeDraws;
        }
        if (r.timedOut) {
            ++outcomeTimeouts;
        }
        totalDurationTicks += static_cast<double>(r.durationTicks);
    }
    const double avgMatchSec =
        matches.empty() ? 0.0 : (totalDurationTicks / static_cast<double>(matches.size())) / sf::TICK_RATE;

    std::ostringstream report;
    report << Fmt("Outcomes: actor0-wins %d, actor1-wins %d, draws %d (timeout %d), avg duration %.2fs\n\n",
                  outcomeAWins, outcomeBWins, outcomeDraws, outcomeTimeouts, avgMatchSec);
    report << "Ranking (score = (W + 0.5*D)/G, 95% Wilson CI; mirror games excluded)\n";
    report << Fmt("%-4s %-*s %5s %3s %3s %3s %3s %7s %13s %6s %6s %6s %6s %7s %6s\n", "#",
                  maxIdWidth, "Weapon", "Games", "W", "L", "D", "Mir", "Score%", "95% CI", "BT",
                  "Sec/G", "Dmg/G", "Hits/G", "S/U/G", "TTK(s)");
    for (int rank = 0; rank < weaponCount; ++rank) {
        const int idx = ranking[static_cast<size_t>(rank)];
        const sf::WeaponDef& w = *selectedWeapons[static_cast<size_t>(idx)];
        const WeaponStats& s = stats[static_cast<size_t>(idx)];
        if (s.games <= 0) {
            report << Fmt("%-4d %-*s %5d %3d %3d %3d %3d %7s %13s %+6.1f %6.2f %6.1f %6.2f %7s %6.2f\n",
                          rank + 1, maxIdWidth, w.id.c_str(), s.games, s.wins, s.losses, s.draws,
                          s.mirrorGames, "--", "--", s.btRating, 0.0, 0.0, 0.0, "-", 0.0);
            continue;
        }
        const std::string ci = Fmt("%4.1f-%4.1f", s.ciLow * 100.0, s.ciHigh * 100.0);
        const std::string casts = Fmt("%.1f/%.1f", s.AvgSmallCasts(), s.AvgUltCasts());
        report << Fmt("%-4d %-*s %5d %3d %3d %3d %3d %6.1f%% %13s %+6.1f %6.2f %6.1f %6.2f %7s %6.2f\n",
                      rank + 1, maxIdWidth, w.id.c_str(), s.games, s.wins, s.losses, s.draws,
                      s.mirrorGames, s.score * 100.0, ci.c_str(), s.btRating, s.AvgDurationSec(),
                      s.AvgDamageDealt(), s.AvgHits(), casts.c_str(), s.AvgTtkSec());
    }

    // 平衡标记：置信区间整体高于/低于目标带。
    report << Fmt("\nBalance flags (target band %.1f%% - %.1f%%, Wilson 95%% CI)\n",
                  opt.bandLow * 100.0, opt.bandHigh * 100.0);
    std::vector<std::string> highFlags;
    std::vector<std::string> lowFlags;
    for (int i = 0; i < weaponCount; ++i) {
        const WeaponStats& s = stats[static_cast<size_t>(i)];
        if (s.games <= 0) {
            continue;
        }
        const std::string label =
            Fmt("%s (score %.1f%%, CI %.1f-%.1f%%, G=%d)", selectedWeapons[static_cast<size_t>(i)]->id.c_str(),
                s.score * 100.0, s.ciLow * 100.0, s.ciHigh * 100.0, s.games);
        if (s.ciLow > opt.bandHigh) {
            highFlags.push_back(label);
        } else if (s.ciHigh < opt.bandLow) {
            lowFlags.push_back(label);
        }
    }
    if (highFlags.empty() && lowFlags.empty()) {
        report << "  none: all weapons' 95% CI intersect the target band (or sample too small";
        if (weaponCount <= 1) {
            report << "; no non-mirror games";
        }
        report << ")\n";
    } else {
        if (!highFlags.empty()) {
            report << "  HIGH:\n";
            for (const std::string& line : highFlags) {
                report << "    " << line << "\n";
            }
        }
        if (!lowFlags.empty()) {
            report << "  LOW:\n";
            for (const std::string& line : lowFlags) {
                report << "    " << line << "\n";
            }
        }
    }

    // 最失衡对位。
    struct MatchupNote {
        int low;
        int high;
        double scoreLow;
        int games;
        int winsLow;
        int winsHigh;
        int draws;
    };
    std::vector<MatchupNote> notes;
    for (int i = 0; i < weaponCount; ++i) {
        for (int j = i + 1; j < weaponCount; ++j) {
            const PairStats& p = pairs[static_cast<size_t>(i)][static_cast<size_t>(j)];
            if (p.games <= 0) {
                continue;
            }
            notes.push_back(MatchupNote{i, j, p.ScoreLow(), p.games, p.winsLow, p.winsHigh, p.draws});
        }
    }
    std::sort(notes.begin(), notes.end(), [](const MatchupNote& a, const MatchupNote& b) {
        return std::fabs(a.scoreLow - 0.5) > std::fabs(b.scoreLow - 0.5);
    });
    report << "\nMost lopsided matchups (row weapon win score%, paired sides)\n";
    if (notes.empty()) {
        report << "  (no non-mirror games)\n";
    } else {
        const int showCount = std::min<int>(static_cast<int>(notes.size()), 8);
        for (int k = 0; k < showCount; ++k) {
            const MatchupNote& n = notes[static_cast<size_t>(k)];
            const sf::WeaponDef& lo = *selectedWeapons[static_cast<size_t>(n.low)];
            const sf::WeaponDef& hi = *selectedWeapons[static_cast<size_t>(n.high)];
            if (n.scoreLow >= 0.5) {
                report << Fmt("  %-*s vs %-*s : %5.1f%% (W/L/D %d/%d/%d, G=%d)\n", maxIdWidth,
                              lo.id.c_str(), maxIdWidth, hi.id.c_str(), n.scoreLow * 100.0,
                              n.winsLow, n.winsHigh, n.draws, n.games);
            } else {
                report << Fmt("  %-*s vs %-*s : %5.1f%% (W/L/D %d/%d/%d, G=%d)\n", maxIdWidth,
                              hi.id.c_str(), maxIdWidth, lo.id.c_str(), (1.0 - n.scoreLow) * 100.0,
                              n.winsHigh, n.winsLow, n.draws, n.games);
            }
        }
    }

    // 对位矩阵。
    if (opt.showMatrix) {
        report << "\nMatchup score% matrix (row weapon vs column weapon, paired sides)\n";
        report << "Legend:";
        for (int i = 0; i < weaponCount; ++i) {
            report << Fmt(" %d=%s", i, selectedWeapons[static_cast<size_t>(i)]->id.c_str());
        }
        report << "\n";
        report << Fmt("%4s %-*s", "", maxIdWidth, "");
        for (int j = 0; j < weaponCount; ++j) {
            report << Fmt(" %5d", j);
        }
        report << "\n";
        for (int i = 0; i < weaponCount; ++i) {
            report << Fmt("%4d %-*s", i, maxIdWidth, selectedWeapons[static_cast<size_t>(i)]->id.c_str());
            for (int j = 0; j < weaponCount; ++j) {
                if (i == j) {
                    report << Fmt(" %5s", "--");
                    continue;
                }
                const int low = std::min(i, j);
                const int high = std::max(i, j);
                const PairStats& p = pairs[static_cast<size_t>(low)][static_cast<size_t>(high)];
                if (p.games <= 0) {
                    report << Fmt(" %5s", "-");
                    continue;
                }
                const double score = (i == low) ? p.ScoreLow() : p.ScoreHigh();
                report << Fmt(" %5.1f", score * 100.0);
            }
            report << "\n";
        }
    }

    report << "\nDefinitions:\n"
              "  Mir = mirror games (same weapon both sides), shown for sanity check only.\n"
              "  Score% = (wins + 0.5*draws) / games; timeout and double-KO count as draws.\n"
              "  BT = Bradley-Terry relative rating, 400*log10(strength), mean ~ 0;\n"
              "       +100 rating means roughly 64% head-to-head win expectation.\n"
              "  Dmg/G = HP damage credited to opponent hits (environment damage excluded).\n"
              "  Hits/G = HIT_EVENT_DAMAGE event count per game.\n"
              "  S/U/G = small skill / ultimate casts per game (cooldown reset detection).\n"
              "  TTK(s) = average match duration when the weapon wins.\n";

    std::printf("%s", report.str().c_str());

    if (!opt.outDir.empty()) {
        std::error_code ec;
        const fs::path outPath = PathFromUtf8(opt.outDir);
        fs::create_directories(outPath, ec);
        if (ec) {
            std::fprintf(stderr, "error: cannot create output dir %s: %s\n", opt.outDir.c_str(),
                         ec.message().c_str());
            return 1;
        }

        // weapons.csv
        {
            std::ofstream f(outPath / "weapons.csv", std::ios::binary);
            f << "id,name,class,games,mirror_games,wins,losses,draws,score,ci_low,ci_high,bt_rating,"
                 "avg_duration_sec,avg_damage_dealt,avg_damage_taken,avg_env_damage,avg_hits,"
                 "avg_small_casts,avg_ult_casts,avg_ttk_sec\n";
            for (int i = 0; i < weaponCount; ++i) {
                const sf::WeaponDef& w = *selectedWeapons[static_cast<size_t>(i)];
                const WeaponStats& s = stats[static_cast<size_t>(i)];
                f << CsvEscape(w.id) << ',' << CsvEscape(w.name) << ',' << WeaponClassLabel(w.cls)
                  << ',' << s.games << ',' << s.mirrorGames << ',' << s.wins << ',' << s.losses
                  << ',' << s.draws << ',' << Fmt("%.6f", s.score) << ','
                  << Fmt("%.6f", s.ciLow) << ',' << Fmt("%.6f", s.ciHigh) << ','
                  << Fmt("%.3f", s.btRating) << ',' << Fmt("%.4f", s.AvgDurationSec()) << ','
                  << Fmt("%.3f", s.AvgDamageDealt()) << ',' << Fmt("%.3f", s.AvgDamageTaken())
                  << ',' << Fmt("%.3f", s.AvgEnvDamage()) << ',' << Fmt("%.4f", s.AvgHits()) << ','
                  << Fmt("%.4f", s.AvgSmallCasts()) << ',' << Fmt("%.4f", s.AvgUltCasts()) << ','
                  << Fmt("%.4f", s.AvgTtkSec()) << '\n';
            }
        }

        // matchups.csv（每个无序组合一行，同时包含两个朝向的合计）
        {
            std::ofstream f(outPath / "matchups.csv", std::ios::binary);
            f << "weaponA,weaponB,games,a_wins,b_wins,draws,a_score,b_score,avg_duration_sec\n";
            for (int i = 0; i < weaponCount; ++i) {
                for (int j = i + 1; j < weaponCount; ++j) {
                    const PairStats& p = pairs[static_cast<size_t>(i)][static_cast<size_t>(j)];
                    const double avgSec =
                        p.games > 0 ? (p.durationTicksSum / p.games) / sf::TICK_RATE : 0.0;
                    f << CsvEscape(selectedWeapons[static_cast<size_t>(i)]->id) << ','
                      << CsvEscape(selectedWeapons[static_cast<size_t>(j)]->id) << ',' << p.games
                      << ',' << p.winsLow << ',' << p.winsHigh << ',' << p.draws << ','
                      << Fmt("%.6f", p.ScoreLow()) << ',' << Fmt("%.6f", p.ScoreHigh()) << ','
                      << Fmt("%.4f", avgSec) << '\n';
                }
            }
        }

        // matches.csv
        {
            std::ofstream f(outPath / "matches.csv", std::ios::binary);
            f << "index,weapon_a,weapon_b,map,seed,result,winner_weapon,duration_ticks,"
                 "duration_sec,hp_a,hp_b,damage_a,damage_b,env_damage_a,env_damage_b,"
                 "hits_a,hits_b,small_casts_a,small_casts_b,ult_casts_a,ult_casts_b\n";
            for (const MatchResult& r : matches) {
                const std::string resultLabel = ResultLabel(r);
                const std::string winnerWeapon =
                    (r.winnerActor >= 0)
                        ? selectedWeapons[static_cast<size_t>(r.weaponIndex[r.winnerActor])]->id
                        : std::string();
                f << r.index << ','
                  << CsvEscape(selectedWeapons[static_cast<size_t>(r.weaponIndex[0])]->id) << ','
                  << CsvEscape(selectedWeapons[static_cast<size_t>(r.weaponIndex[1])]->id) << ','
                  << CsvEscape(r.mapName) << ',' << r.seed << ',' << resultLabel << ','
                  << CsvEscape(winnerWeapon) << ',' << r.durationTicks << ','
                  << Fmt("%.4f", static_cast<double>(r.durationTicks) / sf::TICK_RATE) << ','
                  << r.finalHp[0] << ',' << r.finalHp[1] << ',' << r.damageDealt[0] << ','
                  << r.damageDealt[1] << ',' << r.envDamage[0] << ',' << r.envDamage[1] << ','
                  << r.hits[0] << ',' << r.hits[1] << ',' << r.smallCasts[0] << ','
                  << r.smallCasts[1] << ',' << r.ultCasts[0] << ',' << r.ultCasts[1] << '\n';
            }
        }

        // summary.md
        {
            std::ofstream f(outPath / "summary.md", std::ios::binary);
            f << "# StickFight Weapon Balance Report\n\n";
            f << "- Root: `" << Utf8FromPath(root) << "`\n";
            f << "- Bot module: `" << botHost.ModuleName(moduleIndex) << "`\n";
            f << "- Weapons: " << weaponCount << "\n- Maps: " << mapCount << "\n";
            f << "- Matches: " << totalMatches << " (" << opt.rounds
              << " rounds/pair, paired side swap)\n";
            f << "- Max match time: " << opt.maxSeconds << "s\n- Seed: " << opt.seed << "\n";
            f << "- Bot params: reaction=" << opt.reactionTicks << ", aimNoise=" << opt.aimNoise
              << ", decision=" << opt.decisionTicks << ", useSkills=" << (opt.useSkills ? 1 : 0)
              << "\n\n";
            f << "```text\n" << report.str() << "```\n";
        }

        // report.json
        {
            json rootJson;
            rootJson["config"] = {
                {"root", Utf8FromPath(root)},
                {"bot_module", botHost.ModuleName(moduleIndex)},
                {"weapons", json::array()},
                {"maps", json::array()},
                {"rounds_per_pair", opt.rounds},
                {"max_seconds", opt.maxSeconds},
                {"seed", opt.seed},
                {"reaction_ticks", opt.reactionTicks},
                {"aim_noise_radians", opt.aimNoise},
                {"decision_ticks", opt.decisionTicks},
                {"use_skills", opt.useSkills},
                {"band_low", opt.bandLow},
                {"band_high", opt.bandHigh},
            };
            for (const sf::WeaponDef* w : selectedWeapons) {
                rootJson["config"]["weapons"].push_back(w->id);
            }
            for (const MapEntry& entry : selectedMaps) {
                rootJson["config"]["maps"].push_back(entry.name);
            }
            json weaponsJson = json::array();
            for (int i = 0; i < weaponCount; ++i) {
                const sf::WeaponDef& w = *selectedWeapons[static_cast<size_t>(i)];
                const WeaponStats& s = stats[static_cast<size_t>(i)];
                weaponsJson.push_back({
                    {"id", w.id},
                    {"name", w.name},
                    {"class", WeaponClassLabel(w.cls)},
                    {"games", s.games},
                    {"mirror_games", s.mirrorGames},
                    {"wins", s.wins},
                    {"losses", s.losses},
                    {"draws", s.draws},
                    {"score", s.score},
                    {"ci_low", s.ciLow},
                    {"ci_high", s.ciHigh},
                    {"bt_rating", s.btRating},
                    {"avg_duration_sec", s.AvgDurationSec()},
                    {"avg_damage_dealt", s.AvgDamageDealt()},
                    {"avg_damage_taken", s.AvgDamageTaken()},
                    {"avg_env_damage", s.AvgEnvDamage()},
                    {"avg_hits", s.AvgHits()},
                    {"avg_small_casts", s.AvgSmallCasts()},
                    {"avg_ult_casts", s.AvgUltCasts()},
                    {"avg_ttk_sec", s.AvgTtkSec()},
                });
            }
            rootJson["weapons"] = weaponsJson;
            json matchupsJson = json::array();
            for (int i = 0; i < weaponCount; ++i) {
                for (int j = i + 1; j < weaponCount; ++j) {
                    const PairStats& p = pairs[static_cast<size_t>(i)][static_cast<size_t>(j)];
                    const double avgSec =
                        p.games > 0 ? (p.durationTicksSum / p.games) / sf::TICK_RATE : 0.0;
                    matchupsJson.push_back({
                        {"weapon_a", selectedWeapons[static_cast<size_t>(i)]->id},
                        {"weapon_b", selectedWeapons[static_cast<size_t>(j)]->id},
                        {"games", p.games},
                        {"a_wins", p.winsLow},
                        {"b_wins", p.winsHigh},
                        {"draws", p.draws},
                        {"a_score", p.ScoreLow()},
                        {"b_score", p.ScoreHigh()},
                        {"avg_duration_sec", avgSec},
                    });
                }
            }
            rootJson["matchups"] = matchupsJson;
            rootJson["flags"] = {
                {"high", highFlags},
                {"low", lowFlags},
            };
            json matchesJson = json::array();
            for (const MatchResult& r : matches) {
                matchesJson.push_back({
                    {"index", r.index},
                    {"weapon_a", selectedWeapons[static_cast<size_t>(r.weaponIndex[0])]->id},
                    {"weapon_b", selectedWeapons[static_cast<size_t>(r.weaponIndex[1])]->id},
                    {"map", r.mapName},
                    {"seed", r.seed},
                    {"result", ResultLabel(r)},
                    {"winner_actor", r.winnerActor},
                    {"winner_weapon",
                     r.winnerActor >= 0
                         ? selectedWeapons[static_cast<size_t>(r.weaponIndex[r.winnerActor])]->id
                         : std::string()},
                    {"duration_ticks", r.durationTicks},
                    {"duration_sec", static_cast<double>(r.durationTicks) / sf::TICK_RATE},
                    {"final_hp", {r.finalHp[0], r.finalHp[1]}},
                    {"damage_dealt", {r.damageDealt[0], r.damageDealt[1]}},
                    {"env_damage", {r.envDamage[0], r.envDamage[1]}},
                    {"hits", {r.hits[0], r.hits[1]}},
                    {"small_casts", {r.smallCasts[0], r.smallCasts[1]}},
                    {"ult_casts", {r.ultCasts[0], r.ultCasts[1]}},
                });
            }
            rootJson["matches"] = matchesJson;
            std::ofstream f(outPath / "report.json", std::ios::binary);
            f << rootJson.dump(2) << '\n';
        }

        std::printf("\nReports written to %s\n", Utf8FromPath(outPath).c_str());
    }

    botHost.Shutdown();
    return 0;
}
