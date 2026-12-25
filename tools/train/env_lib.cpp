// StickFight 无头训练环境桥接实现（D13）。
// 只链接确定性模拟库 stickfight_sim 与 nlohmann_json，不依赖 raylib / 前端。

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "bot_master/master_driver.h"
#include "bot_master/master_intent.h"
#include "front/tuning_io.h"
#include "sim/bot_api.h"
#include "sim/bot_obs.h"
#include "sim/skill/skill.h"
#include "sim/types.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/weapon/weapons.h"
#include "sim/world.h"
#include "stickfight_env.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

thread_local std::string g_lastError;

void SetGlobalError(const std::string& msg) { g_lastError = msg; }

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

struct Fnv1a64 {
    uint64_t h = 1469598103934665603ull;

    void AddByte(uint8_t b) {
        h ^= b;
        h *= 1099511628211ull;
    }
    void AddBytes(const void* data, size_t n) {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < n; ++i) {
            AddByte(p[i]);
        }
    }
    void AddString(const std::string& s) {
        AddBytes(s.data(), s.size());
        AddByte(0xFF);
    }
    void AddU64(uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            AddByte(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
        }
    }
    void AddFloat(float v) { AddU64(static_cast<uint64_t>(std::bit_cast<uint32_t>(v))); }
    std::string Hex() const {
        char buf[17];
        std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
        return std::string(buf);
    }
};

void HashFileContent(Fnv1a64& h, const fs::path& p) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec) || ec) {
        return;
    }
    std::ifstream f(p, std::ios::binary);
    if (!f) {
        return;
    }
    char buf[4096];
    while (f) {
        f.read(buf, sizeof(buf));
        const std::streamsize n = f.gcount();
        if (n > 0) {
            h.AddBytes(buf, static_cast<size_t>(n));
        }
    }
}

fs::path ExecutableDir() {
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
    return fs::current_path();
}

bool IsStickFightRoot(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p / "assets" / "data" / "weapons", ec) && !ec &&
           fs::is_directory(p / "assets" / "maps", ec) && !ec;
}

fs::path ResolveRoot(const std::string& explicitRoot, std::string* outErr) {
    if (!explicitRoot.empty()) {
        fs::path p = PathFromUtf8(explicitRoot);
        if (!p.is_absolute()) {
            p = fs::current_path() / p;
        }
        std::error_code ec;
        p = fs::weakly_canonical(p, ec);
        if (!ec && IsStickFightRoot(p)) {
            return p;
        }
        if (outErr != nullptr) {
            *outErr = "root is not a StickFight project directory (missing assets/data/weapons or assets/maps): " +
                      explicitRoot;
        }
        return {};
    }
    std::vector<fs::path> starts{fs::current_path(), ExecutableDir()};
    for (const fs::path& start : starts) {
        std::error_code ec;
        fs::path cur = fs::absolute(start, ec);
        if (ec) {
            cur = start;
        }
        for (int depth = 0; depth < 10; ++depth) {
            if (IsStickFightRoot(cur)) {
                return cur;
            }
            const fs::path parent = cur.parent_path();
            if (parent == cur || parent.empty()) {
                break;
            }
            cur = parent;
        }
    }
    if (outErr != nullptr) {
        *outErr = "cannot locate StickFight project root (pass root explicitly)";
    }
    return {};
}

struct MapEntry {
    std::string name; // 相对 assets/maps 的路径或 "builtin"
    std::string path; // 绝对路径，空表示内置回退地图
    std::string kind; // builtin / tmj / txt
};

std::vector<MapEntry> DiscoverMaps(const fs::path& root) {
    std::vector<MapEntry> entries;
    entries.push_back(MapEntry{"builtin", "", "builtin"});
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
        std::string kind = "tmj";
        entries.push_back(MapEntry{label, Utf8FromPath(fs::absolute(p, relEc)), kind});
    }
    std::sort(entries.begin() + 1, entries.end(),
              [](const MapEntry& a, const MapEntry& b) { return a.name < b.name; });
    return entries;
}

std::vector<std::string> DefaultBotDirs(const fs::path& root) {
    std::vector<std::string> dirs;
    dirs.push_back(Utf8FromPath(root / "build" / "bin" / "Release" / "bots"));
    dirs.push_back(Utf8FromPath(root / "build" / "bin" / "Debug" / "bots"));
    dirs.push_back(Utf8FromPath(root / "bots"));
    dirs.push_back(Utf8FromPath(fs::current_path() / "bots"));
    return dirs;
}

std::vector<std::string> ResolveBotDirs(const json& j, const fs::path& root) {
    std::vector<std::string> dirs;
    if (j.is_object() && j.contains("botDirs") && j["botDirs"].is_array()) {
        for (const auto& item : j["botDirs"]) {
            if (!item.is_string()) {
                continue;
            }
            const std::string raw = item.get<std::string>();
            if (raw.empty()) {
                continue;
            }
            fs::path p = PathFromUtf8(raw);
            if (!p.is_absolute()) {
                const fs::path fromRoot = root / p;
                std::error_code ec;
                if (fs::is_directory(fromRoot, ec) && !ec) {
                    p = fromRoot;
                } else {
                    p = fs::current_path() / p;
                }
            }
            dirs.push_back(Utf8FromPath(p));
        }
        return dirs;
    }
    return j.is_object() ? DefaultBotDirs(root) : std::vector<std::string>{};
}

// --- Bot 动态模块加载（每个环境独立句柄，模块 DLL 只加载一次） ----------------

struct BotModule {
    std::string name;
    std::string path;
    void* library = nullptr;
    SfBotApiVersionFn apiVersion = nullptr;
    SfBotModuleNameFn moduleName = nullptr;
    SfBotCreateFn create = nullptr;
    SfBotDestroyFn destroy = nullptr;
    SfBotResetFn reset = nullptr;
    SfBotThinkFn think = nullptr;
};

void* LoadDynamicLibrary(const fs::path& p, std::string* outErr) {
#if defined(_WIN32)
    HMODULE lib = LoadLibraryW(p.c_str());
    if (lib == nullptr && outErr != nullptr) {
        *outErr = "LoadLibrary failed: " + Utf8FromPath(p.filename());
    }
    return static_cast<void*>(lib);
#else
    void* lib = dlopen(Utf8FromPath(p).c_str(), RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr && outErr != nullptr) {
        *outErr = "dlopen failed: " + Utf8FromPath(p.filename());
    }
    return lib;
#endif
}

void UnloadDynamicLibrary(void* lib) {
    if (lib == nullptr) {
        return;
    }
#if defined(_WIN32)
    FreeLibrary(static_cast<HMODULE>(lib));
#else
    dlclose(lib);
#endif
}

template <typename Fn>
Fn LoadSymbol(void* lib, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<Fn>(GetProcAddress(static_cast<HMODULE>(lib), name));
#else
    return reinterpret_cast<Fn>(dlsym(lib, name));
#endif
}

void UnloadModule(BotModule& m) {
    if (m.library != nullptr) {
        UnloadDynamicLibrary(m.library);
        m.library = nullptr;
    }
}

std::string NormalizedKey(const fs::path& p) {
    std::error_code ec;
    fs::path abs = fs::weakly_canonical(p, ec);
    if (ec) {
        abs = p;
    }
    return LowerAscii(abs.generic_string());
}

