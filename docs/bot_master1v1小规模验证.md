# bot_master 1v1 小规模混合验证（D14）

目标：验证“**adv2 执行器 + 小 MLP 高层决策头**”混合方案在 1v1 对 `bot_advance2` 时
是否可训练、是否能在有限算力下取得可复现的正收益，并打通 Python 训练 → C++ 轻量推理
→ `bot_master.dll` 在模拟中实际对战的完整链路。

## 范围

- 地图（4 张简单图）：`basic.tmj`、`twins.tmj`、`platform.tmj`、`valley.tmj`
- 武器（5 把代表）：`katana`（近战刀）、`hammer`（重锤）、`pistol`（手枪）、
  `bow`（弓）、`laser`（激光）
- 模式：1v1（`MATCH_MULTIPLAYER` 2 人），对手 = `bot_advance2`，使用环境默认
  `SfBotParams`（reaction=12, aimNoise=0.20, decision=6, useSkills=1）
- 评估：镜像同武器，每个 (地图, 武器, 种子) 学习者在两个出生侧各打一局；得分率 =
  (胜 + 0.5 × (平+超时)) / 总局数（与之前 adv2 评估口径一致）。

## 混合结构

### 1. adv2 执行器（低层）

把原 `bot_advance2.cpp` 的寻路/跳跃/落点预检/瞄准/技能对准/普攻安全逻辑抽到
`src/bot_advance2/adv2_core.h`（`bot_advance2.cpp` 只保留 C ABI 壳），新增可选
`sf::Adv2Intent`（`src/bot_advance2/adv2_intent.h`）作为高层可控参数：

- `rangeScale`：期望交战距离倍率（0.70 / 1.00 / 1.35）
- `engageBias`：压近倾向（-0.60 / 0 / +0.60），调整近战贴近阈值与远程保持距离带
- `allowSkills`：技能许可位（训练默认始终允许，由执行器判断命中与对准）

默认意图与原 `bot_advance2` 行为逐 tick 一致；训练环境、`bot_master.dll` 共用同一份
`adv2_core.h` 与 `adv2_intent.h`。

### 2. 高层决策头（小模型）

- 高层动作 **9 个** = 3 档期望距离 × 3 档压近倾向（技能始终允许），
  `action = range*3 + engage`，中性动作为 `4`（等价原 adv2）。
- 观测复用 `src/sim/bot_obs.h` 的 259 维训练/推理共用特征；帧堆叠 4 帧
  （当前 + 最近 3 个决策步，15Hz 决策周期 = 4 tick 保持同一高层动作）→ 输入 1036 维。
- MLP：`1036 → 128 → 128 →` 9 类动作 logits + 1 个 value，共约 15 万参数；
  float32 权重约 0.6MB，C++ 手写前向（无第三方依赖）每 4 tick 一次。
- 动作头偏置初始化为偏中性动作（从 adv2 水平附近起步探索），训练后确定性评估取 argmax。

### 3. 运行链路

- 训练环境：`tools/train/env_lib.cpp` 新增 `hybrid` 控制器（仅 `learnerActor`），
  `Step` 的 action 字节 0..8 解码为 `Adv2Intent`，每个 tick 调 `ThinkAdvance2` 得到最终按键。
- C++ 推理模块：`src/bot_master/bot_master.cpp`（CMake 目标 `stickfight_bot_master`，
  产物 `build/bin/<Config>/bots/bot_master.dll`）。每 4 tick 做一次确定性 MLP 前向，
  其余 tick 重用动作；读取 `bot_master.bin`（模块同目录或 `SF_BOT_MASTER_WEIGHTS`），
  缺失/无效时回退为中性 adv2 意图。
- 训练脚本：`tools/train/train_hybrid_1v1.py`（PPO），每 update 原子保存 checkpoint
  （模型/优化器/step/场景 RNG/manifest 签名/资源池），支持 `--resume` 断续续训、
  `--eval-only` 评估、`--deploy` 部署权重并做 Python/C++ 输出逐 tick 一致性校验。
  新增地图/武器后重新 `discover()` 对比 catalog，用 `--maps`/`--weapons` 扩展资源池即可续训
  （观测含武器数值特征，9 类动作头不依赖武器 id 数量）。

## 训练设置

- 16 个并行环境 × 12 线程，`action_repeat=4`（15Hz 高层决策），`max_ticks=1800`（30 秒/局）
- 每 update：rollout 128 步 × 16 环境 = 2048 决策；PPO `epochs=4`、`minibatch=512`、
  `gamma=0.995`、`lambda=0.95`、`clip=0.2`、`lr=3e-4`（后期降为 `1.5e-4`）、
  `entropy_coef` 从 0.005 后期降到 0.0002、value_coef 0.5
- 训练场景：地图均匀随机， learner/opponent 武器各自从 5 把武器均匀随机
- 共训练 **1400 updates = 2,867,200 个高层决策**（单环境 rollout 多数 update 约 0.2～0.6 秒；
  完整训练几分钟量级）
- 权重产物：`build/train_runs/pilot2/bot_master.bin`（checkpoint 同目录 `checkpoint.pt`）；
  已部署到 `build/bin/Release/bots/` 与 `build/bin/Debug/bots/` 供直接选择 `bot_master` 测试

