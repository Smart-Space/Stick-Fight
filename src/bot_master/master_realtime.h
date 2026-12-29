#pragma once

// bot_master 实时搜索决策核心。
//
// 复制当前 World 快照，对 20 个组合动作（5 机动 × 4 战斗承诺）做固定预算两阶段推演：
// 全部候选先粗筛，前 2 名再精筛，选出最优动作后交给 bot_master 专用驱动执行。
// 只针对一个敌人（actorTeam 不同且存活），队友由 master_driver 的队友安全逻辑规避误伤。
// 固定时间片调度：每 6 tick（10Hz）决策，提前 4 tick 派发并在预测决策状态上开始搜索；
// 每个 Think 最多推进 96 个确定性工作单位，不依赖墙钟时间，确定性可复现。
//
// 仅依赖 sim 头、master_driver/master_rollout（纯算法），
// 不包含 raylib/front，不修改 World。

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "bot_master/master_driver.h"
#include "bot_master/master_intent.h"
#include "bot_master/master_rollout.h"
#include "sim/bot_api.h"
#include "sim/sim.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {
namespace bot_master_realtime {

inline uint32_t MixSeed(uint32_t a, uint32_t b) {
    uint32_t x = a ^ (b + 0x9E3779B9u + (a << 6) + (a >> 2));
    if (x == 0u) x = 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (x == 0u) x = 0x9E3779B9u;
    return x;
}

// 固定搜索配置：10Hz 决策、6 tick 粗筛 + 24 tick 精筛前 2 名。
inline constexpr int kDecisionTicks = 6;
inline constexpr int kCoarseTicks = 6;
inline constexpr int kFineTicks = 42;
inline constexpr int kTopK = 2;
inline constexpr int kMaxCandidates = sf::MASTER_COMBO_ACTION_COUNT;
inline constexpr int kSliceSteps = 96;
inline constexpr int kSliceDelayTicks = 4;

inline int BuildValidActionList(const sf::Actor& learner, int* outActions) {
    const bool smallReady =
        learner.weaponThrown == 0 && learner.skillCooldown <= 1 &&
        !((learner.weaponKind == sf::WeaponKind::Katana && learner.katanaRushTicks > 0) ||
          (learner.weaponKind == sf::WeaponKind::RuyiStaff &&
           learner.ruyiStaffExtendTicks > 0));
    const bool ultReady = learner.weaponThrown == 0 && learner.ultimateCooldown <= 1;
    int count = 0;
    for (int move = 0; move < sf::MASTER_COMBO_MOVE_COUNT; ++move) {
        outActions[count++] =
            move * sf::MASTER_COMBO_COMBAT_COUNT + sf::kMasterCombatPressure;
        outActions[count++] =
            move * sf::MASTER_COMBO_COMBAT_COUNT + sf::kMasterCombatHold;
    }
    if (smallReady) {
        for (int move = 0; move < sf::MASTER_COMBO_MOVE_COUNT; ++move) {
            outActions[count++] =
                move * sf::MASTER_COMBO_COMBAT_COUNT + sf::kMasterCombatSmallSkill;
        }
    }
    if (ultReady) {
        for (int move = 0; move < sf::MASTER_COMBO_MOVE_COUNT; ++move) {
            outActions[count++] =
                move * sf::MASTER_COMBO_COMBAT_COUNT + sf::kMasterCombatUltimate;
        }
    }
    return count;
}

inline SfBotParams EffectiveParams(const SfBotParams* params) {
    if (params != nullptr && params->structSize == sizeof(SfBotParams)) {
        return *params;
    }
    SfBotParams p{};
    p.structSize = static_cast<uint32_t>(sizeof(SfBotParams));
    p.reactionTicks = SF_BOT_DEFAULT_REACTION_TICKS;
    p.aimNoiseRadians = SF_BOT_DEFAULT_AIM_NOISE_RADIANS;
    p.decisionTicks = SF_BOT_DEFAULT_DECISION_TICKS;
    p.useSkills = SF_BOT_DEFAULT_USE_SKILLS;
    return p;
}

inline bool ActorAlive(const sf::World& world, int index) {
    if (index < 0 || index >= sf::MAX_ACTORS) {
        return false;
    }
    const sf::Actor& a = world.actors[index];
    return a.active != 0 && a.dead == 0;
}

// 只看自身与唯一敌人：0=ongoing，1=self 胜，2=self 负，3=同归于尽。
inline int CheckOutcome(const sf::World& world, int selfIndex, int enemyIndex) {
    const bool selfAlive = ActorAlive(world, selfIndex);
    const bool enemyAlive = ActorAlive(world, enemyIndex);
    if (selfAlive && enemyAlive) return 0;
    if (selfAlive && !enemyAlive) return 1;
    if (!selfAlive && enemyAlive) return 2;
    return 3;
}

struct Node {
    sf::World world{};
    bot_master_driver::BotState learner{};
    bot_master_rollout::State opponent{};
    int ticks = 0;
    float trajectory = 0.0f;
};

struct SearchContext {
    SfBotParams params{};
    int selfIndex = 0;
    int enemyIndex = 1;
    int previousAction = sf::MASTER_COMBO_NEUTRAL_ACTION;
    int maxTicks = 1800;
};

inline uint8_t OpponentButtons(Node& node, const SearchContext& ctx) {
    return node.opponent.Think(node.world, &ctx.params);
}

inline bool SimulateTick(Node& node, int actionId, const SearchContext& ctx) {
    if (CheckOutcome(node.world, ctx.selfIndex, ctx.enemyIndex) != 0 ||
        node.ticks >= ctx.maxTicks) {
        return false;
    }
    const sf::MasterIntent intent =
        sf::DecodeMasterComboAction(static_cast<uint8_t>(actionId));
    const uint8_t learnerButtons = bot_master_driver::ThinkMaster(
        node.learner, node.world, &ctx.params, &intent);
    const uint8_t opponentButtons = OpponentButtons(node, ctx);
    sf::InputCmd cmds[sf::MAX_ACTORS] = {};
    cmds[ctx.selfIndex].buttons = learnerButtons;
    cmds[ctx.enemyIndex].buttons = opponentButtons;
    sf::SimStep(node.world, cmds);
    ++node.ticks;

    const sf::Actor& self = node.world.actors[ctx.selfIndex];
    const sf::Actor& enemy = node.world.actors[ctx.enemyIndex];
    const float hpDiff = static_cast<float>(self.hp - enemy.hp);
    const float dx = enemy.pos.x - self.pos.x;
    const float dy = enemy.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float preferred =
        bot_master_driver::PreferredRange(self.weaponKind) * 0.65f;
    node.trajectory += hpDiff * 0.35f - std::fabs(dist - preferred) * 0.012f;
    return true;
}

inline int ChooseRolloutAction(const Node& node, const SearchContext& ctx) {
    if (!ActorAlive(node.world, ctx.selfIndex) ||
        !ActorAlive(node.world, ctx.enemyIndex)) {
        return sf::MASTER_COMBO_NEUTRAL_ACTION;
    }
    return bot_master_rollout::ChooseHeuristicAction(
        node.world, ctx.selfIndex, ctx.enemyIndex);
}

inline float EvaluateLeaf(const Node& node, const SearchContext& ctx) {
    const int outcome = CheckOutcome(node.world, ctx.selfIndex, ctx.enemyIndex);
    if (outcome == 1) {
        return 1.0e6f + static_cast<float>(ctx.maxTicks - node.ticks) * 100.0f;
    }
    if (outcome == 2) {
        return -1.0e6f + static_cast<float>(node.ticks) * 2.0f;
    }
    if (outcome == 3) {
        return -5.0e5f;
    }
    const sf::Actor& self = node.world.actors[ctx.selfIndex];
    const sf::Actor& enemy = node.world.actors[ctx.enemyIndex];
    const float hpDiff = static_cast<float>(self.hp - enemy.hp);
    float score = node.trajectory + hpDiff * 80.0f;
    const float dx = enemy.pos.x - self.pos.x;
    const float dy = enemy.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float preferred =
        bot_master_driver::PreferredRange(self.weaponKind) * 0.65f;
    score -= std::fabs(dist - preferred) * 0.35f;
    score -= bot_master_driver::DangerAt(node.world, ctx.selfIndex, self.pos) * 20.0f;
    score -= static_cast<float>(node.ticks) * 0.02f;
    return score;
}

inline int SelectTieHashAction(const Node& root, const SearchContext& ctx,
                               const int* tiedActions, int tiedCount) {
    const int selfIndex = ctx.selfIndex;
    const sf::Actor& self = root.world.actors[selfIndex];
    uint32_t h = root.world.seed;
    h = MixSeed(h, root.world.rngState);
    h = MixSeed(h, static_cast<uint32_t>(root.world.tick));
    h = MixSeed(h, static_cast<uint32_t>(
        self.hp * 131 + self.weaponDmg * 17 + static_cast<int>(self.pos.x)));
    h = MixSeed(h, static_cast<uint32_t>(
        static_cast<int>(self.pos.y) * 31 + static_cast<int>(ctx.previousAction) * 7));
    return tiedActions[h % static_cast<uint32_t>(tiedCount)];
}

// 可逐步推进的候选评估状态：与完整搜索相同的推演顺序，
// 按每 tick 固定工作单位预算暂停/恢复，供主线程时间片搜索使用。
struct IncrementalCandidate {
    Node node{};
    int actionId = sf::MASTER_COMBO_NEUTRAL_ACTION;
    int decisionTicks = 1;
    int rolloutRemaining = 0;
    int chunkRemaining = 0;
    int stage = 0; // 0=idle，1=commit，2=rollout，3=finished
    bool finished = false;
    float score = 0.0f;