bool LoadBotModules(const std::vector<std::string>& dirs, std::vector<BotModule>& outModules,
                    std::string* outErr) {
    outModules.clear();
    std::vector<fs::path> candidates;
    std::vector<std::string> seen;
    for (const std::string& dirUtf8 : dirs) {
        std::error_code ec;
        const fs::path dir = PathFromUtf8(dirUtf8);
        if (!fs::is_directory(dir, ec) || ec) {
            continue;
        }
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path& p = it->path();
            std::error_code fileEc;
            if (!fs::is_regular_file(p, fileEc) || fileEc) {
                continue;
            }
            const std::string ext = LowerAscii(Utf8FromPath(p.extension()));
#if defined(_WIN32)
            if (ext != ".dll") {
                continue;
            }
#elif defined(__APPLE__)
            if (ext != ".dylib" && ext != ".so") {
                continue;
            }
#else
            if (ext != ".so") {
                continue;
            }
#endif
            const std::string key = NormalizedKey(p);
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
                continue;
            }
            seen.push_back(key);
            candidates.push_back(p);
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const fs::path& a, const fs::path& b) {
        return LowerAscii(a.filename().generic_string()) < LowerAscii(b.filename().generic_string());
    });

    for (const fs::path& path : candidates) {
        std::string loadErr;
        void* lib = LoadDynamicLibrary(path, &loadErr);
        if (lib == nullptr) {
            if (outErr != nullptr) {
                *outErr += loadErr + "; ";
            }
            continue;
        }
        BotModule m;
        m.path = Utf8FromPath(path);
        m.library = lib;
        m.apiVersion = LoadSymbol<SfBotApiVersionFn>(lib, "SfBotApiVersion");
        m.moduleName = LoadSymbol<SfBotModuleNameFn>(lib, "SfBotModuleName");
        m.create = LoadSymbol<SfBotCreateFn>(lib, "SfBotCreate");
        m.destroy = LoadSymbol<SfBotDestroyFn>(lib, "SfBotDestroy");
        m.reset = LoadSymbol<SfBotResetFn>(lib, "SfBotReset");
        m.think = LoadSymbol<SfBotThinkFn>(lib, "SfBotThink");
        if (m.apiVersion == nullptr || m.create == nullptr || m.destroy == nullptr ||
            m.reset == nullptr || m.think == nullptr) {
            if (outErr != nullptr) {
                *outErr += "missing exports: " + path.filename().string() + "; ";
            }
            UnloadDynamicLibrary(lib);
            continue;
        }
        const uint32_t version = m.apiVersion();
        if (version != SF_BOT_API_VERSION) {
            if (outErr != nullptr) {
                *outErr += "API version mismatch: " + path.filename().string() + "; ";
            }
            UnloadDynamicLibrary(lib);
            continue;
        }
        const char* declaredName = (m.moduleName != nullptr) ? m.moduleName() : nullptr;
        m.name = (declaredName != nullptr && declaredName[0] != '\0')
                     ? std::string(declaredName)
                     : path.stem().string();
        const std::string lowerName = LowerAscii(m.name);
        bool duplicate = false;
        for (const BotModule& existing : outModules) {
            if (LowerAscii(existing.name) == lowerName) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            UnloadDynamicLibrary(lib);
            continue;
        }
        outModules.push_back(m);
    }
    return !outModules.empty();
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

struct RewardConfig {
    double damageDealt = 0.01;
    double damageTakenPenalty = 0.01;
    double friendlyFirePenalty = 0.0;
    double win = 1.0;
    double loss = -1.0;
    double draw = 0.0;
    double timeout = -0.2;
    double timePenalty = 0.0;
};

RewardConfig ParseReward(const json& j) {
    RewardConfig r;
    if (!j.is_object()) {
        return r;
    }
    r.damageDealt = j.value("damageDealt", r.damageDealt);
    r.damageTakenPenalty = j.value("damageTakenPenalty", r.damageTakenPenalty);
    r.friendlyFirePenalty = j.value("friendlyFirePenalty", r.friendlyFirePenalty);
    r.win = j.value("win", r.win);
    r.loss = j.value("loss", r.loss);
    r.draw = j.value("draw", r.draw);
    r.timeout = j.value("timeout", r.timeout);
    r.timePenalty = j.value("timePenalty", r.timePenalty);
    return r;
}

SfBotParams ParseBotParams(const json& j) {
    SfBotParams p{};
    p.structSize = static_cast<uint32_t>(sizeof(SfBotParams));
    p.reactionTicks = SF_BOT_DEFAULT_REACTION_TICKS;
    p.aimNoiseRadians = SF_BOT_DEFAULT_AIM_NOISE_RADIANS;
    p.decisionTicks = SF_BOT_DEFAULT_DECISION_TICKS;
    p.useSkills = SF_BOT_DEFAULT_USE_SKILLS;
    if (!j.is_object()) {
        return p;
    }
    p.reactionTicks = j.value("reactionTicks", p.reactionTicks);
    p.aimNoiseRadians = j.value("aimNoiseRadians", p.aimNoiseRadians);
    p.decisionTicks = j.value("decisionTicks", p.decisionTicks);
    p.useSkills = j.value("useSkills", p.useSkills);
    return p;
}

// 简易常驻线程池：主线程下发一次 job，workers 按 stride 处理 env。
class WorkerPool {
public:
    explicit WorkerPool(int workers) : workers_(std::max(1, workers)) {
        if (workers_ > 1) {
            threads_.reserve(static_cast<size_t>(workers_));
            for (int i = 0; i < workers_; ++i) {
                threads_.emplace_back([this, i]() { WorkerLoop(i); });
            }
        }
    }

    ~WorkerPool() { Shutdown(); }

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    int ThreadCount() const { return workers_; }

    void Run(const std::function<void(int, int)>& job) {
        if (workers_ <= 1) {
            job(0, 1);
            return;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        job_ = &job;
        pending_ = workers_;
        ++generation_;
        startCv_.notify_all();
        doneCv_.wait(lock, [this]() { return pending_ == 0; });
        job_ = nullptr;
    }

private:
    void WorkerLoop(int workerId) {
        uint64_t seen = 0;
        for (;;) {
            const std::function<void(int, int)>* job = nullptr;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                startCv_.wait(lock, [this, seen]() { return stop_ || generation_ != seen; });
                if (stop_) {
                    return;
                }
                seen = generation_;
                job = job_;
            }
            if (job != nullptr) {
                (*job)(workerId, workers_);
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (--pending_ == 0) {
                    doneCv_.notify_one();
                }
            }
        }
    }

