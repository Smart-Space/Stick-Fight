#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "sim/bot_api.h"
#include "sim/types.h"

namespace sf::front {

// D11 Bot 动态模块宿主：发现并加载 `bots/` 下的动态库，校验 C ABI 版本，
// 为每个 Bot 控制的角色维护独立句柄，并在固定 tick 中调用 SfBotThink。
class BotHost {
public:
    BotHost() = default;
    ~BotHost();

    BotHost(const BotHost&) = delete;
    BotHost& operator=(const BotHost&) = delete;

    // 在给定目录中扫描 bot 动态库（*.dll / *.so / *.dylib），去重并加载。
    // 返回成功加载的模块数量；失败原因追加到 outErr（可为空）。
    int Discover(const std::vector<std::string>& dirs, std::string* outErr = nullptr);

    void Shutdown();

    int ModuleCount() const { return static_cast<int>(modules_.size()); }
    const std::string& ModuleName(int index) const;
    const std::string& ModulePath(int index) const;
    const std::string& LastError() const { return lastError_; }

    // 角色 onCreate / 重置：销毁旧句柄并创建新实例。
    bool CreateInstance(int moduleIndex, int actorIndex, uint32_t seed, std::string* outErr = nullptr);
    void DestroyInstance(int actorIndex);
    void DestroyAll();
    bool HasInstance(int actorIndex) const;

    // 返回该角色当前 Bot 模块给出的 1 字节按键；无句柄/模块无效时返回 0（不动）。
    InputCmd Think(int moduleIndex, int actorIndex, const World& world, const SfBotParams& params);

private:
    struct Module {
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

    struct Instance {
        int moduleIndex = -1;
        SfBotHandle handle = nullptr;
    };

    std::vector<Module> modules_;
    Instance instances_[MAX_ACTORS];
    std::string lastError_;
};

} // namespace sf::front
