"""StickFight 无头训练环境 Python 桥接（ctypes）。

用法示例：
    from stickfight_env import StickFightEnv

    env = StickFightEnv(num_envs=8, threads=8, learner_actor=0,
                        bot_params={"reactionTicks": 12, "aimNoiseRadians": 0.0})
    env.reset(0, seed=123, map="basic.tmj", mode="1v1",
              weapons=["katana", "katana"], controllers=["learner", "bot:bot_advance2"])
    result = env.step([0])  # 按键字节 0..63
    env.close()

注意：StepResult 中的 numpy 视图指向环境内部复用缓冲区，下一次 step/reset 会覆盖；
如需保留请 .copy()。
"""

from __future__ import annotations

import ctypes
import json
import os
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Iterable, Sequence

import numpy as np

SF_ENV_NUM_ACTORS = 4
SF_ENV_NUM_ACTIONS = 64
SF_ENV_METRIC_COUNT = 12

METRIC_INDEX = {
    "learner_hp": 0,
    "learner_max_hp": 1,
    "damage_dealt": 2,
    "damage_taken": 3,
    "env_damage": 4,
    "friendly_damage": 5,
    "hits": 6,
    "small_casts": 7,
    "ult_casts": 8,
    "episode_ticks": 9,
    "episode_return": 10,
    "learner_dead": 11,
}

OUTCOME_NAMES = {
    0: "ongoing",
    1: "win",
    2: "loss",
    3: "draw",
    4: "timeout",
}

BUTTON_BITS = {
    "left": 1 << 0,
    "right": 1 << 1,
    "up": 1 << 2,
    "down": 1 << 3,
    "dash": 1 << 4,
    "ult": 1 << 5,
}


def project_root() -> Path:
    """仓库根目录：tools/train/stickfight_env.py 上溯两级。"""
    return Path(__file__).resolve().parents[2]


def find_library(root: Path | str | None = None) -> Path:
    override = os.environ.get("STICKFIGHT_ENV_DLL")
    if override:
        p = Path(override)
        if p.is_file():
            return p
        raise FileNotFoundError(f"STICKFIGHT_ENV_DLL does not exist: {p}")
    base = Path(root) if root is not None else project_root()
    candidates = [
        base / "build" / "bin" / "Release" / "train" / "stickfight_env.dll",
        base / "build" / "bin" / "Debug" / "train" / "stickfight_env.dll",
        base / "build" / "bin" / "Release" / "train" / "stickfight_env.so",
        base / "build" / "bin" / "Debug" / "train" / "stickfight_env.so",
        base / "build" / "bin" / "Release" / "train" / "libstickfight_env.so",
        base / "build" / "bin" / "Debug" / "train" / "libstickfight_env.so",
    ]
    for c in candidates:
        if c.is_file():
            return c
    raise FileNotFoundError(
        "stickfight_env library not found; build target stickfight_train_env first "
        f"(looked under {base / 'build' / 'bin'}) or set STICKFIGHT_ENV_DLL"
    )


_LIB: ctypes.CDLL | None = None


def _load_library(root: Path | str | None = None) -> ctypes.CDLL:
    global _LIB
    if _LIB is not None:
        return _LIB
    path = find_library(root)
    lib = ctypes.CDLL(str(path))
    lib.SfTrainEnvApiVersion.argtypes = []
    lib.SfTrainEnvApiVersion.restype = ctypes.c_uint32
    lib.SfTrainEnvManifestJson.argtypes = [ctypes.c_char_p]
    lib.SfTrainEnvManifestJson.restype = ctypes.c_void_p
    lib.SfTrainEnvFreeString.argtypes = [ctypes.c_void_p]
    lib.SfTrainEnvFreeString.restype = None
    lib.SfTrainEnvCreate.argtypes = [ctypes.c_char_p]
    lib.SfTrainEnvCreate.restype = ctypes.c_void_p
    lib.SfTrainEnvDestroy.argtypes = [ctypes.c_void_p]
    lib.SfTrainEnvDestroy.restype = None
    lib.SfTrainEnvNumEnvs.argtypes = [ctypes.c_void_p]
    lib.SfTrainEnvNumEnvs.restype = ctypes.c_int32
    lib.SfTrainEnvObsDim.argtypes = [ctypes.c_void_p]
    lib.SfTrainEnvObsDim.restype = ctypes.c_int32
    lib.SfTrainEnvLastError.argtypes = [ctypes.c_void_p]
    lib.SfTrainEnvLastError.restype = ctypes.c_char_p
    lib.SfTrainEnvReset.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int32,
        ctypes.c_char_p,
        ctypes.c_void_p,
    ]
    lib.SfTrainEnvReset.restype = ctypes.c_int32
    lib.SfTrainEnvStep.argtypes = [
        ctypes.c_void_p,  # handle
        ctypes.c_void_p,  # actions
        ctypes.c_void_p,  # outObs
        ctypes.c_void_p,  # outReward
        ctypes.c_void_p,  # outDone
        ctypes.c_void_p,  # outTruncated
        ctypes.c_void_p,  # outOutcome
        ctypes.c_void_p,  # outActions
        ctypes.c_void_p,  # outHp
        ctypes.c_void_p,  # outMetrics
    ]
    lib.SfTrainEnvStep.restype = ctypes.c_int32
    _LIB = lib
    return lib