    void Shutdown() {
        if (threads_.empty()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        startCv_.notify_all();
        for (std::thread& t : threads_) {
            if (t.joinable()) {
                t.join();
            }
        }
        threads_.clear();
    }

    int workers_ = 1;
    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable startCv_;
    std::condition_variable doneCv_;
    const std::function<void(int, int)>* job_ = nullptr;
    int pending_ = 0;
    uint64_t generation_ = 0;
    bool stop_ = false;
};

struct EnvSlot {
    sf::World world{};
    int ctrlKind[sf::MAX_ACTORS] = {}; // 0 external raw buttons, 1 bot, 2 idle, 3 hybrid master driver
    int ctrlModule[sf::MAX_ACTORS] = {-1, -1, -1, -1};
    SfBotHandle botHandles[sf::MAX_ACTORS] = {};
    bot_master_driver::BotState hybridExec[sf::MAX_ACTORS] = {};
    bool hybridInit[sf::MAX_ACTORS] = {};
    int learnerActor = 0;
    int actionRepeat = 1;
    int maxTicks = 2700;
    int episodeTicks = 0;
    uint8_t done = 0;
    uint8_t truncated = 0;
    int8_t outcome = SF_ENV_OUTCOME_ONGOING;
    int prevHp[sf::MAX_ACTORS] = {};
    int prevSmallCd[sf::MAX_ACTORS] = {};
    int prevUltCd[sf::MAX_ACTORS] = {};
    uint32_t processedHitSerial = 0;
    double episodeReturn = 0.0;
    double damageDealt = 0.0;
    double damageTaken = 0.0;
    double envDamage = 0.0;
    double friendlyDamage = 0.0;
    int hits = 0;
    int smallCasts = 0;
    int ultCasts = 0;
    uint8_t lastButtons[sf::MAX_ACTORS] = {};
    bool initialized = false;
};

void HashWeaponDef(Fnv1a64& h, const sf::WeaponDef& w) {
    h.AddString(w.id);
    h.AddString(w.name);
    h.AddString(w.type);
    h.AddU64(static_cast<uint64_t>(w.kind));
    h.AddU64(static_cast<uint64_t>(w.cls));
    h.AddU64(static_cast<uint64_t>(w.dmg));
    h.AddFloat(w.range);
    h.AddFloat(w.arc);
    h.AddU64(static_cast<uint64_t>(w.windup));
    h.AddU64(static_cast<uint64_t>(w.active));
    h.AddU64(static_cast<uint64_t>(w.recovery));
    h.AddFloat(w.knock);
    h.AddFloat(w.weight);
    h.AddFloat(w.moveMul);
    h.AddFloat(w.projSpeed);
    h.AddFloat(w.projGravity);
    h.AddU64(static_cast<uint64_t>(w.pierce));
    h.AddU64(static_cast<uint64_t>(w.weaponSkills.smallCount));
    h.AddU64(static_cast<uint64_t>(w.weaponSkills.ultimateDamage));
    h.AddU64(static_cast<uint64_t>(w.weaponSkills.skillCooldownTicks));
    h.AddU64(static_cast<uint64_t>(w.weaponSkills.ultimateCooldownTicks));
    for (int s = 0; s < w.weaponSkills.smallCount && s < sf::MAX_WEAPON_SMALL_SKILLS; ++s) {
        h.AddFloat(w.weaponSkills.small[s].probability);
        h.AddU64(static_cast<uint64_t>(w.weaponSkills.small[s].damage));
        h.AddU64(static_cast<uint64_t>(w.weaponSkills.small[s].altDamage));
    }
    if (!w.sourcePath.empty()) {
        HashFileContent(h, PathFromUtf8(w.sourcePath));
    }
}

void HashMaps(Fnv1a64& h, const std::vector<MapEntry>& maps) {
    for (const MapEntry& e : maps) {
        h.AddString(e.name);
        h.AddString(e.kind);
        if (!e.path.empty()) {
            HashFileContent(h, PathFromUtf8(e.path));
        }
    }
}

} // namespace

struct SfTrainEnvHandleImpl {
    uint32_t apiVersion = SF_TRAIN_ENV_API_VERSION;
    fs::path root;
    sf::WeaponDB weapons;
    std::vector<const sf::WeaponDef*> weaponCatalog; // 按 id 排序
    std::unordered_map<std::string, int> weaponIndex; // lower id -> catalog index
    std::vector<MapEntry> maps;
    sf::Tuning tuning{};
    std::string catalogHash;
    std::string weaponsHash;
    std::string mapsHash;
    std::string tuningHash;
    std::string simSignature;
    std::vector<BotModule> modules;
    std::string moduleLoadErrors;
    SfBotParams botParams{};
    RewardConfig reward;
    int numEnvs = 0;
    int threads = 1;
    int learnerActor = 0;
    int actionRepeat = 1;
    int maxTicks = 2700;
    std::string defaultOpponent = "default_bot";
    std::vector<EnvSlot> slots;
    std::unique_ptr<WorkerPool> pool;
    std::string lastError;

    ~SfTrainEnvHandleImpl() {
        pool.reset();
        for (EnvSlot& slot : slots) {
            DestroySlotBots(slot);
        }
        for (BotModule& m : modules) {
            UnloadModule(m);
        }
    }

    void DestroySlotBots(EnvSlot& slot) {
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            if (slot.botHandles[i] == nullptr) {
                continue;
            }
            const int mi = slot.ctrlModule[i];
            if (mi >= 0 && mi < static_cast<int>(modules.size()) &&
                modules[static_cast<size_t>(mi)].destroy != nullptr) {
                modules[static_cast<size_t>(mi)].destroy(slot.botHandles[i]);
            }
            slot.botHandles[i] = nullptr;
        }
    }

    int FindModuleToken(const std::string& raw) const {
        std::string token = raw;
        if (token.rfind("bot:", 0) == 0) {
            token = token.substr(4);
        }
        if (token.empty()) {
            return -1;
        }
        // 纯数字按 manifest 顺序的 0 起始下标解析。
        bool allDigits = true;
        for (char c : token) {
            if (c < '0' || c > '9') {
                allDigits = false;
                break;
            }
        }
        if (allDigits) {
            const int idx = std::atoi(token.c_str());
            if (idx >= 0 && idx < static_cast<int>(modules.size())) {
                return idx;
            }
        }
        for (int i = 0; i < static_cast<int>(modules.size()); ++i) {
            if (modules[static_cast<size_t>(i)].name == token) {
                return i;
            }
        }
        const std::string lower = LowerAscii(token);
        for (int i = 0; i < static_cast<int>(modules.size()); ++i) {
            if (LowerAscii(modules[static_cast<size_t>(i)].name) == lower) {
                return i;
            }
        }
        return -1;
    }

    const MapEntry* FindMap(const std::string& raw) const {
        std::string target = LowerAscii(NormalizeSlashes(raw));
        if (target.empty() || target == "builtin") {
            return &maps.front(); // builtin 固定在第 0 项
        }
        for (const MapEntry& e : maps) {
            const fs::path p = PathFromUtf8(e.path);
            const std::string name = LowerAscii(NormalizeSlashes(e.name));
            const std::string file = LowerAscii(Utf8FromPath(p.filename()));
            const std::string stem = LowerAscii(Utf8FromPath(p.stem()));
            if (name == target || file == target || stem == target) {
                return &e;
            }
        }
        return nullptr;
    }

    const sf::WeaponDef* FindWeapon(const std::string& id) const {
        const auto it = weaponIndex.find(LowerAscii(id));
        if (it == weaponIndex.end()) {
            return nullptr;
        }
        return weaponCatalog[static_cast<size_t>(it->second)];
    }
};

std::string BuildSimSignature() {
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "envApi=%u;botApi=%u;obsVersion=%d;obsDim=%d;worldSize=%u;actorSize=%u;tick=%d",
                  static_cast<unsigned>(SF_TRAIN_ENV_API_VERSION),
                  static_cast<unsigned>(SF_BOT_API_VERSION), sf::BOT_OBS_VERSION,
                  sf::BOT_OBS_DIM, static_cast<unsigned>(sizeof(sf::World)),
                  static_cast<unsigned>(sizeof(sf::Actor)), sf::TICK_RATE);
    return std::string(buf);
}

bool ValidateFinite(double v) { return std::isfinite(v); }

// ============================================================================
// C ABI
// ============================================================================

