"""bot_master 1v1 小规模混合方案训练/评估脚本（D14）。

方案：bot_master 专用驱动（寻路/跳跃/瞄准/技能对准）+ 小 MLP 高层决策头。
高层动作 5 个（贴近压制、稳定贴近、标准距离强压近、中性、后撤规避），见 src/bot_master/master_intent.h。
执行器使用 bot_master 专用驱动 master_driver.h（与 bot_advance2 对手解耦）；
中性动作 3 使用中性意图参数；策略头偏置初始化到中性，PPO 在此基础上探索。

训练流程可继续、可增量：
- 每个 PPO update 结束原子保存 checkpoint（模型/优化器/RNG/step/manifest 签名/资源池）；
- --resume 恢复后从下一个 rollout 继续，不要求连续训练；
- 新增地图/武器后重新 discover() 对比 catalog，旧 checkpoint 保留兼容；
  用 --maps / --weapons 传入新资源池即可继续训练（观测含武器数值特征，无需改模型结构）。

示例：
  python tools/train/train_hybrid_1v1.py --updates 50 --run-dir build/train_runs/hybrid_pilot
  python tools/train/train_hybrid_1v1.py --resume build/train_runs/hybrid_pilot --updates 50
  python tools/train/train_hybrid_1v1.py --eval-only --resume build/train_runs/hybrid_pilot
"""

from __future__ import annotations

import argparse
import json
import os
import random
import shutil
import sys
import time
from pathlib import Path
from typing import Any, Callable

import numpy as np
import torch
import torch.nn.functional as F

sys.path.insert(0, str(Path(__file__).resolve().parent))

from stickfight_env import (  # noqa: E402
    METRIC_INDEX,
    OUTCOME_NAMES,
    StickFightEnv,
    diff_catalog,
    discover,
    project_root,
)
from policy import (  # noqa: E402
    HYBRID_ACTION_COUNT,
    HYBRID_NEUTRAL_ACTION,
    HybridPolicy,
    decode_action,
    flatten_frames,
    init_frame_stack,
    load_reference_policy,
    push_frame,
    reset_frame_stack_row,
    save_policy_binary,
)

DEFAULT_MAPS = ["basic.tmj", "twins.tmj", "platform.tmj", "valley.tmj"]
DEFAULT_WEAPONS = ["katana", "hammer", "pistol", "bow", "laser"]
DEFAULT_BOT_PARAMS = {
    "reactionTicks": 12,
    "aimNoiseRadians": 0.2,
    "decisionTicks": 6,
    "useSkills": 1,
}
OPPONENT_CTRL = "bot:bot_advance2"


# ---------------------------------------------------------------------------
# 资源解析 / 增量 catalog
# ---------------------------------------------------------------------------
def resolve_resource_list(spec: str, available: list[str], kind: str) -> list[str]:
    if spec.strip().lower() == "all":
        if kind == "maps":
            return [m for m in available if m != "builtin"]
        return list(available)
    out: list[str] = []
    lowered = {a.lower(): a for a in available}
    for raw in spec.split(","):
        token = raw.strip()
        if not token:
            continue
        low = token.lower()
        if low in lowered:
            out.append(lowered[low])
            continue
        # 地图允许写去扩展名（basic -> basic.tmj）
        matches = [a for a in available if a.lower().rsplit(".", 1)[0] == low]
        if len(matches) == 1:
            out.append(matches[0])
            continue
        raise ValueError(f"unknown {kind} entry: {token}; available={available}")
    if not out:
        raise ValueError(f"empty {kind} list")
    # 去重保序
    seen = set()
    uniq = []
    for x in out:
        if x not in seen:
            seen.add(x)
            uniq.append(x)
    return uniq


def snapshot_manifest(manifest: dict[str, Any]) -> dict[str, Any]:
    keys = (
        "simSignature",
        "obsVersion",
        "obsDim",
        "catalogHash",
        "weaponsHash",
        "mapsHash",
        "tuningHash",
    )
    snap = {k: manifest.get(k) for k in keys}
    snap["weapons"] = [w["id"] for w in manifest.get("weapons", [])]
    snap["maps"] = [m["name"] for m in manifest.get("maps", [])]
    return snap


def check_manifest_compat(old: dict[str, Any] | None, new: dict[str, Any]) -> dict[str, Any]:
    if old is None:
        return {"ok": True, "catalog_changed": True, "diff": None}
    sim_changed = old.get("simSignature") != new.get("simSignature")
    obs_changed = old.get("obsVersion") != new.get("obsVersion")
    obs_dim_changed = old.get("obsDim") != new.get("obsDim")
    old_dummy = {
        "catalogHash": old.get("catalogHash"),
        "simSignature": old.get("simSignature"),
        "obsVersion": old.get("obsVersion"),
        "weapons": [{"id": i} for i in old.get("weapons", [])],
        "maps": [{"name": n} for n in old.get("maps", [])],
    }
    new_dummy = {
        "catalogHash": new.get("catalogHash"),
        "simSignature": new.get("simSignature"),
        "obsVersion": new.get("obsVersion"),
        "weapons": [{"id": i} for i in new.get("weapons", [])],
        "maps": [{"name": n} for n in new.get("maps", [])],
    }
    diff = diff_catalog(old_dummy, new_dummy)
    return {
        "ok": not (sim_changed or obs_changed or obs_dim_changed),
        "sim_changed": sim_changed,
        "obs_changed": obs_changed,
        "obs_dim_changed": obs_dim_changed,
        "tuning_changed": old.get("tuningHash") != new.get("tuningHash"),
        "catalog_changed": diff["catalog_changed"],
        "diff": diff,
    }