## 结果

### 1. 主评估：4 图 × 5 武器 × 16 个未参与训练开发的新种子 × 2 出生侧 = **640 局**

| 策略（1v1 vs `bot_advance2`） | 胜 | 负 | 平 | 超时 | 得分率 | 场均伤害(造成/承受) | 场均时长 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 中性 adv2 基线（同执行器） | 256 | 256 | 0 | 128 | **50.0%** | 74.3 / 74.3 | 17.7s |
| `bot_master`（小 MLP 高层头） | **315** | **209** | 5 | 111 | **58.3%** | **78.6 / 68.3** | 17.3s |

- 得分率提升 **+8.3 个百分点**（640 局，二项标准误约 2.5 个点）。
- 超时率由 20.0% 降至 17.3%，场均造成伤害 +4.3、承受伤害 -6.0。

### 2. 分武器（4 图 × 8 种子 × 2 侧 = 每武器 64 局）

| 武器 | 得分率 | 胜/负/超时 | 说明 |
| --- | ---: | ---: | --- |
| katana | 46.9% | 24/28/12 | 近战，intent 对刀影响很小，约中性波动 |
| hammer | 51.6% | 32/30/2 | 近战，基本保持 adv2 水平 |
| pistol | **82.8%** | 50/8/6 | 明显学会贴近压制 |
| bow | **55.5%** | 27/20/17 | 正面 |
| laser | **63.3%** | 33/16/11 | 正面 |

### 3. 分地图（5 武器 × 8 种子 × 2 侧 = 每图 64 局）

| 地图 | 得分率 | 胜/负/超时 |
| --- | ---: | ---: |
| basic.tmj | 66.2% | 48/22/10 |
| twins.tmj | 55.6% | 35/26/19 |
| platform.tmj | 53.8% | 40/34/6 |
| valley.tmj | 64.4% | 43/20/13 |

### 4. 交叉武器抽样（5×5 武器组合 × 4 图 × 2 侧 × 1 种子 = 200 局）

- 中性 adv2 基线 50.0%，`bot_master` **58.0%**（99 胜 / 67 负 / 34 超时/平），说明收益不限于镜像武器。

### 5. C++ 推理一致性

- 用 8 个开发种子共 320 局分别跑 Python 训练侧评估与直接加载
  `bot:bot_master` 模块（`bot_master.dll` + `bot_master.bin`）评估，两者结果逐项一致：
  160 胜 / 112 负 / 4 平 / 44 超时，得分率 57.5%，场均伤害 79.2 / 71.0。
- `tools/train/smoke_test.py` 额外验证 `hybrid` 中性动作与 `bot_advance2` 模块逐 tick 完全一致。

## 结论与观察

1. **混合方案可训练且有正收益**：只训练一个约 15 万参数、决策频率 15Hz、权重 0.6MB 的
   MLP 高层头，在 1v1 对 adv2 的新种子上得到 58.3% 得分率（基线 50%），C++ 轻量推理与
   Python 训练行为一致。
2. **收益主要来自远程武器的距离/压近意图**：pistol/bow/laser 明显提升；近战 intent
   几乎不改变 adv2 原有行为，模型基本保持 adv2 水平（katana 略低于 50 属小样本波动）。
3. **动作空间质量很关键**：初期尝试 36 个因子化动作（距离×压近×技能许可）时探索噪声大、
   训练 200 万步后仍停在 45%～53%；收敛到 9 个高价值距离/压近组合后 PPO 才稳定学到
   武器相关的贴近压制策略。后续若要继续提升，应优先为近战/技能时机增加真正有区分度的
   高层选项，而不是盲目扩大网络或动作维度。
4. **可继续/可增量能力已验证**：训练过程每 update 原子保存 checkpoint；`--resume` 能从
   任意 update 继续；manifest 的 catalog/sim 签名用于检测新增资源并允许扩展地图/武器池续训。
5. 小样本限制：单武器/单地图 64 局、每配置约 17 秒对局，单点得分率仍有数个百分点波动；
   结论以 640 局主评估和 200 局交叉抽样为主。

## 复现命令

```powershell
cmake --build --preset debug --target stickfight_bot_advance2 stickfight_bot_master stickfight_train_env
cmake --build --preset release --target stickfight_bot_advance2 stickfight_bot_master stickfight_train_env

# 从零训练（或加 --resume build/train_runs/pilot2 续训）
python tools/train/train_hybrid_1v1.py --updates 1400 --run-dir build/train_runs/pilot2 --deploy

# 新种子主评估（640 局，约 7 秒）
python tools/train/train_hybrid_1v1.py --eval-only --resume build/train_runs/pilot2 `
  --eval-seeds 20001,20002,20003,20004,20005,20006,20007,20008,20009,20010,20011,20012,20013,20014,20015,20016

# 桥接/混合自检
python tools/train/smoke_test.py
```

注：`build/train_runs/` 与 `build/bin/` 属于构建产物（已忽略），不会进入 Git；提交内容为
训练脚本、C++ 执行器/推理模块、桥接与文档，训练好的权重/checkpoint 保留在本地上述路径。
