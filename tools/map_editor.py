"""StickFight 地图编辑器（D10 Tiled .tmj 地图）。

独立 Tkinter 工具，用于编辑最大 40×22、32px 格子的 Tiled JSON 地图
（地图尺寸可设为 1..40 × 1..22 格）：
  - 加载/保存与游戏运行时一致的 .tmj（数组格式 tile layer + objectgroup）。
  - 可设置地图宽高（工具栏“地图尺寸…”），
    缩小/放大时保持左下角对齐（底边与左边不变）。
  - 绘制实心块（solid）/单向平台（one_way）瓦片，支持拖动连续绘制与橡皮擦。
  - 放置/选择/拖动/删除 spawn1..4、弹簧板（spring）、尖刺（spike）、
    滑冰地形（ice）、蜂蜜粘连地形（honey）、加速通道（accel）、
    虫洞对（wormhole）、移动平台（moving_platform）、旋转板（rotating_board），并编辑其属性。
  - 特殊地形、移动平台与旋转板支持上/下/左/右四向朝向（属性面板用下拉框选择，
    兼容旧 horizontal/vertical 地图）；旋转板朝向由初始角度体现并显示在列表/画布箭头中。
    虫洞自动成对（两端同 pair id，删除时成对删除）。
  - 旋转板可设置轴心绝对坐标、初始角度、角速度与顺时针/逆时针方向，
    画布会画出旋转后的板身、正面高亮与朝向箭头、轴心与转向标记；角色不可穿过，武器技能按单向平台。
    “自身轴心（板中心）”按钮可一键把轴心放回板中心。
  - 放置任意地形/对象后自动切回“选择”模式；出生点按真实火柴人站立尺寸绘制。
  - 视图：Shift+滚轮按档位缩放（有上下限）、滚轮竖直平移、横向滚轮水平平移、中键拖拽平移，
    工具栏“适应”按钮适配窗口；鼠标靠近格线交点时高亮点，并在底部状态栏右侧显示像素坐标。
  - 对象可复制（选中后点“复制”或 Ctrl+D）：特殊地形、移动平台与旋转板均可复制，保留自身属性；
    虫洞按对复制并换新 pair id。**不复制对象绑定**：特殊地形副本放到就近的未绑定位置，
    复制移动平台或旋转板时不会连同绑定在它上面的特殊地形一起复制。出生点不参与复制。
  - 弹簧板/尖刺/滑冰/蜂蜜/加速通道/虫洞可贴在移动平台或旋转板任意一边（6px 内）并随平台平移/随板旋转；
    设计器用对象列表标签、画布连线和属性面板标明绑定的平台或旋转板。
  - 撤销/重做（Ctrl+Z / Ctrl+Y）、保存（Ctrl+S）、打开（Ctrl+O）、新建（Ctrl+N）。

用法：
  python tools/map_editor.py [map.tmj]

工具只用于地图编辑，不参与游戏运行时；保存结果由 src/sim/map.cpp 的
LoadMapTiled() 加载（格式说明见 docs/地图制作流程.md）。
"""

from __future__ import annotations

import copy
import ctypes
import json
import math
import subprocess
import sys
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

# 与模拟层 src/sim/types.h 保持一致：当前尺寸可设置，下面的宽高是允许的最大值。
MAP_MAX_W = 40
MAP_MAX_H = 22
MAP_MIN_W = 1
MAP_MIN_H = 1
TILE_SIZE = 32
# 兼容旧引用：最大尺寸常量。
MAP_W = MAP_MAX_W
MAP_H = MAP_MAX_H
MAX_MAP_PIXEL_W = MAP_MAX_W * TILE_SIZE
MAX_MAP_PIXEL_H = MAP_MAX_H * TILE_SIZE

MAX_MAP_ENTITIES = 32
MAX_UNDO = 100
DRAG_SNAP = 4  # 拖动对象时吸附到的像素网格

DEFAULT_SPRING_POWER = 620.0
DEFAULT_SPRING_H = 10.0
DEFAULT_SPIKE_DAMAGE = 5
DEFAULT_SPIKE_H = 10.0
DEFAULT_PLATFORM_W = 3.0 * TILE_SIZE
DEFAULT_PLATFORM_H = 14.0
DEFAULT_PLATFORM_SPEED = 60.0
DEFAULT_ROTATING_BOARD_W = 3.0 * TILE_SIZE
DEFAULT_ROTATING_BOARD_H = 14.0
DEFAULT_ROTATING_BOARD_SPEED = 60.0
DEFAULT_ACCEL_LANE_LENGTH = 3.0 * TILE_SIZE
DEFAULT_ACCEL_LANE_THICKNESS = 16.0
DEFAULT_ACCEL_POWER = 5200.0
DEFAULT_ACCEL_MAX_SPEED = 520.0
DEFAULT_SPECIAL_THICKNESS = 10.0
DEFAULT_WORMHOLE_W = TILE_SIZE
DEFAULT_WORMHOLE_H = 16.0
ATTACH_TOLERANCE = 6.0

# 与 src/sim/types.h 默认 Tuning / ACTOR_HALF_* 一致，用于在出生点按真实火柴
# 人尺寸绘制站立剪影（仅编辑器预览，不参与保存）。
STICKMAN_ACTOR_HALF_W = 15.0
STICKMAN_LEG_LEN = 31.0
STICKMAN_HIP_HEIGHT_RATIO = 0.85
STICKMAN_TORSO_LEN = 22.0
STICKMAN_HEAD_RADIUS = 8.0
STICKMAN_FOOT_SPREAD = 12.84
STICKMAN_ARM_LEN = 24.0
STICKMAN_TOTAL_HEIGHT = (
    STICKMAN_LEG_LEN * STICKMAN_HIP_HEIGHT_RATIO
    + STICKMAN_TORSO_LEN
    + STICKMAN_HEAD_RADIUS * 0.82
    + STICKMAN_HEAD_RADIUS
)

# 画布缩放档位（逻辑像素/格，对应 25%~300%）；滚轮按档位切换，避免连续重绘。
ZOOM_LEVELS = (8, 12, 16, 20, 24, 32, 40, 48, 64, 80, 96)
DEFAULT_CELL = 24  # 默认 75% -> 24 逻辑像素/格
ZOOM_MIN = ZOOM_LEVELS[0]
ZOOM_MAX = ZOOM_LEVELS[-1]
PAN_STEP_LOGICAL_PX = 72.0
HOVER_SNAP_LOGICAL_PX = 11.0

DEFAULT_SOLID_GID = 1
DEFAULT_ONEWAY_GID = 2

# Tiled 图层/对象命名规则（与 src/sim/map.cpp 的 CompactKey 等一致）。
ONE_WAY_LAYER_KEYS = {
    "oneway",
    "oneways",
    "onewayplatform",
    "onewayplatforms",
    "platform",
    "platforms",
}
SOLID_LAYER_KEYS = {
    "solid",
    "solids",
    "collision",
    "collisions",
    "ground",
    "walls",
    "blocks",
    "block",
}
SPRING_KEYS = {"spring", "springboard", "bouncepad", "jumppad"}
SPIKE_KEYS = {"spike", "spikes", "hazard", "hazards"}
ICE_KEYS = {
    "ice",
    "ices",
    "icepatch",
    "icefloor",
    "icesurface",
    "slippery",
    "slick",
    "slide",
    "slidesurface",
}
HONEY_KEYS = {
    "honey",
    "honeys",
    "sticky",
    "stickyhoney",
    "honeyterrain",
    "glue",
    "gluesurface",
    "stickysurface",
}
ACCEL_KEYS = {
    "accel",
    "accellane",
    "acceleration",
    "accelerationlane",
    "speedboost",
    "speedboostlane",
    "boost",
    "boostlane",
    "speedlane",
}
WORMHOLE_KEYS = {"wormhole", "wormholes", "portal", "portals", "teleporter", "teleporters"}
PLATFORM_KEYS = {
    "movingplatform",
    "movingplatforms",
    "platformmoving",
    "moveplatform",
}
ROTATING_BOARD_KEYS = {
    "rotatingboard",
    "rotatingplatform",
    "rotationplatform",
    "rotator",
    "spinner",
    "spinplatform",
}
SPECIAL_KINDS = {"spring", "spike", "ice", "honey", "accel_lane", "wormhole"}
SPECIAL_KIND_LABELS = {
    "spring": "弹簧",
    "spike": "尖刺",
    "ice": "滑冰",
    "honey": "蜂蜜",
    "accel_lane": "加速通道",
    "wormhole": "虫洞",
}
KINEMATIC_KINDS = {"moving_platform", "rotating_board"}

# 配色与游戏内渲染（src/front/render.cpp）及亮色编辑器主题一致。
COLOR_BG = "#f7faff"
COLOR_GRID = "#e6edf6"
COLOR_GRID_MAJOR = "#d3deec"
COLOR_SOLID = "#90b6e4"
COLOR_SOLID_OUTLINE = "#7aa1d0"
COLOR_ONEWAY = "#5cc9b0"
COLOR_ONEWAY_OUTLINE = "#47b299"
COLOR_ONEWAY_TOP = "#c8f4e8"
COLOR_SPRING = "#e65830"
COLOR_SPRING_TOP = "#601814"
COLOR_SPIKE = "#cd4856"
COLOR_SPIKE_BASE = "#9e3442"
COLOR_PLATFORM = "#f6aa58"
COLOR_PLATFORM_TOP = "#ffe0a8"
COLOR_PLATFORM_PATH = "#c28032"
COLOR_ROTATING_BOARD = "#8b78d6"
COLOR_ROTATING_BOARD_OUTLINE = "#6d5bb8"
COLOR_ROTATING_BOARD_TOP = "#e8dcff"
COLOR_ROTATING_BOARD_PIVOT = "#5b21b6"
COLOR_SPAWN = "#d6453d"
COLOR_SPAWN_TEXT = "#ffffff"
COLOR_ACCEL_HEAD = "#9ef0be"
COLOR_ACCEL_TAIL = COLOR_BG
COLOR_ICE = "#a8e2fc"
COLOR_ICE_EDGE = "#4c9ede"
COLOR_ICE_GLINT = "#f5fdff"
COLOR_HONEY = "#f6b226"
COLOR_HONEY_EDGE = "#b2660c"
COLOR_HONEY_GLOSS = "#ffe084"
COLOR_WORMHOLE_FRAMES = ("#56ccff", "#be80ff", "#ffc656", "#70e894", "#ff7cb0", "#ff965a")
COLOR_WORMHOLE_INNER = "#080a0e"
COLOR_BINDING = "#b45309"
COLOR_PENDING = "#7c3aed"
COLOR_SELECT = "#2563eb"
COLOR_HOVER = "#e11d48"
COLOR_UNKNOWN = "#94a3b8"
COLOR_TEXT = "#334155"
COLOR_MUTED = "#64748b"
UI_FONT = "Microsoft YaHei UI"


def compact_key(text: object) -> str:
    """小写并去掉非字母数字，等价于 C++ CompactKey。"""
    return "".join(ch.lower() for ch in str(text or "") if ch.isalnum())


def _finite(value: object, fallback: float = 0.0) -> float:
    try:
        result = float(value)
    except (TypeError, ValueError):
        return float(fallback)
    if not math.isfinite(result):
        return float(fallback)
    return result


def format_number(value: object, fallback: float = 0.0) -> str:
    number = _finite(value, fallback)
    if abs(number - round(number)) < 1e-9:
        return str(int(round(number)))
    return f"{number:.3f}".rstrip("0").rstrip(".")


def find_property(obj: dict, name_key: str) -> dict | None:
    props = obj.get("properties")
    if not isinstance(props, list):
        return None
    key = compact_key(name_key)
    for prop in props:
        if isinstance(prop, dict) and compact_key(prop.get("name", "")) == key:
            return prop
    return None


def property_number(obj: dict, name_key: str, fallback: float) -> float:
    prop = find_property(obj, name_key)
    if prop is None or "value" not in prop:
        return float(fallback)
    return _finite(prop.get("value"), fallback)


def property_string(obj: dict, name_key: str, fallback: str = "") -> str:
    prop = find_property(obj, name_key)
    if prop is None:
        return fallback
    value = prop.get("value", fallback)
    return value if isinstance(value, str) else str(value)


def find_property_any(obj: dict, names: tuple[str, ...]) -> dict | None:
    for name in names:
        prop = find_property(obj, name)
        if prop is not None:
            return prop
    return None


def property_number_any(obj: dict, names: tuple[str, ...], fallback: float) -> float:
    prop = find_property_any(obj, names)
    if prop is None or "value" not in prop:
        return float(fallback)
    return _finite(prop.get("value"), fallback)


FACING_VALUES = ("up", "down", "left", "right")
FACING_LABELS = {"up": "上", "down": "下", "left": "左", "right": "右"}


def normalize_facing(value: object) -> str | None:
    """四向朝向：up / down / left / right（也接受 上/下/左/右 与单字母）。"""
    key = compact_key(value)
    if key in ("up", "u", "上"):
        return "up"
    if key in ("down", "d", "下"):
        return "down"
    if key in ("left", "l", "左"):
        return "left"
    if key in ("right", "r", "右"):
        return "right"
    return None


def normalize_orientation(value: object) -> str | None:
    """兼容旧地图的 horizontal / vertical 长轴轴向。"""
    key = compact_key(value)
    if key in ("vertical", "v", "竖", "竖向"):
        return "vertical"
    if key in ("horizontal", "h", "横", "横向"):
        return "horizontal"
    return None


def legacy_orientation_axis(obj: dict) -> str:
    explicit = normalize_orientation(property_string(obj, "orientation", ""))
    if explicit is not None:
        return explicit
    w = _finite(obj.get("width", 0.0))
    h = _finite(obj.get("height", 0.0))
    return "vertical" if h > w else "horizontal"


def facing_axis_vertical(kind: str, facing: str) -> bool:
    """四向朝向对应的长条轴向：竖条返回 True。"""
    if kind == "accel_lane":
        return facing in ("up", "down")
    # spring / spike / wormhole：上下朝向为横条，左右朝向为竖条。
    return facing in ("left", "right")


def default_facing_for_axis(kind: str, axis: str) -> str:
    """旧 horizontal/vertical 轴向在当前对象类型下的默认四向朝向。"""
    vertical = axis == "vertical"
    if kind == "accel_lane":
        return "up" if vertical else "right"
    if kind == "spike":
        return "left" if vertical else "up"
    if kind == "wormhole":
        return "left" if vertical else "up"
    return "left" if vertical else "up"


def default_direction_tiled(kind: str, orientation: str) -> tuple[float, float]:
    """按朝向返回 Tiled 坐标下的方向 (dx, dy)（dy 向下）。"""
    facing = normalize_facing(orientation)
    if facing is None:
        facing = default_facing_for_axis(kind, normalize_orientation(orientation) or "horizontal")
    if facing == "up":
        return (0.0, -1.0)
    if facing == "down":
        return (0.0, 1.0)
    if facing == "left":
        return (-1.0, 0.0)
    return (1.0, 0.0)


def coerce_facing(kind: str, value: object, fallback: str = "up") -> str:
    explicit = normalize_facing(value)
    if explicit is not None:
        return explicit
    axis = normalize_orientation(value)
    if axis is not None:
        return default_facing_for_axis(kind, axis)
    return fallback


def object_vertical_axis(obj: dict, kind: str) -> bool:
    """对象默认/当前形状是否为竖向长条（与 C++ 解析规则一致）。"""
    explicit = normalize_facing(property_string(obj, "orientation", ""))
    if explicit is not None:
        return facing_axis_vertical(kind, explicit)
    return legacy_orientation_axis(obj) == "vertical"


def object_direction_tiled(obj: dict, kind: str) -> tuple[float, float]:
    direction = normalize_facing(property_string(obj, "direction", ""))
    if direction is not None:
        return default_direction_tiled(kind, direction)
    explicit_orientation = normalize_facing(property_string(obj, "orientation", ""))
    fallback = (
        default_direction_tiled(kind, explicit_orientation)
        if explicit_orientation is not None
        else default_direction_tiled(kind, legacy_orientation_axis(obj))
    )
    prop_x = find_property_any(obj, ("dx", "dirx", "directionx"))
    prop_y = find_property_any(obj, ("dy", "diry", "directiony"))
    dx = _finite(prop_x.get("value"), fallback[0]) if prop_x is not None else fallback[0]
    dy = _finite(prop_y.get("value"), fallback[1]) if prop_y is not None else fallback[1]
    if abs(dx) < 1e-6 and abs(dy) < 1e-6:
        return fallback
    return dx, dy


def moving_platform_facing(obj: dict) -> str:
    """移动平台朝向：dx/dy 是移动偏移，不参与朝向判断。"""
    explicit = normalize_facing(property_string(obj, "orientation", ""))
    if explicit is not None:
        return explicit
    return default_facing_for_axis("moving_platform", legacy_orientation_axis(obj))


def object_facing(obj: dict, kind: str) -> str:
    """返回对象的四向朝向（优先 direction / dx / dy，再退回 orientation / 几何）。"""
    if kind == "moving_platform":
        return moving_platform_facing(obj)
    dx, dy_tiled = object_direction_tiled(obj, kind)
    if abs(dx) < 1e-6 and abs(dy_tiled) < 1e-6:
        explicit = normalize_facing(property_string(obj, "orientation", ""))
        if explicit is not None:
            return explicit
        return default_facing_for_axis(kind, legacy_orientation_axis(obj))
    if abs(dx) >= abs(dy_tiled):
        return "right" if dx > 0.0 else "left"
    return "up" if dy_tiled < 0.0 else "down"


def normalize_rotation_direction(value: object) -> str | None:
    key = compact_key(value)
    if key in ("cw", "clockwise", "顺时针", "顺"):
        return "cw"
    if key in ("ccw", "counterclockwise", "anticlockwise", "逆时针", "逆"):
        return "ccw"
    return None


def rotating_board_pivot(obj: dict) -> tuple[float, float]:
    """轴心的绝对地图坐标（Tiled 像素，原点左上，Y 向下）。"""
    x = _finite(obj.get("x", 0.0))
    y = _finite(obj.get("y", 0.0))
    w = _finite(obj.get("width", DEFAULT_ROTATING_BOARD_W), DEFAULT_ROTATING_BOARD_W)
    h = _finite(obj.get("height", DEFAULT_ROTATING_BOARD_H), DEFAULT_ROTATING_BOARD_H)
    px = property_number_any(obj, ("pivotx", "originx", "pivotpointx"), x + w * 0.5)
    py = property_number_any(obj, ("pivoty", "originy", "pivotpointy"), y + h * 0.5)
    return px, py


def rotating_board_angle(obj: dict) -> float:
    """初始角度（度，游戏世界逆时针为正）。"""
    return property_number_any(obj, ("angle", "startangle"), 0.0)


def rotating_board_speed(obj: dict) -> float:
    return abs(property_number_any(obj, ("speed", "angularspeed"), DEFAULT_ROTATING_BOARD_SPEED))


def rotating_board_direction(obj: dict) -> str:
    explicit = normalize_rotation_direction(property_string(obj, "direction", ""))
    if explicit is not None:
        return explicit
    return "cw" if property_number_any(obj, ("speed", "angularspeed"), DEFAULT_ROTATING_BOARD_SPEED) < 0 else "ccw"


ROTATING_BOARD_FACING_ANGLES = {
    "up": 0.0,
    "left": 90.0,
    "down": 180.0,
    "right": -90.0,
}


def rotating_board_angle_for_facing(facing: str) -> float:
    return ROTATING_BOARD_FACING_ANGLES.get(facing, 0.0)


def rotating_board_facing(obj: dict) -> str:
    """由旋转板当前初始角度推导四向朝向（0°上、90°左、180°下、-90°右）。"""
    angle = rotating_board_angle(obj) % 360.0
    index = int(math.floor(angle / 90.0 + 0.5)) % 4
    return ("up", "left", "down", "right")[index]


def rotating_board_geometry(
    obj: dict,
) -> tuple[tuple[float, float], tuple[float, float], list[tuple[float, float]], tuple[float, float]]:
    """返回 (轴心, 板中心, 四角, 正面外法向)，均为 Tiled 像素坐标（Y 向下）。

    游戏世界为 Y 向上，正面是对象矩形的上边（局部 +Y）；编辑器屏幕 Y 向下，
    因此屏幕旋转角取 -angle，正面初始朝上。
    """
    x = _finite(obj.get("x", 0.0))
    y = _finite(obj.get("y", 0.0))
    w = max(1.0, _finite(obj.get("width", DEFAULT_ROTATING_BOARD_W), DEFAULT_ROTATING_BOARD_W))
    h = max(1.0, _finite(obj.get("height", DEFAULT_ROTATING_BOARD_H), DEFAULT_ROTATING_BOARD_H))
    pivot = rotating_board_pivot(obj)
    center0 = (x + w * 0.5, y + h * 0.5)
    screen_angle = -math.radians(rotating_board_angle(obj))
    c = math.cos(screen_angle)
    s = math.sin(screen_angle)

    def rotate(point: tuple[float, float]) -> tuple[float, float]:
        return (point[0] * c - point[1] * s, point[0] * s + point[1] * c)

    center_delta = rotate((center0[0] - pivot[0], center0[1] - pivot[1]))
    center = (pivot[0] + center_delta[0], pivot[1] + center_delta[1])
    axis_x = rotate((1.0, 0.0))
    normal = rotate((0.0, -1.0))  # 世界正面 +Y 在屏幕坐标中初始朝上
    hw = w * 0.5
    hh = h * 0.5
    corners = [
        (
            center[0] + axis_x[0] * sx * hw + normal[0] * sy * hh,
            center[1] + axis_x[1] * sx * hw + normal[1] * sy * hh,
        )
        for sx, sy in ((-1, -1), (1, -1), (1, 1), (-1, 1))
    ]
    return pivot, center, corners, normal


def point_in_polygon(x: float, y: float, points: list[tuple[float, float]]) -> bool:
    inside = False
    count = len(points)
    for i in range(count):
        x0, y0 = points[i]
        x1, y1 = points[(i + 1) % count]
        if (y0 > y) != (y1 > y):
            cross_x = x0 + (y - y0) * (x1 - x0) / (y1 - y0)
            if x < cross_x:
                inside = not inside
    return inside