# ---------------------------------------------------------------------------
# 训练场景采样
# ---------------------------------------------------------------------------
class ScenarioSampler:
    def __init__(
        self,
        maps: list[str],
        weapons: list[str],
        max_ticks: int,
        seed: int,
        *,
        mirror_prob: float = 0.0,
        core_maps: list[str] | None = None,
        core_weapons: list[str] | None = None,
        core_prob: float = 0.0,
    ) -> None:
        self.maps = list(maps)
        self.weapons = list(weapons)
        self.max_ticks = int(max_ticks)
        self.mirror_prob = float(max(0.0, min(1.0, mirror_prob)))
        self.core_maps = list(core_maps or [])
        self.core_weapons = list(core_weapons or [])
        self.core_prob = float(max(0.0, min(1.0, core_prob)))
        if self.core_prob > 0.0 and (not self.core_maps or not self.core_weapons):
            raise ValueError("core_prob > 0 requires non-empty core maps and core weapons")
        self.rng = random.Random(seed)

    def state(self) -> Any:
        return self.rng.getstate()

    def set_state(self, st: Any) -> None:
        self.rng.setstate(st)

    def next_scenario(self, learner_actor: int = 0, controllers: list[str] | None = None) -> dict[str, Any]:
        seed = self.rng.getrandbits(32)
        use_core = self.core_prob > 0.0 and self.rng.random() < self.core_prob
        pool_maps = self.core_maps if use_core else self.maps
        pool_weapons = self.core_weapons if use_core else self.weapons
        map_name = self.rng.choice(pool_maps)
        learner_weapon = self.rng.choice(pool_weapons)
        if self.mirror_prob > 0.0 and self.rng.random() < self.mirror_prob:
            opp_weapon = learner_weapon
        else:
            opp_weapon = self.rng.choice(pool_weapons)
        if controllers is None:
            controllers = (
                ["hybrid", OPPONENT_CTRL]
                if learner_actor == 0
                else [OPPONENT_CTRL, "hybrid"]
            )
        weapons = (
            [learner_weapon, opp_weapon]
            if learner_actor == 0
            else [opp_weapon, learner_weapon]
        )
        return {
            "seed": seed,
            "map": map_name,
            "mode": "1v1",
            "weapons": weapons,
            "controllers": controllers,
            "maxTicks": self.max_ticks,
        }


# ---------------------------------------------------------------------------
# PPO 训练
# ---------------------------------------------------------------------------
def select_actions(policy: HybridPolicy, flat_np: np.ndarray, deterministic: bool = False):
    x = torch.from_numpy(flat_np).to(torch.float32)
    with torch.no_grad():
        logits, value = policy(x)
        if deterministic:
            action_ids = logits.argmax(dim=-1)
            return action_ids.numpy().astype(np.uint8), value.numpy()
        dist = torch.distributions.Categorical(logits=logits)
        actions = dist.sample()
        logprob = dist.log_prob(actions)
        return (
            actions.numpy().astype(np.uint8),
            logprob.numpy().astype(np.float32),
            value.numpy().astype(np.float32),
        )


