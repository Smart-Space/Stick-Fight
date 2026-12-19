#include "front/bot_host.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>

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

namespace sf::front {

namespace {

namespace fs = std::filesystem;

std::string LowerExt(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext;
}

void* LoadDynamicLibrary(const std::string& path) {
#if defined(_WIN32)
    return static_cast<void*>(LoadLibraryA(path.c_str()));
#else
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void UnloadDynamicLibrary(void* handle) {
    if (handle == nullptr) {
        return;
    }
#if defined(_WIN32)
    FreeLibrary(static_cast<HMODULE>(handle));
#else
    dlclose(handle);
#endif
}

template <typename Fn>
Fn LoadSymbol(void* handle, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<Fn>(GetProcAddress(static_cast<HMODULE>(handle), name));
#else
    return reinterpret_cast<Fn>(dlsym(handle, name));
#endif
}

std::string NormalizedKey(const fs::path& p) {
    std::error_code ec;
    fs::path abs = fs::weakly_canonical(p, ec);
    if (ec) {
        abs = p;
    }
    std::string s = abs.generic_string();
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

} // namespace

BotHost::~BotHost() {
    Shutdown();
}

void BotHost::Shutdown() {
    DestroyAll();
    for (Module& m : modules_) {
        UnloadDynamicLibrary(m.library);
        m.library = nullptr;
    }
    modules_.clear();
}

const std::string& BotHost::ModuleName(int index) const {
    static const std::string kEmpty;
    if (index < 0 || index >= ModuleCount()) {
        return kEmpty;
    }
    return modules_[static_cast<size_t>(index)].name;
}

const std::string& BotHost::ModulePath(int index) const {
    static const std::string kEmpty;
    if (index < 0 || index >= ModuleCount()) {
        return kEmpty;
    }
    return modules_[static_cast<size_t>(index)].path;
}

int BotHost::Discover(const std::vector<std::string>& dirs, std::string* outErr) {
    DestroyAll();
    for (Module& m : modules_) {
        UnloadDynamicLibrary(m.library);
    }
    modules_.clear();
    lastError_.clear();

    std::vector<fs::path> candidates;
    std::vector<std::string> seen;
    for (const std::string& dirUtf8 : dirs) {
        if (dirUtf8.empty()) {
            continue;
        }
        std::error_code ec;
        const std::u8string dirU8(reinterpret_cast<const char8_t*>(dirUtf8.data()), dirUtf8.size());
        const fs::path dir(dirU8);
        if (!fs::is_directory(dir, ec) || ec) {
            continue;
        }
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path& p = it->path();
            if (!fs::is_regular_file(p, ec) || ec) {
                continue;
            }
            const std::string ext = LowerExt(p);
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
    std::sort(candidates.begin(), candidates.end(), [](const fs::path& a, const fs::path& b) {
        return a.filename().generic_string() < b.filename().generic_string();
    });

    for (const fs::path& path : candidates) {
        const std::u8string u8path = path.u8string();
        const std::string pathUtf8(reinterpret_cast<const char*>(u8path.data()), u8path.size());
        void* lib = LoadDynamicLibrary(pathUtf8);
        if (lib == nullptr) {
            if (outErr != nullptr) {
                *outErr += "load failed: " + path.filename().string() + "; ";
            }
            continue;
        }
        Module m;
        m.path = pathUtf8;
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
        modules_.push_back(m);
    }

    lastError_ = (outErr != nullptr) ? *outErr : std::string();
    return static_cast<int>(modules_.size());
}

void BotHost::DestroyInstance(int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Instance& inst = instances_[actorIndex];
    if (inst.handle != nullptr && inst.moduleIndex >= 0 && inst.moduleIndex < ModuleCount()) {
        Module& m = modules_[static_cast<size_t>(inst.moduleIndex)];
        if (m.destroy != nullptr) {
            m.destroy(inst.handle);
        }
    }
    inst = Instance{};
}

void BotHost::DestroyAll() {
    for (int i = 0; i < MAX_ACTORS; ++i) {
        DestroyInstance(i);
    }
}

bool BotHost::HasInstance(int actorIndex) const {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    return instances_[actorIndex].handle != nullptr;
}

bool BotHost::CreateInstance(int moduleIndex, int actorIndex, uint32_t seed,
                             std::string* outErr) {
    DestroyInstance(actorIndex);
    if (moduleIndex < 0 || moduleIndex >= ModuleCount()) {
        if (outErr != nullptr) {
            *outErr = "invalid bot module index";
        }
        return false;
    }
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        if (outErr != nullptr) {
            *outErr = "invalid actor index";
        }
        return false;
    }
    Module& m = modules_[static_cast<size_t>(moduleIndex)];
    SfBotCreateInfo info{};
    info.structSize = static_cast<uint32_t>(sizeof(SfBotCreateInfo));
    info.apiVersion = SF_BOT_API_VERSION;
    info.worldSize = static_cast<uint32_t>(sizeof(World));
    info.actorSize = static_cast<uint32_t>(sizeof(Actor));
    info.tickRate = static_cast<uint32_t>(TICK_RATE);
    info.actorIndex = actorIndex;
    info.seed = seed;
    SfBotHandle handle = m.create(&info);
    if (handle == nullptr) {
        if (outErr != nullptr) {
            *outErr = "SfBotCreate failed for " + m.name;
        }
        return false;
    }
    instances_[actorIndex].moduleIndex = moduleIndex;
    instances_[actorIndex].handle = handle;
    return true;
}

InputCmd BotHost::Think(int moduleIndex, int actorIndex, const World& world,
                        const SfBotParams& params) {
    InputCmd cmd{};
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS || moduleIndex < 0 ||
        moduleIndex >= ModuleCount()) {
        return cmd;
    }
    Instance& inst = instances_[actorIndex];
    if (inst.handle == nullptr || inst.moduleIndex != moduleIndex) {
        return cmd;
    }
    Module& m = modules_[static_cast<size_t>(inst.moduleIndex)];
    if (m.think == nullptr) {
        return cmd;
    }
    cmd.buttons = m.think(inst.handle, &world, &params);
    return cmd;
}

} // namespace sf::front
