"""bot_master 混合策略模型与权重导出（D14）。

结构（默认）：
  input = frame_stack * obs_dim（最早帧 -> 最新帧拼接）
  MLP: Linear(input, 128) -> ReLU -> Linear(128, 128) -> ReLU
  高层动作头：9 类（3 档期望距离 × 3 档压近倾向，技能始终允许）
    id = range*3 + engage（0..8，中性动作 4 = 原 adv2）
  value : 1
动作解码与执行器共用 src/bot_advance2/adv2_intent.h。

权重二进制格式（bot_master.dll 读取）：
  char[4] magic = "SFBM"
  uint32 version = 2
  uint32 obs_dim
  uint32 frame_stack
  uint32 hidden0
  uint32 hidden1
  uint32 decision_interval（每个高层动作保持的 tick 数，默认 4）
  uint32 num_tensors = 8
  随后按顺序 float32 小端：
    fc1.weight [h0, in], fc1.bias [h0],
    fc2.weight [h1, h0], fc2.bias [h1],
    action_head.weight [9, h1], action_head.bias [9],
    value_head.weight [1, h1], value_head.bias [1]
"""

from __future__ import annotations

import struct
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn

HYBRID_RANGE_COUNT = 3
HYBRID_ENGAGE_COUNT = 3
HYBRID_ACTION_COUNT = 9
HYBRID_NEUTRAL_ACTION = 4
WEIGHT_MAGIC = b"SFBM"
WEIGHT_VERSION = 2
NUM_WEIGHT_TENSORS = 8


def encode_action(range_idx: int, engage_idx: int) -> int:
    return range_idx * HYBRID_ENGAGE_COUNT + engage_idx


def decode_action(action_id: int) -> tuple[int, int]:
    aid = int(action_id)
    if aid < 0 or aid >= HYBRID_ACTION_COUNT:
        aid = HYBRID_NEUTRAL_ACTION
    return aid // HYBRID_ENGAGE_COUNT, aid % HYBRID_ENGAGE_COUNT


class HybridPolicy(nn.Module):
    def __init__(self, obs_dim: int, frame_stack: int = 4, hidden=(128, 128)) -> None:
        super().__init__()
        self.obs_dim = int(obs_dim)
        self.frame_stack = int(frame_stack)
        self.hidden = (int(hidden[0]), int(hidden[1]))
        input_dim = self.obs_dim * self.frame_stack
        self.fc1 = nn.Linear(input_dim, self.hidden[0])
        self.fc2 = nn.Linear(self.hidden[0], self.hidden[1])
        self.action_head = nn.Linear(self.hidden[1], HYBRID_ACTION_COUNT)
        self.value_head = nn.Linear(self.hidden[1], 1)
        self._init_neutral_bias()

    def _init_neutral_bias(self) -> None:
        # 初始策略偏向中性动作（等价原 adv2），保留探索概率，便于从 adv2 水平起步。
        with torch.no_grad():
            self.action_head.bias.zero_()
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
    """读取 save_policy_binary 写出的权重（用于评估/校验）。"""
    path = Path(path)
    with path.open("rb") as f:
        magic = f.read(4)
        if magic != WEIGHT_MAGIC:
            raise ValueError("bad weight magic")
        hdr = struct.unpack("<7I", f.read(28))
        version, obs_dim, frame_stack, h0, h1, _decision_interval, num_tensors = hdr
        if version != WEIGHT_VERSION or num_tensors != NUM_WEIGHT_TENSORS:
            raise ValueError(f"unsupported weight file: version={version} num_tensors={num_tensors}")
        policy = HybridPolicy(obs_dim, frame_stack=frame_stack, hidden=(h0, h1))
        in_dim = obs_dim * frame_stack
        shapes = [
            (h0, in_dim), (h0,),
            (h1, h0), (h1,),
            (HYBRID_ACTION_COUNT, h1), (HYBRID_ACTION_COUNT,),
            (1, h1), (1,),
        ]
        names = [
            "fc1.weight", "fc1.bias", "fc2.weight", "fc2.bias",
            "action_head.weight", "action_head.bias", "value_head.weight", "value_head.bias",
        ]
        state = {}
        for name, shape in zip(names, shapes):
            count = int(np.prod(shape))
            arr = np.frombuffer(f.read(count * 4), dtype="<f4").astype(np.float32).reshape(shape)
            state[name] = torch.from_numpy(arr.copy())
        policy.load_state_dict(state)
        policy.eval()
        return policy


def save_policy_binary(policy: HybridPolicy, path: str | Path, decision_interval: int = 4) -> None:
    """原子写出 bot_master.dll 可读取的 float32 权重文件。"""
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