    void Reset() {
        actionId = sf::MASTER_COMBO_NEUTRAL_ACTION;
        decisionTicks = 1;
        rolloutRemaining = 0;
        chunkRemaining = 0;
        stage = 0;
        finished = false;
        score = 0.0f;
    }

    void Begin(const Node& root, int action, int rolloutTicks, int decision) {
        node = root;
        actionId = action;
        decisionTicks = std::max(1, decision);
        rolloutRemaining = std::max(0, rolloutTicks);
        chunkRemaining = decisionTicks;
        stage = 1;
        finished = false;
        score = 0.0f;
    }

    void Finish(const SearchContext& ctx) {
        score = EvaluateLeaf(node, ctx);
        stage = 3;
        finished = true;
    }

    bool Advance(int& budget, const SearchContext& ctx) {
        while (!finished) {
            if (CheckOutcome(node.world, ctx.selfIndex, ctx.enemyIndex) != 0 ||
                node.ticks >= ctx.maxTicks) {
                Finish(ctx);
                break;
            }
            if (stage == 1 || stage == 2) {
                if (budget <= 0) {
                    return false;
                }
                const bool stepped = SimulateTick(node, actionId, ctx);
                --budget;
                if (!stepped) {
                    chunkRemaining = 0;
                } else {
                    --chunkRemaining;
                }
                if (chunkRemaining <= 0) {
                    const bool canContinue =
                        CheckOutcome(node.world, ctx.selfIndex, ctx.enemyIndex) == 0 &&
                        node.ticks < ctx.maxTicks;
                    if (stage == 1) {
                        if (rolloutRemaining > 0 && canContinue) {
                            actionId = ChooseRolloutAction(node, ctx);
                            rolloutRemaining -= decisionTicks;
                            chunkRemaining = decisionTicks;
                            stage = 2;
                        } else {
                            Finish(ctx);
                        }
                    } else {
                        if (rolloutRemaining > 0 && canContinue) {
                            actionId = ChooseRolloutAction(node, ctx);
                            rolloutRemaining -= decisionTicks;
                            chunkRemaining = decisionTicks;
                        } else {
                            Finish(ctx);
                        }
                    }
                }
            } else {
                Finish(ctx);
            }
        }
        return finished;
    }
};

// 固定预算两阶段搜索任务：每 tick 推进固定工作单位预算，可跨多个 tick 完成。
struct SearchTask {
    enum Stage {
        Idle = 0,
        Coarse = 1,
        Fine = 2,
        Done = 3,
        Warm = 4,
    };