def _decode_error(lib: ctypes.CDLL, handle: int | None) -> str:
    ptr = lib.SfTrainEnvLastError(ctypes.c_void_p(handle) if handle else None)
    return ptr.decode("utf-8", errors="replace") if ptr else "unknown error"


def discover(
    root: Path | str | None = None,
    bot_dirs: Sequence[Path | str] | None = None,
    tuning_path: str | None = None,
) -> dict[str, Any]:
    """读取当前 catalog / 特征维度 / 已加载 Bot 模块的 manifest。"""
    base = Path(root) if root is not None else project_root()
    lib = _load_library(base)
    request: dict[str, Any] = {"root": str(base)}
    if bot_dirs is not None:
        request["botDirs"] = [str(Path(p)) for p in bot_dirs]
    if tuning_path is not None:
        request["tuningPath"] = tuning_path
    ptr = lib.SfTrainEnvManifestJson(json.dumps(request).encode("utf-8"))
    if not ptr:
        raise RuntimeError(f"manifest failed: {_decode_error(lib, None)}")
    try:
        raw = ctypes.string_at(ptr).decode("utf-8")
    finally:
        lib.SfTrainEnvFreeString(ctypes.c_void_p(ptr))
    return json.loads(raw)


def diff_catalog(old_manifest: dict[str, Any], new_manifest: dict[str, Any]) -> dict[str, Any]:
    """增量训练辅助：比较两份 manifest 中新增/移除的武器与地图。"""
    old_w = {w["id"] for w in old_manifest.get("weapons", [])}
    new_w = {w["id"] for w in new_manifest.get("weapons", [])}
    old_m = {m["name"] for m in old_manifest.get("maps", [])}
    new_m = {m["name"] for m in new_manifest.get("maps", [])}
    return {
        "weapons_added": sorted(new_w - old_w),
        "weapons_removed": sorted(old_w - new_w),
        "maps_added": sorted(new_m - old_m),
        "maps_removed": sorted(old_m - new_m),
        "catalog_changed": old_manifest.get("catalogHash") != new_manifest.get("catalogHash"),
        "sim_changed": old_manifest.get("simSignature") != new_manifest.get("simSignature"),
        "obs_changed": old_manifest.get("obsVersion") != new_manifest.get("obsVersion"),
    }


@dataclass
class StepResult:
    obs: np.ndarray          # [num_envs, obs_dim] float32（内部视图）
    reward: np.ndarray       # [num_envs] float64（内部视图）
    done: np.ndarray         # [num_envs] uint8（内部视图，终局后保持 1）
    truncated: np.ndarray    # [num_envs] uint8（内部视图）
    outcome: np.ndarray      # [num_envs] int8（0 ongoing / 1 win / 2 loss / 3 draw / 4 timeout）
    metrics: np.ndarray      # [num_envs, 12] float64（内部视图）
    actions: np.ndarray      # [num_envs, 4] uint8，各角色本 tick 实际按键（便于行为克隆）
    hp: np.ndarray           # [num_envs, 4] int32

    def done_indices(self) -> np.ndarray:
        return np.flatnonzero(self.done)


