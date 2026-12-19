#pragma once

#include "sim/types.h"

namespace sf::front {

// 每渲染帧调用一次：采样键盘，并锁存两次模拟 tick 之间出现过的按键，
// 避免短按（例如快速方向键 + 技能组合）在固定 60Hz 采样间隙中被丢弃。
void PollInput();

// 每个模拟 tick 调用一次：返回本 tick 的按键（锁存的短按 + 当前按住），
// 并清掉已消费的锁存；仍按住的键会在后续 tick 继续保留。
InputCmd ConsumeInput();

// 清空锁存与当前按键状态（重置对局 / 菜单 / 暂停切换时使用）。
void ResetInputState();

// 对局期间关闭 Windows 输入法，并在回到菜单时恢复进入对局前的状态。
void SetImeSuppressed(bool suppressed);

// Sample keyboard into the single-byte InputCmd.
// WASD is movement and 8-way aim; W is also jump.
// M triggers the weapon skill.
// Normal attacks come from actor/weapon collision, not a button.
InputCmd SampleInput();

} // namespace sf::front