    Node root{};
    SearchContext ctx{};
    int stage = Idle;
    bool done = false;
    int resultAction = sf::MASTER_COMBO_NEUTRAL_ACTION;
    int warmRemaining = 0;
    int warmAction = sf::MASTER_COMBO_NEUTRAL_ACTION;

    int candidates[sf::MASTER_COMBO_ACTION_COUNT] = {};
    int candidateCount = 0;
    float coarseScores[sf::MASTER_COMBO_ACTION_COUNT] = {};
    int order[sf::MASTER_COMBO_ACTION_COUNT] = {};
    bool twoStage = false;
    int finalists = 0;
    int coarseIndex = 0;
    int fineIndex = 0;
    IncrementalCandidate eval{};
    bool evalActive = false;
    float bestScore = -1.0e30f;
    int bestAction = sf::MASTER_COMBO_NEUTRAL_ACTION;
    int tiedActions[sf::MASTER_COMBO_ACTION_COUNT] = {};
    int tiedCount = 0;

    void Reset() {
        // root/ctx/node 由 Start()/Begin() 完整覆盖，不清零整份快照。
        stage = Idle;
        done = false;
        resultAction = sf::MASTER_COMBO_NEUTRAL_ACTION;
        warmRemaining = 0;
        warmAction = sf::MASTER_COMBO_NEUTRAL_ACTION;
        for (int i = 0; i < sf::MASTER_COMBO_ACTION_COUNT; ++i) {
            candidates[i] = 0;
            coarseScores[i] = 0.0f;
            order[i] = 0;
            tiedActions[i] = 0;
        }
        candidateCount = 0;
        twoStage = false;
        finalists = 0;
        coarseIndex = 0;
        fineIndex = 0;
        eval.Reset();
        evalActive = false;
        bestScore = -1.0e30f;
        bestAction = sf::MASTER_COMBO_NEUTRAL_ACTION;
        tiedCount = 0;
    }