class StickFightEnv:
    """矢量化的 StickFight 无头训练环境。"""

    def __init__(
        self,
        root: Path | str | None = None,
        *,
        num_envs: int = 1,
        threads: int = 0,
        learner_actor: int = 0,
        action_repeat: int = 1,
        max_ticks: int = 2700,
        bot_dirs: Sequence[Path | str] | None = None,
        bot_params: dict[str, Any] | None = None,
        reward: dict[str, float] | None = None,
        default_opponent: str = "default_bot",
        tuning_path: str | None = None,
        load_manifest: bool = True,
    ) -> None:
        self.root = Path(root) if root is not None else project_root()
        self._lib = _load_library(self.root)
        self.num_envs = int(num_envs)
        self.learner_actor = int(learner_actor)
        self.action_repeat = int(action_repeat)
        self.max_ticks = int(max_ticks)
        self.bot_dirs = None if bot_dirs is None else [str(Path(p)) for p in bot_dirs]
        self.tuning_path = tuning_path

        config: dict[str, Any] = {
            "root": str(self.root),
            "numEnvs": self.num_envs,
            "threads": int(threads),
            "learnerActor": self.learner_actor,
            "actionRepeat": self.action_repeat,
            "maxTicks": self.max_ticks,
            "defaultOpponent": default_opponent,
        }
        if self.bot_dirs is not None:
            config["botDirs"] = self.bot_dirs
        if bot_params is not None:
            config["botParams"] = bot_params
        if reward is not None:
            config["reward"] = reward
        if tuning_path is not None:
            config["tuningPath"] = tuning_path

        self.handle = self._lib.SfTrainEnvCreate(json.dumps(config).encode("utf-8"))
        if not self.handle:
            raise RuntimeError(f"env create failed: {_decode_error(self._lib, None)}")

        self.api_version = int(self._lib.SfTrainEnvApiVersion())
        self.obs_dim = int(self._lib.SfTrainEnvObsDim(self.handle))
        self.manifest = (
            discover(self.root, self.bot_dirs, self.tuning_path) if load_manifest else None
        )

        n = self.num_envs
        self.obs = np.zeros((n, self.obs_dim), dtype=np.float32)
        self.reward = np.zeros(n, dtype=np.float64)
        self.done = np.zeros(n, dtype=np.uint8)
        self.truncated = np.zeros(n, dtype=np.uint8)
        self.outcome = np.zeros(n, dtype=np.int8)
        self.actions = np.zeros((n, SF_ENV_NUM_ACTORS), dtype=np.uint8)
        self.hp = np.zeros((n, SF_ENV_NUM_ACTORS), dtype=np.int32)
        self.metrics = np.zeros((n, SF_ENV_METRIC_COUNT), dtype=np.float64)
        self._action_buf = np.zeros(n, dtype=np.uint8)
        self._initialized = np.zeros(n, dtype=bool)
        self.scenarios: list[dict[str, Any] | None] = [None] * n

    # --- 生命周期 ---------------------------------------------------------
    def close(self) -> None:
        if getattr(self, "handle", None):
            self._lib.SfTrainEnvDestroy(self.handle)
            self.handle = None

    def __del__(self) -> None:
        try:
            self.close()
        except Exception:
            pass

    def __enter__(self) -> "StickFightEnv":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    # --- Reset / Step -----------------------------------------------------
    def reset(
        self,
        env_index: int = 0,
        scenario: dict[str, Any] | None = None,
        *,
        seed: int | None = None,
        map: str | None = None,
        mode: str | None = None,
        weapons: Sequence[str] | None = None,
        controllers: Sequence[str] | None = None,
        opponent: str | None = None,
        shuffle_seed: int | None = None,
        max_ticks: int | None = None,
        action_repeat: int | None = None,
    ) -> np.ndarray:
        if env_index < 0 or env_index >= self.num_envs:
            raise IndexError(f"env_index out of range: {env_index}")
        sc: dict[str, Any] = {} if scenario is None else dict(scenario)
        if seed is not None:
            sc["seed"] = int(seed)
        if map is not None:
            sc["map"] = str(map)
        if mode is not None:
            sc["mode"] = str(mode)
        if weapons is not None:
            sc["weapons"] = list(weapons)
        if controllers is not None:
            sc["controllers"] = list(controllers)
        if opponent is not None:
            sc["opponent"] = str(opponent)
        if shuffle_seed is not None:
            sc["shuffleSeed"] = int(shuffle_seed)
        if max_ticks is not None:
            sc["maxTicks"] = int(max_ticks)
        if action_repeat is not None:
            sc["actionRepeat"] = int(action_repeat)

        obs_row_ptr = self.obs[env_index].ctypes.data_as(ctypes.c_void_p)
        rc = self._lib.SfTrainEnvReset(
            self.handle,
            int(env_index),
            json.dumps(sc).encode("utf-8"),
            obs_row_ptr,
        )
        if rc != 0:
            raise RuntimeError(
                f"reset failed (env {env_index}, rc={rc}): {_decode_error(self._lib, self.handle)}"
            )
        self._initialized[env_index] = True
        self.reward[env_index] = 0.0
        self.done[env_index] = 0
        self.truncated[env_index] = 0
        self.outcome[env_index] = 0
        self.metrics[env_index].fill(0.0)
        self.actions[env_index].fill(0)
        self.hp[env_index] = 0
        self.scenarios[env_index] = sc
        return self.obs[env_index]

    def reset_many(
        self,
        scenarios: Sequence[dict[str, Any]],
        env_indices: Iterable[int] | None = None,
    ) -> None:
        indices = list(range(self.num_envs)) if env_indices is None else list(env_indices)
        if len(indices) != len(scenarios):
            raise ValueError("env_indices and scenarios length mismatch")
        for idx, sc in zip(indices, scenarios):
            self.reset(int(idx), sc)

    def step(self, actions: Any = None) -> StepResult:
        if actions is None:
            act_ptr = None
        else:
            arr = np.asarray(actions, dtype=np.uint8)
            if arr.ndim == 0:
                arr = np.full(self.num_envs, int(arr), dtype=np.uint8)
            if arr.shape != (self.num_envs,):
                raise ValueError(f"actions shape must be ({self.num_envs},), got {arr.shape}")
            if arr.size > 0 and int(arr.max()) > 63:
                raise ValueError("action byte must be in [0, 63] (sf::BTN_* bitmask)")
            np.copyto(self._action_buf, arr)
            act_ptr = self._action_buf.ctypes.data_as(ctypes.c_void_p)

        rc = self._lib.SfTrainEnvStep(
            self.handle,
            act_ptr,
            self.obs.ctypes.data_as(ctypes.c_void_p),
            self.reward.ctypes.data_as(ctypes.c_void_p),
            self.done.ctypes.data_as(ctypes.c_void_p),
            self.truncated.ctypes.data_as(ctypes.c_void_p),
            self.outcome.ctypes.data_as(ctypes.c_void_p),
            self.actions.ctypes.data_as(ctypes.c_void_p),
            self.hp.ctypes.data_as(ctypes.c_void_p),
            self.metrics.ctypes.data_as(ctypes.c_void_p),
        )
        if rc != 0:
            raise RuntimeError(
                f"step failed (rc={rc}): {_decode_error(self._lib, self.handle)}"
            )
        return StepResult(
            obs=self.obs,
            reward=self.reward,
            done=self.done,
            truncated=self.truncated,
            outcome=self.outcome,
            metrics=self.metrics,
            actions=self.actions,
            hp=self.hp,
        )

    # --- 便捷读取 ---------------------------------------------------------
    @property
    def weapon_ids(self) -> list[str]:
        if self.manifest is None:
            return []
        return [w["id"] for w in self.manifest["weapons"]]

    @property
    def map_names(self) -> list[str]:
        if self.manifest is None:
            return []
        return [m["name"] for m in self.manifest["maps"]]

    @property
    def bot_modules(self) -> list[str]:
        if self.manifest is None:
            return []
        return [b["name"] for b in self.manifest["botModules"]]