extern "C" {

uint32_t SF_ENV_CALL SfTrainEnvApiVersion(void) { return SF_TRAIN_ENV_API_VERSION; }

const char* SF_ENV_CALL SfTrainEnvManifestJson(const char* requestJson) {
    SetGlobalError("");
    try {
        json req = json::object();
        if (requestJson != nullptr && requestJson[0] != '\0') {
            req = json::parse(requestJson);
        }
        std::string rootStr;
        if (req.is_object()) {
            rootStr = req.value("root", std::string());
        }
        std::string rootErr;
        const fs::path root = ResolveRoot(rootStr, &rootErr);
        if (root.empty()) {
            SetGlobalError(rootErr);
            return nullptr;
        }

        sf::WeaponDB db;
        std::string loadErr;
        const std::string weaponDir = Utf8FromPath(root / "assets" / "data" / "weapons");
        if (!sf::LoadWeaponsDir(weaponDir.c_str(), db, &loadErr)) {
            SetGlobalError("failed to load weapons from " + weaponDir + ": " + loadErr);
            return nullptr;
        }
        std::vector<const sf::WeaponDef*> sortedWeapons;
        sortedWeapons.reserve(db.weapons.size());
        for (const sf::WeaponDef& w : db.weapons) {
            sortedWeapons.push_back(&w);
        }
        std::sort(sortedWeapons.begin(), sortedWeapons.end(),
                  [](const sf::WeaponDef* a, const sf::WeaponDef* b) { return a->id < b->id; });

        const std::vector<MapEntry> maps = DiscoverMaps(root);

        Fnv1a64 weaponsHasher;
        json weaponsJson = json::array();
        for (const sf::WeaponDef* w : sortedWeapons) {
            HashWeaponDef(weaponsHasher, *w);

            json wj;
            wj["id"] = w->id;
            wj["name"] = w->name;
            wj["type"] = w->type;
            wj["kind"] = static_cast<int>(w->kind);
            wj["class"] = static_cast<int>(w->cls);
            wj["dmg"] = w->dmg;
            wj["range"] = w->range;
            wj["arc"] = w->arc;
            wj["windup"] = w->windup;
            wj["active"] = w->active;
            wj["recovery"] = w->recovery;
            wj["knock"] = w->knock;
            wj["weight"] = w->weight;
            wj["moveMul"] = w->moveMul;
            wj["projSpeed"] = w->projSpeed;
            wj["projGravity"] = w->projGravity;
            wj["pierce"] = w->pierce;
            wj["smallSkillCount"] = w->weaponSkills.smallCount;
            wj["ultimateDamage"] = w->weaponSkills.ultimateDamage;
            wj["skillCooldownTicks"] = w->weaponSkills.skillCooldownTicks;
            wj["ultimateCooldownTicks"] = w->weaponSkills.ultimateCooldownTicks;
            weaponsJson.push_back(wj);
        }

        Fnv1a64 mapsHasher;
        json mapsJson = json::array();
        for (const MapEntry& e : maps) {
            mapsHasher.AddString(e.name);
            mapsHasher.AddString(e.kind);
            if (!e.path.empty()) {
                HashFileContent(mapsHasher, PathFromUtf8(e.path));
            }
            json mj;
            mj["name"] = e.name;
            mj["kind"] = e.kind;
            mapsJson.push_back(mj);
        }

        Fnv1a64 catalogHasher;
        catalogHasher.AddString(weaponsHasher.Hex());
        catalogHasher.AddString(mapsHasher.Hex());

        const std::string tuningPathStr =
            req.is_object() ? req.value("tuningPath", std::string()) : std::string();
        fs::path tuningPath;
        if (tuningPathStr.empty()) {
            tuningPath = root / "config" / "default" / "tuning.json";
        } else {
            tuningPath = PathFromUtf8(tuningPathStr);
            if (!tuningPath.is_absolute()) {
                const fs::path fromRoot = root / tuningPath;
                std::error_code ec;
                tuningPath = fs::exists(fromRoot, ec) && !ec ? fromRoot : (fs::current_path() / tuningPath);
            }
        }
        sf::Tuning tuning = sf::DefaultTuning();
        std::string tuneErr;
        if (!sf::front::LoadTuningFile(tuning, Utf8FromPath(tuningPath), &tuneErr)) {
            SetGlobalError("failed to load tuning: " + tuneErr);
            return nullptr;
        }
        Fnv1a64 tuningHasher;
        std::error_code tuningEc;
        if (fs::exists(tuningPath, tuningEc) && !tuningEc) {
            HashFileContent(tuningHasher, tuningPath);
        } else {
            tuningHasher.AddString("default-tuning");
        }

        const std::vector<std::string> botDirs = ResolveBotDirs(req, root);
        std::vector<BotModule> modules;
        std::string botErr;
        LoadBotModules(botDirs, modules, &botErr);
        json botJson = json::array();
        for (const BotModule& m : modules) {
            json bj;
            bj["name"] = m.name;
            bj["path"] = m.path;
            botJson.push_back(bj);
        }
        for (BotModule& m : modules) {
            UnloadModule(m);
        }

        json out;
        out["apiVersion"] = SF_TRAIN_ENV_API_VERSION;
        out["root"] = Utf8FromPath(root);
        out["simSignature"] = BuildSimSignature();
        out["obsVersion"] = sf::BOT_OBS_VERSION;
        out["obsDim"] = sf::BOT_OBS_DIM;
        out["numActions"] = SF_ENV_NUM_ACTIONS;
        out["numActors"] = SF_ENV_NUM_ACTORS;
        out["tickRate"] = sf::TICK_RATE;
        out["worldSize"] = static_cast<uint32_t>(sizeof(sf::World));
        out["actorSize"] = static_cast<uint32_t>(sizeof(sf::Actor));
        out["catalogHash"] = catalogHasher.Hex();
        out["weaponsHash"] = weaponsHasher.Hex();
        out["mapsHash"] = mapsHasher.Hex();
        out["tuningHash"] = tuningHasher.Hex();
        out["weapons"] = weaponsJson;
        out["maps"] = mapsJson;
        out["botModules"] = botJson;
        out["botErrors"] = botErr;
        out["metrics"] = json::array(
            {"learnerHp", "learnerMaxHp", "damageDealt", "damageTaken", "envDamage",
             "friendlyDamage", "hits", "smallCasts", "ultCasts", "episodeTicks",
             "episodeReturn", "learnerDead"});
        out["outcomes"] = json::object({{"0", "ongoing"},
                                        {"1", "win"},
                                        {"2", "loss"},
                                        {"3", "draw"},
                                        {"4", "timeout"}});

        const std::string dumped = out.dump();
        char* copy = new char[dumped.size() + 1];
        std::memcpy(copy, dumped.c_str(), dumped.size() + 1);
        return copy;
    } catch (const std::exception& e) {
        SetGlobalError(std::string("manifest failed: ") + e.what());
        return nullptr;
    }
}

void SF_ENV_CALL SfTrainEnvFreeString(const char* text) { delete[] text; }

SfTrainEnvHandle SF_ENV_CALL SfTrainEnvCreate(const char* configJson) {
    SetGlobalError("");
    try {
        json cfg = json::object();
        if (configJson != nullptr && configJson[0] != '\0') {
            cfg = json::parse(configJson);
        }
        if (!cfg.is_object()) {
            SetGlobalError("config must be a JSON object");
            return nullptr;
        }
        auto handle = std::make_unique<SfTrainEnvHandleImpl>();
        std::string rootErr;
        const std::string rootStr = cfg.value("root", std::string());
        handle->root = ResolveRoot(rootStr, &rootErr);
        if (handle->root.empty()) {
            SetGlobalError(rootErr);
            return nullptr;
        }

        const std::string weaponDir = Utf8FromPath(handle->root / "assets" / "data" / "weapons");
        std::string loadErr;
        if (!sf::LoadWeaponsDir(weaponDir.c_str(), handle->weapons, &loadErr)) {
            SetGlobalError("failed to load weapons: " + loadErr);
            return nullptr;
        }
        for (const sf::WeaponDef& w : handle->weapons.weapons) {
            handle->weaponCatalog.push_back(&w);
        }
        std::sort(handle->weaponCatalog.begin(), handle->weaponCatalog.end(),
                  [](const sf::WeaponDef* a, const sf::WeaponDef* b) { return a->id < b->id; });
        for (int i = 0; i < static_cast<int>(handle->weaponCatalog.size()); ++i) {
            handle->weaponIndex[LowerAscii(handle->weaponCatalog[static_cast<size_t>(i)]->id)] = i;
        }
        if (handle->weaponCatalog.empty()) {
            SetGlobalError("weapon database is empty");
            return nullptr;
        }

        handle->maps = DiscoverMaps(handle->root);

        std::string tuningPathStr = cfg.value("tuningPath", std::string());
        fs::path tuningPath;
        if (tuningPathStr.empty()) {
            tuningPath = handle->root / "config" / "default" / "tuning.json";
        } else {
            tuningPath = PathFromUtf8(tuningPathStr);
            if (!tuningPath.is_absolute()) {
                const fs::path fromRoot = handle->root / tuningPath;
                std::error_code ec;
                tuningPath = fs::exists(fromRoot, ec) && !ec ? fromRoot : (fs::current_path() / tuningPath);
            }
        }
        handle->tuning = sf::DefaultTuning();
        std::string tuneErr;
        if (!sf::front::LoadTuningFile(handle->tuning, Utf8FromPath(tuningPath), &tuneErr)) {
            SetGlobalError("failed to load tuning: " + tuneErr);
            return nullptr;
        }
        {
            Fnv1a64 th;
            std::error_code ec;
            if (fs::exists(tuningPath, ec) && !ec) {
                HashFileContent(th, tuningPath);
            } else {
                th.AddString("default-tuning");
            }
            handle->tuningHash = th.Hex();
        }

        // 计算与 manifest 一致的 catalogHash。
        {
            Fnv1a64 weaponsHasher;
            for (const sf::WeaponDef* w : handle->weaponCatalog) {
                HashWeaponDef(weaponsHasher, *w);
            }
            Fnv1a64 mapsHasher;
            HashMaps(mapsHasher, handle->maps);
            Fnv1a64 ch;
            ch.AddString(weaponsHasher.Hex());
            ch.AddString(mapsHasher.Hex());
            handle->weaponsHash = weaponsHasher.Hex();
            handle->mapsHash = mapsHasher.Hex();
            handle->catalogHash = ch.Hex();
        }

        handle->numEnvs = cfg.value("numEnvs", 1);
        if (handle->numEnvs < 1 || handle->numEnvs > 4096) {
            SetGlobalError("numEnvs must be in [1, 4096]");
            return nullptr;
        }
        handle->threads = cfg.value("threads", 0);
        if (handle->threads <= 0) {
            const unsigned hw = std::thread::hardware_concurrency();
            handle->threads = static_cast<int>(hw > 0 ? hw : 1);
        }
        handle->threads = std::clamp(handle->threads, 1, std::min(64, handle->numEnvs));
        handle->learnerActor = cfg.value("learnerActor", 0);
        if (handle->learnerActor < 0 || handle->learnerActor >= sf::MAX_ACTORS) {
            SetGlobalError("learnerActor must be in [0, 3]");
            return nullptr;
        }
        handle->actionRepeat = cfg.value("actionRepeat", 1);
        if (handle->actionRepeat < 1 || handle->actionRepeat > 60) {
            SetGlobalError("actionRepeat must be in [1, 60]");
            return nullptr;
        }
        handle->maxTicks = cfg.value("maxTicks", 2700);
        if (handle->maxTicks < 1 || handle->maxTicks > 1000000) {
            SetGlobalError("maxTicks must be in [1, 1000000]");
            return nullptr;
        }
        handle->defaultOpponent = cfg.value("defaultOpponent", std::string("default_bot"));
        handle->botParams = ParseBotParams(cfg.contains("botParams") ? cfg["botParams"] : json::object());
        handle->reward = ParseReward(cfg.contains("reward") ? cfg["reward"] : json::object());
        if (!ValidateFinite(handle->reward.damageDealt) ||
            !ValidateFinite(handle->reward.damageTakenPenalty) ||
            !ValidateFinite(handle->reward.friendlyFirePenalty) ||
            !ValidateFinite(handle->reward.win) || !ValidateFinite(handle->reward.loss) ||
            !ValidateFinite(handle->reward.draw) || !ValidateFinite(handle->reward.timeout) ||
            !ValidateFinite(handle->reward.timePenalty)) {
            SetGlobalError("reward weights must be finite");
            return nullptr;
        }

        const std::vector<std::string> botDirs = ResolveBotDirs(cfg, handle->root);
        LoadBotModules(botDirs, handle->modules, &handle->moduleLoadErrors);
        handle->simSignature = BuildSimSignature();

        handle->slots.resize(static_cast<size_t>(handle->numEnvs));
        for (int i = 0; i < handle->numEnvs; ++i) {
            EnvSlot& s = handle->slots[static_cast<size_t>(i)];
            s.learnerActor = handle->learnerActor;
            s.actionRepeat = handle->actionRepeat;
            s.maxTicks = handle->maxTicks;
        }
        handle->pool = std::make_unique<WorkerPool>(handle->threads);
        return handle.release();
    } catch (const std::exception& e) {
        SetGlobalError(std::string("create failed: ") + e.what());
        return nullptr;
    }
}

void SF_ENV_CALL SfTrainEnvDestroy(SfTrainEnvHandle handle) { delete handle; }

int32_t SF_ENV_CALL SfTrainEnvNumEnvs(SfTrainEnvHandle handle) {
    return handle != nullptr ? handle->numEnvs : 0;
}

int32_t SF_ENV_CALL SfTrainEnvObsDim(SfTrainEnvHandle handle) {
    (void)handle;
    return sf::BOT_OBS_DIM;
}

const char* SF_ENV_CALL SfTrainEnvLastError(SfTrainEnvHandle handle) {
    if (handle != nullptr) {
        return handle->lastError.c_str();
    }
    return g_lastError.c_str();
}

int32_t SF_ENV_CALL SfTrainEnvReset(SfTrainEnvHandle handle, int32_t envIndex,
                                    const char* scenarioJson, float* outObs) {
    if (handle == nullptr) {
        SetGlobalError("null env handle");
        return -1;
    }
    handle->lastError.clear();
    if (envIndex < 0 || envIndex >= handle->numEnvs) {
        handle->lastError = "envIndex out of range";
        return -2;
    }
    EnvSlot& slot = handle->slots[static_cast<size_t>(envIndex)];
    std::array<SfBotHandle, sf::MAX_ACTORS> newHandles{};
    int newCtrlKind[sf::MAX_ACTORS] = {2, 2, 2, 2};
    int newCtrlModule[sf::MAX_ACTORS] = {-1, -1, -1, -1};
    auto cleanupNewHandles = [&]() {
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            if (newHandles[static_cast<size_t>(i)] != nullptr) {
                const int mi = newCtrlModule[i];
                if (mi >= 0 && mi < static_cast<int>(handle->modules.size())) {
                    handle->modules[static_cast<size_t>(mi)].destroy(newHandles[static_cast<size_t>(i)]);
                }
                newHandles[static_cast<size_t>(i)] = nullptr;
            }
        }
    };
    try {
        json sc = json::object();
        if (scenarioJson != nullptr && scenarioJson[0] != '\0') {
            sc = json::parse(scenarioJson);
        }
        if (!sc.is_object()) {
            handle->lastError = "scenario must be a JSON object";
            return -3;
        }
        const uint32_t seed = sc.value("seed", 0u);
        const std::string mapName = sc.value("map", std::string());
        const MapEntry* mapEntry = handle->FindMap(mapName);
        if (mapEntry == nullptr) {
            handle->lastError = "map not found: " + mapName;
            return -4;
        }
        std::string mode = LowerAscii(sc.value("mode", std::string("1v1")));
        sf::MatchSetup setup{};
        setup.shuffleSeed = sc.value("shuffleSeed", 0u);
        if (mode == "1v1" || mode == "mp2" || mode == "2p") {
            setup.mode = sf::MATCH_MULTIPLAYER;
            setup.playerCount = 2;
        } else if (mode == "mp3" || mode == "3p") {
            setup.mode = sf::MATCH_MULTIPLAYER;
            setup.playerCount = 3;
        } else if (mode == "mp4" || mode == "4p" || mode == "ffa") {
            setup.mode = sf::MATCH_MULTIPLAYER;
            setup.playerCount = 4;
        } else if (mode == "1v3") {
            setup.mode = sf::MATCH_BOT_1V3;
            setup.botCount = 3;
            setup.freeForAll = 0;
        } else if (mode == "1v3_ffa" || mode == "1v3ffa") {
            setup.mode = sf::MATCH_BOT_1V3;
            setup.botCount = 3;
            setup.freeForAll = 1;
        } else {
            handle->lastError = "unknown mode: " + mode;
            return -5;
        }

        // 先解析控制器（暂存，等世界初始化成功后再写入 slot.ctrlModule 用于清理）。
        // 需要先知道激活角色数量，按模式推断（与 ResolveMatchInfo 一致）。
        int activeCount = sf::MAX_ACTORS;
        if (setup.mode == sf::MATCH_MULTIPLAYER) {
            activeCount = std::clamp(static_cast<int>(setup.playerCount), 2, sf::MAX_ACTORS);
        } else {
            activeCount = 1 + std::clamp(static_cast<int>(setup.botCount), 1, sf::MAX_ACTORS - 1);
        }
        if (handle->learnerActor >= activeCount) {
            handle->lastError = "learnerActor is not active in this mode";
            return -6;
        }

        const json controllersJson =
            sc.contains("controllers") && sc["controllers"].is_array() ? sc["controllers"] : json::array();
        const std::string defaultOpp = sc.value("opponent", handle->defaultOpponent);
        for (int i = 0; i < activeCount; ++i) {
            std::string token;
            if (i < static_cast<int>(controllersJson.size()) && controllersJson[static_cast<size_t>(i)].is_string()) {
                token = controllersJson[static_cast<size_t>(i)].get<std::string>();
            } else if (i == handle->learnerActor) {
                token = "learner";
            } else {
                token = "bot:" + defaultOpp;
            }
            const std::string lower = LowerAscii(token);
            if (lower == "learner" || lower == "external" || lower == "policy") {
                if (i != handle->learnerActor) {
                    handle->lastError = "only learnerActor may use external control";
                    return -7;
                }
                newCtrlKind[i] = 0;
                newCtrlModule[i] = -1;
            } else if (lower == "hybrid") {
                // 外部高层动作（0..4）交给 bot_master 专用驱动，仅限 learnerActor。
                if (i != handle->learnerActor) {
                    handle->lastError = "only learnerActor may use hybrid control";
                    return -7;
                }
                newCtrlKind[i] = 3;
                newCtrlModule[i] = -1;
            } else if (lower == "idle") {
                newCtrlKind[i] = 2;
                newCtrlModule[i] = -1;
            } else {
                int mi = handle->FindModuleToken(token);
                if (mi < 0 && !(token.rfind("bot:", 0) == 0)) {
                    // 允许直接写模块名（无 bot: 前缀）
                    mi = handle->FindModuleToken("bot:" + token);
                }
                if (mi < 0) {
                    handle->lastError = "bot module not found for controller: " + token +
                                        " (available: " + std::to_string(handle->modules.size()) + ")";
                    return -8;
                }
                newCtrlKind[i] = 1;
                newCtrlModule[i] = mi;
            }
        }

        sf::World newWorld{};
        sf::WorldInit(newWorld, seed, handle->tuning, mapEntry->path.empty() ? nullptr : mapEntry->path.c_str(),
                      &setup);

        // 武器分配：json 数组按角色槽位；缺省/空字符串按种子确定性随机。
        const json weaponsJson =
            sc.contains("weapons") && sc["weapons"].is_array() ? sc["weapons"] : json::array();
        uint32_t weaponRng = MixSeed(seed, 0x51ED270Bu ^ static_cast<uint32_t>(newWorld.match.rollSeed));
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            if (newWorld.match.actorActive[i] == 0) {
                continue;
            }
            std::string wid;
            if (i < static_cast<int>(weaponsJson.size()) && weaponsJson[static_cast<size_t>(i)].is_string()) {
                wid = weaponsJson[static_cast<size_t>(i)].get<std::string>();
            }
            const sf::WeaponDef* def = nullptr;
            if (!wid.empty()) {
                def = handle->FindWeapon(wid);
                if (def == nullptr) {
                    handle->lastError = "weapon not found: " + wid;
                    return -9;
                }
            } else {
                weaponRng = MixSeed(weaponRng, static_cast<uint32_t>(i + 1) * 0x9E3779B9u);
                const int pick = static_cast<int>(weaponRng % static_cast<uint32_t>(handle->weaponCatalog.size()));
                def = handle->weaponCatalog[static_cast<size_t>(pick)];
            }
            ApplyWeaponDef(newWorld, newWorld.actors[i], *def);
        }

        // 为 Bot 控制器创建独立句柄（世界初始化成功后）。
        for (int i = 0; i < activeCount; ++i) {
            if (newCtrlKind[i] != 1) {
                continue;
            }
            const int mi = newCtrlModule[i];
            SfBotCreateInfo info{};
            info.structSize = static_cast<uint32_t>(sizeof(SfBotCreateInfo));
            info.apiVersion = SF_BOT_API_VERSION;
            info.worldSize = static_cast<uint32_t>(sizeof(sf::World));
            info.actorSize = static_cast<uint32_t>(sizeof(sf::Actor));
            info.tickRate = static_cast<uint32_t>(sf::TICK_RATE);
            info.actorIndex = i;
            uint32_t botSeed = MixSeed(seed ^ (0x9E3779B9u * static_cast<uint32_t>(i + 1)),
                                       static_cast<uint32_t>(newWorld.match.rollSeed) + 0x85EBCA6Bu);
            if (botSeed == 0u) {
                botSeed = 0x9E3779B9u;
            }
            info.seed = botSeed;
            BotModule& mod = handle->modules[static_cast<size_t>(mi)];
            SfBotHandle bh = mod.create(&info);
            if (bh == nullptr) {
                handle->lastError = "SfBotCreate failed for module: " + mod.name;
                cleanupNewHandles();
                return -10;
            }
            newHandles[static_cast<size_t>(i)] = bh;
        }

        const int newActionRepeat = sc.value("actionRepeat", handle->actionRepeat);
        if (newActionRepeat < 1 || newActionRepeat > 60) {
            cleanupNewHandles();
            handle->lastError = "scenario actionRepeat must be in [1, 60]";
            return -11;
        }
        const int newMaxTicks = sc.value("maxTicks", handle->maxTicks);
        if (newMaxTicks < 1 || newMaxTicks > 1000000) {
            cleanupNewHandles();
            handle->lastError = "scenario maxTicks must be in [1, 1000000]";
            return -12;
        }

        // 提交到 slot。
        handle->DestroySlotBots(slot);
        slot.world = newWorld;
        slot.learnerActor = handle->learnerActor;
        slot.actionRepeat = newActionRepeat;
        slot.maxTicks = newMaxTicks;
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            slot.ctrlKind[i] = newCtrlKind[i];
            slot.ctrlModule[i] = newCtrlModule[i];
            slot.botHandles[i] = newHandles[static_cast<size_t>(i)];
            newHandles[static_cast<size_t>(i)] = nullptr;
            slot.hybridInit[i] = false;
            if (newCtrlKind[i] == 3) {
                uint32_t hybridSeed = MixSeed(seed ^ (0x9E3779B9u * static_cast<uint32_t>(i + 1)),
                                              static_cast<uint32_t>(newWorld.match.rollSeed) + 0x85EBCA6Bu);
                if (hybridSeed == 0u) {
                    hybridSeed = 0x9E3779B9u;
                }
                bot_master_driver::ResetState(slot.hybridExec[i], hybridSeed, i);
                slot.hybridInit[i] = true;
            }
        }
        slot.episodeTicks = 0;
        slot.done = 0;
        slot.truncated = 0;
        slot.outcome = SF_ENV_OUTCOME_ONGOING;
        slot.processedHitSerial = slot.world.hitSerial;
        slot.episodeReturn = 0.0;
        slot.damageDealt = 0.0;
        slot.damageTaken = 0.0;
        slot.envDamage = 0.0;
        slot.friendlyDamage = 0.0;
        slot.hits = 0;
        slot.smallCasts = 0;
        slot.ultCasts = 0;
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            slot.prevHp[i] = slot.world.actors[i].hp;
            slot.prevSmallCd[i] = slot.world.actors[i].skillCooldown;
            slot.prevUltCd[i] = slot.world.actors[i].ultimateCooldown;
            slot.lastButtons[i] = 0;
        }
        slot.initialized = true;
        if (outObs != nullptr) {
            sf::BuildBotObs(slot.world, slot.learnerActor, outObs);
        }
        return 0;
    } catch (const std::exception& e) {
        cleanupNewHandles();
        handle->lastError = std::string("reset failed: ") + e.what();
        return -13;
    }
}

