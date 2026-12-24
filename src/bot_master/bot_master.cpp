// D14 bot_master 混合式专家 Bot：adv2 执行器 + 小 MLP 高层决策头。
//
// 每 4 tick（15Hz）根据最近 4 帧观测（src/sim/bot_obs.h）做一次确定性前向，
// 输出 36 个高层动作之一解码为 Adv2Intent；每个 tick 由 adv2 执行器
// （src/bot_advance2/adv2_core.h，与训练环境共用）生成最终 1 字节按键。
// 权重文件默认查找 bot_master.dll 同目录下的 bot_master.bin，可用环境变量
// SF_BOT_MASTER_WEIGHTS 覆盖；缺失/无效时回退为中性意图（等价原 adv2）。

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "bot_advance2/adv2_core.h"
#include "bot_advance2/adv2_intent.h"
#include "sim/bot_api.h"
#include "sim/bot_obs.h"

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

constexpr int kModelFrameStack = 4;
constexpr int kModelHidden0 = 128;
constexpr int kModelHidden1 = 128;
constexpr int kInputDim = sf::BOT_OBS_DIM * kModelFrameStack;
constexpr uint32_t kWeightVersion = 2u;
constexpr int kNumTensors = 8;

struct MlpModel {
    bool valid = false;
    int obsDim = 0;
    int frameStack = 0;
    int h0 = 0;
    int h1 = 0;
    int decisionInterval = 4;
    std::vector<float> fc1w, fc1b;
    std::vector<float> fc2w, fc2b;
    std::vector<float> actionW, actionB;
    std::vector<float> valueW, valueB;

    static bool ReadFloats(std::ifstream& f, std::vector<float>& out, size_t n) {
        out.resize(n);
        if (n == 0) {
            return true;
        }
        f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(n * sizeof(float)));
        return static_cast<bool>(f);
    }

    bool Load(const fs::path& path) {
        valid = false;
        std::ifstream f(path, std::ios::binary);
        if (!f) {
            return false;
        }
        char magic[4] = {};
        f.read(magic, 4);
        if (!f || std::memcmp(magic, "SFBM", 4) != 0) {
            return false;
        }
        uint32_t hdr[7] = {};
        f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
        if (!f) {
            return false;
        }
        const uint32_t version = hdr[0];
        obsDim = static_cast<int>(hdr[1]);
        frameStack = static_cast<int>(hdr[2]);
        h0 = static_cast<int>(hdr[3]);
        h1 = static_cast<int>(hdr[4]);
        decisionInterval = static_cast<int>(hdr[5]);
        const uint32_t numTensors = hdr[6];
        if (version != kWeightVersion || obsDim != sf::BOT_OBS_DIM ||
            frameStack != kModelFrameStack || h0 != kModelHidden0 || h1 != kModelHidden1 ||
            decisionInterval < 1 || decisionInterval > 60 ||
            numTensors != static_cast<uint32_t>(kNumTensors)) {
            return false;
        }
        const size_t inDim = static_cast<size_t>(obsDim) * static_cast<size_t>(frameStack);
        const size_t u0 = static_cast<size_t>(h0);
        const size_t u1 = static_cast<size_t>(h1);
        if (!ReadFloats(f, fc1w, u0 * inDim) || !ReadFloats(f, fc1b, u0) ||
            !ReadFloats(f, fc2w, u1 * u0) || !ReadFloats(f, fc2b, u1) ||
            !ReadFloats(f, actionW, static_cast<size_t>(sf::HYBRID_ACTION_COUNT) * u1) ||
            !ReadFloats(f, actionB, static_cast<size_t>(sf::HYBRID_ACTION_COUNT)) ||
            !ReadFloats(f, valueW, u1) || !ReadFloats(f, valueB, 1u)) {
            return false;
        }
        valid = true;
        return true;
    }

    static void Linear(const std::vector<float>& w, const std::vector<float>& b, int outDim,
                       int inDim, const float* x, float* y) {
        for (int o = 0; o < outDim; ++o) {
            const float* row = w.data() + static_cast<size_t>(o) * static_cast<size_t>(inDim);
            float acc = b.empty() ? 0.0f : b[static_cast<size_t>(o)];
            for (int i = 0; i < inDim; ++i) {
                acc += row[i] * x[i];
            }
            y[o] = acc;
        }
    }

    static int ArgMax(const float* v, int n) {
        int best = 0;
        float bestVal = v[0];
        for (int i = 1; i < n; ++i) {
            if (v[i] > bestVal) {
                bestVal = v[i];
                best = i;
            }
        }
        return best;
    }

    // 返回高层动作 id（0..35）；模型无效时返回中性动作。
    int Predict(const float* inputFlat) const {
        if (!valid) {
            return sf::HYBRID_NEUTRAL_ACTION;
        }
        const int inDim = obsDim * frameStack;
        float h1buf[kModelHidden0];
        float h2buf[kModelHidden1];
        Linear(fc1w, fc1b, h0, inDim, inputFlat, h1buf);
        for (int i = 0; i < h0; ++i) {
            h1buf[i] = h1buf[i] > 0.0f ? h1buf[i] : 0.0f;
        }
        Linear(fc2w, fc2b, h1, h0, h1buf, h2buf);
        for (int i = 0; i < h1; ++i) {
            h2buf[i] = h2buf[i] > 0.0f ? h2buf[i] : 0.0f;
        }
        float actionLogits[sf::HYBRID_ACTION_COUNT];
        Linear(actionW, actionB, sf::HYBRID_ACTION_COUNT, h1, h2buf, actionLogits);
        return ArgMax(actionLogits, sf::HYBRID_ACTION_COUNT);
    }
};