    void BeginSearch() {
        const int total = BuildValidActionList(root.world.actors[ctx.selfIndex],
                                               candidates);
        candidateCount = std::min(total, kMaxCandidates);
        if (candidateCount <= 0) {
            resultAction = sf::MASTER_COMBO_NEUTRAL_ACTION;
            stage = Done;
            done = true;
            return;
        }
        for (int i = 0; i < candidateCount; ++i) {
            coarseScores[i] = 0.0f;
            order[i] = i;
        }
        stage = Coarse;
        coarseIndex = 0;
        fineIndex = 0;
        evalActive = false;
        eval.Reset();
        resultAction = sf::MASTER_COMBO_NEUTRAL_ACTION;
    }

    void Start(const Node& rootNode, const SearchContext& context, int warmTicks = 0,
               int warmActionId = sf::MASTER_COMBO_NEUTRAL_ACTION) {
        Reset();
        root = rootNode;
        ctx = context;
        warmRemaining = std::max(0, warmTicks);
        warmAction = warmActionId;
        if (warmRemaining > 0) {
            stage = Warm;
            return;
        }
        BeginSearch();
    }

    void FinishCoarse() {
        for (int i = 0; i < candidateCount; ++i) {
            order[i] = i;
        }
        std::stable_sort(order, order + candidateCount, [&](int a, int b) {
            if (coarseScores[a] != coarseScores[b]) {
                return coarseScores[a] > coarseScores[b];
            }
            return a < b;
        });
        twoStage = kFineTicks > kCoarseTicks && kTopK < candidateCount;
        finalists = twoStage ? std::max(1, kTopK)
                             : std::min(candidateCount, 1);
        bestScore = -1.0e30f;
        bestAction = candidates[order[0]];
        tiedCount = 0;
        if (twoStage) {
            stage = Fine;
            fineIndex = 0;
            evalActive = false;
            return;
        }
        bestScore = coarseScores[order[0]];
        for (int j = 0; j < candidateCount; ++j) {
            const int idx = order[j];
            const float score = coarseScores[idx];
            if (std::fabs(score - bestScore) <= 1.0e-6f) {
                if (tiedCount < sf::MASTER_COMBO_ACTION_COUNT) {
                    tiedActions[tiedCount++] = candidates[idx];
                }
            }
        }
        if (tiedCount > 1) {
            resultAction = SelectTieHashAction(root, ctx, tiedActions, tiedCount);
        } else {
            resultAction = bestAction;
        }
        stage = Done;
        done = true;
    }

    void FinishFine() {
        if (tiedCount > 1) {
            resultAction = SelectTieHashAction(root, ctx, tiedActions, tiedCount);
        } else {
            resultAction = bestAction;
        }
        stage = Done;
        done = true;
    }