def _self_test() -> None:
    root = project_root()
    manifest = discover(root)
    print("root:", manifest["root"])
    print("simSignature:", manifest["simSignature"])
    print("obsDim:", manifest["obsDim"], "catalogHash:", manifest["catalogHash"])
    print("weapons:", len(manifest["weapons"]), "maps:", len(manifest["maps"]))
    print("botModules:", [b["name"] for b in manifest["botModules"]])

    opponent = "bot_advance2"
    modules = {b["name"] for b in manifest["botModules"]}
    if opponent not in modules:
        opponent = "default_bot" if "default_bot" in modules else "idle"
    with StickFightEnv(root, num_envs=2, threads=2, learner_actor=0, action_repeat=1) as env:
        for i in range(2):
            env.reset(
                i,
                seed=100 + i,
                map="basic.tmj",
                mode="1v1",
                weapons=["katana", "katana"],
                controllers=["learner", f"bot:{opponent}" if opponent != "idle" else "idle"],
            )
        for _ in range(30):
            result = env.step([0, BUTTON_BITS["right"]])
        print("step ok; obs finite:", bool(np.isfinite(result.obs).all()),
              "hp:", result.hp.tolist(), "metrics[0]:", result.metrics[0].tolist())


if __name__ == "__main__":
    _self_test()