fs::path ModuleDir() {
#if defined(_WIN32)
    HMODULE hm = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&ModuleDir), &hm) != 0 && hm != nullptr) {
        wchar_t buf[32768];
        const DWORD len = GetModuleFileNameW(hm, buf, static_cast<DWORD>(std::size(buf)));
        if (len > 0 && len < std::size(buf)) {
            return fs::path(std::wstring(buf, len)).parent_path();
        }
    }
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&ModuleDir), &info) != 0 && info.dli_fname != nullptr) {
        return fs::path(info.dli_fname).parent_path();
    }
#endif
    return fs::current_path();
}

fs::path ExeDir() {
#if defined(_WIN32)
    wchar_t buf[32768];
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len > 0 && len < std::size(buf)) {
        return fs::path(std::wstring(buf, len)).parent_path();
    }
#endif
    return fs::current_path();
}

const MlpModel& GetModel() {
    static MlpModel model;
    static bool initialized = false;
    if (initialized) {
        return model;
    }
    initialized = true;
    std::vector<fs::path> candidates;
    const char* envPath = std::getenv("SF_BOT_MASTER_WEIGHTS");
    if (envPath != nullptr && envPath[0] != '\0') {
        candidates.emplace_back(fs::path(std::string(envPath)));
    }
    const fs::path modDir = ModuleDir();
    const fs::path exeDir = ExeDir();
    const fs::path cwd = fs::current_path();
    const char* names[] = {"bot_master.bin", "models/bot_master.bin"};
    for (const char* name : names) {
        candidates.push_back(modDir / fs::path(name));
        candidates.push_back(cwd / fs::path(name));
        candidates.push_back(exeDir / fs::path(name));
        candidates.push_back(exeDir / "bots" / fs::path(name));
    }
    for (const fs::path& p : candidates) {
        std::error_code ec;
        if (!fs::is_regular_file(p, ec) || ec) {
            continue;
        }
        if (model.Load(p)) {
            break;
        }
    }
    return model;
}

struct MasterState {
    BotState exec{};
    int actorIndex = 0;
    uint32_t seed = 1u;
    float frames[kModelFrameStack][sf::BOT_OBS_DIM] = {};
    bool stackInit = false;
    int lastDecisionTick = -1;
    uint8_t currentActionId = sf::HYBRID_NEUTRAL_ACTION;
};

void ResetMaster(MasterState& st, uint32_t seed, int actorIndex) {
    ResetState(st.exec, seed, actorIndex);
    st.actorIndex = actorIndex;
    st.seed = seed;
    st.stackInit = false;
    st.lastDecisionTick = -1;
    st.currentActionId = sf::HYBRID_NEUTRAL_ACTION;
    for (int f = 0; f < kModelFrameStack; ++f) {
        for (int d = 0; d < sf::BOT_OBS_DIM; ++d) {
            st.frames[f][d] = 0.0f;
        }
    }
}

