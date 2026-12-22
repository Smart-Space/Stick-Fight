#pragma once

// D11 Bot 动态模块接口标准（C ABI）。
//
// 宿主（StickFight.exe）从 exe 旁 / 项目根目录 / 当前目录的 `bots/` 子目录
// 发现并加载 *.dll（Linux/macOS 为 *.so / *.dylib），校验 SfBotApiVersion 后，
// 为每个 Bot 控制角色创建独立句柄并在每个固定模拟 tick 调用 SfBotThink。
// Bot 只输出 1 字节 InputCmd::buttons，与玩家输入走完全相同的模拟路径。
//
// 第三方替换方式：实现下列导出函数并输出到 `bots/<name>.dll`：
//   - 返回 SF_BOT_API_VERSION；
//   - 实现 SfBotCreate / SfBotDestroy / SfBotReset / SfBotThink；
//   - SfBotThink 必须只读 world，不得修改模拟状态或依赖外部随机源
//     （如需随机请用句柄内自带 RNG，保证可复现）。
//
// 接口结构体布局与 sf::World / sf::Actor 布局绑定；结构体变化时递增
// SF_BOT_API_VERSION，宿主会在加载时校验 worldSize / actorSize / tickRate。

#include <cstdint>

#include "sim/types.h"

constexpr uint32_t SF_BOT_API_VERSION = 2u;

#ifdef _WIN32
#define SF_BOT_CALL __cdecl
#if defined(SF_BOT_BUILD)
#define SF_BOT_EXPORT __declspec(dllexport)
#else
#define SF_BOT_EXPORT
#endif
#else
#define SF_BOT_CALL
#define SF_BOT_EXPORT __attribute__((visibility("default")))
#endif

// 不透明句柄：每个 Bot 角色一个实例，内部状态由模块自行管理。
struct SfBotHandleImpl;
typedef SfBotHandleImpl* SfBotHandle;

// 创建参数（ABI 校验 + 确定性种子）。
typedef struct SfBotCreateInfo {
    uint32_t structSize;   // = sizeof(SfBotCreateInfo)
    uint32_t apiVersion;   // = SF_BOT_API_VERSION
    uint32_t worldSize;    // = sizeof(sf::World)
    uint32_t actorSize;    // = sizeof(sf::Actor)
    uint32_t tickRate;     // = sf::TICK_RATE
    int32_t actorIndex;    // 控制的角色槽位 0..MAX_ACTORS-1
    uint32_t seed;         // 该 Bot 实例的确定性随机种子
} SfBotCreateInfo;

// 面板/Release 共用的默认 Bot 参数（仅 API 常量，不改变结构体布局）。
constexpr int32_t SF_BOT_DEFAULT_REACTION_TICKS = 12;   // 默认反应延迟（tick，约 0.2 秒）
constexpr float SF_BOT_DEFAULT_AIM_NOISE_RADIANS = 0.20f; // 默认瞄准噪声（弧度，约 11.5°）
constexpr int32_t SF_BOT_DEFAULT_DECISION_TICKS = 6;    // 默认决策间隔（tick，约 10Hz）
constexpr int32_t SF_BOT_DEFAULT_USE_SKILLS = 1;        // 默认允许使用 M / Space 技能

// 每次决策可调参数（来自调试面板/难度设置；0 或负值表示模块默认）。
typedef struct SfBotParams {
    uint32_t structSize;     // = sizeof(SfBotParams)
    int32_t reactionTicks;   // 反应延迟（tick），面板默认 12；越小反应越快
    float aimNoiseRadians;   // 瞄准方向噪声幅度（弧度），面板默认 0.20；越小越准
    int32_t decisionTicks;   // 决策间隔（tick），面板默认 6（约 10Hz）；越小决策越勤
    int32_t useSkills;       // 是否使用 M / Space 技能（0/1），面板默认开启
} SfBotParams;

typedef uint32_t(SF_BOT_CALL* SfBotApiVersionFn)(void);
typedef const char*(SF_BOT_CALL* SfBotModuleNameFn)(void);
typedef SfBotHandle(SF_BOT_CALL* SfBotCreateFn)(const SfBotCreateInfo* info);
typedef void(SF_BOT_CALL* SfBotDestroyFn)(SfBotHandle handle);
typedef void(SF_BOT_CALL* SfBotResetFn)(SfBotHandle handle, uint32_t seed);
typedef uint8_t(SF_BOT_CALL* SfBotThinkFn)(SfBotHandle handle, const sf::World* world, const SfBotParams* params);

#ifdef __cplusplus
extern "C" {
#endif

SF_BOT_EXPORT uint32_t SF_BOT_CALL SfBotApiVersion(void);
SF_BOT_EXPORT const char* SF_BOT_CALL SfBotModuleName(void);
SF_BOT_EXPORT SfBotHandle SF_BOT_CALL SfBotCreate(const SfBotCreateInfo* info);
SF_BOT_EXPORT void SF_BOT_CALL SfBotDestroy(SfBotHandle handle);
SF_BOT_EXPORT void SF_BOT_CALL SfBotReset(SfBotHandle handle, uint32_t seed);
SF_BOT_EXPORT uint8_t SF_BOT_CALL SfBotThink(SfBotHandle handle, const sf::World* world, const SfBotParams* params);

#ifdef __cplusplus
}
#endif
