# Bot 动态模块接口（D11）

StickFight 的 Bot 是独立动态链接库，运行时由宿主从 `bots/` 目录加载；默认模块为
`build/bin/<Config>/bots/default_bot.dll`（CMake 目标 `stickfight_bot_default`）。
第三方只要按同一标准导出 C ABI，即可替换默认 Bot，无需重新编译游戏主体。

## 接口头文件

标准接口定义在 `src/sim/bot_api.h`，包含 `sim/types.h`（只读 POD 世界状态）。
结构体布局变化时必须递增 `SF_BOT_API_VERSION`；宿主创建实例时会同时校验
`worldSize`、`actorSize`、`tickRate`。

必须导出的函数（`extern "C"`，`__cdecl`）：

```cpp
uint32_t SfBotApiVersion(void);                  // 必须返回 SF_BOT_API_VERSION
const char* SfBotModuleName(void);               // 可选：面板显示名，缺省用文件名
SfBotHandle SfBotCreate(const SfBotCreateInfo*); // 每个 Bot 角色独立实例
void SfBotDestroy(SfBotHandle);
void SfBotReset(SfBotHandle, uint32_t seed);
uint8_t SfBotThink(SfBotHandle, const sf::World* world, const SfBotParams* params);
```

- `SfBotThink` 每个固定模拟 tick（60Hz）调用一次，返回 1 字节按键位（`sf::BTN_*`），
  宿主把它作为 `InputCmd.buttons` 交给 `SimStep`，与玩家输入完全同路径。
- `world` 是只读的完整 `sf::World`（包含所有角色、地图、武器参数、tick 等）。
- Bot 不得修改世界状态，也不得依赖外部随机源；切换角色或重置对局时使用句柄自身
  由 `seed` 初始化的 RNG，以保证可复现。
- `SfBotParams::reactionTicks`、`aimNoiseRadians`、`decisionTicks`、`useSkills`
  来自调试面板，模块可自行决定如何使用。

## 默认模块（default_bot）

`src/bot_default/bot_default.cpp` 是默认实现和替换模板：

- 优先锁定玩家（Actor 0）；玩家阵亡/不可用后再选择最近的异阵营角色；没有异阵营目标时停手，不会把同阵营 Bot 当目标互相攻击；
- Bot 之间保持同一阵营，且默认 Bot 主动避免误伤：走位/瞄准会避开队友和队友夹在中间的射线，近战保持间距，技能施放前检查队友是否在波及/穿透/返回路径与范围技能半径内；起跳也会检查上方队友；
- 错峰决策（面板默认 6 tick ≈ 10Hz），决策结果按反应延迟（面板默认 12 tick）入队；
- WASD 八向指向 + 接近/拉扯，叠加瞄准噪声（面板默认 0.20 rad），远程武器距离过近会短暂后撤；
- 技能择机释放：按武器类型检查八向瞄准是否对准目标及有效射程后才按 M / Space（单 tick 边沿脉冲），
  冷却未好或武器投掷/伸长状态不按；Laser / Hammer 大招会避开高速移动目标以免预警落空；
- 地刺规避：窄且落点安全才跳过地刺，宽地刺/上方被平台挡住时停在安全距离，下方有地刺时不从单向平台按 S；
- 撞墙卡住时按住 W 蓄力跳（前方/下方有地刺或上方有队友武器风险时不乱跳）。

### 可调参数（SfBotParams）

- `reactionTicks`：反应延迟（tick），默认 12；越小反应越快；
- `aimNoiseRadians`：八向瞄准噪声（弧度），默认 0.20；越小瞄得越准；
- `decisionTicks`：决策间隔（tick），默认 6；越小决策/转身越勤；
- `useSkills`：是否允许释放 M / Space 技能（1/0），默认开启。

## 高级模块（bot_advance2）

`src/bot_advance2/bot_advance2.cpp` 是可选的高级 Bot 实现（CMake 目标 `stickfight_bot_advance2`，
产物 `build/bin/<Config>/bots/bot_advance2.dll`，模块名 `bot_advance2`），与默认模块使用
同一 C ABI / 只读 POD 约束，可在 Debug 面板和 Release 的 ADVANCE 难度中选择：

- 只依赖 `src/sim/bot_api.h` / `sim/types.h` 的只读 POD `World`，不链接 raylib/前端/模拟库，
  随机只来自句柄内由 `seed` 初始化的 RNG，满足确定性；

- 可变高度跳跃：仍须按住 W 蓄满 40 tick 才能起跳；起跳后按目标落点与天花板高度
  动态选择上升阶段继续按住 W 的时长（切换 `jumpHoldGravityMul`：立刻松 W 为短跳，
  可钻低顶棚/跳窄刺，持续按住为长跳，可上高台/跨沟），空中 PD 修正落点。直走遇
  尖刺/弹簧/虫洞提前 58px 触发落点预检并原地蓄满起跳，不可安全落地则停在障碍前。