uint8_t ThinkMaster(MasterState& st, const sf::World& world, const SfBotParams* params) {
    const int selfIndex = st.actorIndex;
    if (selfIndex < 0 || selfIndex >= sf::MAX_ACTORS) {
        return 0;
    }
    const sf::Actor& self = world.actors[selfIndex];
    if (self.active == 0 || self.dead != 0) {
        // 保持执行器内部状态与死亡处理一致，返回空输入。
        sf::Adv2Intent intent = sf::DecodeHybridAction(st.currentActionId);
        return ThinkAdvance2(st.exec, world, params, &intent) & 0u;
    }
    const int tick = world.tick;
    if (st.lastDecisionTick >= 0 && tick < st.lastDecisionTick) {
        // 宿主未调用 SfBotReset 但世界重新开始：按原种子重置。
        ResetMaster(st, st.seed, st.actorIndex);
    }
    if (tick == 0 && st.lastDecisionTick >= 0) {
        ResetMaster(st, st.seed, st.actorIndex);
    }

    float obs[sf::BOT_OBS_DIM];
    sf::BuildBotObs(world, selfIndex, obs);
    if (!st.stackInit) {
        for (int f = 0; f < kModelFrameStack; ++f) {
            for (int d = 0; d < sf::BOT_OBS_DIM; ++d) {
                st.frames[f][d] = obs[d];
            }
        }
        st.stackInit = true;
        st.lastDecisionTick = -1;
    }
    const int decisionInterval = GetModel().decisionInterval > 0 ? GetModel().decisionInterval : 4;
    if (tick % decisionInterval == 0) {
        // 与训练帧堆叠一致：左移并按时间顺序保存，最新帧在最后。
        for (int f = 0; f < kModelFrameStack - 1; ++f) {
            std::memcpy(st.frames[f], st.frames[f + 1], sizeof(st.frames[f]));
        }
        std::memcpy(st.frames[kModelFrameStack - 1], obs, sizeof(obs));
        float inputFlat[kInputDim];
        for (int f = 0; f < kModelFrameStack; ++f) {
            std::memcpy(inputFlat + f * sf::BOT_OBS_DIM, st.frames[f],
                        sizeof(st.frames[f]));
        }
        const int actionId = GetModel().Predict(inputFlat);
        st.currentActionId = static_cast<uint8_t>(actionId >= 0 && actionId < sf::HYBRID_ACTION_COUNT
                                                      ? actionId
                                                      : sf::HYBRID_NEUTRAL_ACTION);
        st.lastDecisionTick = tick;
    }
    const sf::Adv2Intent intent = sf::DecodeHybridAction(st.currentActionId);
    return ThinkAdvance2(st.exec, world, params, &intent);
}

} // namespace

extern "C" {

SF_BOT_EXPORT uint32_t SF_BOT_CALL SfBotApiVersion(void) {
    return SF_BOT_API_VERSION;
}

SF_BOT_EXPORT const char* SF_BOT_CALL SfBotModuleName(void) {
    return "bot_master";
}

SF_BOT_EXPORT SfBotHandle SF_BOT_CALL SfBotCreate(const SfBotCreateInfo* info) {
    if (info == nullptr || info->structSize != sizeof(SfBotCreateInfo)) {
        return nullptr;
    }
    if (info->apiVersion != SF_BOT_API_VERSION || info->worldSize != sizeof(sf::World) ||
        info->actorSize != sizeof(sf::Actor) ||
        info->tickRate != static_cast<uint32_t>(sf::TICK_RATE)) {
        return nullptr;
    }
    if (info->actorIndex < 0 || info->actorIndex >= sf::MAX_ACTORS) {
        return nullptr;
    }
    (void)GetModel(); // 预热权重（缺失时后续安全回退为中性 adv2）
    auto* state = new MasterState();
    ResetMaster(*state, info->seed, info->actorIndex);
    return reinterpret_cast<SfBotHandle>(state);
}

SF_BOT_EXPORT void SF_BOT_CALL SfBotDestroy(SfBotHandle handle) {
    if (handle == nullptr) {
        return;
    }
    delete reinterpret_cast<MasterState*>(handle);
}

SF_BOT_EXPORT void SF_BOT_CALL SfBotReset(SfBotHandle handle, uint32_t seed) {
    if (handle == nullptr) {
        return;
    }
    auto* state = reinterpret_cast<MasterState*>(handle);
    ResetMaster(*state, seed, state->actorIndex);
}

SF_BOT_EXPORT uint8_t SF_BOT_CALL SfBotThink(SfBotHandle handle, const sf::World* world,
                                             const SfBotParams* params) {
    if (handle == nullptr || world == nullptr) {
        return 0;
    }
    auto* state = reinterpret_cast<MasterState*>(handle);
    if (state->actorIndex < 0 || state->actorIndex >= sf::MAX_ACTORS) {
        return 0;
    }
    return ThinkMaster(*state, *world, params);
}

} // extern "C"