def solve_knee_2d(
    hip: tuple[float, float],
    foot: tuple[float, float],
    l1: float,
    l2: float,
    knee_sign: float,
) -> tuple[float, float]:
    """两段骨骼解析 IK（与 src/sim/pose.cpp 的 SolveKnee 一致，坐标 Y 向上）。"""
    dx = foot[0] - hip[0]
    dy = foot[1] - hip[1]
    raw_len = math.hypot(dx, dy)
    min_reach = abs(l1 - l2) + 1e-4
    max_reach = max(1e-4, l1 + l2 - 1e-4)
    d = max(min_reach, min(raw_len, max_reach))
    if dx * dx + dy * dy <= 1e-8:
        dir_x, dir_y = 0.0, -1.0
    else:
        dir_x, dir_y = dx / raw_len, dy / raw_len
    a = (l1 * l1 - l2 * l2 + d * d) / (2.0 * d)
    h = math.sqrt(max(0.0, l1 * l1 - a * a))
    perp_x = -dir_y * knee_sign
    perp_y = dir_x * knee_sign
    return hip[0] + dir_x * a + perp_x * h, hip[1] + dir_y * a + perp_y * h


def wormhole_pair_id(obj: dict) -> int:
    prop = find_property_any(obj, ("pair", "pairid", "pairindex", "channel", "link", "group"))
    if prop is None or "value" not in prop:
        return 0
    value = _finite(prop.get("value"), 0.0)
    pair_id = int(round(value))
    return pair_id if pair_id > 0 else 0


def set_wormhole_pair_id(obj: dict, pair_id: int) -> None:
    remove_properties(obj, "pair", "pairid", "pairindex", "channel", "link", "group")
    set_property(obj, "pair", "int", int(pair_id))


def set_property(obj: dict, name: str, prop_type: str, value: object) -> None:
    props = obj.get("properties")
    if not isinstance(props, list):
        props = []
        obj["properties"] = props
    key = compact_key(name)
    for prop in props:
        if isinstance(prop, dict) and compact_key(prop.get("name", "")) == key:
            prop["name"] = name
            prop["type"] = prop_type
            prop["value"] = value
            return
    props.append({"name": name, "type": prop_type, "value": value})


def remove_properties(obj: dict, *name_keys: str) -> None:
    props = obj.get("properties")
    if not isinstance(props, list):
        return
    keys = {compact_key(k) for k in name_keys}
    obj["properties"] = [
        p for p in props if not (isinstance(p, dict) and compact_key(p.get("name", "")) in keys)
    ]


def iter_layers(layers: object):
    """递归遍历顶层及 group 图层中的图层字典。"""
    if not isinstance(layers, list):
        return
    for layer in layers:
        if not isinstance(layer, dict):
            continue
        yield layer
        children = layer.get("layers")
        if isinstance(children, list):
            yield from iter_layers(children)


def classify_layer(layer: dict) -> str | None:
    if not isinstance(layer, dict) or layer.get("type") != "tilelayer":
        return None
    key = compact_key(layer.get("name", ""))
    if key in ONE_WAY_LAYER_KEYS:
        return "one_way"
    if key in SOLID_LAYER_KEYS:
        return "solid"
    for prop_key in ("collision", "role"):
        prop = compact_key(property_string(layer, prop_key, ""))
        if prop in ONE_WAY_LAYER_KEYS:
            return "one_way"
        if prop in SOLID_LAYER_KEYS:
            return "solid"
    if "oneway" in key or "platform" in key:
        return "one_way"
    if "solid" in key or "collision" in key:
        return "solid"
    return None


def parse_spawn_index(obj: dict) -> int:
    """返回 0..3；无法识别返回 -1（与 C++ 解析规则一致）。"""
    key = compact_key(obj.get("name", ""))
    if not key:
        key = compact_key(obj.get("type", ""))

    def suffix(prefix: str) -> int:
        if not key.startswith(prefix) or len(key) <= len(prefix):
            return -1
        tail = key[len(prefix) :]
        if not tail.isdigit():
            return -1
        value = int(tail)
        return value - 1 if 1 <= value <= 4 else -1

    idx = suffix("spawn")
    if idx >= 0:
        return idx
    idx = suffix("player")
    if idx >= 0:
        return idx
    for prop_name in ("index", "actor", "player", "spawn"):
        prop = find_property(obj, prop_name)
        if prop is None:
            continue
        number = _finite(prop.get("value"), 0.0)
        value = int(round(number))
        if 1 <= value <= 4:
            return value - 1
    return -1


def classify_object(obj: dict) -> str:
    key = compact_key(obj.get("name", ""))
    if not key:
        key = compact_key(obj.get("type", ""))
    if (key.startswith("spawn") or key.startswith("player")) and parse_spawn_index(obj) >= 0:
        return "spawn"
    if key in SPRING_KEYS:
        return "spring"
    if key in SPIKE_KEYS:
        return "spike"
    if key in ICE_KEYS:
        return "ice"
    if key in HONEY_KEYS:
        return "honey"
    if key in ACCEL_KEYS:
        return "accel_lane"
    if key in WORMHOLE_KEYS:
        return "wormhole"
    if key in PLATFORM_KEYS:
        return "moving_platform"
    if key in ROTATING_BOARD_KEYS:
        return "rotating_board"
    return "unknown"


def rect_edge_attach_distance(
    ax0: float,
    ay0: float,
    ax1: float,
    ay1: float,
    bx0: float,
    by0: float,
    bx1: float,
    by1: float,
) -> float:
    """两个轴对齐矩形投影重叠时对应边的最小距离（不重叠返回无穷大）。"""
    overlap_x = ax0 < bx1 and ax1 > bx0
    overlap_y = ay0 < by1 and ay1 > by0
    best = float("inf")
    if overlap_x:
        best = min(best, abs(ay0 - by1), abs(ay1 - by0))
    if overlap_y:
        best = min(best, abs(ax0 - bx1), abs(ax1 - bx0))
    return best


def rotating_board_attach_distance(obj: dict, board: dict) -> float:
    """特殊地形到旋转板（按初始角度旋转后的局部矩形）的贴合距离。"""
    _pivot, center, corners, normal = rotating_board_geometry(board)
    axis_x = (corners[1][0] - corners[0][0], corners[1][1] - corners[0][1])
    axis_len = math.hypot(axis_x[0], axis_x[1])
    if axis_len > 1e-9:
        axis_x = (axis_x[0] / axis_len, axis_x[1] / axis_len)
    else:
        axis_x = (1.0, 0.0)
    normal_len = math.hypot(normal[0], normal[1])
    if normal_len > 1e-9:
        normal = (normal[0] / normal_len, normal[1] / normal_len)
    else:
        normal = (0.0, -1.0)
    x = _finite(obj.get("x", 0.0))
    y = _finite(obj.get("y", 0.0))
    x1 = x + _finite(obj.get("width", 0.0))
    y1 = y + _finite(obj.get("height", 0.0))
    min_lx = min_ly = float("inf")
    max_lx = max_ly = float("-inf")
    for cx, cy in ((x, y), (x1, y), (x1, y1), (x, y1)):
        rel_x = cx - center[0]
        rel_y = cy - center[1]
        lx = rel_x * axis_x[0] + rel_y * axis_x[1]
        ly = rel_x * normal[0] + rel_y * normal[1]
        min_lx = min(min_lx, lx)
        max_lx = max(max_lx, lx)
        min_ly = min(min_ly, ly)
        max_ly = max(max_ly, ly)
    hw = max(1.0, _finite(board.get("width", DEFAULT_ROTATING_BOARD_W), DEFAULT_ROTATING_BOARD_W)) * 0.5
    hh = max(1.0, _finite(board.get("height", DEFAULT_ROTATING_BOARD_H), DEFAULT_ROTATING_BOARD_H)) * 0.5
    return rect_edge_attach_distance(min_lx, min_ly, max_lx, max_ly, -hw, -hh, hw, hh)


def find_bound_platform(mapdoc: "MapDocument", obj: dict) -> dict | None:
    """返回特殊地形贴合绑定的移动平台或旋转板（与模拟层 AttachEntitiesToPlatforms 规则一致）。"""
    kind = classify_object(obj)
    if kind not in SPECIAL_KINDS:
        return None
    x = _finite(obj.get("x", 0.0))
    y = _finite(obj.get("y", 0.0))
    x1 = x + _finite(obj.get("width", 0.0))
    y1 = y + _finite(obj.get("height", 0.0))
    best: dict | None = None
    best_dist = ATTACH_TOLERANCE + 1e-6
    for platform in mapdoc.objects:
        if platform is obj:
            continue
        platform_kind = classify_object(platform)
        if platform_kind == "moving_platform":
            px = _finite(platform.get("x", 0.0))
            py = _finite(platform.get("y", 0.0))
            px1 = px + _finite(platform.get("width", 0.0))
            py1 = py + _finite(platform.get("height", 0.0))
            dist = rect_edge_attach_distance(x, y, x1, y1, px, py, px1, py1)
        elif platform_kind == "rotating_board":
            dist = rotating_board_attach_distance(obj, platform)
        else:
            continue
        if dist <= ATTACH_TOLERANCE and dist < best_dist:
            best_dist = dist
            best = platform
    return best


def platform_kind_label(platform: dict) -> str:
    return "旋转板" if classify_object(platform) == "rotating_board" else "移动平台"


def validate_map_size(width: object, height: object) -> tuple[int, int]:
    """校验并返回整数地图尺寸（格），范围 1..40 x 1..22。"""
    def one(value: object, axis: str, maximum: int) -> int:
        if isinstance(value, bool):
            raise ValueError(f"地图{axis}必须是整数")
        try:
            number = float(value)
        except (TypeError, ValueError) as exc:
            raise ValueError(f"地图{axis}必须是整数") from exc
        if not math.isfinite(number) or abs(number - round(number)) > 1e-9:
            raise ValueError(f"地图{axis}必须是整数")
        count = int(round(number))
        if count < 1 or count > maximum:
            raise ValueError(f"地图{axis}必须在 1..{maximum} 格之间")
        return count

    return one(width, "宽", MAP_MAX_W), one(height, "高", MAP_MAX_H)


def make_new_document(width: int = MAP_MAX_W, height: int = MAP_MAX_H) -> dict:
    width, height = validate_map_size(width, height)
    solid = [0] * (width * height)
    # 默认底部两行实心地面，便于新建后立刻可玩。
    for row in range(max(0, height - 2), height):
        for col in range(width):
            solid[row * width + col] = DEFAULT_SOLID_GID
    one_way = [0] * (width * height)
    objects = []
    spawn_row = max(0, height - 3)
    for index, base_col in enumerate((5, 12, 19, 26)):
        col = min(width - 1, int(base_col * width / MAP_MAX_W))
        objects.append(
            {
                "id": index + 1,
                "name": f"spawn{index + 1}",
                "type": "",
                "point": True,
                "x": (col + 0.5) * TILE_SIZE,
                "y": spawn_row * TILE_SIZE,
                "width": 0,
                "height": 0,
                "rotation": 0,
                "visible": True,
            }
        )
    doc = {
        "compressionlevel": -1,
        "height": height,
        "infinite": False,
        "layers": [
            {
                "data": solid,
                "height": height,
                "id": 1,
                "name": "solid",
                "opacity": 1,
                "type": "tilelayer",
                "visible": True,
                "width": width,
                "x": 0,
                "y": 0,
            },
            {
                "data": one_way,
                "height": height,
                "id": 2,
                "name": "one_way",
                "opacity": 1,
                "type": "tilelayer",
                "visible": True,
                "width": width,
                "x": 0,
                "y": 0,
            },
            {
                "draworder": "topdown",
                "id": 3,
                "layers": [],
                "name": "objects",
                "objects": objects,
                "opacity": 1,
                "type": "objectgroup",
                "visible": True,
                "x": 0,
                "y": 0,
            },
        ],
        "nextlayerid": 4,
        "nextobjectid": 5,
        "orientation": "orthogonal",
        "properties": [],
        "renderorder": "right-down",
        "tiledversion": "1.11.0",
        "tileheight": TILE_SIZE,
        "tilesets": [
            {
                "columns": 2,
                "firstgid": 1,
                "image": "arena_tileset.png",
                "imageheight": TILE_SIZE,
                "imagewidth": 2 * TILE_SIZE,
                "margin": 0,
                "name": "arena_tileset",
                "spacing": 0,
                "tilecount": 2,
                "tileheight": TILE_SIZE,
                "tilewidth": TILE_SIZE,
            }
        ],
        "tilewidth": TILE_SIZE,
        "type": "map",
        "version": "1.10",
        "width": width,
    }
    return doc