def atomic_torch_save(obj: dict[str, Any], path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    torch.save(obj, tmp)
    tmp.replace(path)


def save_checkpoint(
    path: Path,
    policy: HybridPolicy,
    optimizer: torch.optim.Optimizer,
    update: int,
    global_steps: int,
    sampler: ScenarioSampler,
    manifest_snapshot: dict[str, Any],
    pools: dict[str, list[str]],
    args: argparse.Namespace,
    best_eval: dict[str, Any] | None,
    eval_key: dict[str, Any] | None = None,
) -> None:
    payload = {
        "version": 2,
        "action_dim": int(policy.action_count),
        "model_state": policy.state_dict(),
        "optimizer_state": optimizer.state_dict(),
        "update": int(update),
        "global_steps": int(global_steps),
        "obs_dim": policy.obs_dim,
        "frame_stack": policy.frame_stack,
        "hidden": list(policy.hidden),
        "manifest": manifest_snapshot,
        "pools": pools,
        "args": {k: v for k, v in vars(args).items() if k not in ("resume", "eval_only", "deploy")},
        "scenario_rng_state": sampler.state(),
        "torch_rng_state": torch.get_rng_state(),
        "numpy_rng_state": np.random.get_state(),
        "python_rng_state": random.getstate(),
        "best_eval": best_eval,
        "eval_key": eval_key,
    }
    atomic_torch_save(payload, path)


# ---------------------------------------------------------------------------
# 评估
# ---------------------------------------------------------------------------
def eval_scenarios(
    maps: list[str],
    weapons: list[str],
    seeds: list[int],
    max_ticks: int,
) -> list[tuple[int, dict[str, Any]]]:
    """返回 (learner_actor, scenario) 列表；每组 (map,weapon,seed) 跑两个出生侧。"""
    out: list[tuple[int, dict[str, Any]]] = []
    for map_name in maps:
        for weapon in weapons:
            for seed in seeds:
                out.append(
                    (
                        0,
                        {
                            "seed": seed,
                            "map": map_name,
                            "mode": "1v1",
                            "weapons": [weapon, weapon],
                            "controllers": ["hybrid", OPPONENT_CTRL],
                            "maxTicks": max_ticks,
                        },
                    )
                )
                out.append(
                    (
                        1,
                        {
                            "seed": seed,
                            "map": map_name,
                            "mode": "1v1",
                            "weapons": [weapon, weapon],
                            "controllers": [OPPONENT_CTRL, "hybrid"],
                            "maxTicks": max_ticks,
                        },
                    )
                )
    return out


def make_eval_envs(
    root: Path,
    scenarios: list[tuple[int, dict[str, Any]]],
    frame_stack: int,
    action_repeat: int,
    bot_params: dict[str, Any],
    threads: int,
) -> tuple[dict[int, StickFightEnv], dict[int, list[int]]]:
    envs: dict[int, StickFightEnv] = {}
    index_map: dict[int, list[int]] = {}
    for learner_actor in (0, 1):
        sc_list = [sc for (act, sc) in scenarios if act == learner_actor]
        global_idx = [i for i, (act, _) in enumerate(scenarios) if act == learner_actor]
        if not sc_list:
            continue
        n = len(sc_list)
        env = StickFightEnv(
            root,
            num_envs=n,
            threads=min(threads if threads > 0 else 12, n),
            learner_actor=learner_actor,
            action_repeat=action_repeat,
            max_ticks=max_ticks_from_scenarios(sc_list),
            bot_params=bot_params,
            load_manifest=False,
        )
        for local_i, sc in enumerate(sc_list):
            env.reset(local_i, sc)
        envs[learner_actor] = env
        index_map[learner_actor] = global_idx
    return envs, index_map


def max_ticks_from_scenarios(sc_list: list[dict[str, Any]]) -> int:
    return max(int(sc.get("maxTicks", 1800)) for sc in sc_list)


def evaluate_policy(
    root: Path,
    policy_fn: Callable[[np.ndarray], np.ndarray],
    scenarios: list[tuple[int, dict[str, Any]]],
    *,
    obs_dim: int,
    frame_stack: int,
    action_repeat: int,
    bot_params: dict[str, Any],
    threads: int,
) -> dict[str, Any]:
    """policy_fn(flat_obs) -> action ids (uint8)。在场所有场景并行评估。"""
    envs, index_map = make_eval_envs(
        root, scenarios, frame_stack, action_repeat, bot_params, threads
    )
    total = len(scenarios)
    outcomes = np.zeros(total, dtype=np.int8)
    returns = np.zeros(total, dtype=np.float64)
    dealt = np.zeros(total, dtype=np.float64)
    taken = np.zeros(total, dtype=np.float64)
    ticks = np.zeros(total, dtype=np.float64)
    action_counts = np.zeros(HYBRID_ACTION_COUNT, dtype=np.int64)
    decision_count = 0
    try:
        stacks: dict[int, np.ndarray] = {}
        for actor, env in envs.items():
            stacks[actor] = init_frame_stack(env.obs, frame_stack)
        max_steps = (max(int(sc.get("maxTicks", 1800)) for _, sc in scenarios) // max(1, action_repeat)) + 2
        for _ in range(max_steps):
            all_done = True
            for actor, env in envs.items():
                if np.all(env.done):
                    continue
                all_done = False
                flat = flatten_frames(stacks[actor])
                actions = policy_fn(flat)
                active = ~env.done.astype(bool)
                if active.any():
                    chosen = actions[active].astype(np.int64)
                    action_counts += np.bincount(chosen, minlength=HYBRID_ACTION_COUNT)[:HYBRID_ACTION_COUNT]
                    decision_count += int(active.sum())
                actions = np.where(env.done.astype(bool), HYBRID_NEUTRAL_ACTION, actions).astype(np.uint8)
                res = env.step(actions)
                done_mask = res.done.astype(bool).copy()
                push_frame(stacks[actor], res.obs, np.flatnonzero(~done_mask))
                local_done = np.flatnonzero(done_mask)
                if len(local_done) > 0:
                    global_idx = np.asarray(index_map[actor])[local_done]
                    outcomes[global_idx] = res.outcome[local_done]
                    returns[global_idx] = res.metrics[local_done, METRIC_INDEX["episode_return"]]
                    dealt[global_idx] = res.metrics[local_done, METRIC_INDEX["damage_dealt"]]
                    taken[global_idx] = res.metrics[local_done, METRIC_INDEX["damage_taken"]]
                    ticks[global_idx] = res.metrics[local_done, METRIC_INDEX["episode_ticks"]]
            if all_done:
                break
    finally:
        for env in envs.values():
            env.close()
    wins = int(np.sum(outcomes == 1))
    losses = int(np.sum(outcomes == 2))
    draws = int(np.sum(outcomes == 3))
    timeouts = int(np.sum(outcomes == 4))
    unfinished = int(np.sum(outcomes == 0))
    decided = wins + losses
    score = (wins + 0.5 * (draws + timeouts)) / max(1, total - unfinished)
    return {
        "games": total,
        "wins": wins,
        "losses": losses,
        "draws": draws,
        "timeouts": timeouts,
        "unfinished": unfinished,
        "score": score,
        "avg_return": float(returns[:total - unfinished].mean()) if total > unfinished else 0.0,
        "avg_damage_dealt": float(dealt[:total - unfinished].mean()) if total > unfinished else 0.0,
        "avg_damage_taken": float(taken[:total - unfinished].mean()) if total > unfinished else 0.0,
        "avg_seconds": float(ticks[:total - unfinished].mean() / 60.0) if total > unfinished else 0.0,
        "outcomes_counts": {OUTCOME_NAMES[k]: int(np.sum(outcomes == k)) for k in range(5)},
        "outcomes": [int(x) for x in outcomes.tolist()],
        "action_counts": [int(x) for x in action_counts.tolist()],
        "decision_count": decision_count,
    }


def outcome_scores(outcomes: list[int] | np.ndarray) -> np.ndarray:
    """胜=1、负=0、平/超时=0.5、未结束=NaN（与 evaluate_policy score 口径一致）。"""
    oc = np.asarray(outcomes, dtype=np.int8)
    score = np.full(oc.shape, np.nan, dtype=np.float64)
    score[oc == 1] = 1.0
    score[oc == 2] = 0.0
    score[(oc == 3) | (oc == 4)] = 0.5
    return score


def paired_compare(ref_res: dict[str, Any], cand_res: dict[str, Any]) -> dict[str, Any]:
    """同一组固定场景上计算候选相对参考的逐局配对差及标准误（score 为 0/0.5/1）。"""
    ref = np.asarray(ref_res["outcomes"], dtype=np.int8)
    cand = np.asarray(cand_res["outcomes"], dtype=np.int8)
    if ref.shape != cand.shape:
        raise ValueError(f"paired eval length mismatch: ref={ref.shape} cand={cand.shape}")
    ref_score = outcome_scores(ref)
    cand_score = outcome_scores(cand)
    both = ~np.isnan(ref_score) & ~np.isnan(cand_score)
    n = int(both.sum())
    if n == 0:
        return {
            "games": 0, "paired_diff": 0.0, "se": 0.0, "z": 0.0,
            "ref_score": 0.0, "cand_score": 0.0, "swing_gain": 0, "swing_loss": 0,
        }
    diff = (cand_score - ref_score)[both]
    mean = float(diff.mean())
    se = float(diff.std(ddof=1) / np.sqrt(n)) if n > 1 else 0.0
    z = mean / se if se > 1e-12 else 0.0
    return {
        "games": n,
        "paired_diff": mean,
        "se": se,
        "z": float(z),
        "ref_score": float(ref_score[both].mean()),
        "cand_score": float(cand_score[both].mean()),
        "swing_gain": int(np.sum((cand == 1) & (ref == 2))),
        "swing_loss": int(np.sum((cand == 2) & (ref == 1))),
    }


def make_policy_fn(policy: HybridPolicy, deterministic: bool = True):
    def fn(flat: np.ndarray) -> np.ndarray:
        if not deterministic:
            action_ids, *_ = select_actions(policy, flat, deterministic=False)
            return action_ids
        with torch.no_grad():
            x = torch.from_numpy(flat).to(torch.float32)
            logits, _ = policy(x)
            return logits.argmax(-1).numpy().astype(np.uint8)

    return fn


def neutral_policy_fn(flat: np.ndarray) -> np.ndarray:
    return np.full(flat.shape[0], HYBRID_NEUTRAL_ACTION, dtype=np.uint8)


# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------
def parse_args() -> argparse.Namespace:
    p = argparse.ArgumentParser(description="bot_master hybrid 1v1 PPO pilot")
    p.add_argument("--root", default=None)
    p.add_argument("--maps", default=None, help="逗号分隔或 all；新训练默认 4 张简单图")
    p.add_argument("--weapons", default=None, help="逗号分隔或 all；新训练默认 5 把代表武器")
    p.add_argument("--eval-maps", default=None)
    p.add_argument("--eval-weapons", default=None)
    p.add_argument("--eval-seeds", default="1001,2002")
    p.add_argument("--paired-ref", default=None,
                   help="参考策略权重 .bin 或 checkpoint .pt，每次评估在同一批场景上输出配对差")
    p.add_argument("--num-envs", type=int, default=16)
    p.add_argument("--threads", type=int, default=12)
    p.add_argument("--frame-stack", type=int, default=4)
    p.add_argument("--hidden", default="128,128")
    p.add_argument("--action-repeat", type=int, default=4)
    p.add_argument("--max-ticks", type=int, default=1800)
    p.add_argument("--rollout-steps", type=int, default=128)
    p.add_argument("--updates", type=int, default=50)
    p.add_argument("--ppo-epochs", type=int, default=4)
    p.add_argument("--minibatch", type=int, default=512)
    p.add_argument("--lr", type=float, default=None, help="????????????? checkpoint ??????")
    p.add_argument("--reset-optimizer", action="store_true", help="????????????? Adam ?????")
    p.add_argument("--mirror-prob", type=float, default=0.0, help="??????????????0=?????1=?????")
    p.add_argument("--core-prob", type=float, default=0.0, help="??????core-maps x core-weapons????")
    p.add_argument("--core-maps", default=",".join(DEFAULT_MAPS), help="?????????? pilot2 ? 4 ??")
    p.add_argument("--core-weapons", default=",".join(DEFAULT_WEAPONS), help="?????????? pilot2 ? 5 ???")
    p.add_argument("--reward-timeout", type=float, default=None, help="??????? timeout ?????? 0.5 ?????? 0.0?")
    p.add_argument("--gamma", type=float, default=0.995)
    p.add_argument("--gae-lambda", type=float, default=0.95)
    p.add_argument("--clip", type=float, default=0.2)
    p.add_argument("--entropy-coef", type=float, default=0.01)
    p.add_argument("--value-coef", type=float, default=0.5)
    p.add_argument("--max-grad-norm", type=float, default=0.5)
    p.add_argument("--seed", type=int, default=20261224)
    p.add_argument("--run-dir", default=str(project_root() / "build" / "train_runs" / "hybrid_1v1"))
    p.add_argument("--resume", default=None)
    p.add_argument("--eval-every", type=int, default=10)
    p.add_argument("--eval-only", action="store_true")
    p.add_argument("--deploy", action="store_true", help="把权重复制到 build/bin/<Config>/bots/")
    p.add_argument("--deploy-dir", default=None)
    p.add_argument("--torch-threads", type=int, default=4)
    return p.parse_args()


def resolve_root(args: argparse.Namespace) -> Path:
    return Path(args.root) if args.root else project_root()


def resolve_pools(args: argparse.Namespace, manifest: dict[str, Any], ckpt: dict[str, Any] | None):
    all_weapons = [w["id"] for w in manifest["weapons"]]
    all_maps = [m["name"] for m in manifest["maps"]]
    if args.maps is not None:
        maps = resolve_resource_list(args.maps, all_maps, "maps")
    elif ckpt is not None:
        maps = list(ckpt["pools"]["maps"])
    else:
        maps = resolve_resource_list(",".join(DEFAULT_MAPS), all_maps, "maps")
    if args.weapons is not None:
        weapons = resolve_resource_list(args.weapons, all_weapons, "weapons")
    elif ckpt is not None:
        weapons = list(ckpt["pools"]["weapons"])
    else:
        weapons = resolve_resource_list(",".join(DEFAULT_WEAPONS), all_weapons, "weapons")
    # 检查旧池资源仍存在
    for m in maps:
        if m not in all_maps:
            raise ValueError(f"map in training pool no longer exists: {m}")
    for w in weapons:
        if w not in all_weapons:
            raise ValueError(f"weapon in training pool no longer exists: {w}")
    if args.eval_maps is not None:
        eval_maps = resolve_resource_list(args.eval_maps, all_maps, "maps")
    else:
        eval_maps = list(maps)
    if args.eval_weapons is not None:
        eval_weapons = resolve_resource_list(args.eval_weapons, all_weapons, "weapons")
    else:
        eval_weapons = list(weapons)
    return maps, weapons, eval_maps, eval_weapons


def export_weights(policy: HybridPolicy, path: Path, args: argparse.Namespace) -> None:
    save_policy_binary(policy, path, decision_interval=args.action_repeat)


def deploy_weights(weight_path: Path, args: argparse.Namespace) -> list[Path]:
    root = resolve_root(args)
    targets: list[Path] = []
    if args.deploy_dir:
        targets.append(Path(args.deploy_dir) / "bot_master.bin")
    else:
        for cfg in ("Release", "Debug"):
            d = root / "build" / "bin" / cfg / "bots"
            if d.is_dir():
                targets.append(d / "bot_master.bin")
    copied = []
    for dst in targets:
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(weight_path, dst)
        copied.append(dst)
    return copied


def verify_cpp_bot_master(
    root: Path,
    policy: HybridPolicy,
    maps: list[str],
    weapons: list[str],
    bot_params: dict[str, Any],
    action_repeat: int,
    max_ticks: int,
    manifest: dict[str, Any],
    ckpt: dict[str, Any] | None,
    args: argparse.Namespace,
) -> dict[str, Any]:
    """对比 Python 确定性策略与 bot_master.dll 输出（需已部署权重与 DLL）。"""
    modules = {b["name"] for b in manifest["botModules"]}
    if "bot_master" not in modules:
        return {"ok": False, "reason": "bot_master module not found in bots dir"}
    # 直接使用 env 的 bot:bot_master 控制器，与 Python hybrid 并行跑同一场景比较按键。
    scen = {
        "seed": 31415,
        "map": maps[0],
        "mode": "1v1",
        "weapons": [weapons[0], weapons[min(1, len(weapons) - 1)]],
        "controllers": ["bot:bot_master", OPPONENT_CTRL],
        "maxTicks": max_ticks,
    }
    scen_py = dict(scen)
    scen_py["controllers"] = ["hybrid", OPPONENT_CTRL]
    try:
        with StickFightEnv(
            root, num_envs=1, threads=1, learner_actor=0,
            action_repeat=action_repeat, max_ticks=max_ticks, bot_params=bot_params,
        ) as env_dll, StickFightEnv(
            root, num_envs=1, threads=1, learner_actor=0,
            action_repeat=action_repeat, max_ticks=max_ticks, bot_params=bot_params,
            load_manifest=False,
        ) as env_py:
            env_dll.reset(0, scen)
            env_py.reset(0, scen_py)
            stack = init_frame_stack(env_py.obs, policy.frame_stack)
            matched = 0
            compared = 0
            for _ in range(60):
                if env_py.done[0]:
                    break
                flat = flatten_frames(stack)
                action_py = int(make_policy_fn(policy, True)(flat)[0])
                r_dll = env_dll.step([0])
                r_py = env_py.step([action_py])
                btn_dll = int(r_dll.actions[0, 0])
                btn_py = int(r_py.actions[0, 0])
                # 对比下一个决策整段按键序列：逐 tick 无法直接拿 DLL 每 tick 动作，
                # 这里用同 action 下 4 tick 后世界是否一致作为强校验。
                compared += 1
                if btn_py == btn_dll:
                    matched += 1
                else:
                    return {"ok": False, "reason": f"action mismatch at step {compared}: "
                            f"dll={btn_dll} py={btn_py}"}
                push_frame(stack, env_py.obs)
            return {"ok": True, "steps": compared, "matched": matched}
    except Exception as e:  # noqa: BLE001
        return {"ok": False, "reason": str(e)}


def main() -> int:
    args = parse_args()
    root = resolve_root(args)
    torch.set_num_threads(max(1, args.torch_threads))
    manifest = discover(root)
    manifest_snap = snapshot_manifest(manifest)

    ckpt: dict[str, Any] | None = None
    resume_path: Path | None = None
    if args.resume:
        rp = Path(args.resume)
        if rp.is_dir():
            rp = rp / "checkpoint.pt"
        if not rp.is_file():
            print(f"error: checkpoint not found: {rp}", file=sys.stderr)
            return 1
        ckpt = torch.load(rp, map_location="cpu", weights_only=False)
        resume_path = rp

    compat = check_manifest_compat(ckpt.get("manifest") if ckpt else None, manifest_snap)
    if ckpt is not None and not compat["ok"]:
        print("error: checkpoint incompatible with current sim/obs:", file=sys.stderr)
        print(json.dumps(compat, ensure_ascii=False, indent=2), file=sys.stderr)
        return 2
    if ckpt is not None and compat.get("catalog_changed"):
        print("[catalog] changed since checkpoint:")
        print(json.dumps(compat.get("diff"), ensure_ascii=False, indent=2))
        if compat.get("tuning_changed"):
            print("[catalog] tuningHash changed (parallel physics changed)")

    maps, weapons, eval_maps, eval_weapons = resolve_pools(args, manifest, ckpt)
    eval_seeds = [int(x) for x in args.eval_seeds.split(",") if x.strip()]
    hidden = tuple(int(x) for x in args.hidden.split(","))
    if len(hidden) != 2:
        raise ValueError("--hidden must be H0,H1")
    if args.resume is not None and ckpt is not None:
        ckpt_action_dim = ckpt.get("action_dim")
        if ckpt_action_dim != int(HYBRID_ACTION_COUNT):
            raise ValueError(
                f"checkpoint action space mismatch: ckpt action_dim={ckpt_action_dim} "
                f"vs current {HYBRID_ACTION_COUNT}; old action-space checkpoints cannot be resumed, "
                "start a new run directory"
            )
        if int(ckpt["frame_stack"]) != args.frame_stack or list(ckpt["hidden"]) != list(hidden):
            raise ValueError(
                f"checkpoint architecture mismatch: ckpt frame_stack={ckpt['frame_stack']} "
                f"hidden={ckpt['hidden']} vs args frame_stack={args.frame_stack} hidden={hidden}"
            )
        if int(ckpt["obs_dim"]) != int(manifest["obsDim"]):
            raise ValueError("checkpoint obs_dim mismatch")

    requested_lr = args.lr
    base_lr = 3e-4 if requested_lr is None else float(requested_lr)
    policy = HybridPolicy(manifest["obsDim"], frame_stack=args.frame_stack, hidden=hidden)
    optimizer = torch.optim.Adam(policy.parameters(), lr=base_lr)
    paired_ref_policy = None
    if args.paired_ref:
        paired_ref_policy = load_reference_policy(args.paired_ref)
        print(f"[paired-ref] {args.paired_ref} ({type(paired_ref_policy).__name__})")
    if ckpt is not None and not args.eval_only:
        policy.load_state_dict(ckpt["model_state"])
        if args.reset_optimizer:
            print("[optimizer] reset (weights only from checkpoint)")
        elif "optimizer_state" in ckpt:
            optimizer.load_state_dict(ckpt["optimizer_state"])
            if requested_lr is not None:
                for group in optimizer.param_groups:
                    group["lr"] = float(requested_lr)
    elif ckpt is not None and args.eval_only:
        policy.load_state_dict(ckpt["model_state"])
    effective_lr = (
        float(optimizer.param_groups[0]["lr"])
        if ckpt is not None and not args.eval_only and "optimizer_state" in ckpt and not args.reset_optimizer
        else base_lr
    )
    args.lr = effective_lr
    update_idx = int(ckpt["update"]) if ckpt is not None and not args.eval_only else 0
    global_steps = int(ckpt["global_steps"]) if ckpt is not None and not args.eval_only else 0
    eval_key = {
        "maps": list(eval_maps),
        "weapons": list(eval_weapons),
        "seeds": list(eval_seeds),
        "max_ticks": int(args.max_ticks),
        "action_repeat": int(args.action_repeat),
        "bot_params": DEFAULT_BOT_PARAMS,
        "paired_ref": str(Path(args.paired_ref).resolve()) if args.paired_ref else None,
    }
    best_eval = ckpt.get("best_eval") if ckpt is not None else None
    if ckpt is not None and best_eval is not None and ckpt.get("eval_key") != eval_key:
        print("[best] eval config changed or legacy checkpoint; reset best_eval")
        best_eval = None
    if args.core_prob > 0.0:
        all_maps = [m["name"] for m in manifest["maps"]]
        all_weapons = [w["id"] for w in manifest["weapons"]]
        core_maps = resolve_resource_list(args.core_maps, all_maps, "maps")
        core_weapons = resolve_resource_list(args.core_weapons, all_weapons, "weapons")
    else:
        core_maps = []
        core_weapons = []
    if not (0.0 <= args.mirror_prob <= 1.0) or not (0.0 <= args.core_prob <= 1.0):
        raise ValueError("--mirror-prob and --core-prob must be in [0, 1]")

    run_dir = Path(args.run_dir)
    if ckpt is not None and args.resume:
        # 默认与 resume 的 checkpoint 同目录保存，除非显式另给 run-dir
        if args.run_dir == str(project_root() / "build" / "train_runs" / "hybrid_1v1"):
            run_dir = resume_path.parent
    run_dir.mkdir(parents=True, exist_ok=True)
    weight_path = run_dir / "bot_master.bin"
    ckpt_path = run_dir / "checkpoint.pt"

    eval_results: dict[str, Any] | None = None
    paired_ref_res: dict[str, Any] | None = None

    def do_eval(tag: str) -> dict[str, Any]:
        nonlocal eval_results, paired_ref_res
        t0 = time.perf_counter()
        scenarios = eval_scenarios(eval_maps, eval_weapons, eval_seeds, args.max_ticks)
        res = evaluate_policy(
            root,
            make_policy_fn(policy, deterministic=True),
            scenarios,
            obs_dim=manifest["obsDim"],
            frame_stack=args.frame_stack,
            action_repeat=args.action_repeat,
            bot_params=DEFAULT_BOT_PARAMS,
            threads=args.threads,
        )
        if paired_ref_policy is not None:
            if paired_ref_res is None:
                ref_t0 = time.perf_counter()
                paired_ref_res = evaluate_policy(
                    root,
                    make_policy_fn(paired_ref_policy, deterministic=True),
                    scenarios,
                    obs_dim=manifest["obsDim"],
                    frame_stack=args.frame_stack,
                    action_repeat=args.action_repeat,
                    bot_params=DEFAULT_BOT_PARAMS,
                    threads=args.threads,
                )
                print(
                    f"[paired-ref eval] score={paired_ref_res['score'] * 100:.2f}% "
                    f"W/L/D/TO={paired_ref_res['wins']}/{paired_ref_res['losses']}/"
                    f"{paired_ref_res['draws']}/{paired_ref_res['timeouts']} "
                    f"({time.perf_counter() - ref_t0:.1f}s)"
                )
            res["paired_ref"] = paired_compare(paired_ref_res, res)
        res["tag"] = tag
        res["eval_seconds"] = time.perf_counter() - t0
        eval_results = res
        print(
            f"[eval {tag}] games={res['games']} W/L/D/TO="
            f"{res['wins']}/{res['losses']}/{res['draws']}/{res['timeouts']} "
            f"score={res['score'] * 100:.1f}% dmg={res['avg_damage_dealt']:.1f}/"
            f"{res['avg_damage_taken']:.1f} dur={res['avg_seconds']:.1f}s "
            f"({res['eval_seconds']:.1f}s)"
        )
        if "paired_ref" in res:
            pr = res["paired_ref"]
            print(
                f"[paired {tag} vs ref] diff={pr['paired_diff'] * 100:+.2f}% "
                f"± {pr['se'] * 100:.2f}% (z={pr['z']:.2f}, games={pr['games']}, "
                f"swing={pr['swing_gain']}W/{pr['swing_loss']}L)",
                flush=True,
            )
        counts = res.get("action_counts") or []
        total_dec = max(1, int(res.get("decision_count", 0)))
        if counts:
            print(
                "  actions: " + ", ".join(
                    f"{i}:{100.0 * c / total_dec:.1f}%" for i, c in enumerate(counts) if c > 0
                ),
                flush=True,
            )
        return res

    if args.eval_only:
        assert ckpt is not None
        scenarios = eval_scenarios(eval_maps, eval_weapons, eval_seeds, args.max_ticks)
        print(f"[eval-only] maps={eval_maps} weapons={eval_weapons} seeds={eval_seeds}")
        base = evaluate_policy(
            root, neutral_policy_fn, scenarios,
            obs_dim=manifest["obsDim"], frame_stack=args.frame_stack,
            action_repeat=args.action_repeat, bot_params=DEFAULT_BOT_PARAMS, threads=args.threads,
        )
        print(f"[baseline neutral master] W/L/D/TO={base['wins']}/{base['losses']}/"
              f"{base['draws']}/{base['timeouts']} score={base['score'] * 100:.1f}% "
              f"dmg={base['avg_damage_dealt']:.1f}/{base['avg_damage_taken']:.1f}")
        learned = do_eval("learned")
        print(json.dumps({"baseline": base, "learned": learned}, ensure_ascii=False, indent=2))
        export_weights(policy, weight_path, args)
        print(f"[export] {weight_path}")
        if args.deploy:
            for p in deploy_weights(weight_path, args):
                print(f"[deploy] {p}")
            parity = verify_cpp_bot_master(
                root, policy, eval_maps, eval_weapons, DEFAULT_BOT_PARAMS,
                args.action_repeat, args.max_ticks, manifest, ckpt, args,
            )
            print("[cpp parity]", parity)
        return 0

    if ckpt is not None:
        torch.set_rng_state(ckpt["torch_rng_state"])
        np.random.set_state(ckpt["numpy_rng_state"])
        random.setstate(ckpt["python_rng_state"])
        print(f"[resume] update={update_idx} global_steps={global_steps} lr={effective_lr:g} from {resume_path}")
    sampler = ScenarioSampler(
        maps, weapons, args.max_ticks, args.seed,
        mirror_prob=args.mirror_prob,
        core_maps=core_maps,
        core_weapons=core_weapons,
        core_prob=args.core_prob,
    )
    print(f"[sampler] maps={len(maps)} weapons={len(weapons)} mirror_prob={args.mirror_prob:g} "
          f"core_prob={args.core_prob:g} max_ticks={args.max_ticks}")
    reward_cfg = None
    if args.reward_timeout is not None:
        reward_cfg = {"timeout": float(args.reward_timeout)}
    if ckpt is not None and "scenario_rng_state" in ckpt:
        sampler.set_state(ckpt["scenario_rng_state"])

    # 环境
    env = StickFightEnv(
        root,
        num_envs=args.num_envs,
        threads=args.threads,
        learner_actor=0,
        action_repeat=args.action_repeat,
        max_ticks=args.max_ticks,
        bot_params=DEFAULT_BOT_PARAMS,
        reward=reward_cfg,
        load_manifest=False,
    )
    try:
        for i in range(args.num_envs):
            env.reset(i, sampler.next_scenario(learner_actor=0))

        # 基线评估（仅在首次/每 eval-every 时按需；默认训练前先记录一次）
        if args.eval_every > 0:
            base_scen = eval_scenarios(eval_maps, eval_weapons, eval_seeds, args.max_ticks)
            base = evaluate_policy(
                root, neutral_policy_fn, base_scen,
                obs_dim=manifest["obsDim"], frame_stack=args.frame_stack,
                action_repeat=args.action_repeat, bot_params=DEFAULT_BOT_PARAMS,
                threads=args.threads,
            )
            print(f"[baseline neutral master] W/L/D/TO={base['wins']}/{base['losses']}/"
                  f"{base['draws']}/{base['timeouts']} score={base['score'] * 100:.1f}% "
                  f"dmg={base['avg_damage_dealt']:.1f}/{base['avg_damage_taken']:.1f}")

        N = args.num_envs
        T = args.rollout_steps
        obs_dim = manifest["obsDim"]
        input_dim = obs_dim * args.frame_stack
        stack = init_frame_stack(env.obs, args.frame_stack)
        ep_return = np.zeros(N, dtype=np.float64)
        ep_dealt = np.zeros(N, dtype=np.float64)
        ep_taken = np.zeros(N, dtype=np.float64)
        recent_outcomes: list[int] = []
        recent_returns: list[float] = []
        recent_dealt: list[float] = []
        recent_taken: list[float] = []
        recent_ticks: list[float] = []

        # 预分配 buffer
        buf_obs = np.zeros((T, N, input_dim), dtype=np.float32)
        buf_actions = np.zeros((T, N), dtype=np.int64)
        buf_logprob = np.zeros((T, N), dtype=np.float32)
        buf_values = np.zeros((T, N), dtype=np.float32)
        buf_rewards = np.zeros((T, N), dtype=np.float32)
        buf_dones = np.zeros((T, N), dtype=np.float32)

        total_updates_target = update_idx + args.updates
        t_start = time.perf_counter()
        total_decisions = 0
        interrupted = False
        while update_idx < total_updates_target:
            roll_t0 = time.perf_counter()
            for t in range(T):
                flat = flatten_frames(stack)
                action_ids, logprob, value = select_actions(policy, flat, deterministic=False)
                buf_obs[t] = flat
                buf_actions[t] = action_ids
                buf_logprob[t] = logprob
                buf_values[t] = value
                res = env.step(action_ids)
                rewards = res.reward
                done_mask = res.done.astype(bool).copy()
                buf_rewards[t] = rewards.astype(np.float32)
                buf_dones[t] = done_mask.astype(np.float32)
                ep_return += rewards
                # 每局伤害增量（通过 metrics 差值也可，但这里用当前累计 metrics）
                ep_dealt = res.metrics[:, METRIC_INDEX["damage_dealt"]].copy()
                ep_taken = res.metrics[:, METRIC_INDEX["damage_taken"]].copy()
                done_idx = np.flatnonzero(done_mask)
                for idx in done_idx:
                    i = int(idx)
                    recent_outcomes.append(int(res.outcome[i]))
                    recent_returns.append(float(ep_return[i]))
                    recent_dealt.append(float(ep_dealt[i]))
                    recent_taken.append(float(ep_taken[i]))
                    recent_ticks.append(float(res.metrics[i, METRIC_INDEX["episode_ticks"]]))
                    ep_return[i] = 0.0
                if len(done_idx) > 0:
                    for idx in done_idx:
                        i = int(idx)
                        env.reset(i, sampler.next_scenario(learner_actor=0))
                    # 更新帧堆叠：done 行重置；其余行压入新观测
                    active_idx = np.flatnonzero(~done_mask)
                    if len(active_idx) > 0:
                        push_frame(stack, res.obs, active_idx)
                    for idx in done_idx:
                        i = int(idx)
                        reset_frame_stack_row(stack, i, res.obs[i])
                else:
                    push_frame(stack, res.obs)
            total_decisions += T * N
            # 计算末态 value 用于 GAE bootstrap
            with torch.no_grad():
                x_last = torch.from_numpy(flatten_frames(stack)).to(torch.float32)
                _, next_value = policy(x_last)
                next_value = next_value.numpy().astype(np.float32)

            adv = np.zeros((T, N), dtype=np.float32)
            lastgaelam = np.zeros(N, dtype=np.float32)
            for t in range(T - 1, -1, -1):
                nonterminal = 1.0 - buf_dones[t]
                next_values = next_value if t == T - 1 else buf_values[t + 1]
                delta = buf_rewards[t] + args.gamma * next_values * nonterminal - buf_values[t]
                lastgaelam = delta + args.gamma * args.gae_lambda * nonterminal * lastgaelam
                adv[t] = lastgaelam
            returns = adv + buf_values

            batch_size = T * N
            b_obs = torch.from_numpy(buf_obs.reshape(batch_size, input_dim))
            b_actions = torch.from_numpy(buf_actions.reshape(batch_size))
            b_logprob = torch.from_numpy(buf_logprob.reshape(batch_size))
            b_values = torch.from_numpy(buf_values.reshape(batch_size))
            b_adv = torch.from_numpy(adv.reshape(batch_size))
            b_returns = torch.from_numpy(returns.reshape(batch_size))
            b_adv = (b_adv - b_adv.mean()) / (b_adv.std() + 1e-8)

            policy.train()
            inds = np.arange(batch_size)
            mb_size = max(1, min(args.minibatch, batch_size))
            approx_kl = 0.0
            clip_frac = 0.0
            ent_sum = 0.0
            nb = 0
            for _epoch in range(args.ppo_epochs):
                np.random.shuffle(inds)
                for start in range(0, batch_size, mb_size):
                    mb = inds[start:start + mb_size]
                    mb_t = torch.from_numpy(mb)
                    logits, new_value = policy(b_obs[mb_t])
                    dist = torch.distributions.Categorical(logits=logits)
                    new_logprob = dist.log_prob(b_actions[mb_t])
                    entropy = dist.entropy()
                    logratio = new_logprob - b_logprob[mb_t]
                    ratio = torch.exp(logratio)
                    mb_adv = b_adv[mb_t]
                    surr1 = ratio * mb_adv
                    surr2 = torch.clamp(ratio, 1.0 - args.clip, 1.0 + args.clip) * mb_adv
                    policy_loss = -torch.min(surr1, surr2).mean()
                    value_loss = F.mse_loss(new_value, b_returns[mb_t])
                    entropy_loss = entropy.mean()
                    loss = policy_loss + args.value_coef * value_loss - args.entropy_coef * entropy_loss
                    optimizer.zero_grad()
                    loss.backward()
                    torch.nn.utils.clip_grad_norm_(policy.parameters(), args.max_grad_norm)
                    optimizer.step()
                    with torch.no_grad():
                        approx_kl += float(((ratio - 1.0) - logratio).mean())
                        clip_frac += float((torch.abs(ratio - 1.0) > args.clip).float().mean())
                        ent_sum += float(entropy_loss)
                    nb += 1
            approx_kl /= max(1, nb)
            clip_frac /= max(1, nb)
            ent_avg = ent_sum / max(1, nb)

            update_idx += 1
            global_steps += total_decisions
            roll_dt = time.perf_counter() - roll_t0

            def _recent_mean(xs: list[float], k: int = 50) -> float:
                return float(np.mean(xs[-k:])) if xs else 0.0

            wins = recent_outcomes[-50:].count(1)
            losses = recent_outcomes[-50:].count(2)
            draws = len(recent_outcomes[-50:]) - wins - losses
            print(
                f"[u {update_idx}] steps={global_steps} dec={total_decisions} "
                f"{roll_dt:.2f}s ({total_decisions / max(1e-6, roll_dt):.0f} dec/s) "
                f"ret50={_recent_mean(recent_returns):.3f} out={wins}/{losses}/{draws} "
                f"dmg={_recent_mean(recent_dealt):.1f}/{_recent_mean(recent_taken):.1f} "
                f"ent={ent_avg:.3f} kl={approx_kl:.4f} clip={clip_frac:.3f}"
            )
            eval_dict = None
            if args.eval_every > 0 and (update_idx % args.eval_every == 0 or update_idx == total_updates_target):
                eval_dict = do_eval(f"u{update_idx}")
                if best_eval is None or eval_dict["score"] > best_eval.get("score", -1.0):
                    best_eval = eval_dict
                    export_weights(policy, run_dir / "bot_master_best.bin", args)
                    save_checkpoint(
                        run_dir / "checkpoint_best.pt", policy, optimizer, update_idx,
                        global_steps, sampler, manifest_snap,
                        {"maps": maps, "weapons": weapons}, args, best_eval, eval_key,
                    )
                    paired_note = ""
                    if "paired_ref" in eval_dict:
                        pr = eval_dict["paired_ref"]
                        paired_note = (
                            f" paired={pr['paired_diff'] * 100:+.2f}%"
                            f"±{pr['se'] * 100:.2f}%"
                        )
                    print(f"[best] u{update_idx} score={eval_dict['score'] * 100:.1f}%"
                          f"{paired_note} -> bot_master_best.bin / checkpoint_best.pt")
            save_checkpoint(
                ckpt_path, policy, optimizer, update_idx, global_steps, sampler,
                manifest_snap, {"maps": maps, "weapons": weapons}, args, best_eval, eval_key,
            )
            total_decisions = 0
            if interrupted:
                break
    except KeyboardInterrupt:
        interrupted = True
        print("\n[interrupt] saving current checkpoint ...")
        save_checkpoint(
            ckpt_path, policy, optimizer, update_idx, global_steps, sampler,
            manifest_snap, {"maps": maps, "weapons": weapons}, args, best_eval, eval_key,
        )
    finally:
        env.close()

    export_weights(policy, weight_path, args)
    save_checkpoint(
        ckpt_path, policy, optimizer, update_idx, global_steps, sampler,
        manifest_snap, {"maps": maps, "weapons": weapons}, args, best_eval, eval_key,
    )
    print(f"[done] updates={update_idx} steps={global_steps} ckpt={ckpt_path} weights={weight_path}")
    if args.deploy:
        for p in deploy_weights(weight_path, args):
            print(f"[deploy] {p}")
        parity = verify_cpp_bot_master(
            root, policy, eval_maps, eval_weapons, DEFAULT_BOT_PARAMS,
            args.action_repeat, args.max_ticks, manifest, ckpt, args,
        )
        print("[cpp parity]", parity)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
