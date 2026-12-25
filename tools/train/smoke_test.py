"""训练环境桥接自检脚本。

运行：
    python tools/train/smoke_test.py
    python tools/train/smoke_test.py --bench

检查项：manifest / 确定性（单线程 vs 多线程）/ 行为克隆动作输出 /
奖励与指标累计 / 终局与超时 / 1v3 / 增量 catalog diff。
"""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))

from stickfight_env import (  # noqa: E402
    BUTTON_BITS,
    OUTCOME_NAMES,
    StickFightEnv,
    diff_catalog,
    discover,
    project_root,
)
from policy import HYBRID_ACTION_COUNT, HYBRID_NEUTRAL_ACTION  # noqa: E402


def _pick_opponent(manifest: dict) -> str | None:
    names = {b["name"] for b in manifest["botModules"]}
    for preferred in ("bot_advance2", "default_bot"):
        if preferred in names:
            return preferred
    return None


def _bot_ctrl(name: str | None) -> str:
    return f"bot:{name}" if name else "idle"


def test_manifest(root: Path) -> dict:
    m = discover(root)
    assert m["apiVersion"] == 1
    assert m["obsDim"] > 0 and m["obsDim"] == int(m["obsDim"])
    assert m["tickRate"] == 60
    assert len(m["weapons"]) >= 1
    assert len(m["maps"]) >= 1
    ids = [w["id"] for w in m["weapons"]]
    assert ids == sorted(ids), "weapon catalog must be sorted by id"
    assert len(ids) == len(set(ids)), "duplicate weapon ids"
    map_names = [x["name"] for x in m["maps"]]
    assert len(map_names) == len(set(map_names)), "duplicate map names"
    modules = [b["name"] for b in m["botModules"]]
    assert len(modules) == len(set(modules)), "duplicate bot module names"
    assert m["catalogHash"]
    assert m["simSignature"]
    print(f"[manifest] weapons={len(ids)} maps={len(map_names)} modules={modules} "
          f"obsDim={m['obsDim']} catalog={m['catalogHash']}")
    return m