    void Advance(int budget) {
        if (done) {
            return;
        }
        int remainingBudget = std::max(0, budget);
        while (!done) {
            if (remainingBudget <= 0) {
                return;
            }
            if (stage == Warm) {
                while (warmRemaining > 0 && remainingBudget > 0) {
                    if (!SimulateTick(root, warmAction, ctx)) {
                        warmRemaining = 0;
                        break;
                    }
                    --warmRemaining;
                    --remainingBudget;
                }
                if (warmRemaining == 0) {
                    root.ticks = 0;
                    root.trajectory = 0.0f;
                    BeginSearch();
                }
                continue;
            }
            if (stage == Coarse) {
                if (!evalActive) {
                    if (coarseIndex >= candidateCount) {
                        FinishCoarse();
                        continue;
                    }
                    eval.Begin(root, candidates[coarseIndex], kCoarseTicks,
                               kDecisionTicks);
                    evalActive = true;
                    --remainingBudget;
                    if (remainingBudget <= 0) {
                        return;
                    }
                    continue;
                }
                if (eval.Advance(remainingBudget, ctx)) {
                    coarseScores[coarseIndex] = eval.score;
                    ++coarseIndex;
                    evalActive = false;
                }
                if (remainingBudget <= 0) {
                    return;
                }
            } else if (stage == Fine) {
                if (!evalActive) {
                    if (fineIndex >= finalists) {
                        FinishFine();
                        continue;
                    }
                    const int idx = order[fineIndex];
                    eval.Begin(root, candidates[idx], kFineTicks,
                               kDecisionTicks);
                    evalActive = true;
                    --remainingBudget;
                    if (remainingBudget <= 0) {
                        return;
                    }
                    continue;
                }
                if (eval.Advance(remainingBudget, ctx)) {
                    const float score = eval.score;
                    const int action = candidates[order[fineIndex]];
                    if (score > bestScore + 1.0e-6f) {
                        bestScore = score;
                        bestAction = action;
                        tiedCount = 0;
                        tiedActions[tiedCount++] = action;
                    } else if (std::fabs(score - bestScore) <= 1.0e-6f) {
                        if (tiedCount < sf::MASTER_COMBO_ACTION_COUNT) {
                            tiedActions[tiedCount++] = action;
                        }
                    }
                    ++fineIndex;
                    evalActive = false;
                }
                if (remainingBudget <= 0) {
                    return;
                }
            } else {
                return;
            }
        }
    }
};

// 在单个调用内完整执行一次固定预算搜索（首次决策/完整搜索场景使用）。
inline int RunFullSearch(const Node& root, const SearchContext& ctx) {
    SearchTask task;
    task.Start(root, ctx);
    task.Advance(INT_MAX);
    return task.resultAction;
}

// 一个 bot 实例的实时搜索代理。每 tick 在主线程推进固定预算时间片；
// 所有状态都保存在句柄内，确定性可复现。
class Agent {
public:
    Agent() = default;
    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;
    ~Agent() = default;

    void Init(uint32_t seed, int actorIndex) {
        seed_ = seed == 0u ? 0x9E3779B9u : seed;
        actorIndex_ = actorIndex;
        ResetInternal(seed_);
    }

    void Reset(uint32_t seed) {
        seed_ = seed == 0u ? 0x9E3779B9u : seed;
        ResetInternal(seed_);
    }