namespace {

void FillSlotOutputs(const EnvSlot& slot, double rewardChunk, float* obsRow, double* outReward,
                     uint8_t* outDone, uint8_t* outTruncated, int8_t* outOutcome,
                     uint8_t* outActions, int32_t* outHp, double* outMetrics) {
    if (obsRow != nullptr) {
        sf::BuildBotObs(slot.world, slot.learnerActor, obsRow);
    }
    if (outReward != nullptr) {
        *outReward = rewardChunk;
    }
    if (outDone != nullptr) {
        *outDone = slot.done;
    }
    if (outTruncated != nullptr) {
        *outTruncated = slot.truncated;
    }
    if (outOutcome != nullptr) {
        *outOutcome = slot.outcome;
    }
    if (outActions != nullptr) {
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            outActions[i] = slot.lastButtons[i];
        }
    }
    if (outHp != nullptr) {
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            outHp[i] = slot.world.actors[i].hp;
        }
    }
    if (outMetrics != nullptr) {
        const sf::Actor& learner = slot.world.actors[static_cast<size_t>(slot.learnerActor)];
        outMetrics[SF_ENV_METRIC_LEARNER_HP] = static_cast<double>(learner.hp);
        outMetrics[SF_ENV_METRIC_LEARNER_MAX_HP] = static_cast<double>(learner.maxHp);
        outMetrics[SF_ENV_METRIC_DAMAGE_DEALT] = slot.damageDealt;
        outMetrics[SF_ENV_METRIC_DAMAGE_TAKEN] = slot.damageTaken;
        outMetrics[SF_ENV_METRIC_ENV_DAMAGE] = slot.envDamage;
        outMetrics[SF_ENV_METRIC_FRIENDLY_DAMAGE] = slot.friendlyDamage;
        outMetrics[SF_ENV_METRIC_HITS] = static_cast<double>(slot.hits);
        outMetrics[SF_ENV_METRIC_SMALL_CASTS] = static_cast<double>(slot.smallCasts);
        outMetrics[SF_ENV_METRIC_ULT_CASTS] = static_cast<double>(slot.ultCasts);
        outMetrics[SF_ENV_METRIC_EPISODE_TICKS] = static_cast<double>(slot.episodeTicks);
        outMetrics[SF_ENV_METRIC_EPISODE_RETURN] = slot.episodeReturn;
        outMetrics[SF_ENV_METRIC_LEARNER_DEAD] = learner.dead != 0 ? 1.0 : 0.0;
    }
}

