#pragma once

// StickFight 无头训练环境 C ABI（D13）。
//
// 构建产物：build/bin/<Config>/train/stickfight_env.dll。
// Python 侧通过 ctypes 调用（见 tools/train/stickfight_env.py），
// 不引入 raylib / 前端 / pybind11 依赖。
//
// 设计要点：
// - 一个 handle 管理 numEnvs 个并行对局，Step 时用内部线程池并行推进；
// - 每个环境支持独立场景重置（地图、模式、各角色武器、各角色控制器、种子）；
// - 观测由 src/sim/bot_obs.h 的 BuildBotObs 生成，未来 bot_master DLL 复用同一函数；
// - 动作是每 tick 1 字节按键（sf::BTN_*），与玩家/Bot 输入完全同路径；
// - 全流程确定性：相同场景种子 + 相同动作序列 -> 相同观测/奖励/结果。

#include <cstdint>

#ifdef _WIN32
#define SF_ENV_CALL __cdecl
#if defined(SF_TRAIN_ENV_BUILD)
#define SF_ENV_EXPORT __declspec(dllexport)
#else
#define SF_ENV_EXPORT
#endif
#else
#define SF_ENV_CALL
#define SF_ENV_EXPORT __attribute__((visibility("default")))
#endif

constexpr uint32_t SF_TRAIN_ENV_API_VERSION = 1u;
constexpr int32_t SF_ENV_NUM_ACTORS = 4;
constexpr int32_t SF_ENV_NUM_ACTIONS = 64;
constexpr int32_t SF_ENV_METRIC_COUNT = 12;

// outMetrics 每环境 12 个 double 的字段顺序。
enum SfEnvMetric : int32_t {
    SF_ENV_METRIC_LEARNER_HP = 0,
    SF_ENV_METRIC_LEARNER_MAX_HP = 1,
    SF_ENV_METRIC_DAMAGE_DEALT = 2,      // 学习者对敌方累计伤害
    SF_ENV_METRIC_DAMAGE_TAKEN = 3,      // 学习者累计受伤
    SF_ENV_METRIC_ENV_DAMAGE = 4,        // 学习者受到的环境伤害（无攻击者）
    SF_ENV_METRIC_FRIENDLY_DAMAGE = 5,   // 学习者对队友造成的伤害
    SF_ENV_METRIC_HITS = 6,              // 学习者普通攻击命中事件数
    SF_ENV_METRIC_SMALL_CASTS = 7,       // 学习者小技能施放次数
    SF_ENV_METRIC_ULT_CASTS = 8,         // 学习者大招施放次数
    SF_ENV_METRIC_EPISODE_TICKS = 9,     // 本局已模拟 tick
    SF_ENV_METRIC_EPISODE_RETURN = 10,   // 本局累计奖励
    SF_ENV_METRIC_LEARNER_DEAD = 11,     // 0/1
};

// outOutcome 取值：0 未结束，1 学习者阵营胜利，2 失败，3 同归于尽/平局，4 超时。
enum SfEnvOutcome : int8_t {
    SF_ENV_OUTCOME_ONGOING = 0,
    SF_ENV_OUTCOME_WIN = 1,
    SF_ENV_OUTCOME_LOSS = 2,
    SF_ENV_OUTCOME_DRAW = 3,
    SF_ENV_OUTCOME_TIMEOUT = 4,
};

struct SfTrainEnvHandleImpl;
typedef SfTrainEnvHandleImpl* SfTrainEnvHandle;

#ifdef __cplusplus
extern "C" {
#endif

SF_ENV_EXPORT uint32_t SF_ENV_CALL SfTrainEnvApiVersion(void);

// 返回 manifest JSON 字符串（调用方用 SfTrainEnvFreeString 释放）。
// requestJson: {"root": "<可选>", "botDirs": ["<可选>", ...]}
// 内容：版本/尺寸、catalogHash、tuningHash、武器列表、地图列表、Bot 模块列表。
SF_ENV_EXPORT const char* SF_ENV_CALL SfTrainEnvManifestJson(const char* requestJson);

SF_ENV_EXPORT void SF_ENV_CALL SfTrainEnvFreeString(const char* text);

// configJson 见 docs/训练环境桥接.md。失败返回 nullptr，错误通过 SfTrainEnvLastError(nullptr) 获取。
SF_ENV_EXPORT SfTrainEnvHandle SF_ENV_CALL SfTrainEnvCreate(const char* configJson);
SF_ENV_EXPORT void SF_ENV_CALL SfTrainEnvDestroy(SfTrainEnvHandle handle);

SF_ENV_EXPORT int32_t SF_ENV_CALL SfTrainEnvNumEnvs(SfTrainEnvHandle handle);
SF_ENV_EXPORT int32_t SF_ENV_CALL SfTrainEnvObsDim(SfTrainEnvHandle handle);
SF_ENV_EXPORT const char* SF_ENV_CALL SfTrainEnvLastError(SfTrainEnvHandle handle);

// 重置单个环境，返回 0 成功；outObs 可为 nullptr，否则写入 obsDim 个 float。
SF_ENV_EXPORT int32_t SF_ENV_CALL SfTrainEnvReset(SfTrainEnvHandle handle, int32_t envIndex,
                                                  const char* scenarioJson, float* outObs);

// 推进所有环境（已 done 的环境不变，输出保持终局状态）。
// actions: [numEnvs] 字节，可为 nullptr（视为 0）；仅外部控制的学习者角色消费。
// 其余 out* 指针可为 nullptr。
SF_ENV_EXPORT int32_t SF_ENV_CALL SfTrainEnvStep(
    SfTrainEnvHandle handle, const uint8_t* actions, float* outObs, double* outReward,
    uint8_t* outDone, uint8_t* outTruncated, int8_t* outOutcome, uint8_t* outActions,
    int32_t* outHp, double* outMetrics);

#ifdef __cplusplus
}
#endif