- 接触武器贴近压制：按武器碰撞长度设置贴身距离；武器命中后不主动后撤，利用对方
  被击退或走位产生的自然接触断开继续追打。
- 技能/大招：取消保守期望收益阈值，冷却就绪且预测目标满足命中锥时积极释放；
  当前手部朝向未对准时最多用 3 tick 摆臂再按 M/Space（技能方向取上一 tick 姿态），
  打刀小技能按当 tick 八向按键瞄准；技能与大招不考虑队友误伤。
- 寻路：按需构建静态格点 + 当前移动平台顶面节点 A*；实体/单向平台均作为障碍，
  低矮贴地地刺允许跳过；寻路不可达时原地用技能周旋；非计划滞空仅在朝目标方向
  会落到地刺/断层时才改就近安全落点。
- 多 Bot：按同队存活顺位分配左右侧翼偏移目标点；普通攻击继续硬规避队友
  （瞄准/当前姿态/起跳落点/贴身间距）；技能与大招不检查队友。
- 新增 `sf::WeaponKind` 时需要同步注册到 `PreferredRange`、`GetSkillProfile`、
  `SkillTravelTicks` 等武器表；`SfBotParams` 四个参数的界面含义与默认模块一致
  （`useSkills=0` 时只使用普通攻击）。

## 混合式专家模块（bot_master）

`src/bot_master/bot_master.cpp`（CMake 目标 `stickfight_bot_master`，产物
`build/bin/<Config>/bots/bot_master.dll`，模块名 `bot_master`）是 D14 混合式实现：

- 执行器：使用 `bot_master` 专用驱动 `src/bot_master/master_driver.h`（从 `adv2_core` 分叉并
  独立演进，不再复用 `src/bot_advance2/adv2_core.h`；对手 `bot_advance2` 行为与难度保持不变），
  通过 `src/bot_master/master_intent.h` 的 5 个高层动作调节 `rangeScale` / `engageBias` /
  `evadeMode`（贴近压制、稳定贴近、标准距离强压近、中性、后撤/规避）。专用驱动包含：
  全局收紧保持距离（0.65×）；规避只后退到 1.25×保持距离后停下继续输出；领先 ≥20 HP 时
  进一步压近距离并忽略规避动作强制收尾；进阶跳跃预检/执行（分轴滑动碰撞、跳上高平台时
  先垂直上升越过平台面再水平移动，支持单向平台/高台目标）；长时间无伤害僵局时允许向
  障碍边缘靠近后再起跳；
- 决策头：每 4 tick（15Hz）用最近 4 帧 `BuildBotObs` 观测做一次确定性 MLP 前向
  （1036 → 128 → 128 → 5 类动作），其余 tick 保持同一高层意图；
- 权重文件：默认查找模块同目录 `bot_master.bin`，也可用环境变量
  `SF_BOT_MASTER_WEIGHTS` 指定；仅支持版本 4（5 动作）权重，文件缺失/格式不符/旧版本
  权重时自动回退为中性意图；
- 训练/导出：`tools/train/policy.py` 导出并读取版本 4 权重，
  `tools/train/train_hybrid_1v1.py` 为可断点续训、可增量扩展地图/武器的 1v1 PPO 验证脚本，
  支持 `--paired-ref` 在同批固定场景上输出逐局配对差；

## 加载与替换

宿主依次扫描：exe 所在目录的 `bots/`、项目根目录的 `bots/`、当前工作目录的 `bots/`，
加载全部动态库并校验导出符号与版本；加载失败或版本不匹配的模块会被忽略并在日志提示。

替换方式：把编译好的 `<name>.dll` 放进 `bots/`，在 Debug 面板 `Match / Bot setup` 的
`Bot module` 下拉框中选择；选择 `Idle (do nothing)` 时 Bot 槽位输出空输入（不动）。
面板的 `Reload bot DLLs` 可以重新扫描并加载，无需重启。

## 对局与出生点规则（D11）

- **人机 1v3**：Actor 0 固定为蓝色用户（当前用预览武器，后续接入用户配置）；
  Actor 1~3 为红色敌人 Bot，每局从武器表随机分配武器；玩家出生点 1，敌人占 2/3/4。
- **正常多人**：
  - 2 人：使用出生点 2、4，随机顺序分配给两名玩家；
  - 3 人：使用出生点 1、4，加随机出生点 2 或 3，随机顺序分配；
  - 4 人：使用全部四个出生点，随机顺序分配。
  当前仅 Actor 0 接入本地键盘，其余人类槽位保留待输入映射；可在面板中临时改为
  Bot / Idle 测试。每次 Apply / Reset 会推进随机种子，重新抽取出生点顺序与敌人武器。
- Debug 面板 `Match / Bot setup (D11)` 中可查看当前生效的出生点/颜色/武器分配，
  设置模式、人数、每个槽位的控制器（Human / Bot / Idle）、Bot 模块与 AI 参数。