    uint8_t Think(const sf::World& world, const SfBotParams* rawParams) {
        if (actorIndex_ < 0 || actorIndex_ >= sf::MAX_ACTORS) {
            return 0;
        }
        const int tick = world.tick;
        if ((lastDecisionTick_ >= 0 && tick < lastDecisionTick_) ||
            (tick == 0 && lastDecisionTick_ >= 0)) {
            ResetInternal(seed_);
        }
        const sf::Actor& self = world.actors[actorIndex_];
        if (self.active == 0 || self.dead != 0) {
            return 0;
        }
        const SfBotParams params = EffectiveParams(rawParams);
        const int enemy = bot_master_driver::FindTarget(world, actorIndex_);
        if (enemy < 0 || enemy >= sf::MAX_ACTORS || !ActorAlive(world, enemy)) {
            return 0;
        }
        if (!opponentInitialized_ || enemy != currentEnemy_) {
            InitOpponentStates(world, enemy);
        }

        const int interval = kDecisionTicks;
        const int phase = actorIndex_ % interval;
        const bool decisionTick = (tick % interval) == phase;

        auto MakeRoot = [&]() {
            Node root;
            root.world = world;
            // 搜索只评估自身与唯一目标；同队队友不参与胜负判定，且驱动层已有
            // 队友安全约束，因此搜索快照中冻结非焦点队友，避免为无关角色推进
            // 控制器/姿态/碰撞。
            const uint8_t selfTeam = world.match.actorTeam[actorIndex_];
            for (int i = 0; i < sf::MAX_ACTORS; ++i) {
                if (i != actorIndex_ && i != enemy &&
                    world.match.actorTeam[i] == selfTeam) {
                    root.world.actors[i].active = 0;
                }
            }
            root.learner = exec_;
            root.ticks = 0;
            root.trajectory = 0.0f;
            root.opponent = opponent_;
            return root;
        };
        auto MakeContext = [&]() {
            SearchContext context;
            context.params = params;
            context.selfIndex = actorIndex_;
            context.enemyIndex = enemy;
            context.previousAction = static_cast<int>(currentActionId_);
            context.maxTicks = 1800;
            return context;
        };

        bool didWork = false;
        if (slicedActive_ && slicedTask_.done && tick >= slicedApplyTick_) {
            ApplySlicedResult(tick);
        }
        if (slicedActive_ && !slicedTask_.done) {
            slicedTask_.Advance(kSliceSteps);
            didWork = true;
            if (slicedTask_.done && tick >= slicedApplyTick_) {
                ApplySlicedResult(tick);
            }
        }
        const int dispatchPhase =
            ((phase - (kSliceDelayTicks % interval)) + interval) % interval;
        const bool dispatchTick = (tick % interval) == dispatchPhase;
        const bool firstDecision = decisionTick && tick < kSliceDelayTicks;
        if (firstDecision) {
            Node root = MakeRoot();
            SearchContext context = MakeContext();
            const int best = RunFullSearch(root, context);
            if (best >= 0) {
                currentActionId_ =
                    static_cast<uint8_t>(best % sf::MASTER_COMBO_ACTION_COUNT);
                lastDecisionTick_ = tick;
                ++searchCount_;
            }
        } else if (!slicedActive_ && dispatchTick) {
            // 提前 4 tick 派发，预热旧动作到原决策 tick 再搜索；
            // 每 tick 只推进固定 96 工作单位，结果在原决策 tick 生效。
            Node root = MakeRoot();
            SearchContext context = MakeContext();
            slicedTask_.Start(root, context, kSliceDelayTicks,
                              static_cast<int>(currentActionId_));
            slicedActive_ = true;
            slicedApplyTick_ = tick + kSliceDelayTicks;
            if (!slicedTask_.done && !didWork) {
                slicedTask_.Advance(kSliceSteps);
                didWork = true;
                if (slicedTask_.done && tick >= slicedApplyTick_) {
                    ApplySlicedResult(tick);
                }
            }
        }

        // 让持久化对手预测状态跟随真实世界推进，供下一决策 tick 的根快照使用。
        if (opponentInitialized_) {
            (void)opponent_.Think(world, &params);
        }

        const sf::MasterIntent intent = sf::DecodeMasterComboAction(currentActionId_);
        return bot_master_driver::ThinkMaster(exec_, world, &params, &intent);
    }

    int SearchCount() const { return searchCount_; }
    int ActorIndex() const { return actorIndex_; }
    int CurrentAction() const { return static_cast<int>(currentActionId_); }

private:
    void ResetInternal(uint32_t seed) {
        slicedTask_.Reset();
        slicedActive_ = false;
        slicedApplyTick_ = -1;
        bot_master_driver::ResetState(exec_, seed, actorIndex_);
        lastDecisionTick_ = -1;
        currentActionId_ = static_cast<uint8_t>(sf::MASTER_COMBO_NEUTRAL_ACTION);
        opponentInitialized_ = false;
        currentEnemy_ = -1;
        searchCount_ = 0;
    }

    void InitOpponentStates(const sf::World& world, int enemy) {
        currentEnemy_ = enemy;
        uint32_t oppSeed = world.seed ^ world.match.rollSeed ^
                           (0x9E3779B9u * static_cast<uint32_t>(enemy + 1));
        if (oppSeed == 0u) {
            oppSeed = 0x9E3779B9u;
        }
        opponent_.Reset(oppSeed, enemy);
        opponentInitialized_ = true;
    }

    void ApplySlicedResult(int tick) {
        const int action = slicedTask_.resultAction;
        if (action >= 0) {
            currentActionId_ =
                static_cast<uint8_t>(action % sf::MASTER_COMBO_ACTION_COUNT);
            lastDecisionTick_ = tick;
            ++searchCount_;
        }
        slicedActive_ = false;
        slicedApplyTick_ = -1;
        slicedTask_.Reset();
    }

    bot_master_driver::BotState exec_{};
    bot_master_rollout::State opponent_{};
    uint32_t seed_ = 1u;
    int actorIndex_ = 0;
    int lastDecisionTick_ = -1;
    int currentEnemy_ = -1;
    bool opponentInitialized_ = false;
    uint8_t currentActionId_ = sf::MASTER_COMBO_NEUTRAL_ACTION;
    int searchCount_ = 0;

    SearchTask slicedTask_{};
    bool slicedActive_ = false;
    int slicedApplyTick_ = -1;
};

} // namespace bot_master_realtime
} // namespace sf