class MapDocument:
    """对 Tiled .tmj JSON 的薄封装；未知顶层字段与非主对象层原样保留。"""

    def __init__(self, doc: dict, path: str | Path | None = None) -> None:
        if not isinstance(doc, dict):
            raise ValueError("地图 JSON 根节点必须是对象")
        self.doc = doc
        self.path = Path(path) if path is not None else None
        self.width = 0
        self.height = 0
        self._validate_header()
        self.layers = self.doc.get("layers")
        if not isinstance(self.layers, list):
            raise ValueError("地图缺少 layers 数组")
        self.solid_layer: dict | None = None
        self.one_way_layer: dict | None = None
        self.object_layer: dict | None = None
        self._first_object_layer: dict | None = None
        self._prepare_layers()
        self.solid_gid = self._pick_gid(self.solid_layer, DEFAULT_SOLID_GID)
        self.one_way_gid = self._pick_gid(self.one_way_layer, DEFAULT_ONEWAY_GID)
        self._next_layer_id = self._compute_next_layer_id()
        self._next_object_id = self._compute_next_object_id()
        self._normalize_wormholes()

    # --- Loading / saving ---------------------------------------------------

    @property
    def pixel_width(self) -> int:
        return self.width * TILE_SIZE

    @property
    def pixel_height(self) -> int:
        return self.height * TILE_SIZE

    @classmethod
    def new(
        cls, width: int = MAP_MAX_W, height: int = MAP_MAX_H
    ) -> "MapDocument":
        return cls(make_new_document(width, height))

    @classmethod
    def load(cls, path: str | Path) -> "MapDocument":
        p = Path(path)
        try:
            text = p.read_text(encoding="utf-8-sig")
            doc = json.loads(text)
        except OSError as exc:
            raise ValueError(f"无法读取地图文件：{exc}") from exc
        except json.JSONDecodeError as exc:
            raise ValueError(f"JSON 解析失败：{exc}") from exc
        instance = cls(doc, p)
        instance._validate_existing_data()
        return instance

    def save(self, path: str | Path | None = None) -> Path:
        target = Path(path) if path is not None else self.path
        if target is None:
            raise ValueError("未指定保存路径")
        self._validate_existing_data()
        self._next_layer_id = max(self._next_layer_id, self._compute_next_layer_id())
        self._next_object_id = max(self._next_object_id, self._compute_next_object_id())
        self.doc["nextlayerid"] = self._next_layer_id
        self.doc["nextobjectid"] = self._next_object_id
        text = json.dumps(self.doc, ensure_ascii=False, indent=1) + "\n"
        try:
            target.write_text(text, encoding="utf-8", newline="\r\n")
        except OSError as exc:
            raise ValueError(f"无法保存地图文件：{exc}") from exc
        self.path = target
        return target

    def _validate_header(self) -> None:
        for key in ("tilewidth", "tileheight"):
            value = self.doc.get(key)
            if isinstance(value, bool):
                raise ValueError(f"地图字段 {key} 非法")
            try:
                actual = int(value)
            except (TypeError, ValueError) as exc:
                raise ValueError(f"地图字段 {key} 非法") from exc
            if actual != TILE_SIZE:
                raise ValueError(
                    f"格子尺寸必须为 {TILE_SIZE}px（当前 {key}={value!r}）"
                )
        w, h = validate_map_size(self.doc.get("width"), self.doc.get("height"))
        self.width = w
        self.height = h
        self.doc["width"] = w
        self.doc["height"] = h

    def _prepare_layers(self) -> None:
        for layer in self.layers:
            if not isinstance(layer, dict):
                continue
            kind = classify_layer(layer)
            if kind == "solid" and self.solid_layer is None:
                self.solid_layer = layer
            elif kind == "one_way" and self.one_way_layer is None:
                self.one_way_layer = layer
            elif layer.get("type") == "objectgroup":
                if self._first_object_layer is None:
                    self._first_object_layer = layer
                if compact_key(layer.get("name", "")) == "objects" and self.object_layer is None:
                    self.object_layer = layer
        if self.solid_layer is None:
            self.solid_layer = self._create_tile_layer("solid")
        if self.one_way_layer is None:
            self.one_way_layer = self._create_tile_layer("one_way")
        if self.object_layer is None:
            self.object_layer = self._first_object_layer
        if self.object_layer is None:
            self.object_layer = self._create_object_layer("objects")
        if not isinstance(self.object_layer.get("objects"), list):
            self.object_layer["objects"] = []

    def _create_tile_layer(self, name: str) -> dict:
        layer = {
            "data": [0] * (self.width * self.height),
            "height": self.height,
            "id": self._allocate_layer_id_for_new(),
            "name": name,
            "opacity": 1,
            "type": "tilelayer",
            "visible": True,
            "width": self.width,
            "x": 0,
            "y": 0,
        }
        self.layers.append(layer)
        return layer

    def _create_object_layer(self, name: str) -> dict:
        layer = {
            "draworder": "topdown",
            "id": self._allocate_layer_id_for_new(),
            "layers": [],
            "name": name,
            "objects": [],
            "opacity": 1,
            "type": "objectgroup",
            "visible": True,
            "x": 0,
            "y": 0,
        }
        self.layers.append(layer)
        return layer

    def _allocate_layer_id_for_new(self) -> int:
        ids = [1]
        for layer in self.layers:
            if isinstance(layer, dict) and isinstance(layer.get("id"), int):
                ids.append(layer["id"])
        next_id = max(int(self.doc.get("nextlayerid", 1) or 1), max(ids) + 1)
        self.doc["nextlayerid"] = next_id + 1
        return next_id

    def _compute_next_layer_id(self) -> int:
        max_id = 0
        for layer in self.layers:
            if isinstance(layer, dict) and isinstance(layer.get("id"), int):
                max_id = max(max_id, layer["id"])
        try:
            declared = int(self.doc.get("nextlayerid", 1))
        except (TypeError, ValueError):
            declared = 1
        return max(declared, max_id + 1, 1)

    def _compute_next_object_id(self) -> int:
        max_id = 0
        for layer in self.layers:
            if not isinstance(layer, dict):
                continue
            objects = layer.get("objects")
            if not isinstance(objects, list):
                continue
            for obj in objects:
                if isinstance(obj, dict):
                    try:
                        max_id = max(max_id, int(obj.get("id", 0)))
                    except (TypeError, ValueError):
                        pass
        try:
            declared = int(self.doc.get("nextobjectid", 1))
        except (TypeError, ValueError):
            declared = 1
        return max(declared, max_id + 1, 1)

    def _validate_existing_data(self) -> None:
        for layer_name, layer in (("solid", self.solid_layer), ("one_way", self.one_way_layer)):
            if layer is None:
                continue
            data = layer.get("data")
            expected = self.width * self.height
            if not isinstance(data, list) or len(data) != expected:
                raise ValueError(
                    f"图层 {layer_name!r} 的 data 必须是 {expected} 长度的 JSON 数组"
                    "（Tiled 导出请选择 CSV/JSON 数组，不要用 base64 压缩）"
                )
            for value in data:
                if isinstance(value, bool) or not isinstance(value, int):
                    raise ValueError(f"图层 {layer_name!r} 的 data 含非整数 gid")
        for layer in iter_layers(self.layers):
            if layer.get("type") == "tilelayer":
                layer["width"] = self.width
                layer["height"] = self.height
        if not isinstance(self.object_layer, dict):
            raise ValueError("地图对象层缺失或非法")

    @staticmethod
    def _pick_gid(layer: dict, fallback: int) -> int:
        if isinstance(layer, dict):
            data = layer.get("data")
            if isinstance(data, list):
                for value in data:
                    if isinstance(value, int) and value != 0:
                        return value
        return fallback

    # --- Tiles --------------------------------------------------------------

    def get_tile(self, layer: dict, col: int, trow: int) -> int:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            return 0
        return int(layer["data"][trow * self.width + col])

    def set_tile(self, layer: dict, col: int, trow: int, kind: str) -> bool:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            return False
        if kind == "solid":
            gid = self.solid_gid
        elif kind == "one_way":
            gid = self.one_way_gid
        else:
            gid = 0
        index = trow * self.width + col
        if layer["data"][index] == gid:
            return False
        layer["data"][index] = gid
        return True

    # --- Map size -----------------------------------------------------------

    def set_size(self, width: int, height: int) -> bool:
        """设置地图尺寸（格）；内容保持左下角对齐，返回是否有变化。

        瓦片数据按模拟坐标底部对齐复制（缩小时裁掉上方/右侧，放大时向上/向右扩展）；
        Tiled 对象坐标原点在左上角，因此高度变化时所有对象 y 按像素差平移，
        使其在世界坐标中的位置保持不变。
        """
        new_w, new_h = validate_map_size(width, height)
        old_w, old_h = self.width, self.height
        if new_w == old_w and new_h == old_h:
            return False

        copy_w = min(old_w, new_w)
        copy_h = min(old_h, new_h)
        all_layers = list(iter_layers(self.layers))
        for layer in all_layers:
            if layer.get("type") != "tilelayer":
                continue
            data = layer.get("data")
            if isinstance(data, list):
                new_data = [0] * (new_w * new_h)
                for sim_row in range(copy_h):  # sim 行自下而上
                    old_trow = old_h - 1 - sim_row
                    new_trow = new_h - 1 - sim_row
                    old_base = old_trow * old_w
                    new_base = new_trow * new_w
                    for col in range(copy_w):
                        src = old_base + col
                        if src < len(data):
                            new_data[new_base + col] = data[src]
                layer["data"] = new_data
            layer["width"] = new_w
            layer["height"] = new_h

        delta_y = (new_h - old_h) * TILE_SIZE
        if delta_y != 0:
            for layer in all_layers:
                if layer.get("type") != "objectgroup":
                    continue
                objects = layer.get("objects")
                if not isinstance(objects, list):
                    continue
                for obj in objects:
                    if isinstance(obj, dict) and "y" in obj:
                        try:
                            shifted = _finite(obj.get("y", 0.0)) + delta_y
                            obj["y"] = int(shifted) if float(shifted).is_integer() else shifted
                        except (TypeError, ValueError):
                            pass

        self.width = new_w
        self.height = new_h
        self.doc["width"] = new_w
        self.doc["height"] = new_h
        return True

    # --- Wormhole pairing / bounds -----------------------------------------

    def _next_wormhole_pair_id(self) -> int:
        maximum = 0
        for obj in self.objects:
            if isinstance(obj, dict) and classify_object(obj) == "wormhole":
                maximum = max(maximum, wormhole_pair_id(obj))
        return maximum + 1

    def _normalize_wormholes(self) -> None:
        """保证虫洞总是成对：整理 pair id，未设置 pair 的按顺序两两配对。"""
        wormholes = [
            obj for obj in self.objects if isinstance(obj, dict) and classify_object(obj) == "wormhole"
        ]
        if not wormholes:
            return
        groups: dict[int, list[dict]] = {}
        unassigned: list[dict] = []
        for obj in wormholes:
            pair_id = wormhole_pair_id(obj)
            if pair_id > 0:
                groups.setdefault(pair_id, []).append(obj)
            else:
                unassigned.append(obj)
        for pair_id, members in groups.items():
            if len(members) != 2:
                raise ValueError(f"虫洞对 #{pair_id} 必须恰好包含两个虫洞（当前 {len(members)} 个）")
        if len(unassigned) % 2 != 0:
            raise ValueError("虫洞必须成对出现（未配对的虫洞数量必须为偶数）")
        next_id = max(groups.keys(), default=0) + 1
        for start in range(0, len(unassigned), 2):
            members = unassigned[start : start + 2]
            pair_id = next_id
            next_id += 1
            for member in members:
                set_wormhole_pair_id(member, pair_id)
            groups[pair_id] = members
        # 统一属性名为 pair，并补齐缺失/无效的 orientation 默认值。
        for pair_id, members in groups.items():
            for member in members:
                if wormhole_pair_id(member) != pair_id or find_property(member, "pair") is None:
                    set_wormhole_pair_id(member, pair_id)
                orientation = property_string(member, "orientation", "")
                if (
                    normalize_facing(orientation) is None
                    and normalize_orientation(orientation) is None
                ):
                    set_property(member, "orientation", "string", object_facing(member, "wormhole"))

    def wormhole_partner(self, obj: dict) -> dict | None:
        if classify_object(obj) != "wormhole":
            return None
        pair_id = wormhole_pair_id(obj)
        if pair_id <= 0:
            return None
        for other in self.objects:
            if other is not obj and isinstance(other, dict) and classify_object(other) == "wormhole":
                if wormhole_pair_id(other) == pair_id:
                    return other
        return None

    # --- Objects ------------------------------------------------------------

    @property
    def objects(self) -> list[dict]:
        return self.object_layer["objects"]

    def alloc_object_id(self) -> int:
        value = self._next_object_id
        self._next_object_id += 1
        return value

    def _new_rect_object(self, name: str, x: float, y: float, width: float, height: float) -> dict:
        obj = {
            "id": self.alloc_object_id(),
            "name": name,
            "type": "",
            "point": False,
            "x": x,
            "y": y,
            "width": width,
            "height": height,
            "rotation": 0,
            "visible": True,
        }
        self.objects.append(obj)
        return obj

    def add_spawn(self, col: int, trow: int, index: int) -> dict:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            raise ValueError("出生点格子超出地图范围")
        obj = {
            "id": self.alloc_object_id(),
            "name": f"spawn{index + 1}",
            "type": "",
            "point": True,
            "x": (col + 0.5) * TILE_SIZE,
            "y": min((trow + 1) * TILE_SIZE, self.pixel_height),
            "width": 0,
            "height": 0,
            "rotation": 0,
            "visible": True,
        }
        self.objects.append(obj)
        return obj

    def _clamp_object_pos(self, x: float, y: float, w: float, h: float) -> tuple[float, float]:
        x = max(0.0, min(x, max(0.0, self.pixel_width - w)))
        y = max(0.0, min(y, max(0.0, self.pixel_height - h)))
        return x, y

    def add_spring(self, col: int, trow: int, orientation: str = "up") -> dict:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            raise ValueError("弹簧板格子超出地图范围")
        facing = coerce_facing("spring", orientation)
        if facing in ("up", "down"):
            w, h = float(TILE_SIZE), DEFAULT_SPRING_H
            x = col * TILE_SIZE
            y = (trow + 1) * TILE_SIZE - h if facing == "up" else trow * TILE_SIZE
        else:
            w, h = DEFAULT_SPECIAL_THICKNESS, float(TILE_SIZE)
            x = (col + 1) * TILE_SIZE - w if facing == "left" else col * TILE_SIZE
            y = trow * TILE_SIZE
        x, y = self._clamp_object_pos(x, y, w, h)
        obj = self._new_rect_object("spring", x, y, w, h)
        set_property(obj, "power", "float", DEFAULT_SPRING_POWER)
        set_property(obj, "orientation", "string", facing)
        dx, dy = default_direction_tiled("spring", facing)
        set_property(obj, "dx", "float", dx)
        set_property(obj, "dy", "float", dy)
        return obj

    def add_spike(self, col: int, trow: int, orientation: str = "up") -> dict:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            raise ValueError("尖刺格子超出地图范围")
        facing = coerce_facing("spike", orientation)
        if facing in ("up", "down"):
            w, h = float(TILE_SIZE), DEFAULT_SPIKE_H
            x = col * TILE_SIZE
            y = (trow + 1) * TILE_SIZE - h if facing == "up" else trow * TILE_SIZE
        else:
            w, h = DEFAULT_SPECIAL_THICKNESS, float(TILE_SIZE)
            x = (col + 1) * TILE_SIZE - w if facing == "left" else col * TILE_SIZE
            y = trow * TILE_SIZE
        x, y = self._clamp_object_pos(x, y, w, h)
        obj = self._new_rect_object("spike", x, y, w, h)
        set_property(obj, "damage", "int", DEFAULT_SPIKE_DAMAGE)
        set_property(obj, "orientation", "string", facing)
        dx, dy = default_direction_tiled("spike", facing)
        set_property(obj, "dx", "float", dx)
        set_property(obj, "dy", "float", dy)
        return obj

    def _add_surface_terrain(
        self, name: str, label: str, col: int, trow: int, orientation: str
    ) -> dict:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            raise ValueError(f"{label}格子超出地图范围")
        facing = coerce_facing(name, orientation)
        if facing in ("up", "down"):
            w, h = float(TILE_SIZE), DEFAULT_SPECIAL_THICKNESS
            x = col * TILE_SIZE
            y = (trow + 1) * TILE_SIZE - h if facing == "up" else trow * TILE_SIZE
        else:
            w, h = DEFAULT_SPECIAL_THICKNESS, float(TILE_SIZE)
            x = (col + 1) * TILE_SIZE - w if facing == "left" else col * TILE_SIZE
            y = trow * TILE_SIZE
        x, y = self._clamp_object_pos(x, y, w, h)
        obj = self._new_rect_object(name, x, y, w, h)
        set_property(obj, "orientation", "string", facing)
        return obj

    def add_ice(self, col: int, trow: int, orientation: str = "up") -> dict:
        return self._add_surface_terrain("ice", "滑冰地形", col, trow, orientation)

    def add_honey(self, col: int, trow: int, orientation: str = "up") -> dict:
        return self._add_surface_terrain("honey", "蜂蜜粘连地形", col, trow, orientation)

    def add_accel_lane(self, col: int, trow: int, orientation: str = "up") -> dict:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            raise ValueError("加速通道格子超出地图范围")
        facing = coerce_facing("accel_lane", orientation)
        if facing in ("up", "down"):
            w, h = DEFAULT_ACCEL_LANE_THICKNESS, DEFAULT_ACCEL_LANE_LENGTH
            x = col * TILE_SIZE + (TILE_SIZE - w) * 0.5
            y = trow * TILE_SIZE
        else:
            w, h = DEFAULT_ACCEL_LANE_LENGTH, DEFAULT_ACCEL_LANE_THICKNESS
            x = col * TILE_SIZE
            y = trow * TILE_SIZE + (TILE_SIZE - h) * 0.5
        x, y = self._clamp_object_pos(x, y, w, h)
        obj = self._new_rect_object("accel", x, y, w, h)
        set_property(obj, "accel", "float", DEFAULT_ACCEL_POWER)
        set_property(obj, "maxSpeed", "float", DEFAULT_ACCEL_MAX_SPEED)
        set_property(obj, "orientation", "string", facing)
        dx, dy = default_direction_tiled("accel_lane", facing)
        set_property(obj, "dx", "float", dx)
        set_property(obj, "dy", "float", dy)
        return obj

    def add_wormhole(
        self,
        col: int,
        trow: int,
        orientation: str = "up",
        pair_id: int | None = None,
    ) -> dict:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            raise ValueError("虫洞格子超出地图范围")
        facing = coerce_facing("wormhole", orientation)
        if facing_axis_vertical("wormhole", facing):
            w, h = DEFAULT_WORMHOLE_H, DEFAULT_WORMHOLE_W
            x = col * TILE_SIZE + (TILE_SIZE - w) * 0.5
            y = trow * TILE_SIZE
        else:
            w, h = DEFAULT_WORMHOLE_W, DEFAULT_WORMHOLE_H
            x = col * TILE_SIZE
            y = trow * TILE_SIZE + (TILE_SIZE - h) * 0.5
        x, y = self._clamp_object_pos(x, y, w, h)
        if pair_id is None:
            pair_id = self._next_wormhole_pair_id()
        obj = self._new_rect_object("wormhole", x, y, w, h)
        set_property(obj, "orientation", "string", facing)
        set_wormhole_pair_id(obj, int(pair_id))
        return obj

    def add_wormhole_pair(
        self,
        col1: int,
        trow1: int,
        col2: int,
        trow2: int,
        orientation: str = "up",
    ) -> tuple[dict, dict]:
        for col, trow in ((col1, trow1), (col2, trow2)):
            if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
                raise ValueError("虫洞格子超出地图范围")
        if col1 == col2 and trow1 == trow2:
            raise ValueError("虫洞对的两个位置不能相同")
        facing = normalize_facing(orientation)
        if facing is None:
            axis = normalize_orientation(orientation)
            if axis is None:
                raise ValueError("虫洞朝向必须是 up/down/left/right（上/下/左/右）")
            facing = default_facing_for_axis("wormhole", axis)
        pair_id = self._next_wormhole_pair_id()
        first = self.add_wormhole(col1, trow1, facing, pair_id)
        second = self.add_wormhole(col2, trow2, facing, pair_id)
        return first, second

    def add_moving_platform(self, col: int, trow: int, orientation: str = "up") -> dict:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            raise ValueError("移动平台格子超出地图范围")
        facing = coerce_facing("moving_platform", orientation)
        if facing in ("up", "down"):
            w, h = DEFAULT_PLATFORM_W, DEFAULT_PLATFORM_H
            x = col * TILE_SIZE
            # 正面（up=顶边 / down=底边）对齐所点格子的对应边，平台主体在背面。
            y = (trow + 1) * TILE_SIZE if facing == "up" else trow * TILE_SIZE - h
        else:
            w, h = DEFAULT_PLATFORM_H, DEFAULT_PLATFORM_W
            # 正面（left=左边 / right=右边）对齐所点格子的对应边，平台主体在背面。
            x = (col + 1) * TILE_SIZE if facing == "left" else col * TILE_SIZE - w
            y = trow * TILE_SIZE
        x, y = self._clamp_object_pos(x, y, w, h)
        obj = self._new_rect_object("moving_platform", x, y, w, h)
        set_property(obj, "orientation", "string", facing)
        set_property(obj, "dx", "float", 0.0)
        set_property(obj, "dy", "float", 0.0)
        set_property(obj, "speed", "float", DEFAULT_PLATFORM_SPEED)
        set_property(obj, "phase", "float", 0.0)
        return obj

    def add_rotating_board(self, col: int, trow: int, orientation: str = "up") -> dict:
        if col < 0 or col >= self.width or trow < 0 or trow >= self.height:
            raise ValueError("旋转板格子超出地图范围")
        facing = coerce_facing("rotating_board", orientation)
        w, h = DEFAULT_ROTATING_BOARD_W, DEFAULT_ROTATING_BOARD_H
        # 朝向决定初始正面方向：上 0°、左 90°、下 180°、右 -90°。
        initial_angle = {"up": 0.0, "down": 180.0, "left": 90.0, "right": -90.0}[facing]
        # 以点击格中心放置，轴心默认在板中心，之后可在属性面板任意调整。
        x = (col + 0.5) * TILE_SIZE - w * 0.5
        y = (trow + 0.5) * TILE_SIZE - h * 0.5
        x, y = self._clamp_object_pos(x, y, w, h)
        obj = self._new_rect_object("rotating_board", x, y, w, h)
        set_property(obj, "pivotX", "float", x + w * 0.5)
        set_property(obj, "pivotY", "float", y + h * 0.5)
        set_property(obj, "angle", "float", initial_angle)
        set_property(obj, "speed", "float", DEFAULT_ROTATING_BOARD_SPEED)
        set_property(obj, "direction", "string", "ccw")
        return obj

    def delete_object(self, obj: dict) -> bool:
        try:
            self.objects.remove(obj)
            return True
        except ValueError:
            return False

    def _duplicate_offset(self, source: dict) -> tuple[float, float]:
        """为副本挑选一个不与平台/旋转板绑定的就近偏移（绑定由几何贴合决定）。"""
        x = _finite(source.get("x", 0.0))
        y = _finite(source.get("y", 0.0))
        w = _finite(source.get("width", 0.0))
        h = _finite(source.get("height", 0.0))
        candidates = (
            (TILE_SIZE, -TILE_SIZE),
            (-TILE_SIZE, -TILE_SIZE),
            (TILE_SIZE, TILE_SIZE),
            (-TILE_SIZE, TILE_SIZE),
            (2.0 * TILE_SIZE, 0.0),
            (-2.0 * TILE_SIZE, 0.0),
            (0.0, -2.0 * TILE_SIZE),
            (0.0, 2.0 * TILE_SIZE),
            (TILE_SIZE, 0.0),
            (-TILE_SIZE, 0.0),
            (0.0, -TILE_SIZE),
            (0.0, TILE_SIZE),
        )
        fallback: tuple[float, float] | None = None
        for dx, dy in candidates:
            nx = max(0.0, min(x + dx, max(0.0, self.pixel_width - w)))
            ny = max(0.0, min(y + dy, max(0.0, self.pixel_height - h)))
            offset = (nx - x, ny - y)
            probe = dict(source)
            probe["x"] = nx
            probe["y"] = ny
            if find_bound_platform(self, probe) is None:
                return offset
            if fallback is None:
                fallback = offset
        # 没有完全脱离平台的空位时，退回第一个候选偏移（仍会在状态栏提示）。
        return fallback if fallback is not None else candidates[0]

    def duplicate_object(self, obj: dict) -> list[dict]:
        """复制可放置对象：特殊地形（弹簧/尖刺/滑冰/蜂蜜/加速通道/虫洞对）、移动平台与旋转板。

        副本保留自身属性（power/damage/accel/方向/移动/旋转参数等），分配新 id；
        不复制对象绑定关系：
          - 特殊地形副本会被放到不再贴合移动平台/旋转板的就近位置；
          - 复制移动平台或旋转板时不会连同绑定在它上面的特殊地形一起复制。
        虫洞按对复制并使用新的 pair id，保证仍然成对。
        """
        kind = classify_object(obj)
        if kind not in SPECIAL_KINDS and kind not in KINEMATIC_KINDS:
            raise ValueError("只能复制特殊地形、滑冰、蜂蜜、移动平台或旋转板")
        sources = [obj]
        new_pair_id: int | None = None
        if kind == "wormhole":
            partner = self.wormhole_partner(obj)
            if partner is None:
                raise ValueError("虫洞必须成对后才能复制")
            sources = [obj, partner]
            new_pair_id = self._next_wormhole_pair_id()

        clones: list[dict] = []
        for source in sources:
            dx, dy = self._duplicate_offset(source)
            clone = copy.deepcopy(source)
            clone["id"] = self.alloc_object_id()
            clone["x"] = _finite(source.get("x", 0.0)) + dx
            clone["y"] = _finite(source.get("y", 0.0)) + dy
            if new_pair_id is not None:
                set_wormhole_pair_id(clone, new_pair_id)
            self.objects.append(clone)
            clones.append(clone)
        return clones

    def count_entities(self) -> int:
        return sum(1 for obj in self.objects if classify_object(obj) != "spawn")


# ---------------------------------------------------------------------------
# Tkinter editor UI
# ---------------------------------------------------------------------------


def enable_windows_dpi_awareness() -> None:
    """启用 Windows 高 DPI 感知（与 tools/weapon_sketch.py 一致）。"""
    if sys.platform != "win32":
        return
    try:
        set_awareness = ctypes.WinDLL("user32", use_last_error=True).SetProcessDpiAwarenessContext
        set_awareness.argtypes = [ctypes.c_void_p]
        set_awareness.restype = ctypes.c_bool
        # DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = -4
        if set_awareness(ctypes.c_void_p(-4)):
            return
        if ctypes.get_last_error() == 5:  # ERROR_ACCESS_DENIED：已设置过
            return
    except Exception:
        return


_USER32 = None


def _shift_key_down() -> bool:
    """检测物理 Shift 是否按下。

    Windows 的 Tk 8.6 会把“横向滚轮”也伪装成 <Shift-MouseWheel>，通过物理按键
    状态区分：按住 Shift 滚动 = 缩放，未按 Shift 的横向滚轮 = 水平平移。
    """
    if sys.platform != "win32":
        return True
    global _USER32
    try:
        if _USER32 is None:
            _USER32 = ctypes.WinDLL("user32", use_last_error=True)
        return (_USER32.GetAsyncKeyState(0x10) & 0x8000) != 0
    except Exception:
        return True


