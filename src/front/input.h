#pragma once

#include <raylib.h>

#include "sim/types.h"

namespace sf::front {

// 绑定编码：正数 = raylib 键盘键值；负数 = -(鼠标按键 + 1)。
inline int MakeMouseBinding(int mouseButton) { return -1 - mouseButton; }
inline bool IsMouseBinding(int binding) { return binding < 0; }
inline int MouseButtonFromBinding(int binding) { return -1 - binding; }

struct InputBindings {
    int jump = KEY_W;
    int skill = KEY_M;
    int ult = KEY_SPACE;
    bool mouseAim = false;
};

// Release 设置菜单写入：蓄力跳跃 / 小技能 / 大招按键与鼠标操作开关。
// 未调用时保持默认键位（Debug 直开流程与旧行为一致）。
void SetInputBindings(const InputBindings& bindings);
// 每渲染帧在 PollInput 之前写入：角色到鼠标的世界向量（sim Y 向上）。
// 鼠标模式用该向量代替 WASD 的八向指向/行动，并自动量化到 8 个方向。
void SetMouseAimDirection(float dx, float dy);

// 每渲染帧调用一次：采样键盘/鼠标，并锁存两次模拟 tick 之间出现过的按键，
// 避免短按（例如快速方向键 + 技能组合）在固定 60Hz 采样间隙中被丢弃。
void PollInput();

// 每个模拟 tick 调用一次：返回本 tick 的按键（锁存的短按 + 当前按住），
// 并清掉已消费的锁存；仍按住的键会在后续 tick 继续保留。
InputCmd ConsumeInput();

// 每个模拟 tick 调用一次：返回本 tick 的模拟指向（鼠标指向或键盘八向指向）。
AimInput ConsumeAimInput();

// 清空锁存与当前按键状态（重置对局 / 菜单 / 暂停切换时使用）。
void ResetInputState();

// 对局期间关闭 Windows 输入法，并在回到菜单时恢复进入对局前的状态。
void SetImeSuppressed(bool suppressed);

// Sample keyboard into the single-byte InputCmd.
// A/D is movement (and 8-way aim in keyboard mode); W is also jump.
// M triggers the weapon skill; Space triggers the ultimate.
// Normal attacks come from actor/weapon collision, not a button.
InputCmd SampleInput();

} // namespace sf::front