void StepOneSlot(SfTrainEnvHandleImpl& h, EnvSlot& slot, uint8_t actionByte, float* obsRow,
                 double* outReward, uint8_t* outDone, uint8_t* outTruncated, int8_t* outOutcome,
                 uint8_t* outActions, int32_t* outHp, double* outMetrics) {
    if (!slot.initialized) {
        FillSlotOutputs(slot, 0.0, obsRow, outReward, outDone, outTruncated, outOutcome,
                        outActions, outHp, outMetrics);
        return;
    }
    if (slot.done != 0) {
        FillSlotOutputs(slot, 0.0, obsRow, outReward, outDone, outTruncated, outOutcome,
                        outActions, outHp, outMetrics);
        return;
    }

    const int learner = slot.learnerActor;
    const uint8_t learnerTeam = slot.world.match.actorTeam[learner];
    const RewardConfig& rw = h.reward;
    const bool hybridLearner = slot.ctrlKind[learner] == 3;
    const uint8_t action = (slot.ctrlKind[learner] == 0) ? static_cast<uint8_t>(actionByte & 0x3Fu) : 0u;
    const sf::MasterIntent hybridIntent =
        hybridLearner ? sf::DecodeMasterAction(actionByte) : sf::MasterIntent{};
    double chunkReward = 0.0;

    for (int rep = 0; rep < slot.actionRepeat && slot.done == 0; ++rep) {
        sf::InputCmd cmds[sf::MAX_ACTORS] = {};
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            const sf::Actor& a = slot.world.actors[i];
            if (a.active == 0 || a.dead != 0) {
                cmds[i].buttons = 0;
                slot.lastButtons[i] = 0;
                continue;
            }
            uint8_t buttons = 0;
            if (slot.ctrlKind[i] == 1) {
                const int mi = slot.ctrlModule[i];
                if (mi >= 0 && mi < static_cast<int>(h.modules.size()) &&
                    slot.botHandles[i] != nullptr) {
                    buttons = h.modules[static_cast<size_t>(mi)].think(slot.botHandles[i], &slot.world,
                                                                       &h.botParams);
                }
            } else if (slot.ctrlKind[i] == 3) {
                if (slot.hybridInit[i]) {
                    buttons = bot_master_driver::ThinkMaster(slot.hybridExec[i], slot.world,
                                                     &h.botParams, &hybridIntent);
                }
            } else if (slot.ctrlKind[i] == 0) {
                buttons = (i == learner) ? action : 0u;
            } else {
                buttons = 0u;
            }
            cmds[i].buttons = buttons;
            slot.lastButtons[i] = buttons;
        }

        sf::SimStep(slot.world, cmds);
        ++slot.episodeTicks;

        double deltaDealt = 0.0;
        double deltaTaken = 0.0;
        double deltaFriendly = 0.0;
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            const sf::Actor& a = slot.world.actors[j];
            const int hp = a.hp;
            if (hp < slot.prevHp[j]) {
                const int loss = slot.prevHp[j] - hp;
                const uint8_t attacker = a.lastAttacker;
                if (j == learner) {
                    deltaTaken += static_cast<double>(loss);
                    if (attacker >= sf::MAX_ACTORS) {
                        slot.envDamage += static_cast<double>(loss);
                    }
                } else {
                    const bool enemy = slot.world.match.actorTeam[j] != learnerTeam;
                    const bool byLearner = attacker == static_cast<uint8_t>(learner);
                    if (enemy && byLearner) {
                        deltaDealt += static_cast<double>(loss);
                    } else if (!enemy && byLearner) {
                        deltaFriendly += static_cast<double>(loss);
                    }
                }
            }
            slot.prevHp[j] = hp;
        }
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            const sf::Actor& a = slot.world.actors[i];
            if (a.active == 0) {
                continue;
            }
            if (a.skillCooldown > slot.prevSmallCd[i] && i == learner) {
                ++slot.smallCasts;
            }
            if (a.ultimateCooldown > slot.prevUltCd[i] && i == learner) {
                ++slot.ultCasts;
            }
            slot.prevSmallCd[i] = a.skillCooldown;
            slot.prevUltCd[i] = a.ultimateCooldown;
        }
        if (slot.world.hitSerial > slot.processedHitSerial) {
            uint32_t start = slot.processedHitSerial + 1u;
            if (slot.world.hitSerial - slot.processedHitSerial >
                static_cast<uint32_t>(sf::MAX_HIT_EVENTS)) {
                start = slot.world.hitSerial - static_cast<uint32_t>(sf::MAX_HIT_EVENTS) + 1u;
            }
            for (uint32_t serial = start; serial <= slot.world.hitSerial; ++serial) {
                const sf::HitEvent& event =
                    slot.world.hitEvents[(serial - 1u) % static_cast<uint32_t>(sf::MAX_HIT_EVENTS)];
                if (event.valid == 0 || event.serial != serial) {
                    continue;
                }
                if (event.effectKind == sf::HIT_EVENT_DAMAGE &&
                    event.attackerIndex == static_cast<uint8_t>(learner)) {
                    ++slot.hits;
                }
            }
            slot.processedHitSerial = slot.world.hitSerial;
        }
        slot.damageDealt += deltaDealt;
        slot.damageTaken += deltaTaken;
        slot.friendlyDamage += deltaFriendly;

        double tickReward = deltaDealt * rw.damageDealt - deltaTaken * rw.damageTakenPenalty -
                            deltaFriendly * rw.friendlyFirePenalty - rw.timePenalty;

        const bool learnerDead = slot.world.actors[learner].active == 0 ||
                                 slot.world.actors[learner].dead != 0;
        int enemyAlive = 0;
        for (int i = 0; i < sf::MAX_ACTORS; ++i) {
            const sf::Actor& a = slot.world.actors[i];
            if (a.active != 0 && a.dead == 0 &&
                slot.world.match.actorTeam[i] != learnerTeam) {
                ++enemyAlive;
            }
        }
        int8_t outcome = SF_ENV_OUTCOME_ONGOING;
        if (enemyAlive == 0 && learnerDead) {
            outcome = SF_ENV_OUTCOME_DRAW;
        } else if (enemyAlive == 0) {
            outcome = SF_ENV_OUTCOME_WIN;
        } else if (learnerDead) {
            outcome = SF_ENV_OUTCOME_LOSS;
        } else if (slot.episodeTicks >= slot.maxTicks) {
            outcome = SF_ENV_OUTCOME_TIMEOUT;
        }
        if (outcome != SF_ENV_OUTCOME_ONGOING) {
            slot.done = 1;
            slot.outcome = outcome;
            slot.truncated = (outcome == SF_ENV_OUTCOME_TIMEOUT) ? 1 : 0;
            if (outcome == SF_ENV_OUTCOME_WIN) {
                tickReward += rw.win;
            } else if (outcome == SF_ENV_OUTCOME_LOSS) {
                tickReward += rw.loss;
            } else if (outcome == SF_ENV_OUTCOME_DRAW) {
                tickReward += rw.draw;
            } else {
                tickReward += rw.timeout;
            }
        }
        chunkReward += tickReward;
        slot.episodeReturn += tickReward;
    }

    FillSlotOutputs(slot, chunkReward, obsRow, outReward, outDone, outTruncated, outOutcome,
                    outActions, outHp, outMetrics);
}

} // namespace

