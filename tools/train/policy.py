"""bot_master 混合策略模型与权重导出（D14）。

结构（默认）：
  input = frame_stack * obs_dim（最早帧 -> 最新帧拼接）
  MLP: Linear(input, 128) -> ReLU -> Linear(128, 128) -> ReLU
  高层动作头：5 类（1v1 校准后的距离/压近姿态 + 后撤规避，见 master_intent.h）
    中性动作 3 使用中性意图参数（rangeScale=1, engageBias=0, allowSkills=3, target=nearest）
  value : 1
动作解码与执行器共用 src/bot_master/master_intent.h / master_driver.h
（bot_advance2 对手仍使用冻结的 src/bot_advance2/adv2_core.h）。

权重二进制格式（bot_master.dll 仅读取该版本）：
  char[4] magic = "SFBM"
  uint32 version = 4
  uint32 obs_dim
  uint32 frame_stack
  uint32 hidden0
  uint32 hidden1
  uint32 decision_interval（每个高层动作保持的 tick 数，默认 4）
  uint32 num_tensors = 8
  随后按顺序 float32 小端：
    fc1.weight [h0, in], fc1.bias [h0],
    fc2.weight [h1, h0], fc2.bias [h1],
    action_head.weight [5, h1], action_head.bias [5],
    value_head.weight [1, h1], value_head.bias [1]
"""

from __future__ import annotations

import struct
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn

HYBRID_ACTION_COUNT = 5
HYBRID_NEUTRAL_ACTION = 3
WEIGHT_MAGIC = b"SFBM"
WEIGHT_VERSION = 4
NUM_WEIGHT_TENSORS = 8

# 与 src/bot_master/master_intent.h 的 kMasterActions 保持一致：
# (rangeScale, engageBias, allowSkills, evadeMode, targetMode)
HYBRID_ACTION_SPECS = (
    (0.70, 0.60, 3, 0, 0),  # 0 贴近压制
    (0.70, 0.00, 3, 0, 0),  # 1 稳定贴近
    (1.00, 0.60, 3, 0, 0),  # 2 标准距离 + 强压近
    (1.00, 0.00, 3, 0, 0),  # 3 中性（原 adv2）
    (1.00, 0.00, 3, 1, 0),  # 4 后撤/规避 + 全部技能
)


def decode_action(action_id: int) -> tuple[float, float, int, int, int]:
    aid = int(action_id)
    if aid < 0 or aid >= HYBRID_ACTION_COUNT:
        aid = HYBRID_NEUTRAL_ACTION
    return HYBRID_ACTION_SPECS[aid]


class HybridPolicy(nn.Module):
    def __init__(
        self,
        obs_dim: int,
        frame_stack: int = 4,
        hidden=(128, 128),
        action_count: int = HYBRID_ACTION_COUNT,
    ) -> None:
        super().__init__()
        self.obs_dim = int(obs_dim)
        self.frame_stack = int(frame_stack)
        self.hidden = (int(hidden[0]), int(hidden[1]))
        self.action_count = int(action_count)
        input_dim = self.obs_dim * self.frame_stack
        self.fc1 = nn.Linear(input_dim, self.hidden[0])
        self.fc2 = nn.Linear(self.hidden[0], self.hidden[1])
        self.action_head = nn.Linear(self.hidden[1], self.action_count)
        self.value_head = nn.Linear(self.hidden[1], 1)
        self._init_neutral_bias()

    def _init_neutral_bias(self) -> None:
        # 初始策略偏向中性动作（等价原 adv2），保留探索概率，便于从 adv2 水平起步。
        with torch.no_grad():
            self.action_head.bias.zero_()
            if HYBRID_NEUTRAL_ACTION < self.action_count:
                self.action_head.bias[HYBRID_NEUTRAL_ACTION] = 1.0
            self.action_head.weight.mul_(0.1)

    def forward(self, x: torch.Tensor):
        h = torch.relu(self.fc1(x))
        h = torch.relu(self.fc2(h))
        return self.action_head(h), self.value_head(h).squeeze(-1)


def flatten_frames(stack: np.ndarray) -> np.ndarray:
    """[..., frame_stack, obs_dim] -> [..., frame_stack*obs_dim]（最早帧在前）。"""
    lead = stack.shape[:-2]
    return stack.reshape(*lead, stack.shape[-2] * stack.shape[-1])


def init_frame_stack(obs: np.ndarray, frame_stack: int) -> np.ndarray:
    """[N, obs_dim] -> [N, frame_stack, obs_dim]，初始帧重复当前观测。"""
    return np.repeat(obs[:, None, :], frame_stack, axis=1)


def push_frame(stack: np.ndarray, obs: np.ndarray, indices: np.ndarray | None = None) -> None:
    """原地把新观测追加到帧堆叠末尾（左移）。indices 可只更新部分环境行。"""
    if indices is None:
        stack[:, :-1, :] = stack[:, 1:, :]
        stack[:, -1, :] = obs
    else:
        for idx in indices:
            i = int(idx)
            stack[i, :-1, :] = stack[i, 1:, :]
            stack[i, -1, :] = obs[i]


