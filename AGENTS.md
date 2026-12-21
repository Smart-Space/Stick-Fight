# AGENTS.md

C++20 火柴人武器格斗游戏。`docs/总规划.md` 是最初的路线图，其中部分内容已过时——以代码和下面的约束为准。

## 构建

- 配置预设：`cmake --preset vs2026`；构建 Debug（面板调试开发）：`cmake --build --preset debug`；构建 Release（游戏本体）：`cmake --build --preset release`（一般情况下不需要Release构建）。
- 运行 `build\bin\Debug\StickFight.exe` 或 `build\bin\Release\StickFight.exe`。`assets/` 和 `config/` 会在构建后复制到 exe 目录，所以修改这些目录后需要重新构建。
- 仓库内没有测试套件/CI。涉及模拟层时，可另建临时无头测试程序，只链接 `src/sim/unity.cpp` 和 nlohmann_json（不要引入 raylib）。
- `build/` 已预配置好 `FETCHCONTENT_SOURCE_DIR_*` 缓存变量，指向本地 `build/_deps/*-src`。不要随意清空 `build/`。

## 架构 / 编辑规则

- 两个 unity build：`src/sim/unity.cpp` 和 `src/front/unity.cpp`。新增 `.cpp` 文件**必须**加入对应的 `unity.cpp`，否则不会被编译。
- `src/sim` 是静态库，**不得**包含 raylib 或调用前端代码。`src/front` 负责 raylib、渲染、输入、相机、音频和 ImGui。
- 模拟状态必须保持确定性和 POD：`InputCmd` 固定为 1 字节（有 `static_assert`），`Actor`/`World` 必须可平凡复制，模拟结构体中不得出现指针或 STL 容器。浮点编译保持 `/fp:precise`，禁止添加 `/fp:fast` 或 `-ffast-math`。
- 固定 60Hz 时间步（`DT`、`TICK_RATE`）；模拟坐标 Y 轴向上，相机渲染时翻转 Y。当前渲染只使用 raylib 基础图形。
- 调试界面只在 `SF_DEBUG_UI=1` 时存在（CMake 仅在 Debug 配置定义）。ImGui 头文件引用和面板/绘制调用都必须用 `#if defined(SF_DEBUG_UI) && SF_DEBUG_UI` 包裹；Release 不得显示 F1 提示，也不得执行任何 ImGui 代码。
- 运行时资源查找先看当前工作目录，再看 exe 所在目录（`ResolveRoot`，位于 `src/front/app.cpp`）。角色/姿态调参只加载 `config/default/tuning.json`（Debug 面板保存时写回该文件）；武器数据在 `assets/data/weapons/<武器类型>/<武器名>.json`，每把武器有自己的 `pendulum`（二级摆/力道）参数，Debug 面板保存时写回各武器文件；`config/user/` 预留给未来用户自身持久化信息，不参与调参覆盖。
- 地图编辑器是独立 C++ 目标 `MapEditor`（源码 `tools/map_editor/`，Win32/raylib/ImGui，中文界面 + 高 DPI），构建后自动复制到 `tools/MapEditor.exe`，`tools/package_release.py` 会把它打进发行包的 `tools/`。旧 `tools/map_editor.py` 仅作参考保留。

## 非显而易见的约束 / 注意事项

- **不要**添加 `FLAG_WINDOW_HIGHDPI`：raylib 5.5 在启用它时窗口缩放有问题。窗口先隐藏创建，再按 `GetWindowScaleDPI()` 手动设置物理分辨率，HUD/ImGui 也手动缩放；动态 DPI 更新使用 `ImGui::GetStyle().FontScaleMain`（旧版 `FontGlobalScale` 已移除）。`tools/map_editor/` 里的地图编辑器沿用同样的 DPI 做法。
- Space / `BTN_ULT` 预留给 D9 大招，目前对物理没有任何效果。M （`BTN_DASH`）当前用冲刺替代实现，之后改为武器小技能。
- 普通攻击通过人物与武器碰撞判定，无自伤、友伤。
- 跳跃是按住 W 蓄力：只有接触实体格子或角色时（或在 coyote/跳跃缓冲窗口内）才能开始蓄力，蓄满 `JUMP_CHARGE_TICKS = 40` 帧后起跳，松开 W 取消；可变跳高来自上升阶段按住 W 时的 `jumpHoldGravityMul`。
- 遵循现有风格：使用 `sf::` 命名空间、`#include "sim/..."` / `#include "front/..."` 路径，玩法代码中可以写注释。
- 文件使用 CRLF 换行（`core.autocrlf=true`）；编辑时保持 CRLF，避免无意义的 diff 和 Git 警告。
- 占位模块是有意保留的（`combat.cpp`、`ragdoll.cpp`、`bot.cpp`、`ability.cpp`、`map.cpp` 中的 `TODO`；`pose.cpp` 只有 `SolveKnee`）。路线图下一阶段是 D3 姿态/IK 渲染。

## 其他文档
- 武器制作：docs\武器制作流程.md
- 地图设计：docs\地图制作流程.md
- 网络模块：docs\网络模块.md