def test_determinism(root: Path, manifest: dict) -> None:
    opp = _pick_opponent(manifest)
    weapons = [w["id"] for w in manifest["weapons"]]
    w0 = weapons[0]
    w1 = weapons[len(weapons) // 2]
    scenarios = [
        {
            "seed": 12345,
            "map": "basic.tmj",
            "mode": "1v1",
            "weapons": [w0, w1],
            "controllers": ["learner", _bot_ctrl(opp)],
            "maxTicks": 600,
        },
        {
            "seed": 998877,
            "map": "twins.tmj",
            "mode": "1v1",
            "weapons": [w1, w0],
            "controllers": ["learner", _bot_ctrl(opp)],
            "maxTicks": 600,
        },
    ]
    env_a = StickFightEnv(root, num_envs=2, threads=1, bot_params={"aimNoiseRadians": 0.0})
    env_b = StickFightEnv(root, num_envs=2, threads=2, bot_params={"aimNoiseRadians": 0.0})
    try:
        for idx, sc in enumerate(scenarios):
            env_a.reset(idx, sc)
            env_b.reset(idx, sc)
        assert np.array_equal(env_a.obs, env_b.obs)

        rng = np.random.default_rng(20261224)
        actions = rng.integers(0, 64, size=(160, 2), dtype=np.uint8)
        for step, act in enumerate(actions):
            ra = env_a.step(act)
            rb = env_b.step(act)
            assert np.array_equal(ra.obs, rb.obs), f"obs mismatch at step {step}"
            assert np.array_equal(ra.reward, rb.reward), f"reward mismatch at step {step}"
            assert np.array_equal(ra.done, rb.done), f"done mismatch at step {step}"
            assert np.array_equal(ra.outcome, rb.outcome)
            assert np.array_equal(ra.actions, rb.actions)
            assert np.array_equal(ra.hp, rb.hp)
            assert np.array_equal(ra.metrics, rb.metrics)
            assert np.isfinite(ra.obs).all()
            assert np.isfinite(ra.reward).all()
        print("[determinism] single-thread == multi-thread over 160 steps")
    finally:
        env_a.close()
        env_b.close()


def test_hybrid_driver_smoke(root: Path, manifest: dict) -> None:
    """bot_master 专用驱动：hybrid 中性动作确定性可运行，5 个动作均有效。"""
    assert HYBRID_ACTION_COUNT == 5, f"unexpected hybrid action count {HYBRID_ACTION_COUNT}"
    names = {b["name"] for b in manifest["botModules"]}
    if "bot_advance2" not in names:
        print("[hybrid] skipped (bot_advance2 module not built)")
        return
    weapons = [w["id"] for w in manifest["weapons"]]
    w = "katana" if "katana" in weapons else weapons[0]
    sc = {
        "seed": 24680,
        "map": "basic.tmj",
        "mode": "1v1",
        "weapons": [w, w],
        "maxTicks": 200,
    }
    bp = {"reactionTicks": 12, "aimNoiseRadians": 0.0, "decisionTicks": 6, "useSkills": 1}
    with StickFightEnv(root, num_envs=1, threads=1, learner_actor=0, bot_params=bp) as env_a, \
         StickFightEnv(root, num_envs=1, threads=1, learner_actor=0, bot_params=bp) as env_b:
        env_a.reset(0, dict(sc, controllers=["hybrid", "bot:bot_advance2"]))
        env_b.reset(0, dict(sc, controllers=["hybrid", "bot:bot_advance2"]))
        for step in range(20):
            r_a = env_a.step([HYBRID_NEUTRAL_ACTION])
            r_b = env_b.step([HYBRID_NEUTRAL_ACTION])
            assert np.array_equal(r_a.obs, r_b.obs), f"hybrid determinism mismatch step {step}"
            assert np.array_equal(r_a.actions, r_b.actions)
            assert np.isfinite(r_a.obs).all()
        for action_id in range(HYBRID_ACTION_COUNT):
            env_a.reset(0, dict(sc, controllers=["hybrid", "bot:bot_advance2"]))
            out = env_a.step([action_id])
            assert np.isfinite(out.obs).all()
        print(f"[hybrid] dedicated master driver deterministic over 20 ticks; "
              f"all {HYBRID_ACTION_COUNT} actions step ok")


def test_bc_and_reward_consistency(root: Path, manifest: dict) -> None:
    opp = _pick_opponent(manifest)
    weapons = [w["id"] for w in manifest["weapons"]]
    w = "katana" if "katana" in weapons else weapons[0]

    # 全 Bot 控制：采集行为克隆数据时 outActions 应包含教师模型真实按键。
    with StickFightEnv(root, num_envs=1, threads=1, bot_params={"aimNoiseRadians": 0.0}) as env:
        env.reset(
            0,
            seed=4242,
            map="basic.tmj",
            mode="1v1",
            weapons=[w, w],
            controllers=[_bot_ctrl(opp), _bot_ctrl(opp)],
            max_ticks=1200,
        )
        saw_action = False
        for _ in range(300):
            r = env.step([0])
            assert r.actions.shape == (1, 4)
            if r.actions.any():
                saw_action = True
            assert np.isfinite(r.obs).all()
            if r.done[0]:
                break
        assert saw_action, "scripted bot controllers produced no actions"
        print(f"[bc] teacher actions captured; episode_ticks={int(r.metrics[0, 9])} "
              f"outcome={OUTCOME_NAMES[int(r.outcome[0])]}")

    # 外部学习器 + 随机动作：检查奖励累计、终局粘滞与超时。
    with StickFightEnv(
        root,
        num_envs=1,
        threads=1,
        reward={"timeout": -0.5, "damageDealt": 0.01, "damageTakenPenalty": 0.01},
    ) as env:
        env.reset(
            0,
            seed=777,
            map="basic.tmj",
            mode="1v1",
            weapons=[w, w],
            controllers=["learner", _bot_ctrl(opp)],
            max_ticks=400,
        )
        rng = np.random.default_rng(7)
        total_reward = 0.0
        done = False
        for step in range(400):
            r = env.step(int(rng.integers(0, 64)))
            total_reward += float(r.reward[0])
            assert np.isfinite(r.obs).all() and np.isfinite(r.reward[0])
            if r.done[0]:
                done = True
                assert int(r.outcome[0]) in (1, 2, 3, 4)
                break
        assert done, "episode did not finish within max_ticks"
        assert abs(total_reward - float(r.metrics[0, 10])) < 1e-9
        assert int(r.metrics[0, 9]) <= 400
        outcome = int(r.outcome[0])
        if outcome == 4:
            assert int(r.truncated[0]) == 1
        # 终局后重复 Step 应保持终局状态且奖励为 0。
        obs_before = r.obs.copy()
        r2 = env.step([0])
        assert int(r2.done[0]) == 1 and float(r2.reward[0]) == 0.0
        assert np.array_equal(obs_before, r2.obs)
        print(f"[reward] steps={step + 1} outcome={OUTCOME_NAMES[outcome]} "
              f"ticks={int(r.metrics[0, 9])} return={total_reward:.4f}")

    # 超时路径。
    with StickFightEnv(root, num_envs=1, threads=1, reward={"timeout": -0.5}) as env:
        env.reset(
            0,
            seed=1,
            map="basic.tmj",
            mode="1v1",
            weapons=[w, w],
            controllers=["learner", "idle"],
            max_ticks=30,
        )
        for _ in range(30):
            r = env.step([0])
            if r.done[0]:
                break
        assert int(r.done[0]) == 1
        assert int(r.truncated[0]) == 1
        assert int(r.outcome[0]) == 4
        assert int(r.metrics[0, 9]) == 30
        assert abs(float(r.metrics[0, 10]) - (-0.5)) < 1e-9
        print("[timeout] ok")


def test_1v3(root: Path, manifest: dict) -> None:
    opp = _pick_opponent(manifest)
    weapons = [w["id"] for w in manifest["weapons"]]
    w = ["katana", "lightsaber", "hammer", "bow"]
    w = [x if x in weapons else weapons[i % len(weapons)] for i, x in enumerate(w)]

    # 学习者是 1v3 中的一名红方 Bot（actor 1），有 2 个 Bot 队友。
    with StickFightEnv(root, num_envs=1, threads=1, learner_actor=1) as env:
        env.reset(
            0,
            seed=555,
            map="basic.tmj",
            mode="1v3",
            weapons=w,
            controllers=[_bot_ctrl(opp), "learner", _bot_ctrl(opp), _bot_ctrl(opp)],
            max_ticks=200,
        )
        for _ in range(20):
            r = env.step([BUTTON_BITS["right"]])
        assert np.isfinite(r.obs).all()
        assert r.hp.shape == (1, 4)
        assert int(r.metrics[0, 1]) == 100
        print(f"[1v3] learner=actor1 teammate mode ok; hp={r.hp[0].tolist()}")

    # 学习者是 1v3 中单独一方的玩家槽位（actor 0）。
    with StickFightEnv(root, num_envs=1, threads=1, learner_actor=0) as env:
        env.reset(
            0,
            seed=556,
            map="basic.tmj",
            mode="1v3",
            weapons=[w[0], w[1], w[2], w[3]],
            controllers=["learner", _bot_ctrl(opp), _bot_ctrl(opp), _bot_ctrl(opp)],
            max_ticks=200,
        )
        for _ in range(20):
            r = env.step([0])
        assert np.isfinite(r.obs).all()
        print(f"[1v3] learner=actor0 solo mode ok; hp={r.hp[0].tolist()}")


def test_incremental_helpers(manifest: dict) -> None:
    fake = {
        "catalogHash": "other",
        "simSignature": manifest["simSignature"],
        "obsVersion": manifest["obsVersion"],
        "weapons": manifest["weapons"] + [{"id": "dummy_new_weapon"}],
        "maps": manifest["maps"] + [{"name": "dummy_new_map.tmj"}],
    }
    d = diff_catalog(manifest, fake)
    assert d["weapons_added"] == ["dummy_new_weapon"]
    assert d["maps_added"] == ["dummy_new_map.tmj"]
    assert d["catalog_changed"] and not d["sim_changed"] and not d["obs_changed"]
    print("[incremental] diff_catalog ok")


def bench(root: Path, manifest: dict, envs: int = 16, steps: int = 200) -> None:
    opp = _pick_opponent(manifest)
    with StickFightEnv(root, num_envs=envs, threads=min(envs, 12), action_repeat=1) as env:
        for i in range(envs):
            env.reset(
                i,
                seed=1000 + i,
                map=manifest["maps"][1 + (i % max(1, len(manifest["maps"]) - 1))]["name"],
                mode="1v1",
                controllers=["learner", _bot_ctrl(opp)],
                max_ticks=100000,
            )
        actions = np.zeros(envs, dtype=np.uint8)
        t0 = time.perf_counter()
        ticks = 0
        for _ in range(steps):
            r = env.step(actions)
            ticks += envs
            # 简单自动重置，保持所有环境都参与基准。
            done_idx = np.flatnonzero(r.done)
            for idx in done_idx:
                env.reset(
                    int(idx),
                    seed=1000 + ticks + int(idx),
                    map=manifest["maps"][1]["name"],
                    mode="1v1",
                    controllers=["learner", _bot_ctrl(opp)],
                    max_ticks=100000,
                )
        dt = time.perf_counter() - t0
        print(f"[bench] {envs} envs x {steps} steps = {ticks} env-ticks in {dt:.3f}s "
              f"=> {ticks / dt:,.0f} ticks/s")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--bench", action="store_true")
    args = parser.parse_args()
    root = project_root()
    manifest = test_manifest(root)
    test_determinism(root, manifest)
    test_hybrid_driver_smoke(root, manifest)
    test_bc_and_reward_consistency(root, manifest)
    test_1v3(root, manifest)
    test_incremental_helpers(manifest)
    if args.bench:
        bench(root, manifest)
    print("ALL SMOKE TESTS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