def reset_frame_stack_row(stack: np.ndarray, idx: int, obs_row: np.ndarray) -> None:
    stack[idx, :, :] = obs_row[None, :]


def load_policy_binary(path: str | Path) -> HybridPolicy:
    """读取版本 4 的 5 动作权重文件。"""
    path = Path(path)
    with path.open("rb") as f:
        magic = f.read(4)
        if magic != WEIGHT_MAGIC:
            raise ValueError("bad weight magic")
        hdr = struct.unpack("<7I", f.read(28))
        version, obs_dim, frame_stack, h0, h1, _decision_interval, num_tensors = hdr
        if version != WEIGHT_VERSION:
            raise ValueError(f"unsupported weight version: {version} (expected {WEIGHT_VERSION})")
        if num_tensors != NUM_WEIGHT_TENSORS:
            raise ValueError(f"unsupported weight file: version={version} num_tensors={num_tensors}")
        policy = HybridPolicy(
            obs_dim, frame_stack=frame_stack, hidden=(h0, h1),
            action_count=HYBRID_ACTION_COUNT,
        )
        action_count = HYBRID_ACTION_COUNT
        in_dim = obs_dim * frame_stack
        shapes = [
            (h0, in_dim), (h0,),
            (h1, h0), (h1,),
            (action_count, h1), (action_count,),
            (1, h1), (1,),
        ]
        names = [
            "fc1.weight", "fc1.bias", "fc2.weight", "fc2.bias",
            "action_head.weight", "action_head.bias", "value_head.weight", "value_head.bias",
        ]
        state = {}
        for name, shape in zip(names, shapes):
            count = int(np.prod(shape))
            raw = f.read(count * 4)
            if len(raw) != count * 4:
                raise ValueError(f"truncated weight file at tensor {name}")
            arr = np.frombuffer(raw, dtype="<f4").astype(np.float32).reshape(shape)
            state[name] = torch.from_numpy(arr.copy())
        policy.load_state_dict(state)
        policy.eval()
        return policy


def load_reference_policy(path: str | Path) -> HybridPolicy:
    """加载配对评估/参考策略：版本 4 权重 .bin 或 5 动作训练 checkpoint .pt。"""
    path = Path(path)
    if path.suffix.lower() == ".bin":
        return load_policy_binary(path)
    if path.suffix.lower() != ".pt":
        raise ValueError(f"unsupported reference file: {path}")
    ckpt = torch.load(path, map_location="cpu", weights_only=False)
    state = ckpt.get("model_state", ckpt) if isinstance(ckpt, dict) else ckpt
    if not isinstance(state, dict) or "action_head.weight" not in state:
        raise ValueError(f"reference checkpoint has no model_state/action_head: {path}")
    action_n = int(state["action_head.weight"].shape[0])
    hidden = (int(state["fc1.weight"].shape[0]), int(state["fc2.weight"].shape[0]))
    frame_stack = int(ckpt.get("frame_stack", 4)) if isinstance(ckpt, dict) else 4
    if isinstance(ckpt, dict) and "obs_dim" in ckpt:
        obs_dim = int(ckpt["obs_dim"])
    else:
        obs_dim = int(state["fc1.weight"].shape[1]) // frame_stack
    if action_n != HYBRID_ACTION_COUNT:
        raise ValueError(
            f"unsupported reference checkpoint action count {action_n} "
            f"(expected {HYBRID_ACTION_COUNT})"
        )
    policy = HybridPolicy(obs_dim, frame_stack=frame_stack, hidden=hidden,
                          action_count=HYBRID_ACTION_COUNT)
    policy.load_state_dict(state)
    policy.eval()
    return policy


def save_policy_binary(policy: HybridPolicy, path: str | Path, decision_interval: int = 4) -> None:
    """原子写出 bot_master.dll 可读取的 float32 权重文件（版本 4）。"""
    if policy.action_count != HYBRID_ACTION_COUNT:
        raise ValueError(f"bot_master only supports {HYBRID_ACTION_COUNT} actions")
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    state = policy.state_dict()
    arrays = [
        state["fc1.weight"],
        state["fc1.bias"],
        state["fc2.weight"],
        state["fc2.bias"],
        state["action_head.weight"],
        state["action_head.bias"],
        state["value_head.weight"],
        state["value_head.bias"],
    ]
    assert len(arrays) == NUM_WEIGHT_TENSORS
    with tmp.open("wb") as f:
        f.write(WEIGHT_MAGIC)
        f.write(
            struct.pack(
                "<7I",
                WEIGHT_VERSION,
                policy.obs_dim,
                policy.frame_stack,
                policy.hidden[0],
                policy.hidden[1],
                int(decision_interval),
                len(arrays),
            )
        )
        for tensor in arrays:
            arr = tensor.detach().cpu().to(torch.float32).contiguous().numpy()
            f.write(np.asarray(arr, dtype="<f4").tobytes())
        f.flush()
    tmp.replace(path)
