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
| W | 跳跃（按住跳更高）/ 向上瞄准 |
| S | 向下 |
| E | 冲刺（D9） |
| Space | 大招（D9） |
| Shift / L | 闪避 |
| R | 重置当前对局 |
| F1 | 显示/隐藏 ImGui 调试面板（仅 Debug 构建；Release 无调试面板） |

> 普通攻击由人物与武器碰撞判定（无自伤），不使用 J / 鼠标左键。

## 目录

```
/src
  /sim      # 静态库，不 include raylib
    math.h  types.h  world.h  sim.h
    controller.cpp  map.cpp  world.cpp
    pose.cpp  ragdoll.cpp  combat.cpp  weapons.cpp  ability.cpp  bot.cpp
  /front    # raylib 渲染 / 输入 / 相机 / ImGui（仅 Debug）/ 音频
/assets
  /data     # weapons.json  abilities.json
  /maps     # arena.txt（D10 换 Tiled .tmj）
/config
  /default  # tuning.json 默认值
  /user     # tuning.json 用户覆盖（运行时生成）
```
