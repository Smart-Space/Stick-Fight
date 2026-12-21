# Stick Fight

火柴人武器格斗。

## 构建

需要 Visual Studio（MSVC，C++20）和 CMake ≥ 3.24。

```powershell
cmake --preset vs2026
cmake --build --preset debug
.\build\bin\Debug\StickFight.exe
```

## 操作

| 按键 | 作用 |
|---|---|
| A / D | 左右移动 / 左右瞄准 |
| W | 蓄力起跳 / 向上瞄准 |
| S | 快速下坠 / 向下瞄准 |
| M | 武器技能（D9） |
| Space | 大招（D9） |
| R | 重置当前对局（仅 Debug 构建） |
| F1 | 显示/隐藏 ImGui 调试面板（仅 Debug 构建；Release 无调试面板） |

> 普通攻击由人物与武器刃部接触判定（手柄无伤害、无自伤）。

## 目录

```
/src
  /sim      # 静态库，不 include raylib
    math.h  types.h  world.h  sim.h
    controller.cpp  map.cpp  world.cpp
    pose.cpp  ragdoll.cpp  combat.cpp  ability.cpp  bot.cpp
    /stickman # 姿态 / 身体碰撞
    /weapon   # 武器数据 / 二级摆物理
  /front    # raylib 渲染 / 输入 / 相机 / ImGui（仅 Debug）/ 音频
    /stickman # 火柴人渲染
    /weapon   # 武器渲染
/assets
  /data     # abilities.json；weapons/<武器类型>/<武器名>.json（每把武器独立 pendulum 参数）
  /maps     # arena.txt（D10 换 Tiled .tmj）
/config
  /default  # tuning.json 角色/姿态调参默认值（Debug 面板保存到这里）
  /user     # 预留给未来用户自身持久化信息（不参与调参）
```

## 发行打包

```powershell
python tools/package_release.py
```

脚本会在 `dist/` 生成 `StickFight-v<版本>-win64.zip`（含 exe、`bots/`、`tools/MapEditor.exe` 地图编辑器、`docs/地图制作流程.md`、`assets/`、`config/default/`、空 `config/user/`、`LICENSE`、第三方声明与 README），并检查 Release 的 `StickFight.exe` 与 `MapEditor.exe` 均为无控制台黑框的 GUI 子系统。

## 地图编辑器

地图编辑器 C++ 源码位于 `tools/map_editor/`，构建目标为 `MapEditor`（Debug/Release 构建都会自动把它复制到 `tools/MapEditor.exe`）。它使用中文界面并支持高 DPI 缩放：

```powershell
.\tools\MapEditor.exe
.\tools\MapEditor.exe assets\maps\arena.tmj
```

功能与 `tools/map_editor.py` 一致（旧脚本保留作参考）：瓦片绘制、对象放置/选择/拖动/删除、属性编辑、移动平台绑定提示、撤销/重做、地图尺寸调整以及 `.tmj` 读写。更详细的说明见 `docs/地图制作流程.md`。

## 许可证

本项目自有代码、文档、工具以及 `assets/`、`config/` 中的游戏素材采用 **GNU General Public License v3.0**（`GPL-3.0-only`）授权，完整条款见根目录 [`LICENSE`](LICENSE)。