class MapEditorApp:
    def __init__(self, root: tk.Tk, mapdoc: MapDocument) -> None:
        self.root = root
        self.mapdoc = mapdoc
        self.selected: dict | None = None
        self.undo_stack: list[dict] = []
        self.redo_stack: list[dict] = []
        self.dirty = False

        # DPI 缩放：self.cell 为逻辑像素/格，画布绘制时乘 dpi_scale 转物理像素。
        self.dpi_scale = max(0.5, float(root.winfo_fpixels("1i")) / 96.0)
        self.cell = DEFAULT_CELL  # 逻辑像素/格（地图逻辑规格仍为 32px/格）
        self.mode_var = tk.StringVar(value="select")
        self.orientation_var = tk.StringVar(value="up")
        self.status_var = tk.StringVar(value="")
        self.coord_var = tk.StringVar(value="")
        self.size_var = tk.StringVar(value="")
        self._pending_wormhole: tuple[int, int, str] | None = None

        # 视图滚动区域与鼠标悬停（网格交点高亮）
        self._view_region = (0.0, 0.0, 1.0, 1.0)
        self._mouse_pos: tuple[int, int] | None = None
        self._hover_key: tuple[int, int, float, float] | None = None
        self._panning = False

        # 鼠标拖动状态
        self._paint_undo_pushed = False
        self._last_paint_cell: tuple[int, int, str] | None = None
        self._drag_obj: dict | None = None
        self._drag_offset = (0.0, 0.0)
        self._drag_undo_pushed = False

        # 对象列表/属性控件
        self._list_objects: list[dict] = []
        self._refreshing_list = False
        self.prop_vars: dict[str, tk.StringVar] = {}
        self._combo_maps: dict[str, dict[str, str]] = {}
        self.prop_kind = ""

        self._build_ui()
        self._bind_events()
        self._refresh_all()
        self._update_title()

    def _px(self, value: float) -> float:
        """逻辑像素（96dpi 基准）-> 当前 DPI 物理像素。"""
        return float(value) * self.dpi_scale

    def _cell_phys(self) -> float:
        """每个地图格子在画布上的物理像素尺寸。"""
        return self.cell * self.dpi_scale

    def _canvas_font(self, logical_px: float, weight: str = "normal") -> tuple:
        return (UI_FONT, -max(1, int(round(self._px(logical_px)))), weight)

    # --- UI construction ----------------------------------------------------

    def _build_ui(self) -> None:
        self.root.title("StickFight 地图编辑器")
        screen_w = self.root.winfo_screenwidth()
        screen_h = self.root.winfo_screenheight()
        window_w = min(
            round(self._px(1480)),
            max(min(800, screen_w), screen_w - round(self._px(40))),
        )
        window_h = min(
            round(self._px(820)),
            max(min(560, screen_h), screen_h - round(self._px(40))),
        )
        self.root.geometry(
            f"{window_w}x{window_h}+{round(self._px(10))}+{round(self._px(10))}"
        )
        self.root.minsize(
            min(round(self._px(1080)), window_w),
            min(round(self._px(660)), window_h),
        )

        style = ttk.Style(self.root)
        style.configure("Map.Treeview", rowheight=max(20, round(self._px(22))))
        style.configure("Tool.TRadiobutton", padding=(round(self._px(2)), round(self._px(2))))

        toolbar = ttk.Frame(self.root, padding=(round(self._px(8)), round(self._px(6))))
        toolbar.pack(side=tk.TOP, fill=tk.X)
        ttk.Button(toolbar, text="新建", command=self.cmd_new).pack(side=tk.LEFT, padx=2)
        ttk.Button(toolbar, text="打开…", command=self.cmd_open).pack(side=tk.LEFT, padx=2)
        ttk.Button(toolbar, text="保存", command=self.cmd_save).pack(side=tk.LEFT, padx=2)
        ttk.Button(toolbar, text="另存为…", command=self.cmd_save_as).pack(side=tk.LEFT, padx=2)
        ttk.Button(toolbar, text="地图尺寸…", command=self.cmd_map_size).pack(
            side=tk.LEFT, padx=2
        )
        ttk.Label(toolbar, textvariable=self.size_var, foreground=COLOR_MUTED).pack(
            side=tk.LEFT, padx=(4, 0)
        )
        ttk.Separator(toolbar, orient=tk.VERTICAL).pack(side=tk.LEFT, fill=tk.Y, padx=8)
        self.undo_button = ttk.Button(toolbar, text="撤销", command=self.cmd_undo)
        self.undo_button.pack(side=tk.LEFT, padx=2)
        self.redo_button = ttk.Button(toolbar, text="重做", command=self.cmd_redo)
        self.redo_button.pack(side=tk.LEFT, padx=2)
        ttk.Separator(toolbar, orient=tk.VERTICAL).pack(side=tk.LEFT, fill=tk.Y, padx=8)
        ttk.Button(toolbar, text="适应", command=self.fit_view).pack(side=tk.LEFT, padx=2)
        ttk.Button(toolbar, text="测试地图", command=self.cmd_test_map).pack(
            side=tk.RIGHT, padx=2
        )
        ttk.Label(
            toolbar,
            text="滚轮平移 · Shift+滚轮缩放 · 中键拖动平移 · Ctrl+Z/Y 撤销重做 · Ctrl+D 复制 · Delete 删除",
            foreground=COLOR_MUTED,
        ).pack(side=tk.RIGHT)

        status_bar = ttk.Frame(
            self.root, padding=(round(self._px(8)), round(self._px(4)))
        )
        status_bar.pack(side=tk.BOTTOM, fill=tk.X)
        ttk.Label(
            status_bar,
            textvariable=self.coord_var,
            anchor="e",
            foreground=COLOR_HOVER,
        ).pack(side=tk.RIGHT)
        ttk.Label(
            status_bar,
            textvariable=self.status_var,
            anchor="w",
            foreground=COLOR_TEXT,
        ).pack(side=tk.LEFT, fill=tk.X, expand=True)

        main = ttk.Frame(
            self.root, padding=(round(self._px(8)), 0, round(self._px(8)), round(self._px(4)))
        )
        main.pack(side=tk.TOP, fill=tk.BOTH, expand=True)

        # 左侧工具区
        left = ttk.Frame(main, width=round(self._px(190)))
        left.pack(side=tk.LEFT, fill=tk.Y, padx=(0, round(self._px(8))))
        left.pack_propagate(False)

        tools_box = ttk.LabelFrame(left, text="瓦片工具", padding=round(self._px(4)))
        tools_box.pack(side=tk.TOP, fill=tk.X, pady=(0, round(self._px(8))))
        for text, value in (
            ("选择 / 移动", "select"),
            ("实心块 solid", "paint_solid"),
            ("单向平台 one_way", "paint_oneway"),
            ("橡皮擦", "erase"),
        ):
            self._add_tool_button(tools_box, text, value)

        orient_box = ttk.LabelFrame(left, text="特殊地形/平台朝向", padding=round(self._px(4)))
        orient_box.pack(side=tk.TOP, fill=tk.X, pady=(0, round(self._px(8))))
        orient_row = ttk.Frame(orient_box)
        orient_row.pack(fill=tk.X)
        for text, value in (
            ("上", "up"),
            ("下", "down"),
            ("左", "left"),
            ("右", "right"),
        ):
            ttk.Radiobutton(
                orient_row,
                text=text,
                value=value,
                variable=self.orientation_var,
                command=self._on_orientation_changed,
            ).pack(side=tk.LEFT, expand=True)

        entity_box = ttk.LabelFrame(left, text="放置对象", padding=round(self._px(4)))
        entity_box.pack(side=tk.TOP, fill=tk.X)
        for text, value in (
            ("出生点 1 (spawn1)", "place_spawn1"),
            ("出生点 2 (spawn2)", "place_spawn2"),
            ("出生点 3 (spawn3)", "place_spawn3"),
            ("出生点 4 (spawn4)", "place_spawn4"),
            ("弹簧板 (spring)", "place_spring"),
            ("尖刺 (spike)", "place_spike"),
            ("滑冰地形 (ice)", "place_ice"),
            ("蜂蜜粘连 (honey)", "place_honey"),
            ("加速通道 (accel)", "place_accel"),
            ("移动平台", "place_platform"),
            ("旋转板", "place_rotating_board"),
            ("虫洞对 (wormhole)", "place_wormhole"),
        ):
            self._add_tool_button(entity_box, text, value)

        # 右侧对象列表与属性
        right = ttk.Frame(main, width=round(self._px(320)))
        right.pack(side=tk.RIGHT, fill=tk.Y, padx=(round(self._px(8)), 0))
        right.pack_propagate(False)

        list_box = ttk.LabelFrame(right, text="对象列表", padding=round(self._px(4)))
        list_box.pack(side=tk.TOP, fill=tk.X)
        list_frame = ttk.Frame(list_box)
        list_frame.pack(fill=tk.X)
        self.object_tree = ttk.Treeview(
            list_frame,
            columns=("label",),
            show="headings",
            height=11,
            selectmode="browse",
            style="Map.Treeview",
        )
        self.object_tree.heading("label", text="对象", anchor="w")
        self.object_tree.column(
            "label", anchor="w", stretch=True, width=max(100, round(self._px(280)))
        )
        obj_scroll = ttk.Scrollbar(list_frame, orient=tk.VERTICAL, command=self.object_tree.yview)
        self.object_tree.configure(yscrollcommand=obj_scroll.set)
        self.object_tree.pack(side=tk.LEFT, fill=tk.X, expand=True)
        obj_scroll.pack(side=tk.RIGHT, fill=tk.Y)
        self.object_tree.bind("<<TreeviewSelect>>", self._on_tree_select)

        edit_row = ttk.Frame(list_box)
        edit_row.pack(fill=tk.X, pady=(round(self._px(4)), 0))
        ttk.Button(edit_row, text="复制 (Ctrl+D)", command=self.duplicate_selected).pack(
            side=tk.LEFT, fill=tk.X, expand=True, padx=(0, round(self._px(2)))
        )
        ttk.Button(edit_row, text="删除 (Del)", command=self.delete_selected).pack(
            side=tk.LEFT, fill=tk.X, expand=True, padx=(round(self._px(2)), 0)
        )

        self.prop_panel = ttk.LabelFrame(right, text="选中对象属性", padding=round(self._px(6)))
        self.prop_panel.pack(side=tk.TOP, fill=tk.X, pady=(round(self._px(8)), 0))
        self.prop_frame = ttk.Frame(self.prop_panel)
        self.prop_frame.pack(fill=tk.X)

        # 中央地图画布
        center = ttk.Frame(main)
        center.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        self.canvas = tk.Canvas(center, bg=COLOR_BG, highlightthickness=0)
        hscroll = ttk.Scrollbar(center, orient=tk.HORIZONTAL, command=self.canvas.xview)
        vscroll = ttk.Scrollbar(center, orient=tk.VERTICAL, command=self.canvas.yview)
        self.canvas.configure(xscrollcommand=hscroll.set, yscrollcommand=vscroll.set)
        self.canvas.grid(row=0, column=0, sticky="nsew")
        vscroll.grid(row=0, column=1, sticky="ns")
        hscroll.grid(row=1, column=0, sticky="ew")
        center.rowconfigure(0, weight=1)
        center.columnconfigure(0, weight=1)

    def _add_tool_button(self, parent: tk.Misc, text: str, value: str) -> None:
        rb = ttk.Radiobutton(
            parent,
            text=text,
            value=value,
            variable=self.mode_var,
            style="Tool.TRadiobutton",
            command=self._on_mode_changed,
        )
        rb.pack(fill=tk.X, anchor="w", pady=0)

    def _bind_events(self) -> None:
        self.canvas.bind("<ButtonPress-1>", self._on_mouse_down)
        self.canvas.bind("<B1-Motion>", self._on_mouse_drag)
        self.canvas.bind("<ButtonRelease-1>", self._on_mouse_up)
        self.canvas.bind("<Motion>", self._on_mouse_move)
        self.canvas.bind("<Leave>", self._on_mouse_leave)
        self.canvas.bind("<ButtonPress-2>", self._on_pan_press)
        self.canvas.bind("<B2-Motion>", self._on_pan_drag)
        self.canvas.bind("<ButtonRelease-2>", self._on_pan_release)
        self.canvas.bind("<MouseWheel>", self._on_mouse_wheel)
        self.canvas.bind("<Shift-MouseWheel>", self._on_shift_mouse_wheel)
        self.canvas.bind("<Configure>", self._on_canvas_configure)
        self.root.bind("<Delete>", self._on_delete_key)
        self.root.bind("<Control-d>", self._on_duplicate_key)
        self.root.bind("<Control-D>", self._on_duplicate_key)
        self.root.bind("<Control-z>", self._on_undo_key)
        self.root.bind("<Control-Z>", self._on_undo_key)
        self.root.bind("<Control-y>", self._on_redo_key)
        self.root.bind("<Control-Y>", self._on_redo_key)
        self.root.bind("<Control-s>", self._on_save_key)
        self.root.bind("<Control-S>", self._on_save_key)
        self.root.bind("<Control-o>", self._on_open_key)
        self.root.bind("<Control-O>", self._on_open_key)
        self.root.bind("<Control-n>", self._on_new_key)
        self.root.bind("<Control-N>", self._on_new_key)
        self.root.bind("<Escape>", self._on_escape_key)
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)

    # --- Small helpers ------------------------------------------------------

    def _set_status(self, text: str) -> None:
        self.status_var.set(text)

    def _update_title(self) -> None:
        name = self.mapdoc.path.name if self.mapdoc.path is not None else "未命名.tmj"
        mark = " *" if self.dirty else ""
        self.size_var.set(f"{self.mapdoc.width}×{self.mapdoc.height} 格")
        self.root.title(
            f"StickFight 地图编辑器 - {name} ({self.mapdoc.width}×{self.mapdoc.height}){mark}"
        )

    def _set_dirty(self, dirty: bool = True) -> None:
        self.dirty = dirty
        self._update_title()

    def _focus_in_text(self) -> bool:
        widget = self.root.focus_get()
        return isinstance(widget, (tk.Entry, ttk.Entry, tk.Spinbox, ttk.Combobox, tk.Text))

    def _map_to_canvas(self, x: float, y: float) -> tuple[float, float]:
        scale = self._cell_phys() / float(TILE_SIZE)
        return x * scale, y * scale

    def _screen_to_map(self, sx: float, sy: float) -> tuple[float, float]:
        cx = self.canvas.canvasx(sx)
        cy = self.canvas.canvasy(sy)
        scale = float(TILE_SIZE) / self._cell_phys()
        return cx * scale, cy * scale

    def _canvas_to_map(self, event: tk.Event) -> tuple[float, float]:
        return self._screen_to_map(event.x, event.y)

    def _cell_at(self, x: float, y: float) -> tuple[int, int]:
        col = max(0, min(self.mapdoc.width - 1, int(math.floor(x / TILE_SIZE))))
        trow = max(0, min(self.mapdoc.height - 1, int(math.floor(y / TILE_SIZE))))
        return col, trow

    # --- Undo / redo / document reset ---------------------------------------

    def _push_undo(self) -> None:
        self.undo_stack.append(copy.deepcopy(self.mapdoc.doc))
        if len(self.undo_stack) > MAX_UNDO:
            self.undo_stack.pop(0)
        self.redo_stack.clear()
        self._set_dirty(True)
        self._update_undo_buttons()

    def _restore_doc(self, doc: dict) -> None:
        old_path = self.mapdoc.path
        self.mapdoc = MapDocument(copy.deepcopy(doc), old_path)
        self.selected = None
        self._pending_wormhole = None
        self._drag_obj = None
        self._last_paint_cell = None
        self._refresh_all()
        self._set_dirty(True)

    def _update_undo_buttons(self) -> None:
        self.undo_button.configure(state=("normal" if self.undo_stack else "disabled"))
        self.redo_button.configure(state=("normal" if self.redo_stack else "disabled"))

    def cmd_undo(self) -> None:
        if not self.undo_stack:
            return
        self.redo_stack.append(copy.deepcopy(self.mapdoc.doc))
        doc = self.undo_stack.pop()
        self._restore_doc(doc)
        self._set_status("已撤销")

    def cmd_redo(self) -> None:
        if not self.redo_stack:
            return
        self.undo_stack.append(copy.deepcopy(self.mapdoc.doc))
        doc = self.redo_stack.pop()
        self._restore_doc(doc)
        self._set_status("已重做")

    # --- File commands ------------------------------------------------------

    def _confirm_discard(self) -> bool:
        if not self.dirty:
            return True
        answer = messagebox.askyesnocancel("未保存修改", "当前地图有未保存修改，是否保存？")
        if answer is None:
            return False
        if answer:
            return self.cmd_save()
        return True

    def cmd_new(self) -> None:
        if not self._confirm_discard():
            return
        self.mapdoc = MapDocument.new()
        self.selected = None
        self._pending_wormhole = None
        self.undo_stack.clear()
        self.redo_stack.clear()
        self._refresh_all()
        self._set_dirty(False)
        self._refresh_toolbar()
        self._set_status(f"已新建 {self.mapdoc.width}×{self.mapdoc.height} 地图")

    def _refresh_toolbar(self) -> None:
        self.size_var.set(f"{self.mapdoc.width}×{self.mapdoc.height} 格")
        self._update_title()

    def _apply_map_size(self, width: object, height: object) -> bool:
        """应用新的地图尺寸（格），支持撤销/重做；非法或未变化时返回 False。"""
        try:
            new_w, new_h = validate_map_size(width, height)
        except ValueError as exc:
            messagebox.showerror("地图尺寸无效", str(exc))
            self._set_status(f"地图尺寸无效：{exc}")
            return False
        if new_w == self.mapdoc.width and new_h == self.mapdoc.height:
            self._set_status(f"地图尺寸未变化（{new_w}×{new_h}）")
            return False
        old_w, old_h = self.mapdoc.width, self.mapdoc.height
        self._push_undo()
        self.mapdoc.set_size(new_w, new_h)
        self._set_dirty(True)
        self._refresh_all()
        self._set_status(
            f"地图尺寸已从 {old_w}×{old_h} 改为 {new_w}×{new_h} 格（左侧/底边对齐）"
        )
        return True

    def cmd_map_size(self) -> None:
        dialog = tk.Toplevel(self.root)
        dialog.title("地图尺寸")
        dialog.transient(self.root)
        dialog.resizable(False, False)

        width_var = tk.StringVar(value=str(self.mapdoc.width))
        height_var = tk.StringVar(value=str(self.mapdoc.height))
        frame = ttk.Frame(dialog, padding=round(self._px(12)))
        frame.pack(fill=tk.BOTH, expand=True)

        ttk.Label(frame, text=f"宽（格，{MAP_MIN_W}..{MAP_MAX_W}）").grid(
            row=0, column=0, sticky="w", pady=round(self._px(4))
        )
        width_spin = ttk.Spinbox(
            frame,
            from_=MAP_MIN_W,
            to=MAP_MAX_W,
            textvariable=width_var,
            width=8,
            justify="right",
        )
        width_spin.grid(row=0, column=1, sticky="ew", padx=(round(self._px(8)), 0))
        ttk.Label(frame, text=f"高（格，{MAP_MIN_H}..{MAP_MAX_H}）").grid(
            row=1, column=0, sticky="w", pady=round(self._px(4))
        )
        height_spin = ttk.Spinbox(
            frame,
            from_=MAP_MIN_H,
            to=MAP_MAX_H,
            textvariable=height_var,
            width=8,
            justify="right",
        )
        height_spin.grid(row=1, column=1, sticky="ew", padx=(round(self._px(8)), 0))

        preview_var = tk.StringVar()

        def refresh_preview(*_args) -> None:
            try:
                w, h = validate_map_size(width_var.get(), height_var.get())
            except ValueError:
                preview_var.set("请输入合法格数（宽 1..40，高 1..22）")
                return
            preview_var.set(f"像素尺寸：{w * TILE_SIZE} × {h * TILE_SIZE}")

        ttk.Label(frame, textvariable=preview_var, foreground=COLOR_MUTED).grid(
            row=2, column=0, columnspan=2, sticky="w", pady=(round(self._px(6)), round(self._px(2)))
        )
        ttk.Label(
            frame,
            text="缩放时保持左下角对齐：收起会裁掉上方/右侧，扩展会向上/向右增加空间。",
            foreground=COLOR_MUTED,
            wraplength=round(self._px(330)),
        ).grid(row=3, column=0, columnspan=2, sticky="w", pady=(0, round(self._px(8))))

        def apply_and_close(_event=None):
            if self._apply_map_size(width_var.get(), height_var.get()):
                dialog.destroy()
            return "break"

        button_row = ttk.Frame(frame)
        button_row.grid(row=4, column=0, columnspan=2, sticky="ew")
        ttk.Button(button_row, text="应用尺寸", command=apply_and_close).pack(
            side=tk.RIGHT, padx=(round(self._px(6)), 0)
        )
        ttk.Button(button_row, text="取消", command=dialog.destroy).pack(side=tk.RIGHT)

        width_var.trace_add("write", refresh_preview)
        height_var.trace_add("write", refresh_preview)
        width_spin.bind("<Return>", apply_and_close)
        width_spin.bind("<KP_Enter>", apply_and_close)
        height_spin.bind("<Return>", apply_and_close)
        height_spin.bind("<KP_Enter>", apply_and_close)
        dialog.bind("<Escape>", lambda _event: dialog.destroy())
        refresh_preview()

        dialog.update_idletasks()
        x = self.root.winfo_rootx() + max(0, (self.root.winfo_width() - dialog.winfo_width()) // 2)
        y = self.root.winfo_rooty() + max(0, (self.root.winfo_height() - dialog.winfo_height()) // 3)
        dialog.geometry(f"+{x}+{y}")
        dialog.grab_set()
        width_spin.focus_set()
        width_spin.selection_range(0, tk.END)

    def cmd_open(self) -> None:
        if not self._confirm_discard():
            return
        filename = filedialog.askopenfilename(
            title="打开 Tiled 地图",
            filetypes=[("Tiled JSON 地图", "*.tmj *.json"), ("所有文件", "*.*")],
            initialdir=str(self._default_dir()),
        )
        if not filename:
            return
        try:
            self.mapdoc = MapDocument.load(filename)
        except ValueError as exc:
            messagebox.showerror("打开失败", str(exc))
            return
        self.selected = None
        self._pending_wormhole = None
        self.undo_stack.clear()
        self.redo_stack.clear()
        self._refresh_all()
        self._set_dirty(False)
        self._set_status(f"已打开 {Path(filename).name}")

    def cmd_save(self) -> bool:
        if self.mapdoc.path is None:
            return self.cmd_save_as()
        try:
            self.mapdoc.save()
        except ValueError as exc:
            messagebox.showerror("保存失败", str(exc))
            return False
        self._set_dirty(False)
        self._set_status(f"已保存 {self.mapdoc.path}")
        return True

    def cmd_save_as(self) -> bool:
        filename = filedialog.asksaveasfilename(
            title="另存为 Tiled 地图",
            defaultextension=".tmj",
            filetypes=[("Tiled JSON 地图", "*.tmj"), ("所有文件", "*.*")],
            initialdir=str(self._default_dir()),
            initialfile=self.mapdoc.path.name if self.mapdoc.path else "map.tmj",
        )
        if not filename:
            return False
        try:
            self.mapdoc.save(filename)
        except ValueError as exc:
            messagebox.showerror("保存失败", str(exc))
            return False
        self._set_dirty(False)
        self._set_status(f"已保存 {self.mapdoc.path}")
        return True

    @staticmethod
    def _default_dir() -> Path:
        candidate = Path(__file__).resolve().parent.parent / "assets" / "maps"
        return candidate if candidate.exists() else Path.cwd()

    @staticmethod
    def _find_game_exe() -> Path | None:
        """查找游戏本体：打包目录的 StickFight.exe，或仓库 build 下的 Release/Debug 构建。"""
        root = Path(__file__).resolve().parent.parent
        for candidate in (
            root / "StickFight.exe",
            root / "build" / "bin" / "Release" / "StickFight.exe",
            root / "build" / "bin" / "Debug" / "StickFight.exe",
        ):
            if candidate.is_file():
                return candidate
        return None

    def cmd_test_map(self) -> None:
        """先保存地图，再启动游戏本体以 `map <name>` 参数进入 3 Bot 地图测试模式。"""
        if not self.cmd_save():
            return
        map_path = self.mapdoc.path
        if map_path is None:
            return
        exe = self._find_game_exe()
        if exe is None:
            messagebox.showerror(
                "找不到游戏本体",
                "未找到 StickFight.exe。\n请先构建游戏（Release 或 Debug）后再测试地图。",
            )
            return
        try:
            subprocess.Popen(
                [str(exe), "map", str(map_path.resolve())],
                cwd=str(exe.parent),
            )
        except OSError as exc:
            messagebox.showerror("启动游戏失败", str(exc))
            return
        self._set_status(f"已保存并用 3 Bot 测试模式启动游戏：{map_path.name}（Bot 静止）")

    # --- Event wrappers -----------------------------------------------------

    def _cancel_pending_wormhole(self) -> None:
        if self._pending_wormhole is not None:
            self._pending_wormhole = None
            self._redraw_objects_layer()

    def _on_orientation_changed(self) -> None:
        self._cancel_pending_wormhole()
        facing = normalize_facing(self.orientation_var.get()) or "up"
        label = FACING_LABELS[facing]
        self._set_status(
            f"特殊地形/移动平台/旋转板朝向：{label} ({facing})（弹簧/尖刺/滑冰/蜂蜜/加速通道/虫洞对/移动平台/旋转板）"
        )

    def _on_mode_changed(self) -> None:
        mode = self.mode_var.get()
        if not mode.startswith("place_wormhole"):
            self._cancel_pending_wormhole()
        descriptions = {
            "select": "选择/移动对象：点击对象选中并拖动，Ctrl+D 复制对象（不含绑定），Delete 删除",
            "paint_solid": "绘制实心块：在格子内按下并拖动连续绘制",
            "paint_oneway": "绘制单向平台：在格子内按下并拖动连续绘制",
            "erase": "橡皮擦：清除格子内的实心块/单向平台",
            "place_spawn1": "放置出生点 1（spawn1）",
            "place_spawn2": "放置出生点 2（spawn2）",
            "place_spawn3": "放置出生点 3（spawn3）",
            "place_spawn4": "放置出生点 4（spawn4）",
            "place_spring": "放置弹簧板（按所选上/下/左/右朝向贴格边摆放，可贴在移动平台/旋转板任意边）",
            "place_spike": "放置尖刺（按所选上/下/左/右朝向贴格边摆放，可贴在移动平台/旋转板任意边）",
            "place_ice": "放置滑冰地形（按所选上/下/左/右朝向贴格边摆放，角色踩上后降低摩擦并保持滑行惯性）",
            "place_honey": "放置蜂蜜粘连地形（按所选上/下/左/右朝向贴格边摆放，接触角色移动/跳跃变慢并被持续拖拽）",
            "place_accel": "放置加速通道（长条渐变，按所选上/下/左/右朝向摆放）",
            "place_platform": "放置移动平台（按所选上/下/左/右朝向贴格边摆放，横 96×14 / 竖 14×96）",
            "place_rotating_board": "放置旋转板（朝向设为初始正面方向，默认轴心在板中心；属性面板可设置绝对轴心、角度、速度与顺/逆时针，另有“自身轴心”快捷按钮）",
            "place_wormhole": "放置虫洞对：依次点击两个格子，自动配对为一对（上/下为横放，左/右为竖放）",
        }
        self._set_status(descriptions.get(mode, ""))

    # --- 视图缩放 / 平移 / 网格交点悬停 -----------------------------------

    def _current_zoom_index(self) -> int:
        if self.cell in ZOOM_LEVELS:
            return ZOOM_LEVELS.index(self.cell)
        return min(range(len(ZOOM_LEVELS)), key=lambda i: abs(ZOOM_LEVELS[i] - self.cell))

    def _view_origin(self) -> tuple[float, float]:
        return float(self.canvas.canvasx(0)), float(self.canvas.canvasy(0))

    def _scroll_origin(self, left: float, top: float) -> None:
        x0, y0, x1, y1 = self._view_region
        view_w = max(1.0, float(self.canvas.winfo_width()))
        view_h = max(1.0, float(self.canvas.winfo_height()))
        max_left = max(x0, x1 - view_w)
        max_top = max(y0, y1 - view_h)
        left = max(x0, min(left, max_left))
        top = max(y0, min(top, max_top))
        self.canvas.xview_moveto((left - x0) / max(1e-6, x1 - x0))
        self.canvas.yview_moveto((top - y0) / max(1e-6, y1 - y0))

    def _update_scrollregion(self) -> None:
        scale = self._cell_phys() / float(TILE_SIZE)
        width_px = self.mapdoc.pixel_width * scale
        height_px = self.mapdoc.pixel_height * scale
        view_w = float(self.canvas.winfo_width())
        view_h = float(self.canvas.winfo_height())
        pad_x = max(0.0, (view_w - width_px) * 0.5) if view_w > 2.0 else 0.0
        pad_y = max(0.0, (view_h - height_px) * 0.5) if view_h > 2.0 else 0.0
        self._view_region = (-pad_x, -pad_y, width_px + pad_x, height_px + pad_y)
        self.canvas.configure(scrollregion=self._view_region)

    def _on_canvas_configure(self, _event=None) -> None:
        self._update_scrollregion()
        self._refresh_hover()

    def _zoom_to_level(self, index: int, anchor_x: float, anchor_y: float) -> bool:
        index = max(0, min(len(ZOOM_LEVELS) - 1, index))
        new_cell = ZOOM_LEVELS[index]
        if new_cell == self.cell:
            return False
        map_x, map_y = self._screen_to_map(anchor_x, anchor_y)
        self.cell = new_cell
        self.redraw()
        scale = self._cell_phys() / float(TILE_SIZE)
        self._scroll_origin(map_x * scale - anchor_x, map_y * scale - anchor_y)
        self._refresh_hover(force=True)
        return True

    def _zoom_by_wheel_direction(self, direction: int, anchor_x: float, anchor_y: float) -> str:
        index = self._current_zoom_index()
        if not self._zoom_to_level(index + direction, anchor_x, anchor_y):
            self._set_status("已达到最大缩放" if direction > 0 else "已达到最小缩放")
        return "break"

    def _wheel_notches(self, event: tk.Event) -> float:
        delta = float(getattr(event, "delta", 0) or 0)
        if delta == 0.0:
            return 0.0
        if sys.platform == "darwin":
            return delta
        notches = delta / 120.0
        # 部分平台/驱动可能发送更细的步进，保留最小一档方向。
        if 0.0 < abs(notches) < 1.0:
            return math.copysign(1.0, notches)
        return notches

    def _pan_by_wheel_notches(self, notches: float, horizontal: bool) -> str:
        if abs(notches) < 1e-6:
            return "break"
        left, top = self._view_origin()
        distance = notches * PAN_STEP_LOGICAL_PX * self.dpi_scale
        if horizontal:
            self._scroll_origin(left - distance, top)
        else:
            self._scroll_origin(left, top - distance)
        self._refresh_hover()
        return "break"

    def _pan_by_wheel_direction(self, direction: int, horizontal: bool) -> str:
        return self._pan_by_wheel_notches(float(direction), horizontal)

    def _on_mouse_wheel(self, event: tk.Event) -> str:
        if int(getattr(event, "state", 0)) & 0x0001:
            return self._on_shift_mouse_wheel(event)
        return self._pan_by_wheel_notches(self._wheel_notches(event), False)

    def _on_shift_mouse_wheel(self, event: tk.Event) -> str:
        if sys.platform == "win32" and not _shift_key_down():
            # 未按物理 Shift：这是横向滚轮（Tk 8.6 Windows 伪装成 Shift-MouseWheel）。
            return self._pan_by_wheel_notches(self._wheel_notches(event), True)
        direction = 1 if float(getattr(event, "delta", 0) or 0) > 0.0 else -1
        return self._zoom_by_wheel_direction(direction, event.x, event.y)

    def fit_view(self) -> None:
        view_w = float(self.canvas.winfo_width())
        view_h = float(self.canvas.winfo_height())
        if view_w <= 2.0 or view_h <= 2.0:
            view_w, view_h = 900.0 * self.dpi_scale, 650.0 * self.dpi_scale
        margin = self._px(28.0)
        usable_w = max(1.0, view_w - 2.0 * margin)
        usable_h = max(1.0, view_h - 2.0 * margin)
        fit_cell = min(
            usable_w / max(1, self.mapdoc.width),
            usable_h / max(1, self.mapdoc.height),
        ) / self.dpi_scale
        chosen = ZOOM_LEVELS[0]
        for level in ZOOM_LEVELS:
            if level <= fit_cell + 1e-6:
                chosen = level
            else:
                break
        self.cell = max(ZOOM_MIN, min(ZOOM_MAX, chosen))
        self.redraw()
        scale = self._cell_phys() / float(TILE_SIZE)
        width_px = self.mapdoc.pixel_width * scale
        height_px = self.mapdoc.pixel_height * scale
        self._scroll_origin((width_px - view_w) * 0.5, (height_px - view_h) * 0.5)
        self._refresh_hover(force=True)
        self._set_status("已适应窗口")

    def _on_pan_press(self, event: tk.Event) -> str:
        self.canvas.focus_set()
        self._panning = True
        self.canvas.scan_mark(event.x, event.y)
        self.canvas.configure(cursor="fleur")
        return "break"

    def _on_pan_drag(self, event: tk.Event) -> str:
        if self._panning:
            self.canvas.scan_dragto(event.x, event.y, gain=1)
            self._mouse_pos = (event.x, event.y)
            self._refresh_hover()
        return "break"

    def _on_pan_release(self, event: tk.Event) -> str:
        self._panning = False
        self.canvas.configure(cursor="")
        self._mouse_pos = (event.x, event.y)
        self._refresh_hover()
        return "break"

    def _on_mouse_move(self, event: tk.Event) -> None:
        self._mouse_pos = (event.x, event.y)
        self._refresh_hover()

    def _on_mouse_leave(self, _event=None) -> None:
        self._mouse_pos = None
        self._refresh_hover()

    def _refresh_hover(self, force: bool = False) -> None:
        canvas = self.canvas
        if self._mouse_pos is None:
            if self._hover_key is not None or force:
                canvas.delete("hover")
                self._hover_key = None
                self.coord_var.set("")
            return
        sx, sy = self._mouse_pos
        cell_px = self._cell_phys()
        if cell_px <= 1e-6:
            return
        cx = canvas.canvasx(sx)
        cy = canvas.canvasy(sy)
        col = int(round(cx / cell_px))
        trow = int(round(cy / cell_px))
        point: tuple[int, int] | None = None
        ix = iy = 0.0
        if 0 <= col <= self.mapdoc.width and 0 <= trow <= self.mapdoc.height:
            ix = col * cell_px
            iy = trow * cell_px
            threshold = max(2.0, min(self._px(HOVER_SNAP_LOGICAL_PX), cell_px * 0.45))
            if math.hypot(cx - ix, cy - iy) <= threshold:
                point = (col * TILE_SIZE, trow * TILE_SIZE)
        key = None if point is None else (point[0], point[1], ix, iy)
        if not force and key == self._hover_key:
            return
        self._hover_key = key
        canvas.delete("hover")
        if point is None:
            self.coord_var.set("")
            return
        self.coord_var.set(f"坐标：({point[0]}, {point[1]})")
        radius = max(3.0, self._px(4.5))
        outline_w = max(1, int(round(self._px(1.5))))
        canvas.create_oval(
            ix - radius,
            iy - radius,
            ix + radius,
            iy + radius,
            fill=COLOR_HOVER,
            outline="#ffffff",
            width=outline_w,
            tags=("hover",),
        )

    def _on_delete_key(self, _event=None):
        if self._focus_in_text():
            return None
        self.delete_selected()
        return "break"

    def _on_duplicate_key(self, _event=None):
        if self._focus_in_text():
            return None
        self.duplicate_selected()
        return "break"

    def _on_escape_key(self, _event=None):
        if self._pending_wormhole is not None:
            self._cancel_pending_wormhole()
            self._set_status("已取消放置虫洞对")
            return "break"
        return None

    def _on_undo_key(self, _event=None):
        if self._focus_in_text():
            return None
        self.cmd_undo()
        return "break"

    def _on_redo_key(self, _event=None):
        if self._focus_in_text():
            return None
        self.cmd_redo()
        return "break"

    def _on_save_key(self, _event=None):
        self.cmd_save()
        return "break"

    def _on_open_key(self, _event=None):
        self.cmd_open()
        return "break"

    def _on_new_key(self, _event=None):
        self.cmd_new()
        return "break"

    def _on_close(self) -> None:
        if not self._confirm_discard():
            return
        self.root.destroy()

    # --- Refresh ------------------------------------------------------------

    def _refresh_all(self, objects_only: bool = False) -> None:
        self._refresh_toolbar()
        self._refresh_object_list()
        self._rebuild_properties()
        self._update_undo_buttons()
        if objects_only:
            self._redraw_objects_layer()
        else:
            self.redraw()

    def _bound_platform(self, obj: dict) -> dict | None:
        return find_bound_platform(self.mapdoc, obj)

    def _bound_specials(self, platform: dict) -> list[dict]:
        bound: list[dict] = []
        for obj in self.mapdoc.objects:
            if isinstance(obj, dict) and classify_object(obj) in SPECIAL_KINDS:
                if find_bound_platform(self.mapdoc, obj) is platform:
                    bound.append(obj)
        return bound

    def _binding_suffix(self, obj: dict) -> str:
        platform = self._bound_platform(obj)
        if platform is None:
            return ""
        return f" [绑定 {platform_kind_label(platform)}#{platform.get('id', '?')}]"

    def _object_label(self, obj: dict) -> str:
        kind = classify_object(obj)
        x = _finite(obj.get("x", 0.0))
        y = _finite(obj.get("y", 0.0))
        orient = (
            FACING_LABELS[object_facing(obj, kind)]
            if kind in SPECIAL_KINDS or kind == "moving_platform"
            else ""
        )
        if kind == "spawn":
            index = parse_spawn_index(obj)
            return f"spawn{index + 1 if index >= 0 else '?'}  ({format_number(x)}, {format_number(y)})"
        if kind == "spring":
            return (
                f"弹簧[{orient}] ({format_number(x)}, {format_number(y)}) "
                f"P={format_number(property_number(obj, 'power', DEFAULT_SPRING_POWER))}"
                + self._binding_suffix(obj)
            )
        if kind == "spike":
            return (
                f"尖刺[{orient}] ({format_number(x)}, {format_number(y)}) "
                f"D={format_number(property_number(obj, 'damage', DEFAULT_SPIKE_DAMAGE))}"
                + self._binding_suffix(obj)
            )
        if kind == "ice":
            return (
                f"滑冰[{orient}] ({format_number(x)}, {format_number(y)})"
                + self._binding_suffix(obj)
            )
        if kind == "honey":
            return (
                f"蜂蜜粘连[{orient}] ({format_number(x)}, {format_number(y)})"
                + self._binding_suffix(obj)
            )
        if kind == "accel_lane":
            return (
                f"加速通道[{orient}] ({format_number(x)}, {format_number(y)}) "
                f"A={format_number(property_number_any(obj, ('accel', 'acceleration', 'power', 'strength'), DEFAULT_ACCEL_POWER))}"
                + self._binding_suffix(obj)
            )
        if kind == "wormhole":
            pair_id = wormhole_pair_id(obj)
            return (
                f"虫洞对#{pair_id}[{orient}] ({format_number(x)}, {format_number(y)})"
                + self._binding_suffix(obj)
            )
        if kind == "rotating_board":
            px, py = rotating_board_pivot(obj)
            arrow = "CCW" if rotating_board_direction(obj) == "ccw" else "CW"
            facing = FACING_LABELS[rotating_board_facing(obj)]
            bound_count = len(self._bound_specials(obj))
            bound_text = f" [绑定地形 {bound_count}]" if bound_count else ""
            return (
                f"旋转板[朝向{facing}/{arrow}] ({format_number(x)}, {format_number(y)}) "
                f"{format_number(rotating_board_angle(obj))}° "
                f"{format_number(rotating_board_speed(obj))}°/s "
                f"轴心({format_number(px)}, {format_number(py)}){bound_text}"
            )
        if kind == "moving_platform":
            dx = property_number(obj, "dx", 0.0)
            dy = property_number(obj, "dy", 0.0)
            bound_count = len(self._bound_specials(obj))
            bound_text = f" [绑定地形 {bound_count}]" if bound_count else ""
            return (
                f"移动平台#{obj.get('id', '?')}[{orient}] ({format_number(x)}, {format_number(y)}) "
                f"d=({format_number(dx)}, {format_number(dy)}){bound_text}"
            )
        name = obj.get("name", "") or "(未命名)"
        return f"未知: {name}"

    def _refresh_object_list(self) -> None:
        self._refreshing_list = True
        try:
            for item in self.object_tree.get_children():
                self.object_tree.delete(item)
            self._list_objects = list(self.mapdoc.objects)
            for index, obj in enumerate(self._list_objects):
                self.object_tree.insert("", tk.END, iid=str(index), values=(self._object_label(obj),))
            if self.selected in self._list_objects:
                index = self._list_objects.index(self.selected)
                self.object_tree.selection_set(str(index))
                self.object_tree.see(str(index))
            else:
                self.selected = None
        finally:
            self._refreshing_list = False

    def _on_tree_select(self, _event=None) -> None:
        if self._refreshing_list:
            return
        selection = self.object_tree.selection()
        if not selection:
            return
        try:
            index = int(selection[0])
        except ValueError:
            return
        if 0 <= index < len(self._list_objects):
            self.selected = self._list_objects[index]
            self._rebuild_properties()
            self._redraw_objects_layer()

    def _clear_frame(self, frame: tk.Misc) -> None:
        for child in frame.winfo_children():
            child.destroy()

    def _rebuild_properties(self) -> None:
        self._clear_frame(self.prop_frame)
        self.prop_vars = {}
        self._combo_maps = {}
        self.prop_kind = ""
        if self.selected is None:
            ttk.Label(self.prop_frame, text="尚未选中对象", foreground=COLOR_MUTED).pack(
                anchor="w"
            )
            return

        kind = classify_object(self.selected)
        self.prop_kind = kind
        if kind == "unknown":
            ttk.Label(
                self.prop_frame,
                text="未知对象（保存时原样保留，可用删除按钮移除）",
                wraplength=round(self._px(292)),
                foreground=COLOR_MUTED,
            ).pack(anchor="w")
            return

        if kind == "spawn":
            fields = [
                ("spawn_index", "出生点编号 (1..4)"),
                ("x", "X (px)"),
                ("y", "Y (px)"),
            ]
        elif kind == "spring":
            fields = [
                ("x", "X (px)"),
                ("y", "Y (px)"),
                ("width", "宽 (px)"),
                ("height", "高 (px)"),
                ("orientation", "朝向 orientation"),
                ("dx", "方向 dx (Tiled)"),
                ("dy", "方向 dy (Tiled, 下为正)"),
                ("power", "弹射速度 power"),
            ]
        elif kind == "spike":
            fields = [
                ("x", "X (px)"),
                ("y", "Y (px)"),
                ("width", "宽 (px)"),
                ("height", "高 (px)"),
                ("orientation", "朝向 orientation"),
                ("dx", "尖端方向 dx (Tiled)"),
                ("dy", "尖端方向 dy (Tiled, 下为正)"),
                ("damage", "伤害 damage"),
            ]
        elif kind in ("ice", "honey"):
            fields = [
                ("x", "X (px)"),
                ("y", "Y (px)"),
                ("width", "宽 (px)"),
                ("height", "高 (px)"),
                ("orientation", "朝向 orientation"),
            ]
        elif kind == "accel_lane":
            fields = [
                ("x", "X (px)"),
                ("y", "Y (px)"),
                ("width", "宽 (px)"),
                ("height", "高 (px)"),
                ("orientation", "朝向 orientation"),
                ("dx", "风向 dx (Tiled)"),
                ("dy", "风向 dy (Tiled, 下为正)"),
                ("accel", "加速度 accel (px/s²)"),
                ("maxSpeed", "最高速度 maxSpeed (px/s)"),
            ]
        elif kind == "wormhole":
            fields = [
                ("x", "X (px)"),
                ("y", "Y (px)"),
                ("width", "宽 (px)"),
                ("height", "高 (px)"),
                ("orientation", "摆放 orientation"),
            ]
        elif kind == "rotating_board":
            fields = [
                ("x", "X (px)"),
                ("y", "Y (px)"),
                ("width", "宽 (px)"),
                ("height", "高 (px)"),
                ("orientation", "朝向 orientation"),
                ("pivotX", "轴心 X（绝对, px）"),
                ("pivotY", "轴心 Y（绝对, px）"),
                ("angle", "初始角度 angle (°, 逆时针为正)"),
                ("speed", "角速度 speed (°/s, 绝对值)"),
                ("direction", "旋转方向 direction"),
            ]
        else:  # moving_platform
            fields = [
                ("x", "X (px)"),
                ("y", "Y (px)"),
                ("width", "宽 (px)"),
                ("height", "高 (px)"),
                ("orientation", "朝向 orientation"),
                ("dx", "水平偏移 dx (px)"),
                ("dy", "垂直偏移 dy (px, 下为正)"),
                ("speed", "速度 speed (px/s)"),
                ("phase", "初始相位 phase (0..1)"),
            ]

        combos = {
            "orientation": [
                ("up", "上 (up)"),
                ("down", "下 (down)"),
                ("left", "左 (left)"),
                ("right", "右 (right)"),
            ],
        }
        if kind == "rotating_board":
            combos["direction"] = [
                ("ccw", "逆时针 (ccw)"),
                ("cw", "顺时针 (cw)"),
            ]

        for row, (key, label) in enumerate(fields):
            ttk.Label(self.prop_frame, text=label).grid(
                row=row, column=0, sticky="w", pady=round(self._px(2))
            )
            var = tk.StringVar()
            self.prop_vars[key] = var
            if key in combos:
                options = combos[key]
                display_values = [display for _value, display in options]
                self._combo_maps[key] = {display: value for value, display in options}
                combo = ttk.Combobox(
                    self.prop_frame,
                    textvariable=var,
                    values=display_values,
                    state="readonly",
                    width=14,
                )
                combo.grid(
                    row=row, column=1, sticky="ew", padx=(round(self._px(6)), 0),
                    pady=round(self._px(2)),
                )

                def combo_handler(_event, field_key=key):
                    self._commit_field(field_key)

                combo.bind("<<ComboboxSelected>>", combo_handler)
            else:
                entry = ttk.Entry(self.prop_frame, textvariable=var, width=13)
                entry.grid(
                    row=row, column=1, sticky="ew", padx=(round(self._px(6)), 0),
                    pady=round(self._px(2)),
                )

                def commit_handler(_event, field_key=key):
                    self._commit_field(field_key)
                    return "break"

                entry.bind("<Return>", commit_handler)
                entry.bind("<KP_Enter>", commit_handler)
        self.prop_frame.columnconfigure(1, weight=1)

        info_row = len(fields)
        if kind in SPECIAL_KINDS:
            platform = self._bound_platform(self.selected)
            if platform is not None:
                pkind = platform_kind_label(platform)
                suffix = "随板旋转" if pkind == "旋转板" else "随平台移动"
                binding_text = f"绑定{pkind}：#{platform.get('id', '?')}（{suffix}）"
            else:
                binding_text = "绑定平台：无（静止）"
            ttk.Label(
                self.prop_frame,
                text=binding_text,
                foreground=COLOR_BINDING if platform is not None else COLOR_MUTED,
            ).grid(row=info_row, column=0, columnspan=2, sticky="w", pady=(round(self._px(6)), 0))
            info_row += 1
        if kind == "wormhole":
            pair_id = wormhole_pair_id(self.selected)
            ttk.Label(
                self.prop_frame,
                text=f"虫洞配对：对 #{pair_id}（总是一对，删除其一将成对删除）",
                foreground=COLOR_BINDING,
            ).grid(row=info_row, column=0, columnspan=2, sticky="w", pady=(round(self._px(4)), 0))
            info_row += 1
        if kind == "ice":
            ttk.Label(
                self.prop_frame,
                text="滑冰地形：角色接触时降低摩擦/加速度并保持滑行惯性",
                foreground=COLOR_MUTED,
                wraplength=round(self._px(292)),
                justify=tk.LEFT,
            ).grid(row=info_row, column=0, columnspan=2, sticky="w", pady=(round(self._px(4)), 0))
            info_row += 1
        if kind == "honey":
            ttk.Label(
                self.prop_frame,
                text="蜂蜜粘连地形：接触角色移动/起跳变慢，并持续拖拽速度",
                foreground=COLOR_MUTED,
                wraplength=round(self._px(292)),
                justify=tk.LEFT,
            ).grid(row=info_row, column=0, columnspan=2, sticky="w", pady=(round(self._px(4)), 0))
            info_row += 1
        if kind == "rotating_board":
            ttk.Button(
                self.prop_frame,
                text="自身轴心（板中心）",
                command=self._set_rotating_board_self_pivot,
            ).grid(
                row=info_row,
                column=0,
                columnspan=2,
                sticky="ew",
                pady=(round(self._px(4)), 0),
            )
            info_row += 1
        if kind in KINEMATIC_KINDS:
            bound = self._bound_specials(self.selected)
            if bound:
                ids = ", ".join(
                    f"{SPECIAL_KIND_LABELS.get(classify_object(o), '特殊地形')}#{o.get('id', '?')}"
                    for o in bound
                )
                ttk.Label(
                    self.prop_frame,
                    text=f"已绑定特殊地形：{ids}",
                    foreground=COLOR_BINDING,
                    wraplength=round(self._px(292)),
                    justify=tk.LEFT,
                ).grid(row=info_row, column=0, columnspan=2, sticky="w", pady=(round(self._px(6)), 0))
        self._load_property_values()

    def _set_combo_display(self, key: str, value: str) -> None:
        var = self.prop_vars.get(key)
        if var is None:
            return
        mapping = self._combo_maps.get(key)
        if mapping:
            for display, stored in mapping.items():
                if stored == value:
                    var.set(display)
                    return
        var.set(str(value))

    def _load_property_values(self) -> None:
        obj = self.selected
        if obj is None or not self.prop_vars:
            return
        kind = self.prop_kind
        if kind == "spawn":
            index = parse_spawn_index(obj)
            self.prop_vars["spawn_index"].set(str(index + 1 if index >= 0 else 1))
        self.prop_vars["x"].set(format_number(obj.get("x", 0.0)))
        self.prop_vars["y"].set(format_number(obj.get("y", 0.0)))
        if kind in SPECIAL_KINDS or kind in KINEMATIC_KINDS:
            vertical_axis = (
                object_vertical_axis(obj, kind)
                if kind in SPECIAL_KINDS or kind in KINEMATIC_KINDS
                else False
            )
            if kind == "rotating_board":
                default_w = DEFAULT_ROTATING_BOARD_H if vertical_axis else DEFAULT_ROTATING_BOARD_W
                default_h = DEFAULT_ROTATING_BOARD_W if vertical_axis else DEFAULT_ROTATING_BOARD_H
            elif kind == "moving_platform":
                if vertical_axis:
                    default_w, default_h = DEFAULT_PLATFORM_H, DEFAULT_PLATFORM_W
                else:
                    default_w, default_h = DEFAULT_PLATFORM_W, DEFAULT_PLATFORM_H
            elif kind == "accel_lane":
                default_w = (
                    DEFAULT_ACCEL_LANE_THICKNESS
                    if vertical_axis
                    else DEFAULT_ACCEL_LANE_LENGTH
                )
                default_h = (
                    DEFAULT_ACCEL_LANE_LENGTH
                    if vertical_axis
                    else DEFAULT_ACCEL_LANE_THICKNESS
                )
            elif kind == "wormhole":
                default_w = DEFAULT_WORMHOLE_H if vertical_axis else DEFAULT_WORMHOLE_W
                default_h = DEFAULT_WORMHOLE_W if vertical_axis else DEFAULT_WORMHOLE_H
            elif kind == "spring":
                default_w = DEFAULT_SPECIAL_THICKNESS if vertical_axis else float(TILE_SIZE)
                default_h = float(TILE_SIZE) if vertical_axis else DEFAULT_SPRING_H
            elif kind == "spike":
                default_w = DEFAULT_SPECIAL_THICKNESS if vertical_axis else float(TILE_SIZE)
                default_h = float(TILE_SIZE) if vertical_axis else DEFAULT_SPIKE_H
            else:  # ice / honey：与弹簧/尖刺相同的贴边薄条默认尺寸
                default_w = DEFAULT_SPECIAL_THICKNESS if vertical_axis else float(TILE_SIZE)
                default_h = float(TILE_SIZE) if vertical_axis else DEFAULT_SPECIAL_THICKNESS
            self.prop_vars["width"].set(format_number(obj.get("width", default_w), default_w))
            self.prop_vars["height"].set(format_number(obj.get("height", default_h), default_h))
        if kind == "rotating_board":
            self._set_combo_display("orientation", rotating_board_facing(obj))
        elif kind in SPECIAL_KINDS or kind == "moving_platform":
            self._set_combo_display("orientation", object_facing(obj, kind))
        if kind in ("spring", "spike", "accel_lane"):
            dx, dy = object_direction_tiled(obj, kind)
            self.prop_vars["dx"].set(format_number(dx))
            self.prop_vars["dy"].set(format_number(dy))
        if kind == "spring":
            self.prop_vars["power"].set(
                format_number(property_number(obj, "power", DEFAULT_SPRING_POWER))
            )
        elif kind == "spike":
            self.prop_vars["damage"].set(
                format_number(property_number(obj, "damage", DEFAULT_SPIKE_DAMAGE))
            )
        elif kind == "accel_lane":
            self.prop_vars["accel"].set(
                format_number(
                    property_number_any(
                        obj, ("accel", "acceleration", "power", "strength"), DEFAULT_ACCEL_POWER
                    )
                )
            )
            self.prop_vars["maxSpeed"].set(
                format_number(
                    property_number_any(
                        obj, ("maxSpeed", "maxvelocity", "speedlimit"), DEFAULT_ACCEL_MAX_SPEED
                    )
                )
            )
        elif kind == "moving_platform":
            self.prop_vars["dx"].set(format_number(property_number(obj, "dx", 0.0)))
            self.prop_vars["dy"].set(format_number(property_number(obj, "dy", 0.0)))
            self.prop_vars["speed"].set(
                format_number(property_number(obj, "speed", DEFAULT_PLATFORM_SPEED))
            )
            self.prop_vars["phase"].set(format_number(property_number(obj, "phase", 0.0)))
        elif kind == "rotating_board":
            px, py = rotating_board_pivot(obj)
            self.prop_vars["pivotX"].set(format_number(px))
            self.prop_vars["pivotY"].set(format_number(py))
            self.prop_vars["angle"].set(format_number(rotating_board_angle(obj)))
            self.prop_vars["speed"].set(format_number(rotating_board_speed(obj)))
            self._set_combo_display("direction", rotating_board_direction(obj))

    # --- Property commit / delete ------------------------------------------

    def _apply_rotating_board_pivot(self, obj: dict, pivot_x: float, pivot_y: float) -> None:
        """设置绝对轴心，并同步调整 x/y 让板身的视觉位置保持不动。"""
        _old_pivot, center, _corners, _normal = rotating_board_geometry(obj)
        screen_angle = -math.radians(rotating_board_angle(obj))
        c = math.cos(screen_angle)
        s = math.sin(screen_angle)
        dx = center[0] - pivot_x
        dy = center[1] - pivot_y
        center_x = pivot_x + dx * c + dy * s
        center_y = pivot_y - dx * s + dy * c
        w = _finite(obj.get("width", DEFAULT_ROTATING_BOARD_W), DEFAULT_ROTATING_BOARD_W)
        h = _finite(obj.get("height", DEFAULT_ROTATING_BOARD_H), DEFAULT_ROTATING_BOARD_H)
        set_property(obj, "pivotX", "float", round(pivot_x, 4))
        set_property(obj, "pivotY", "float", round(pivot_y, 4))
        obj["x"] = round(center_x - w * 0.5, 4)
        obj["y"] = round(center_y - h * 0.5, 4)

    def _set_rotating_board_self_pivot(self) -> None:
        """快捷按钮：把绝对轴心设到旋转板自身的视觉中心，板身保持不动。"""
        obj = self.selected
        if obj is None or classify_object(obj) != "rotating_board":
            return
        _pivot, center, _corners, _normal = rotating_board_geometry(obj)
        target_x = round(center[0], 4)
        target_y = round(center[1], 4)
        old_x, old_y = rotating_board_pivot(obj)
        if (
            abs(target_x - old_x) < 1e-6
            and abs(target_y - old_y) < 1e-6
            and find_property(obj, "pivotX") is not None
            and find_property(obj, "pivotY") is not None
        ):
            self._load_property_values()
            self._set_status("轴心已在板中心")
            return
        self._push_undo()
        self._apply_rotating_board_pivot(obj, target_x, target_y)
        self._after_property_change(
            f"轴心已设为板中心：({format_number(target_x)}, {format_number(target_y)})"
        )

    def _prop_error(self, message: str) -> None:
        self._load_property_values()
        self.root.bell()
        self._set_status(f"属性无效：{message}")

    def _after_property_change(self, message: str) -> None:
        self._set_dirty(True)
        self._update_undo_buttons()
        self._rebuild_properties()
        self._refresh_object_list()
        self._redraw_objects_layer()
        self._set_status(message)

    def _commit_field(self, key: str) -> None:
        """回车或选择下拉项确认单个属性字段（无效时恢复原值，不修改地图）。"""
        obj = self.selected
        if obj is None or key not in self.prop_vars:
            return
        kind = self.prop_kind
        if kind in ("", "unknown"):
            return
        raw = self.prop_vars[key].get().strip()
        if key in self._combo_maps:
            raw = self._combo_maps[key].get(raw, raw)
        if key == "orientation":
            facing = normalize_facing(raw)
            if facing is None:
                legacy_axis = normalize_orientation(raw)
                if legacy_axis is not None:
                    facing = default_facing_for_axis(kind, legacy_axis)
            if facing is None:
                self._prop_error("朝向必须是 up/down/left/right（或 上/下/左/右）")
                return
            if kind == "rotating_board":
                target_angle = rotating_board_angle_for_facing(facing)
                old_angle = rotating_board_angle(obj)
                diff = abs((old_angle - target_angle + 180.0) % 360.0 - 180.0)
                if diff < 1e-6 and find_property(obj, "angle") is not None:
                    self._load_property_values()
                    return
                self._push_undo()
                set_property(obj, "angle", "float", target_angle)
                self._after_property_change(
                    f"已更新旋转板朝向为 {FACING_LABELS[facing]} ({facing})，初始角度 {format_number(target_angle)}°"
                )
                return
            old_facing = object_facing(obj, kind)
            old_stored = normalize_facing(property_string(obj, "orientation", ""))
            if facing == old_facing and facing == old_stored:
                self._load_property_values()
                return
            self._push_undo()
            old_vertical = object_vertical_axis(obj, kind)
            new_vertical = facing_axis_vertical(kind, facing)
            w = _finite(obj.get("width", 0.0))
            h = _finite(obj.get("height", 0.0))
            x = _finite(obj.get("x", 0.0))
            y = _finite(obj.get("y", 0.0))
            if old_vertical != new_vertical and w > 0.0 and h > 0.0:
                cx = x + w * 0.5
                cy = y + h * 0.5
                obj["width"], obj["height"] = h, w
                obj["x"] = cx - h * 0.5
                obj["y"] = cy - w * 0.5
            set_property(obj, "orientation", "string", facing)
            if kind in ("spring", "spike", "accel_lane"):
                dx, dy = default_direction_tiled(kind, facing)
                set_property(obj, "dx", "float", dx)
                set_property(obj, "dy", "float", dy)
            self._after_property_change(
                f"已更新朝向为 {FACING_LABELS[facing]} ({facing})"
            )
            return
        if key == "direction":
            direction = normalize_rotation_direction(raw)
            if direction is None:
                self._prop_error("旋转方向必须是 cw / ccw（顺时针 / 逆时针）")
                return
            speed = property_number_any(obj, ("speed", "angularspeed"), DEFAULT_ROTATING_BOARD_SPEED)
            if (
                rotating_board_direction(obj) == direction
                and speed >= 0.0
                and find_property(obj, "direction") is not None
            ):
                self._load_property_values()
                return
            self._push_undo()
            set_property(obj, "direction", "string", direction)
            if speed < 0.0:
                set_property(obj, "speed", "float", abs(speed))
            self._after_property_change(
                f"已更新旋转方向为 {'逆时针' if direction == 'ccw' else '顺时针'} ({direction})"
            )
            return
        try:
            value = float(raw)
        except ValueError:
            self._prop_error(f"{key} 必须是数字")
            return
        if not math.isfinite(value):
            self._prop_error(f"{key} 必须是有限数值")
            return

        if kind == "spawn":
            if key == "spawn_index":
                index = int(round(value))
                if abs(value - index) > 1e-6 or index < 1 or index > 4:
                    self._prop_error("出生点编号必须是 1..4 的整数")
                    return
                current = parse_spawn_index(obj) + 1
                if index == current:
                    self._load_property_values()
                    return
                for other in self.mapdoc.objects:
                    if other is obj:
                        continue
                    if classify_object(other) == "spawn" and parse_spawn_index(other) == index - 1:
                        self._prop_error(f"spawn{index} 已存在，请先修改或删除另一个出生点")
                        return
                self._push_undo()
                obj["name"] = f"spawn{index}"
                obj["point"] = True
                obj["width"] = 0
                obj["height"] = 0
                remove_properties(obj, "index", "actor", "player", "spawn")
                self._after_property_change(f"已更新为 spawn{index}")
                return
            if key not in ("x", "y"):
                return
            old = _finite(obj.get(key, 0.0))
            if abs(value - old) < 1e-6:
                self._load_property_values()
                return
            self._push_undo()
            obj[key] = value
            self._after_property_change(f"已更新 {key} = {format_number(value)}")
            return

        if key in ("x", "y"):
            old = _finite(obj.get(key, 0.0))
            if abs(value - old) < 1e-6:
                self._load_property_values()
                return
            self._push_undo()
            obj[key] = value
            self._after_property_change(f"已更新 {key} = {format_number(value)}")
            return

        if key in ("width", "height"):
            if value <= 0.0:
                self._prop_error("宽和高必须大于 0")
                return
            old = _finite(obj.get(key, 0.0))
            if abs(value - old) < 1e-6:
                self._load_property_values()
                return
            self._push_undo()
            obj[key] = value
            self._after_property_change(f"已更新 {key} = {format_number(value)}")
            return

        if kind in ("spring", "spike", "accel_lane") and key in ("dx", "dy"):
            dx, dy = object_direction_tiled(obj, kind)
            if key == "dx":
                dx = value
            else:
                dy = value
            if abs(dx) < 1e-6 and abs(dy) < 1e-6:
                self._prop_error("方向 dx/dy 不能同时为 0")
                return
            rounded_dx, rounded_dy = round(dx, 4), round(dy, 4)
            old_dx, old_dy = object_direction_tiled(obj, kind)
            if abs(rounded_dx - old_dx) < 1e-6 and abs(rounded_dy - old_dy) < 1e-6:
                self._load_property_values()
                return
            self._push_undo()
            set_property(obj, "dx", "float", rounded_dx)
            set_property(obj, "dy", "float", rounded_dy)
            self._after_property_change(
                f"已更新方向 dx={format_number(rounded_dx)}, dy={format_number(rounded_dy)}"
            )
            return

        if kind == "spring":
            if key != "power":
                return
            if value <= 0.0:
                self._prop_error("弹射速度必须大于 0")
                return
            rounded = round(value, 4)
            old = property_number(obj, "power", DEFAULT_SPRING_POWER)
            if abs(rounded - old) < 1e-6:
                self._load_property_values()
                return
            self._push_undo()
            set_property(obj, "power", "float", rounded)
            self._after_property_change(f"已更新 power = {format_number(rounded)}")
            return

        if kind == "spike":
            if key != "damage":
                return
            damage = int(round(value))
            if abs(value - damage) > 1e-6:
                self._prop_error("伤害必须是整数")
                return
            if damage < 0 or damage > 100:
                self._prop_error("伤害必须在 0..100 之间（与模拟层上限一致）")
                return
            old = int(round(property_number(obj, "damage", DEFAULT_SPIKE_DAMAGE)))
            if damage == old:
                self._load_property_values()
                return
            self._push_undo()
            set_property(obj, "damage", "int", damage)
            self._after_property_change(f"已更新 damage = {damage}")
            return

        if kind == "accel_lane":
            if key == "accel":
                if value <= 0.0:
                    self._prop_error("加速度 accel 必须大于 0")
                    return
                rounded = round(value, 4)
                old = property_number_any(
                    obj, ("accel", "acceleration", "power", "strength"), DEFAULT_ACCEL_POWER
                )
                if abs(rounded - old) < 1e-6:
                    self._load_property_values()
                    return
                self._push_undo()
                set_property(obj, "accel", "float", rounded)
                self._after_property_change(f"已更新 accel = {format_number(rounded)}")
                return
            if key == "maxSpeed":
                if value < 0.0:
                    self._prop_error("最高速度 maxSpeed 不能为负数")
                    return
                rounded = round(value, 4)
                old = property_number_any(
                    obj, ("maxSpeed", "maxvelocity", "speedlimit"), DEFAULT_ACCEL_MAX_SPEED
                )
                if abs(rounded - old) < 1e-6:
                    self._load_property_values()
                    return
                self._push_undo()
                set_property(obj, "maxSpeed", "float", rounded)
                self._after_property_change(f"已更新 maxSpeed = {format_number(rounded)}")
                return
            return

        if kind == "rotating_board":
            if key == "angle":
                rounded = round(value, 4)
                old = rotating_board_angle(obj)
                if abs(rounded - old) < 1e-6 and find_property(obj, "angle") is not None:
                    self._load_property_values()
                    return
                self._push_undo()
                set_property(obj, "angle", "float", rounded)
                self._after_property_change(f"已更新 angle = {format_number(rounded)}")
                return
            if key in ("pivotX", "pivotY"):
                rounded = round(value, 4)
                old_x, old_y = rotating_board_pivot(obj)
                new_x = rounded if key == "pivotX" else old_x
                new_y = rounded if key == "pivotY" else old_y
                if (
                    abs(new_x - old_x) < 1e-6
                    and abs(new_y - old_y) < 1e-6
                    and find_property(obj, "pivotX") is not None
                    and find_property(obj, "pivotY") is not None
                ):
                    self._load_property_values()
                    return
                self._push_undo()
                self._apply_rotating_board_pivot(obj, new_x, new_y)
                self._after_property_change(
                    f"已更新轴心 = ({format_number(new_x)}, {format_number(new_y)})"
                )
                return
            if key == "speed":
                magnitude = abs(value)
                if magnitude > 720.0:
                    self._prop_error("角速度绝对值不能超过 720°/s（与模拟层上限一致）")
                    return
                rounded = round(magnitude, 4)
                old = rotating_board_speed(obj)
                old_direction = rotating_board_direction(obj)
                new_direction = "cw" if value < 0.0 else old_direction
                if abs(rounded - old) < 1e-6 and new_direction == old_direction:
                    self._load_property_values()
                    return
                self._push_undo()
                set_property(obj, "speed", "float", rounded)
                if new_direction != old_direction or find_property(obj, "direction") is None:
                    set_property(obj, "direction", "string", new_direction)
                self._after_property_change(f"已更新 speed = {format_number(rounded)}°/s")
                return
            return

        if kind == "wormhole":
            return

        if kind == "moving_platform":
            if key in ("dx", "dy"):
                rounded = round(value, 4)
                old = property_number(obj, key, 0.0)
                if abs(rounded - old) < 1e-6:
                    self._load_property_values()
                    return
                self._push_undo()
                set_property(obj, key, "float", rounded)
                self._after_property_change(f"已更新 {key} = {format_number(rounded)}")
                return
            if key == "speed":
                if value < 0.0:
                    self._prop_error("速度不能为负数")
                    return
                rounded = round(value, 4)
                old = property_number(obj, "speed", DEFAULT_PLATFORM_SPEED)
                if abs(rounded - old) < 1e-6:
                    self._load_property_values()
                    return
                self._push_undo()
                set_property(obj, "speed", "float", rounded)
                self._after_property_change(f"已更新 speed = {format_number(rounded)}")
                return
            if key == "phase":
                if value < 0.0 or value > 1.0:
                    self._prop_error("初始相位必须在 0..1 之间")
                    return
                rounded = round(value, 4)
                old = property_number(obj, "phase", 0.0)
                if abs(rounded - old) < 1e-6:
                    self._load_property_values()
                    return
                self._push_undo()
                set_property(obj, "phase", "float", rounded)
                self._after_property_change(f"已更新 phase = {format_number(rounded)}")
                return

    def duplicate_selected(self) -> None:
        if self.selected is None:
            self._set_status("请先选中要复制的对象")
            return
        kind = classify_object(self.selected)
        if kind not in SPECIAL_KINDS and kind not in KINEMATIC_KINDS:
            self._set_status("只能复制特殊地形（弹簧/尖刺/滑冰/蜂蜜/加速通道/虫洞）、移动平台或旋转板")
            return
        extra = 2 if kind == "wormhole" else 1
        if self.mapdoc.count_entities() + extra > MAX_MAP_ENTITIES:
            messagebox.showwarning("对象过多", f"地图实体数量上限 {MAX_MAP_ENTITIES} 个。")
            return
        self._push_undo()
        try:
            clones = self.mapdoc.duplicate_object(self.selected)
        except ValueError as exc:
            self.undo_stack.pop()
            self._update_undo_buttons()
            messagebox.showerror("复制失败", str(exc))
            self._set_status(f"复制失败：{exc}")
            return
        self._set_dirty(True)
        self.selected = clones[0]
        self._refresh_all(objects_only=True)
        label = (
            "虫洞对"
            if kind == "wormhole"
            else "移动平台"
            if kind == "moving_platform"
            else "旋转板"
            if kind == "rotating_board"
            else "特殊地形"
        )
        if kind in KINEMATIC_KINDS:
            suffix = "（不复制绑定在其上的特殊地形）"
        else:
            still_bound = any(self._bound_platform(clone) is not None for clone in clones)
            suffix = (
                "（当前位置有限，副本可能仍贴合平台）"
                if still_bound
                else "（不继承平台绑定）"
            )
        self._set_status(f"已复制{label}：{self._object_label(clones[0])}{suffix}")

    def delete_selected(self) -> None:
        if self.selected is None:
            return
        obj = self.selected
        partner = self.mapdoc.wormhole_partner(obj) if classify_object(obj) == "wormhole" else None
        self._push_undo()
        self.mapdoc.delete_object(obj)
        if partner is not None:
            self.mapdoc.delete_object(partner)
        self.selected = None
        self._set_dirty(True)
        self._refresh_all(objects_only=True)
        self._set_status("已删除虫洞对" if partner is not None else "已删除对象")

    # --- Canvas drawing -----------------------------------------------------

    def _tag_new_items(self, tag: str, before: set[int]) -> None:
        canvas = self.canvas
        for item in canvas.find_all():
            if item not in before:
                canvas.addtag_withtag(tag, item)

    def _draw_tile_cell(
        self,
        canvas: tk.Canvas,
        col: int,
        trow: int,
        cell_px: float,
        *,
        lower: bool = True,
    ) -> None:
        cell_tag = f"cell_{col}_{trow}"
        if lower:
            canvas.delete(cell_tag)
        map_w = self.mapdoc.width
        map_h = self.mapdoc.height
        if col < 0 or col >= map_w or trow < 0 or trow >= map_h:
            return
        index = trow * map_w + col
        if self.mapdoc.solid_layer["data"][index] == 0 and self.mapdoc.one_way_layer["data"][index] == 0:
            return
        x0 = col * cell_px
        y0 = trow * cell_px
        x1 = x0 + cell_px
        y1 = y0 + cell_px
        tags = ("tiles", cell_tag)
        if self.mapdoc.solid_layer["data"][index] != 0:
            canvas.create_rectangle(
                x0,
                y0,
                x1,
                y1,
                fill=COLOR_SOLID,
                outline=COLOR_SOLID_OUTLINE,
                tags=tags,
            )
        else:
            canvas.create_rectangle(
                x0,
                y0,
                x1,
                y1,
                fill=COLOR_ONEWAY,
                outline=COLOR_ONEWAY_OUTLINE,
                tags=tags,
            )
            top_h = max(1.0, 2.0 / 32.0 * cell_px)
            canvas.create_rectangle(
                x0 + 1,
                y0 + 1,
                x1 - 1,
                y0 + 1 + top_h,
                fill=COLOR_ONEWAY_TOP,
                outline="",
                tags=tags,
            )
        if not lower:
            return
        # 增量刷新时把新瓦片放回对象/路径/悬停标记下面。
        for overlay_tag in ("paths", "objects", "bindings", "pending", "hover"):
            if canvas.find_withtag(overlay_tag):
                canvas.tag_lower(cell_tag, overlay_tag)
                break

    def _refresh_tile_cell(self, col: int, trow: int) -> None:
        self._draw_tile_cell(self.canvas, col, trow, self._cell_phys())

    def _draw_grid_and_tiles(self, canvas: tk.Canvas, cell_px: float) -> None:
        map_w = self.mapdoc.width
        map_h = self.mapdoc.height
        width_px = map_w * cell_px
        height_px = map_h * cell_px
        canvas.create_rectangle(
            0, 0, width_px, height_px, fill=COLOR_BG, outline="", tags=("map_bg",)
        )
        grid_width = max(1, int(round(self._px(1.0))))

        # 背景网格
        for col in range(map_w + 1):
            x = col * cell_px
            major = (col % 5 == 0)
            canvas.create_line(
                x,
                0,
                x,
                height_px,
                fill=COLOR_GRID_MAJOR if major else COLOR_GRID,
                width=grid_width,
                tags=("grid",),
            )
        for row in range(map_h + 1):
            y = row * cell_px
            major = (row % 5 == 0)
            canvas.create_line(
                0,
                y,
                width_px,
                y,
                fill=COLOR_GRID_MAJOR if major else COLOR_GRID,
                width=grid_width,
                tags=("grid",),
            )

        # 瓦片
        for trow in range(map_h):
            for col in range(map_w):
                self._draw_tile_cell(canvas, col, trow, cell_px, lower=False)

    def _redraw_objects_layer(self, refresh_hover: bool = True) -> None:
        canvas = self.canvas
        canvas.delete("paths")
        canvas.delete("objects")
        canvas.delete("bindings")
        canvas.delete("pending")
        scale = self._cell_phys() / float(TILE_SIZE)

        # 移动平台路径预览先画在对象下面
        before = set(canvas.find_all())
        for obj in self.mapdoc.objects:
            if classify_object(obj) == "moving_platform":
                self._draw_platform_path(canvas, obj, scale)
        self._tag_new_items("paths", before)

        # 对象（按列表顺序绘制，后画的在上）
        before = set(canvas.find_all())
        for obj in self.mapdoc.objects:
            self._draw_object(canvas, obj, obj is self.selected, scale)
        self._tag_new_items("objects", before)

        # 特殊地形绑定到移动平台/旋转板时，在设计器中明确标出连线与标签。
        before = set(canvas.find_all())
        self._draw_binding_marks(canvas, scale)
        self._tag_new_items("bindings", before)
        before = set(canvas.find_all())
        self._draw_pending_wormhole(canvas, scale)
        self._tag_new_items("pending", before)

        if refresh_hover:
            self._hover_key = None
            self._refresh_hover(force=True)

    def redraw(self) -> None:
        canvas = self.canvas
        canvas.delete("all")
        self._hover_key = None
        cell_px = self._cell_phys()
        self._update_scrollregion()
        self._draw_grid_and_tiles(canvas, cell_px)
        self._redraw_objects_layer(refresh_hover=False)
        self._refresh_hover(force=True)

    def _object_rect_canvas(self, obj: dict, scale: float) -> tuple[float, float, float, float]:
        x = _finite(obj.get("x", 0.0))
        y = _finite(obj.get("y", 0.0))
        w = _finite(obj.get("width", 0.0))
        h = _finite(obj.get("height", 0.0))
        return x * scale, y * scale, (x + w) * scale, (y + h) * scale

    def _draw_platform_path(self, canvas: tk.Canvas, obj: dict, scale: float) -> None:
        dx = property_number(obj, "dx", 0.0)
        dy = property_number(obj, "dy", 0.0)
        if abs(dx) < 1e-6 and abs(dy) < 1e-6:
            return
        x0, y0, x1, y1 = self._object_rect_canvas(obj, scale)
        path_width = max(1, int(round(self._px(1.0))))
        dash = (max(2, round(self._px(4.0))), max(2, round(self._px(3.0))))
        canvas.create_rectangle(
            x0 + dx * scale,
            y0 + dy * scale,
            x1 + dx * scale,
            y1 + dy * scale,
            outline=COLOR_PLATFORM_PATH,
            dash=dash,
            width=path_width,
        )
        cx = (x0 + x1) * 0.5
        cy = (y0 + y1) * 0.5
        canvas.create_line(
            cx,
            cy,
            cx + dx * scale,
            cy + dy * scale,
            fill=COLOR_PLATFORM_PATH,
            dash=(max(1, round(self._px(2.0))), max(1, round(self._px(2.0)))),
            arrow=tk.LAST,
            width=path_width,
        )

    @staticmethod
    def _blend_hex(color_a: str, color_b: str, t: float) -> str:
        t = max(0.0, min(1.0, t))
        a = tuple(int(color_a[i : i + 2], 16) for i in (1, 3, 5))
        b = tuple(int(color_b[i : i + 2], 16) for i in (1, 3, 5))
        mixed = tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))
        return f"#{mixed[0]:02x}{mixed[1]:02x}{mixed[2]:02x}"

    def _object_bounds_canvas(self, obj: dict, scale: float) -> tuple[float, float, float, float]:
        if classify_object(obj) == "rotating_board":
            _pivot, _center, corners, _normal = rotating_board_geometry(obj)
            xs = [point[0] * scale for point in corners]
            ys = [point[1] * scale for point in corners]
            return min(xs), min(ys), max(xs), max(ys)
        return self._object_rect_canvas(obj, scale)

    def _draw_binding_marks(self, canvas: tk.Canvas, scale: float) -> None:
        line_w = max(1, round(self._px(1.5)))
        dash = (max(2, round(self._px(4.0))), max(2, round(self._px(3.0))))
        for obj in self.mapdoc.objects:
            if classify_object(obj) not in SPECIAL_KINDS:
                continue
            platform = self._bound_platform(obj)
            if platform is None:
                continue
            sx0, sy0, sx1, sy1 = self._object_rect_canvas(obj, scale)
            px0, py0, px1, py1 = self._object_bounds_canvas(platform, scale)
            scx, scy = (sx0 + sx1) * 0.5, (sy0 + sy1) * 0.5
            pcx, pcy = (px0 + px1) * 0.5, (py0 + py1) * 0.5
            highlight = obj is self.selected or platform is self.selected
            color = COLOR_SELECT if highlight else COLOR_BINDING
            canvas.create_line(
                scx,
                scy,
                pcx,
                pcy,
                fill=color,
                dash=dash,
                width=line_w + (1 if highlight else 0),
                arrow=tk.LAST,
            )
            label_x = (scx + pcx) * 0.5
            label_y = min(sy0, py0) - self._px(8.0)
            canvas.create_text(
                label_x,
                max(self._px(7.0), label_y),
                text=f"绑定{platform_kind_label(platform)}#{platform.get('id', '?')}",
                fill=color,
                font=self._canvas_font(8, "bold"),
            )

    def _draw_pending_wormhole(self, canvas: tk.Canvas, scale: float) -> None:
        if self._pending_wormhole is None:
            return
        col, trow, orient = self._pending_wormhole
        if col < 0 or col >= self.mapdoc.width or trow < 0 or trow >= self.mapdoc.height:
            return
        facing = coerce_facing("wormhole", orient)
        if facing_axis_vertical("wormhole", facing):
            w, h = DEFAULT_WORMHOLE_H, DEFAULT_WORMHOLE_W
            x = col * TILE_SIZE + (TILE_SIZE - w) * 0.5
            y = trow * TILE_SIZE
        else:
            w, h = DEFAULT_WORMHOLE_W, DEFAULT_WORMHOLE_H
            x = col * TILE_SIZE
            y = trow * TILE_SIZE + (TILE_SIZE - h) * 0.5
        x = max(0.0, min(x, max(0.0, self.mapdoc.pixel_width - w)))
        y = max(0.0, min(y, max(0.0, self.mapdoc.pixel_height - h)))
        x0, y0, x1, y1 = x * scale, y * scale, (x + w) * scale, (y + h) * scale
        line_w = max(2, round(self._px(2.0)))
        dash = (max(2, round(self._px(4.0))), max(2, round(self._px(3.0))))
        canvas.create_oval(
            x0,
            y0,
            x1,
            y1,
            outline=COLOR_PENDING,
            dash=dash,
            width=line_w,
        )
        canvas.create_text(
            (x0 + x1) * 0.5,
            y1 + self._px(9.0),
            text="虫洞 1（再点一格配对）",
            fill=COLOR_PENDING,
            font=self._canvas_font(8, "bold"),
        )

    def _draw_object(self, canvas: tk.Canvas, obj: dict, selected: bool, scale: float) -> None:
        kind = classify_object(obj)
        if kind == "spawn":
            self._draw_spawn(canvas, obj, scale)
            return
        if kind == "unknown":
            x0, y0, x1, y1 = self._object_rect_canvas(obj, scale)
            if x1 <= x0:
                x1 = x0 + self._px(10.0)
            if y1 <= y0:
                y1 = y0 + self._px(10.0)
            canvas.create_rectangle(x0, y0, x1, y1, outline=COLOR_UNKNOWN, dash=(2, 2))
            canvas.create_text(
                (x0 + x1) * 0.5,
                max(self._px(6.0), y0 - self._px(7.0)),
                text=str(obj.get("name", "?")),
                fill=COLOR_UNKNOWN,
                font=self._canvas_font(8),
            )
            if selected:
                self._draw_selection_rect(canvas, x0, y0, x1, y1)
            return

        x0, y0, x1, y1 = self._object_rect_canvas(obj, scale)
        if x1 <= x0:
            x1 = x0 + 2
        if y1 <= y0:
            y1 = y0 + 2
        w_px = x1 - x0
        h_px = y1 - y0
        if kind == "spring":
            canvas.create_rectangle(x0, y0, x1, y1, fill=COLOR_SPRING, outline=COLOR_SPRING_TOP)
            facing = object_facing(obj, "spring")
            if facing in ("left", "right"):
                cap_w = max(self._px(2.0), min(self._px(6.0), w_px * 0.35))
                cap_left = facing == "left"
                cx0 = x0 if cap_left else x1 - cap_w
                canvas.create_rectangle(cx0, y0, cx0 + cap_w, y1, fill=COLOR_SPRING_TOP, outline="")
            else:
                cap_h = max(self._px(2.0), min(self._px(6.0), h_px * 0.35))
                cap_top = facing == "up"
                cy0 = y0 if cap_top else y1 - cap_h
                canvas.create_rectangle(x0, cy0, x1, cy0 + cap_h, fill=COLOR_SPRING_TOP, outline="")
                if w_px > self._px(26.0):
                    canvas.create_text(
                        (x0 + x1) * 0.5,
                        (y0 + y1) * 0.5 + cap_h * 0.35,
                        text="弹簧",
                        fill="#fff2e8",
                        font=self._canvas_font(8),
                    )
        elif kind == "spike":
            cell_px = self._cell_phys()
            facing = object_facing(obj, "spike")
            tooth_unit = max(self._px(5.0), cell_px * 0.42)
            if facing in ("left", "right"):
                point_left = facing == "left"
                base_w = w_px * 0.42
                base_x = x1 - base_w if point_left else x0
                base_edge_x = base_x if point_left else base_x + base_w
                tip_x = x0 if point_left else x1
                canvas.create_rectangle(
                    base_x, y0, base_x + base_w, y1, fill=COLOR_SPIKE_BASE, outline=COLOR_SPIKE_BASE
                )
                teeth = max(1, int(round(h_px / tooth_unit)))
                for index in range(teeth):
                    ty0 = y0 + h_px * index / teeth
                    ty1 = y0 + h_px * (index + 1) / teeth
                    mid = (ty0 + ty1) * 0.5
                    canvas.create_polygon(
                        tip_x,
                        mid,
                        base_edge_x,
                        ty0,
                        base_edge_x,
                        ty1,
                        fill=COLOR_SPIKE,
                        outline=COLOR_SPIKE_BASE,
                    )
            else:
                point_up = facing == "up"
                base_h = h_px * 0.42
                base_y = y1 - base_h if point_up else y0
                base_edge_y = base_y if point_up else base_y + base_h
                tip_y = y0 if point_up else y1
                canvas.create_rectangle(
                    x0, base_y, x1, base_y + base_h, fill=COLOR_SPIKE_BASE, outline=COLOR_SPIKE_BASE
                )
                teeth = max(1, int(round(w_px / tooth_unit)))
                for index in range(teeth):
                    tx0 = x0 + w_px * index / teeth
                    tx1 = x0 + w_px * (index + 1) / teeth
                    mid = (tx0 + tx1) * 0.5
                    canvas.create_polygon(
                        mid,
                        tip_y,
                        tx0,
                        base_edge_y,
                        tx1,
                        base_edge_y,
                        fill=COLOR_SPIKE,
                        outline=COLOR_SPIKE_BASE,
                    )
        elif kind in ("ice", "honey"):
            is_ice = kind == "ice"
            body = COLOR_ICE if is_ice else COLOR_HONEY
            edge = COLOR_ICE_EDGE if is_ice else COLOR_HONEY_EDGE
            canvas.create_rectangle(
                x0, y0, x1, y1, fill=body, outline=edge, width=max(1, round(self._px(1.0)))
            )
            facing = object_facing(obj, kind)
            vertical_strip = facing in ("left", "right")
            edge_size = max(1.5, min(self._px(3.0), (w_px if vertical_strip else h_px) * 0.32))
            if vertical_strip:
                edge_x0 = x0 if facing == "left" else x1 - edge_size
                canvas.create_rectangle(
                    edge_x0, y0, edge_x0 + edge_size, y1, fill=edge, outline=""
                )
                long0, long1 = y0, y1
                thick0, thick1 = x0, x1
            else:
                edge_y0 = y0 if facing == "up" else y1 - edge_size
                canvas.create_rectangle(
                    x0, edge_y0, x1, edge_y0 + edge_size, fill=edge, outline=""
                )
                long0, long1 = x0, x1
                thick0, thick1 = y0, y1
            mark_count = 4
            for index in range(mark_count):
                u = (index + 0.5) / mark_count
                along = long0 + (long1 - long0) * u
                if is_ice:
                    glint_w = max(1, round(self._px(1.3)))
                    half_len = max(1.5, (long1 - long0) / mark_count * 0.28)
                    if vertical_strip:
                        canvas.create_line(
                            thick0 + 1, along - half_len, thick1 - 1, along + half_len,
                            fill=COLOR_ICE_GLINT, width=glint_w,
                        )
                    else:
                        canvas.create_line(
                            along - half_len, thick0 + 1, along + half_len, thick1 - 1,
                            fill=COLOR_ICE_GLINT, width=glint_w,
                        )
                else:
                    radius = max(1.5, min(self._px(2.2), (thick1 - thick0) * 0.20))
                    offset = (thick1 - thick0) * 0.22
                    if vertical_strip:
                        cx = thick0 + offset if facing == "left" else thick1 - offset
                        cy = along
                    else:
                        cx = along
                        cy = thick0 + offset if facing == "up" else thick1 - offset
                    canvas.create_oval(
                        cx - radius, cy - radius, cx + radius, cy + radius,
                        fill=COLOR_HONEY_GLOSS, outline="",
                    )
            text = "滑冰" if is_ice else "蜂蜜"
            if (w_px > self._px(28.0) and h_px > self._px(12.0)) or (
                h_px > self._px(40.0) and w_px > self._px(8.0)
            ):
                canvas.create_text(
                    (x0 + x1) * 0.5,
                    (y0 + y1) * 0.5,
                    text=text if not vertical_strip else "\n".join(text),
                    fill="#155a8a" if is_ice else "#7a3f00",
                    font=self._canvas_font(8, "bold"),
                    justify=tk.CENTER,
                )
        elif kind == "accel_lane":
            dx, dy_tiled = object_direction_tiled(obj, "accel_lane")
            sim_dx, sim_dy = dx, -dy_tiled
            segments = 14
            if abs(sim_dx) >= abs(sim_dy):
                head_right = sim_dx >= 0.0
                for i in range(segments):
                    t = (i + 0.5) / segments
                    color = (
                        self._blend_hex(COLOR_ACCEL_TAIL, COLOR_ACCEL_HEAD, t)
                        if head_right
                        else self._blend_hex(COLOR_ACCEL_HEAD, COLOR_ACCEL_TAIL, t)
                    )
                    sx0 = x0 + w_px * i / segments
                    sx1 = x0 + w_px * (i + 1) / segments
                    canvas.create_rectangle(sx0, y0, sx1 + 0.5, y1, fill=color, outline="")
                if w_px > self._px(34.0):
                    canvas.create_text(
                        (x0 + x1) * 0.5,
                        (y0 + y1) * 0.5,
                        text="加速 →" if head_right else "← 加速",
                        fill="#1d6b46",
                        font=self._canvas_font(8, "bold"),
                    )
            else:
                head_up = sim_dy >= 0.0
                for i in range(segments):
                    t = (i + 0.5) / segments
                    color = (
                        self._blend_hex(COLOR_ACCEL_HEAD, COLOR_ACCEL_TAIL, t)
                        if head_up
                        else self._blend_hex(COLOR_ACCEL_TAIL, COLOR_ACCEL_HEAD, t)
                    )
                    sy0 = y0 + h_px * i / segments
                    sy1 = y0 + h_px * (i + 1) / segments
                    canvas.create_rectangle(x0, sy0, x1, sy1 + 0.5, fill=color, outline="")
                if h_px > self._px(46.0):
                    canvas.create_text(
                        (x0 + x1) * 0.5,
                        (y0 + y1) * 0.5,
                        text="加\n速\n↑" if head_up else "加\n速\n↓",
                        fill="#1d6b46",
                        font=self._canvas_font(8, "bold"),
                        justify=tk.CENTER,
                    )
                elif w_px > self._px(34.0) and h_px > self._px(10.0):
                    canvas.create_text(
                        (x0 + x1) * 0.5,
                        (y0 + y1) * 0.5,
                        text="↑ 加速" if head_up else "↓ 加速",
                        fill="#1d6b46",
                        font=self._canvas_font(8, "bold"),
                    )
        elif kind == "wormhole":
            pair_id = wormhole_pair_id(obj)
            frame = COLOR_WORMHOLE_FRAMES[(max(1, pair_id) - 1) % len(COLOR_WORMHOLE_FRAMES)]
            canvas.create_oval(x0, y0, x1, y1, fill=frame, outline=frame, width=1)
            pad_x = max(1.0, w_px * 0.20)
            pad_y = max(1.0, h_px * 0.20)
            canvas.create_oval(
                x0 + pad_x,
                y0 + pad_y,
                x1 - pad_x,
                y1 - pad_y,
                fill=COLOR_WORMHOLE_INNER,
                outline="",
            )
            if pair_id > 0:
                canvas.create_text(
                    (x0 + x1) * 0.5,
                    (y0 + y1) * 0.5,
                    text=str(pair_id),
                    fill=frame,
                    font=self._canvas_font(8, "bold"),
                )
        elif kind == "rotating_board":
            cell_px = self._cell_phys()
            pivot, center, corners, _normal = rotating_board_geometry(obj)
            points = [(px * scale, py * scale) for px, py in corners]
            flat = [coord for point in points for coord in point]
            canvas.create_polygon(
                *flat,
                fill=COLOR_ROTATING_BOARD,
                outline=COLOR_ROTATING_BOARD_OUTLINE,
                width=max(1, round(self._px(1.0))),
            )
            # 正面（局部 +Y 边，Tiled 中为对象上边）高亮。
            canvas.create_line(
                points[3][0],
                points[3][1],
                points[2][0],
                points[2][1],
                fill=COLOR_ROTATING_BOARD_TOP,
                width=max(2, round(self._px(3.0))),
            )
            pivot_px = (pivot[0] * scale, pivot[1] * scale)
            center_px = (center[0] * scale, center[1] * scale)
            front_mid = (
                (points[3][0] + points[2][0]) * 0.5,
                (points[3][1] + points[2][1]) * 0.5,
            )
            canvas.create_line(
                center_px[0],
                center_px[1],
                front_mid[0],
                front_mid[1],
                fill=COLOR_ROTATING_BOARD_TOP,
                width=max(1, round(self._px(1.8))),
                arrow=tk.LAST,
            )
            canvas.create_line(
                pivot_px[0],
                pivot_px[1],
                center_px[0],
                center_px[1],
                fill=COLOR_ROTATING_BOARD_PIVOT,
                dash=(max(1, round(self._px(2.0))), max(1, round(self._px(2.0)))),
            )
            cross = max(self._px(4.0), cell_px * 0.18)
            canvas.create_line(
                pivot_px[0] - cross, pivot_px[1], pivot_px[0] + cross, pivot_px[1],
                fill=COLOR_ROTATING_BOARD_PIVOT, width=max(1, round(self._px(1.5))),
            )
            canvas.create_line(
                pivot_px[0], pivot_px[1] - cross, pivot_px[0], pivot_px[1] + cross,
                fill=COLOR_ROTATING_BOARD_PIVOT, width=max(1, round(self._px(1.5))),
            )
            radius = max(self._px(10.0), cell_px * 0.55)
            start_deg = 30.0
            extent = 120.0 if rotating_board_direction(obj) == "ccw" else -120.0
            canvas.create_arc(
                pivot_px[0] - radius,
                pivot_px[1] - radius,
                pivot_px[0] + radius,
                pivot_px[1] + radius,
                start=start_deg,
                extent=extent,
                style=tk.ARC,
                outline=COLOR_ROTATING_BOARD_PIVOT,
                width=max(1, round(self._px(1.5))),
            )
            end_deg = math.radians(start_deg + extent)
            ex = pivot_px[0] + radius * math.cos(end_deg)
            ey = pivot_px[1] - radius * math.sin(end_deg)
            sign = 1.0 if extent > 0.0 else -1.0
            tangent = (-math.sin(end_deg) * sign, -math.cos(end_deg) * sign)
            arrow_len = max(self._px(5.0), cell_px * 0.22)
            arrow_w = arrow_len * 0.55
            back = (ex - tangent[0] * arrow_len, ey - tangent[1] * arrow_len)
            perp = (-tangent[1] * arrow_w, tangent[0] * arrow_w)
            canvas.create_polygon(
                ex,
                ey,
                back[0] + perp[0],
                back[1] + perp[1],
                back[0] - perp[0],
                back[1] - perp[1],
                fill=COLOR_ROTATING_BOARD_PIVOT,
                outline="",
            )
            # 选中框使用旋转后多边形的包围盒，而不是未旋转的原始矩形。
            x0 = min(point[0] for point in points)
            y0 = min(point[1] for point in points)
            x1 = max(point[0] for point in points)
            y1 = max(point[1] for point in points)
        elif kind == "moving_platform":
            canvas.create_rectangle(
                x0, y0, x1, y1, fill=COLOR_PLATFORM, outline=COLOR_PLATFORM_PATH
            )
            facing = moving_platform_facing(obj)
            if facing in ("left", "right"):
                edge_w = max(self._px(2.0), min(self._px(6.0), w_px * 0.32))
                ex0 = x0 if facing == "left" else x1 - edge_w
                canvas.create_rectangle(
                    ex0, y0, ex0 + edge_w, y1, fill=COLOR_PLATFORM_TOP, outline=""
                )
            else:
                edge_h = max(self._px(2.0), min(self._px(6.0), h_px * 0.32))
                ey0 = y0 if facing == "up" else y1 - edge_h
                canvas.create_rectangle(
                    x0, ey0, x1, ey0 + edge_h, fill=COLOR_PLATFORM_TOP, outline=""
                )
            if w_px > self._px(42.0) and h_px > self._px(10.0):
                canvas.create_text(
                    (x0 + x1) * 0.5,
                    (y0 + y1) * 0.5 + 1,
                    text=f"移动平台#{obj.get('id', '?')}",
                    fill="#7a4310",
                    font=self._canvas_font(8),
                )
        if selected:
            self._draw_selection_rect(canvas, x0, y0, x1, y1)

    def _draw_spawn(self, canvas: tk.Canvas, obj: dict, scale: float) -> None:
        """按游戏内默认火柴人尺寸绘制站立剪影，脚底位于出生点坐标。"""
        origin_x = _finite(obj.get("x", 0.0)) * scale
        origin_y = _finite(obj.get("y", 0.0)) * scale
        index = parse_spawn_index(obj)

        def P(dx: float, up: float) -> tuple[float, float]:
            return origin_x + dx * scale, origin_y - up * scale

        leg_len = STICKMAN_LEG_LEN
        leg_seg = leg_len * 0.5
        hip_height = leg_len * STICKMAN_HIP_HEIGHT_RATIO
        hip = (0.0, hip_height)
        foot_l = (-STICKMAN_FOOT_SPREAD, 0.0)
        foot_r = (STICKMAN_FOOT_SPREAD, 0.0)
        knee_l = solve_knee_2d(hip, foot_l, leg_seg, leg_seg, -1.0)
        knee_r = solve_knee_2d(hip, foot_r, leg_seg, leg_seg, +1.0)
        neck = (0.0, hip_height + STICKMAN_TORSO_LEN)
        head = (0.0, neck[1] + STICKMAN_HEAD_RADIUS * 0.82)
        shoulder = (0.0, hip_height + STICKMAN_TORSO_LEN * 0.86)
        arm_seg = STICKMAN_ARM_LEN * 0.5
        out_x = STICKMAN_ARM_LEN * 0.32
        upper_y = math.sqrt(max(0.0, arm_seg * arm_seg - out_x * out_x))
        elbow_l = (-out_x, shoulder[1] - upper_y)
        hand_l = (-out_x, elbow_l[1] - arm_seg)
        elbow_r = (out_x, shoulder[1] - upper_y)
        hand_r = (out_x, elbow_r[1] - arm_seg)

        body_w = max(1, int(round(4.2 * scale)))
        arm_w = max(1, int(round(3.4 * scale)))
        halo_pad = max(1, int(round(1.4 * scale)))
        bones = (
            (hip, knee_l, body_w),
            (knee_l, foot_l, body_w),
            (hip, knee_r, body_w),
            (knee_r, foot_r, body_w),
            (hip, neck, body_w),
            (shoulder, elbow_l, arm_w),
            (elbow_l, hand_l, arm_w),
            (shoulder, elbow_r, arm_w),
            (elbow_r, hand_r, arm_w),
        )

        def draw_bone(p1: tuple[float, float], p2: tuple[float, float], width: int, color: str) -> None:
            x1, y1 = P(*p1)
            x2, y2 = P(*p2)
            canvas.create_line(
                x1, y1, x2, y2, fill=color, width=width, capstyle=tk.ROUND, joinstyle=tk.ROUND
            )

        head_px = P(*head)
        head_radius = max(1.5, STICKMAN_HEAD_RADIUS * scale)
        # 白色描边光晕提高在实心块/背景上的对比度。
        for p1, p2, width in bones:
            draw_bone(p1, p2, width + halo_pad * 2, COLOR_SPAWN_TEXT)
        halo_r = head_radius + halo_pad * 1.5
        canvas.create_oval(
            head_px[0] - halo_r,
            head_px[1] - halo_r,
            head_px[0] + halo_r,
            head_px[1] + halo_r,
            fill=COLOR_SPAWN_TEXT,
            outline="",
        )
        for p1, p2, width in bones:
            draw_bone(p1, p2, width, COLOR_SPAWN)
        canvas.create_oval(
            head_px[0] - head_radius,
            head_px[1] - head_radius,
            head_px[0] + head_radius,
            head_px[1] + head_radius,
            fill=COLOR_SPAWN,
            outline="",
        )

        label_text = f"P{index + 1}" if index >= 0 else "P?"
        label_x, label_y = P(0.0, head[1] + STICKMAN_HEAD_RADIUS)
        label_y -= self._px(2.0)
        label_id = canvas.create_text(
            label_x,
            label_y,
            text=label_text,
            anchor="s",
            fill=COLOR_SPAWN,
            font=self._canvas_font(8, "bold"),
        )
        bbox = canvas.bbox(label_id)
        if bbox is not None:
            rect_id = canvas.create_rectangle(
                bbox[0] - 2,
                bbox[1] - 1,
                bbox[2] + 2,
                bbox[3] + 1,
                fill="#ffffff",
                outline="",
            )
            canvas.tag_lower(rect_id, label_id)

        if obj is self.selected:
            half_w = STICKMAN_ACTOR_HALF_W * scale
            self._draw_selection_rect(
                canvas,
                origin_x - half_w,
                origin_y - STICKMAN_TOTAL_HEIGHT * scale,
                origin_x + half_w,
                origin_y,
            )

    def _draw_selection_rect(
        self, canvas: tk.Canvas, x0: float, y0: float, x1: float, y1: float
    ) -> None:
        gap = self._px(2.0)
        canvas.create_rectangle(
            x0 - gap,
            y0 - gap,
            x1 + gap,
            y1 + gap,
            outline=COLOR_SELECT,
            dash=(max(2, round(self._px(4.0))), max(2, round(self._px(3.0)))),
            width=max(1, round(self._px(1.5))),
        )

    # --- Mouse interaction --------------------------------------------------

    def _hit_test(self, mx: float, my: float) -> dict | None:
        for obj in reversed(self.mapdoc.objects):
            kind = classify_object(obj)
            x = _finite(obj.get("x", 0.0))
            y = _finite(obj.get("y", 0.0))
            if kind == "spawn":
                if (
                    x - STICKMAN_ACTOR_HALF_W - 2.0 <= mx <= x + STICKMAN_ACTOR_HALF_W + 2.0
                    and y - STICKMAN_TOTAL_HEIGHT - 2.0 <= my <= y + 2.0
                ):
                    return obj
            elif kind == "rotating_board":
                _pivot, _center, corners, _normal = rotating_board_geometry(obj)
                if point_in_polygon(mx, my, corners):
                    return obj
            else:
                w = _finite(obj.get("width", 0.0))
                h = _finite(obj.get("height", 0.0))
                pad = 4.0
                if x - pad <= mx <= x + max(w, 1.0) + pad and y - pad <= my <= y + max(
                    h, 1.0
                ) + pad:
                    return obj
        return None

    def _select_object(self, obj: dict | None) -> None:
        self.selected = obj
        self._refresh_object_list()
        self._rebuild_properties()
        self._redraw_objects_layer()

    def _on_mouse_down(self, event: tk.Event) -> None:
        mx, my = self._canvas_to_map(event)
        col, trow = self._cell_at(mx, my)
        mode = self.mode_var.get()
        self._paint_undo_pushed = False
        self._last_paint_cell = None
        self._drag_obj = None
        self._drag_undo_pushed = False

        if mode in ("paint_solid", "paint_oneway", "erase"):
            self._paint_cell(col, trow, mode)
            self._last_paint_cell = (col, trow, mode)
            return
        if mode.startswith("place_"):
            self._place_object(mode, col, trow)
            return

        # select / move
        hit = self._hit_test(mx, my)
        self._select_object(hit)
        if hit is not None:
            self._drag_obj = hit
            self._drag_offset = (
                mx - _finite(hit.get("x", 0.0)),
                my - _finite(hit.get("y", 0.0)),
            )
            kind = classify_object(hit)
            if kind == "rotating_board":
                # 旋转板按旋转后的视觉中心拖动，避免轴心固定时鼠标与板身脱节。
                _pivot, center, _corners, _normal = rotating_board_geometry(hit)
                self._drag_offset = (mx - center[0], my - center[1])
            self._set_status(f"已选中：{self._object_label(hit)}")
        else:
            self._set_status("未选中对象")

    def _paint_cell(self, col: int, trow: int, mode: str) -> None:
        if mode == "paint_solid":
            layer = self.mapdoc.solid_layer
            kind = "solid"
        elif mode == "paint_oneway":
            layer = self.mapdoc.one_way_layer
            kind = "one_way"
        else:
            layer = None
            kind = "erase"
        if mode == "erase":
            changed = False
            if not self._paint_undo_pushed:
                # 先探测是否有变化，避免无意义撤销快照
                if self.mapdoc.get_tile(self.mapdoc.solid_layer, col, trow) != 0 or self.mapdoc.get_tile(
                    self.mapdoc.one_way_layer, col, trow
                ) != 0:
                    self._push_undo()
                    self._paint_undo_pushed = True
            if self.mapdoc.set_tile(self.mapdoc.solid_layer, col, trow, "erase"):
                changed = True
            if self.mapdoc.set_tile(self.mapdoc.one_way_layer, col, trow, "erase"):
                changed = True
            if changed:
                self._set_dirty(True)
                self._refresh_tile_cell(col, trow)
            return
        current = self.mapdoc.get_tile(layer, col, trow)
        new_gid = self.mapdoc.solid_gid if kind == "solid" else self.mapdoc.one_way_gid
        if current == new_gid:
            return
        if not self._paint_undo_pushed:
            self._push_undo()
            self._paint_undo_pushed = True
        self.mapdoc.set_tile(layer, col, trow, kind)
        self._set_dirty(True)
        self._refresh_tile_cell(col, trow)

    def _place_object(self, mode: str, col: int, trow: int) -> None:
        orientation = normalize_facing(self.orientation_var.get()) or "up"
        if mode == "place_wormhole":
            if self._pending_wormhole is None:
                self._pending_wormhole = (col, trow, orientation)
                self._set_status(
                    "已标记第 1 个虫洞：请点击第 2 个格子完成配对（Esc 取消）"
                )
                self._redraw_objects_layer()
                return
            first_col, first_trow, first_orient = self._pending_wormhole
            if first_col == col and first_trow == trow:
                self._set_status("第二个虫洞不能与第一个在同一格")
                return
            if self.mapdoc.count_entities() + 2 > MAX_MAP_ENTITIES:
                messagebox.showwarning("对象过多", f"地图实体数量上限 {MAX_MAP_ENTITIES} 个。")
                return
            self._push_undo()
            try:
                _first, second = self.mapdoc.add_wormhole_pair(
                    first_col, first_trow, col, trow, first_orient
                )
            except ValueError as exc:
                self.undo_stack.pop()
                self._update_undo_buttons()
                self._pending_wormhole = None
                self._redraw_objects_layer()
                messagebox.showerror("虫洞对无效", str(exc))
                return
            self._pending_wormhole = None
            self._set_dirty(True)
            self.selected = second
            self.mode_var.set("select")
            self._refresh_all(objects_only=True)
            self._set_status(
                f"已放置虫洞对 #{wormhole_pair_id(second)}：两个虫洞已自动配对，已切换到选择模式"
            )
            return
        if mode.startswith("place_spawn"):
            index = int(mode[-1]) - 1
            # 避免重复出生点
            for obj in self.mapdoc.objects:
                if classify_object(obj) == "spawn" and parse_spawn_index(obj) == index:
                    messagebox.showwarning("出生点已存在", f"spawn{index + 1} 已存在，请拖动已有出生点。")
                    self._set_status(f"spawn{index + 1} 已存在")
                    return
            self._push_undo()
            obj = self.mapdoc.add_spawn(col, trow, index)
        elif mode == "place_spring":
            if self.mapdoc.count_entities() >= MAX_MAP_ENTITIES:
                messagebox.showwarning("对象过多", f"地图实体数量已达上限 {MAX_MAP_ENTITIES} 个。")
                return
            self._push_undo()
            obj = self.mapdoc.add_spring(col, trow, orientation)
        elif mode == "place_spike":
            if self.mapdoc.count_entities() >= MAX_MAP_ENTITIES:
                messagebox.showwarning("对象过多", f"地图实体数量已达上限 {MAX_MAP_ENTITIES} 个。")
                return
            self._push_undo()
            obj = self.mapdoc.add_spike(col, trow, orientation)
        elif mode == "place_ice":
            if self.mapdoc.count_entities() >= MAX_MAP_ENTITIES:
                messagebox.showwarning("对象过多", f"地图实体数量已达上限 {MAX_MAP_ENTITIES} 个。")
                return
            self._push_undo()
            obj = self.mapdoc.add_ice(col, trow, orientation)
        elif mode == "place_honey":
            if self.mapdoc.count_entities() >= MAX_MAP_ENTITIES:
                messagebox.showwarning("对象过多", f"地图实体数量已达上限 {MAX_MAP_ENTITIES} 个。")
                return
            self._push_undo()
            obj = self.mapdoc.add_honey(col, trow, orientation)
        elif mode == "place_accel":
            if self.mapdoc.count_entities() >= MAX_MAP_ENTITIES:
                messagebox.showwarning("对象过多", f"地图实体数量已达上限 {MAX_MAP_ENTITIES} 个。")
                return
            self._push_undo()
            obj = self.mapdoc.add_accel_lane(col, trow, orientation)
        elif mode == "place_platform":
            if self.mapdoc.count_entities() >= MAX_MAP_ENTITIES:
                messagebox.showwarning("对象过多", f"地图实体数量已达上限 {MAX_MAP_ENTITIES} 个。")
                return
            self._push_undo()
            obj = self.mapdoc.add_moving_platform(col, trow, orientation)
        elif mode == "place_rotating_board":
            if self.mapdoc.count_entities() >= MAX_MAP_ENTITIES:
                messagebox.showwarning("对象过多", f"地图实体数量已达上限 {MAX_MAP_ENTITIES} 个。")
                return
            self._push_undo()
            obj = self.mapdoc.add_rotating_board(col, trow, orientation)
        else:
            return
        self._set_dirty(True)
        self.selected = obj
        self.mode_var.set("select")
        self._refresh_all(objects_only=True)
        self._set_status(f"已放置：{self._object_label(obj)}（格 {col},{trow}），已切换到选择模式")

    def _on_mouse_drag(self, event: tk.Event) -> None:
        mx, my = self._canvas_to_map(event)
        mode = self.mode_var.get()

        if mode in ("paint_solid", "paint_oneway", "erase") and self._last_paint_cell is not None:
            col, trow = self._cell_at(mx, my)
            last_col, last_trow, last_mode = self._last_paint_cell
            if col == last_col and trow == last_trow and last_mode == mode:
                return
            # 用线性插值补齐快速拖动跳过的格子
            steps = max(abs(col - last_col), abs(trow - last_trow))
            for step in range(1, steps + 1):
                if steps == 0:
                    cx, cy = col, trow
                else:
                    cx = int(round(last_col + (col - last_col) * step / steps))
                    cy = int(round(last_trow + (trow - last_trow) * step / steps))
                self._paint_cell(cx, cy, mode)
            self._last_paint_cell = (col, trow, mode)
            return

        if self._drag_obj is None:
            return
        obj = self._drag_obj
        width = _finite(obj.get("width", 0.0))
        height = _finite(obj.get("height", 0.0))
        if classify_object(obj) == "rotating_board":
            desired_cx = mx - self._drag_offset[0]
            desired_cy = my - self._drag_offset[1]
            if (
                find_property(obj, "pivotX") is not None
                or find_property(obj, "pivotY") is not None
            ):
                # 轴心是绝对坐标且拖动时保持不动：把鼠标期望的视觉中心反旋转回
                # 未旋转矩形坐标，再换算成对象 x/y，板身才能跟住鼠标。
                pivot_x, pivot_y = rotating_board_pivot(obj)
                screen_angle = -math.radians(rotating_board_angle(obj))
                c = math.cos(screen_angle)
                s = math.sin(screen_angle)
                dx = desired_cx - pivot_x
                dy = desired_cy - pivot_y
                center_x = pivot_x + dx * c + dy * s
                center_y = pivot_y - dx * s + dy * c
            else:
                # 没有显式轴心时默认轴心就是板中心，视觉中心直接跟鼠标。
                center_x = desired_cx
                center_y = desired_cy
            nx = center_x - width * 0.5
            ny = center_y - height * 0.5
        else:
            nx = mx - self._drag_offset[0]
            ny = my - self._drag_offset[1]
        nx = round(nx / DRAG_SNAP) * DRAG_SNAP
        ny = round(ny / DRAG_SNAP) * DRAG_SNAP
        # 允许对象略微超出边界，但限制在当前地图范围内，避免拖丢。
        nx = max(-TILE_SIZE, min(self.mapdoc.pixel_width, nx))
        ny = max(-TILE_SIZE, min(self.mapdoc.pixel_height, ny))
        old_x = _finite(obj.get("x", 0.0))
        old_y = _finite(obj.get("y", 0.0))
        if nx == old_x and ny == old_y:
            return
        obj_kind = classify_object(obj)
        bound_specials: list[dict] = []
        if obj_kind in KINEMATIC_KINDS:
            bound_specials = self._bound_specials(obj)
        if not self._drag_undo_pushed:
            self._push_undo()
            self._drag_undo_pushed = True
        dx_move = nx - old_x
        dy_move = ny - old_y
        obj["x"] = nx
        obj["y"] = ny
        # 拖动移动平台/旋转板时，连同当前绑定在它上面的特殊地形一起平移，保持绑定关系。
        # 旋转板有绝对轴心时，板身视觉位移是未旋转 x/y 位移按当前角度旋转后的结果。
        move_x, move_y = dx_move, dy_move
        if obj_kind == "rotating_board" and (
            find_property(obj, "pivotX") is not None
            or find_property(obj, "pivotY") is not None
        ):
            screen_angle = -math.radians(rotating_board_angle(obj))
            c = math.cos(screen_angle)
            s = math.sin(screen_angle)
            move_x = dx_move * c - dy_move * s
            move_y = dx_move * s + dy_move * c
        for special in bound_specials:
            special["x"] = round(_finite(special.get("x", 0.0)) + move_x, 4)
            special["y"] = round(_finite(special.get("y", 0.0)) + move_y, 4)
        self._set_dirty(True)
        if self.prop_vars:
            self._load_property_values()
        # 拖动过程中不重建 Listbox，只重画对象层
        self._redraw_objects_layer()
        self._set_status(
            f"移动 {self._object_label(obj)}  尺寸 {format_number(width)}×{format_number(height)}"
        )

    def _on_mouse_up(self, _event: tk.Event) -> None:
        moved_or_edited = self._drag_obj is not None and self._drag_undo_pushed
        if self._paint_undo_pushed:
            self._last_paint_cell = None
        self._drag_obj = None
        self._paint_undo_pushed = False
        self._last_paint_cell = None
        self._drag_undo_pushed = False
        if moved_or_edited:
            self._refresh_object_list()
            self._rebuild_properties()
            self._redraw_objects_layer()


def main() -> int:
    import argparse

    parser = argparse.ArgumentParser(description="StickFight Tiled .tmj 地图编辑器")
    parser.add_argument(
        "map",
        nargs="?",
        default=str(Path(__file__).resolve().parent.parent / "assets" / "maps" / "arena.tmj"),
        help="要打开的 .tmj 地图（默认 assets/maps/arena.tmj）",
    )
    args = parser.parse_args()

    enable_windows_dpi_awareness()
    root = tk.Tk()
    try:
        mapdoc = MapDocument.load(args.map)
    except ValueError as exc:
        messagebox.showerror("打开失败", str(exc))
        mapdoc = MapDocument.new()
    app = MapEditorApp(root, mapdoc)
    if mapdoc.path is not None:
        app._set_status(f"已打开 {mapdoc.path.name}")
    else:
        app._set_status(f"已新建 {mapdoc.width}×{mapdoc.height} 地图")
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