int32_t SF_ENV_CALL SfTrainEnvStep(SfTrainEnvHandle handle, const uint8_t* actions, float* outObs,
                                   double* outReward, uint8_t* outDone, uint8_t* outTruncated,
                                   int8_t* outOutcome, uint8_t* outActions, int32_t* outHp,
                                   double* outMetrics) {
    if (handle == nullptr) {
        SetGlobalError("null env handle");
        return -1;
    }
    for (const EnvSlot& slot : handle->slots) {
        if (!slot.initialized) {
            handle->lastError = "SfTrainEnvStep called before all envs were reset";
            return -2;
        }
    }
    const int n = handle->numEnvs;
    const int dim = sf::BOT_OBS_DIM;
    handle->lastError.clear();
    const std::function<void(int, int)> job = [&](int workerId, int workerCount) {
        for (int env = workerId; env < n; env += workerCount) {
            EnvSlot& slot = handle->slots[static_cast<size_t>(env)];
            const uint8_t actionByte = (actions != nullptr) ? actions[env] : 0u;
            float* obsRow = (outObs != nullptr) ? outObs + static_cast<size_t>(env) * dim : nullptr;
            double* rewardRow = (outReward != nullptr) ? outReward + env : nullptr;
            uint8_t* doneRow = (outDone != nullptr) ? outDone + env : nullptr;
            uint8_t* truncRow = (outTruncated != nullptr) ? outTruncated + env : nullptr;
            int8_t* outcomeRow = (outOutcome != nullptr) ? outOutcome + env : nullptr;
            uint8_t* actionsRow = (outActions != nullptr) ? outActions + static_cast<size_t>(env) * sf::MAX_ACTORS : nullptr;
            int32_t* hpRow = (outHp != nullptr) ? outHp + static_cast<size_t>(env) * sf::MAX_ACTORS : nullptr;
            double* metricsRow = (outMetrics != nullptr) ? outMetrics + static_cast<size_t>(env) * SF_ENV_METRIC_COUNT : nullptr;
            StepOneSlot(*handle, slot, actionByte, obsRow, rewardRow, doneRow, truncRow, outcomeRow,
                        actionsRow, hpRow, metricsRow);
        }
    };
    if (handle->pool != nullptr) {
        handle->pool->Run(job);
    } else {
        job(0, 1);
    }
    return 0;
}

} // extern "C"
