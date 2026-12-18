"""StickFight 武器外观草图工具（D5 武器设计阶段，D6 前置）。

独立的 Tkinter 小工具，用于在带吸附的网格画布上绘制武器轮廓。
仅用于设计，不参与模拟或游戏运行时。

设计坐标约定（与模拟层武器朝向一致）：
  - 原点 (0, 0) 为武器主握点。
  - +X 从握点指向武器尖端（“朝向”）。
  - +Y 向上（渲染到屏幕时翻转 Y）。
  - 单位与 StickFight 模拟单位一致（例如 katana 长度为 42）。

可编辑的 JSON 保存矢量轮廓、握持信息、导引范围和视图状态。
PNG 与 SVG 导出均为自包含实现（仅使用 Python 标准库，不依赖 Pillow）。

用法：
  python tools/weapon_sketch.py [sketch.json]
  python tools/weapon_sketch.py --from-weapon assets/data/weapons/刀剑/katana.json
  python tools/weapon_sketch.py sketch.json --export-png out.png --export-svg out.svg
"""

from __future__ import annotations

import argparse
import copy
import ctypes
import json
import math
import re
import struct
import sys
import zlib
from pathlib import Path

import tkinter as tk
from tkinter import filedialog, messagebox, ttk
from xml.sax.saxutils import escape as xml_escape


SCHEMA = "weapon-sketch/v1"
MAX_UNDO = 100

GRIP_STYLES = ("one_hand", "two_hand")
ATTACK_KINDS = ("sector", "line")
WEAPON_CLASSES = ("swing", "projectile", "hitscan")
SHAPE_KINDS = ("line", "polyline", "polygon")

WEAPON_CLASS_LABELS = {
    "swing": "近战挥砍 (swing)",
    "projectile": "投射物 (projectile)",
    "hitscan": "射线 (hitscan)",
}
GRIP_STYLE_LABELS = {
    "one_hand": "单手 (one_hand)",
    "two_hand": "双手 (two_hand)",
}
ATTACK_KIND_LABELS = {
    "sector": "扇形 (sector)",
    "line": "直线 (line)",
}
SHAPE_KIND_LABELS = {"line": "线段", "polyline": "折线", "polygon": "多边形"}

# 每把武器独立的技能冷却（秒）；与武器 JSON 的 skill_cooldown_sec / ultimate_cooldown_sec 对应。
DEFAULT_SKILL_COOLDOWN_SEC = 3.0
DEFAULT_ULTIMATE_COOLDOWN_SEC = 15.0
MAX_COOLDOWN_SEC = 3600.0

# Palette shared by Tk canvas, SVG and PNG exports.
COLOR_BG = "#fbfcfe"
COLOR_GRID_MINOR = "#edf1f6"
COLOR_GRID_MAJOR = "#d7dfea"
COLOR_GRID_AXIS = "#bcc7d6"
COLOR_SHAPE_STROKE = "#1f2937"
COLOR_SHAPE_FILL = "#c9d8e8"
COLOR_MIRROR = "#94a3b8"
COLOR_MIRROR_FILL = "#dbe4f0"
COLOR_GRIP = "#d6453d"
COLOR_OFFHAND = "#c26a12"
COLOR_DIRECTION = "#2563eb"
COLOR_COLLISION = "#d97706"
COLOR_ATTACK = "#0f9f6e"
COLOR_ATTACK_FILL = "#34b37f"
COLOR_TEXT = "#475569"
COLOR_SELECTION = "#2563eb"
UI_FONT_FAMILY = "Microsoft YaHei UI"

# Fixed simulation constants (kept in sync with src/sim/weapon/weapon_swing.cpp).
SIM_COLLISION_SAMPLE_COUNT = 6
SIM_COLLISION_START_RATIO = 0.25


# ---------------------------------------------------------------------------
# Document model
# ---------------------------------------------------------------------------


def _finite(value: object, fallback: float) -> float:
    try:
        result = float(value)
    except (TypeError, ValueError):
        return float(fallback)
    if not math.isfinite(result):
        return float(fallback)
    return result


def _clamp(value: float, lo: float, hi: float) -> float:
    return max(lo, min(hi, value))


def _damage(value: object, fallback: int = 0) -> int:
    return max(0, int(_finite(value, fallback) + 0.5))


def _cooldown_sec(value: object, fallback: float) -> float:
    """Clamp cooldown seconds to 0..MAX_COOLDOWN_SEC with millisecond precision."""
    return round(_clamp(_finite(value, fallback), 0.0, MAX_COOLDOWN_SEC), 3)


def _valid_color(value: object, fallback: str) -> str:
    if isinstance(value, str) and re.fullmatch(r"#[0-9a-fA-F]{6}", value.strip()):
        return value.strip().lower()
    return fallback


def _normalize_point(value: object, fallback: tuple[float, float] = (0.0, 0.0)) -> list[float]:
    if isinstance(value, (list, tuple)) and len(value) >= 2:
        return [_finite(value[0], fallback[0]), _finite(value[1], fallback[1])]
    return [float(fallback[0]), float(fallback[1])]


def default_doc() -> dict:
    return {
        "schema": SCHEMA,
        "weapon": {
            "id": "new_weapon",
            "name": "新建武器",
            "type": "",
            "class": "swing",
            "dmg": 0,
            "skills": [
                {"probability": 0.0, "dmg": 0},
                {"probability": 0.0, "dmg": 0},
            ],
            "ultimate_dmg": 0,
            "skill_cooldown_sec": DEFAULT_SKILL_COOLDOWN_SEC,
            "ultimate_cooldown_sec": DEFAULT_ULTIMATE_COOLDOWN_SEC,
        },
        "view": {"center": [20.0, 0.0], "zoom": 6.0},
        "grid": {
            "size": 4.0,
            "major_every": 5,
            "visible": True,
            "snap": True,
        },
        "display": {
            "mirror": False,
            "guides": True,
        },
        "grip": {
            "style": "two_hand",
            "offhand": [-12.0, 0.0],
        },
        "geometry": [],
        "guides": {
            "length": 42.0,
            "direction": {"enabled": True},
            "collision": {
                "enabled": True,
                "radius": 4.0,
                "start_ratio": SIM_COLLISION_START_RATIO,
                "sample_count": SIM_COLLISION_SAMPLE_COUNT,
            },
            "attack": {
                "enabled": True,
                "kind": "sector",
                "range": 58.0,
                "arc_deg": 91.7,
                "angle_deg": 0.0,
            },
        },
    }


def normalize_shape(raw: object, index: int) -> dict:
    if not isinstance(raw, dict):
        raise ValueError(f"geometry[{index}] 必须是对象")
    kind = str(raw.get("kind", "")).strip().lower()
    if kind not in SHAPE_KINDS:
        raise ValueError(f"geometry[{index}].kind 必须是 {', '.join(SHAPE_KINDS)} 之一")
    raw_points = raw.get("points")
    if not isinstance(raw_points, list):
        raise ValueError(f"geometry[{index}].points 必须是数组")
    points = [_normalize_point(p) for p in raw_points]
    min_points = 3 if kind == "polygon" else 2
    if len(points) < min_points:
        raise ValueError(f"geometry[{index}]（{kind}）至少需要 {min_points} 个点")
    if kind == "line":
        points = points[:2]

    stroke = _valid_color(raw.get("stroke"), COLOR_SHAPE_STROKE)
    stroke_width = _clamp(_finite(raw.get("stroke_width"), 2.2), 0.2, 30.0)
    fill_raw = raw.get("fill", COLOR_SHAPE_FILL if kind == "polygon" else None)
    if kind == "polygon" and fill_raw is not None:
        fill = _valid_color(fill_raw, COLOR_SHAPE_FILL)
    else:
        fill = None
    fill_opacity = _clamp(_finite(raw.get("fill_opacity"), 0.65), 0.0, 1.0)
    dash_raw = raw.get("dash")
    dash = None
    if isinstance(dash_raw, (list, tuple)) and len(dash_raw) >= 2:
        dash = [max(0.5, _finite(v, 0.0)) for v in dash_raw[:2]]
    shape = {
        "kind": kind,
        "points": points,
        "stroke": stroke,
        "stroke_width": stroke_width,
        "fill": fill,
        "fill_opacity": fill_opacity,
    }
    if dash:
        shape["dash"] = dash
    return shape


def normalize_doc(raw: object) -> dict:
    if not isinstance(raw, dict):
        raise ValueError("草图 JSON 根节点必须是对象")
    doc = default_doc()

    weapon = raw.get("weapon")
    if isinstance(weapon, dict):
        doc["weapon"]["id"] = str(weapon.get("id", doc["weapon"]["id"])).strip() or "new_weapon"
        doc["weapon"]["name"] = str(weapon.get("name", doc["weapon"]["name"]))
        doc["weapon"]["type"] = str(weapon.get("type", ""))
        cls = str(weapon.get("class", doc["weapon"]["class"])).strip().lower()
        doc["weapon"]["class"] = cls if cls in WEAPON_CLASSES else "swing"
        doc["weapon"]["dmg"] = _damage(weapon.get("dmg"))
        raw_skills = weapon.get("skills")
        if isinstance(raw_skills, list):
            for index, skill in enumerate(raw_skills[:2]):
                if isinstance(skill, dict):
                    doc["weapon"]["skills"][index]["probability"] = _clamp(
                        _finite(skill.get("probability"), 0.0), 0.0, 100.0
                    )
                    doc["weapon"]["skills"][index]["dmg"] = _damage(skill.get("dmg"))
        doc["weapon"]["ultimate_dmg"] = _damage(weapon.get("ultimate_dmg"))
        doc["weapon"]["skill_cooldown_sec"] = _cooldown_sec(
            weapon.get("skill_cooldown_sec"), DEFAULT_SKILL_COOLDOWN_SEC
        )
        doc["weapon"]["ultimate_cooldown_sec"] = _cooldown_sec(
            weapon.get("ultimate_cooldown_sec"), DEFAULT_ULTIMATE_COOLDOWN_SEC
        )

    view = raw.get("view")
    if isinstance(view, dict):
        doc["view"]["center"] = _normalize_point(view.get("center"), (20.0, 0.0))
        doc["view"]["zoom"] = _clamp(_finite(view.get("zoom"), 6.0), 0.25, 50.0)

    grid = raw.get("grid")
    if isinstance(grid, dict):
        doc["grid"]["size"] = _clamp(_finite(grid.get("size"), 4.0), 0.25, 200.0)
        doc["grid"]["major_every"] = int(_clamp(round(_finite(grid.get("major_every"), 5)), 2, 20))
        doc["grid"]["visible"] = bool(grid.get("visible", True))
        doc["grid"]["snap"] = bool(grid.get("snap", True))

    display = raw.get("display")
    if isinstance(display, dict):
        doc["display"]["mirror"] = bool(display.get("mirror", False))
        doc["display"]["guides"] = bool(display.get("guides", True))

    grip = raw.get("grip")
    if isinstance(grip, dict):
        style = str(grip.get("style", "one_hand")).strip().lower()
        doc["grip"]["style"] = style if style in GRIP_STYLES else "one_hand"
        doc["grip"]["offhand"] = _normalize_point(grip.get("offhand"), (-12.0, 0.0))
    else:
        doc["grip"]["style"] = "one_hand"

    geometry = raw.get("geometry", [])
    if geometry is None:
        geometry = []
    if not isinstance(geometry, list):
        raise ValueError("geometry 必须是数组")
    doc["geometry"] = [normalize_shape(item, i) for i, item in enumerate(geometry)]

    guides = raw.get("guides")
    if isinstance(guides, dict):
        doc["guides"]["length"] = max(1.0, _finite(guides.get("length"), 42.0))
        direction = guides.get("direction")
        if isinstance(direction, dict):
            doc["guides"]["direction"]["enabled"] = bool(direction.get("enabled", True))

        collision = guides.get("collision")
        if isinstance(collision, dict):
            c = doc["guides"]["collision"]
            c["enabled"] = bool(collision.get("enabled", True))
            c["radius"] = _clamp(_finite(collision.get("radius"), 4.0), 0.0, 200.0)
            c["start_ratio"] = _clamp(_finite(collision.get("start_ratio"), 0.25), 0.0, 0.95)
            c["sample_count"] = int(
                _clamp(round(_finite(collision.get("sample_count"), 6)), 2, 24)
            )

        attack = guides.get("attack")
        if isinstance(attack, dict):
            a = doc["guides"]["attack"]
            a["enabled"] = bool(attack.get("enabled", True))
            kind = str(attack.get("kind", "sector")).strip().lower()
            a["kind"] = kind if kind in ATTACK_KINDS else "sector"
            a["range"] = max(0.5, _finite(attack.get("range"), 58.0))
            a["arc_deg"] = _clamp(_finite(attack.get("arc_deg"), 91.7), 0.0, 360.0)
            a["angle_deg"] = _finite(attack.get("angle_deg"), 0.0)

    return doc


def load_sketch(path: str | Path) -> dict:
    p = Path(path)
    try:
        raw = json.loads(p.read_text(encoding="utf-8"))
    except OSError as exc:
        raise ValueError(f"无法读取 {p}：{exc}") from exc
    except json.JSONDecodeError as exc:
        raise ValueError(f"{p} 中的 JSON 无效：{exc}") from exc
    return normalize_doc(raw)


def save_sketch(path: str | Path, doc: dict) -> None:
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    text = json.dumps(normalize_doc(doc), ensure_ascii=False, indent=2) + "\n"
    p.write_text(text, encoding="utf-8")


def fmt_num(value: float) -> str:
    text = f"{float(value):.3f}".rstrip("0").rstrip(".")
    return "0" if text in ("", "-0") else text


# ---------------------------------------------------------------------------
# Geometric helpers
# ---------------------------------------------------------------------------


def snap_value(value: float, step: float) -> float:
    if step <= 0.0:
        return float(value)
    return round(value / step) * step


def snap_point(point: list[float] | tuple[float, float], step: float) -> list[float]:
    return [snap_value(float(point[0]), step), snap_value(float(point[1]), step)]


def dir_from_deg(deg: float) -> tuple[float, float]:
    rad = math.radians(deg)
    return math.cos(rad), math.sin(rad)


def arc_points(
    center: tuple[float, float], radius: float, start_deg: float, end_deg: float, segments: int = 48
) -> list[list[float]]:
    cx, cy = center
    sweep = end_deg - start_deg
    if abs(sweep) < 1e-6:
        return [[cx + math.cos(math.radians(start_deg)) * radius,
                 cy + math.sin(math.radians(start_deg)) * radius]]
    steps = max(4, int(math.ceil(segments * abs(sweep) / 360.0)))
    pts = []
    for i in range(steps + 1):
        ang = math.radians(start_deg + sweep * i / steps)
        pts.append([cx + math.cos(ang) * radius, cy + math.sin(ang) * radius])
    return pts


def dist_point_segment(
    p: tuple[float, float], a: tuple[float, float], b: tuple[float, float]
) -> float:
    px, py = p
    ax, ay = a
    bx, by = b
    dx = bx - ax
    dy = by - ay
    length_sq = dx * dx + dy * dy
    if length_sq <= 1e-12:
        return math.hypot(px - ax, py - ay)
    t = _clamp(((px - ax) * dx + (py - ay) * dy) / length_sq, 0.0, 1.0)
    qx = ax + dx * t
    qy = ay + dy * t
    return math.hypot(px - qx, py - qy)


def point_in_polygon(p: tuple[float, float], poly: list[list[float]]) -> bool:
    x, y = p
    inside = False
    n = len(poly)
    j = n - 1
    for i in range(n):
        xi, yi = poly[i][0], poly[i][1]
        xj, yj = poly[j][0], poly[j][1]
        if (yi > y) != (yj > y):
            x_cross = (xj - xi) * (y - yi) / (yj - yi) + xi
            if x < x_cross:
                inside = not inside
        j = i
    return inside


# ---------------------------------------------------------------------------
# Weapon JSON baseline import
# ---------------------------------------------------------------------------


def apply_weapon_json(doc: dict, weapon_data: dict, grip_style: str | None = None) -> None:
    """Apply numeric baseline fields from an assets/data/weapons/.../*.json file."""
    if not isinstance(weapon_data, dict):
        raise ValueError("武器 JSON 根节点必须是对象")
    doc["weapon"]["id"] = str(weapon_data.get("id", doc["weapon"]["id"])).strip() or doc["weapon"]["id"]
    doc["weapon"]["name"] = str(weapon_data.get("name", doc["weapon"]["name"]))
    doc["weapon"]["dmg"] = _damage(weapon_data.get("dmg"), doc["weapon"]["dmg"])
    skills = weapon_data.get("skills")
    if isinstance(skills, list):
        for index, skill in enumerate(skills[:2]):
            if isinstance(skill, dict):
                doc["weapon"]["skills"][index]["probability"] = _clamp(
                    _finite(skill.get("probability"), 0.0), 0.0, 100.0
                )
                doc["weapon"]["skills"][index]["dmg"] = _damage(skill.get("dmg"))
    doc["weapon"]["ultimate_dmg"] = _damage(
        weapon_data.get("ultimate_dmg"), doc["weapon"]["ultimate_dmg"]
    )
    doc["weapon"]["skill_cooldown_sec"] = _cooldown_sec(
        weapon_data.get("skill_cooldown_sec"), doc["weapon"]["skill_cooldown_sec"]
    )
    doc["weapon"]["ultimate_cooldown_sec"] = _cooldown_sec(
        weapon_data.get("ultimate_cooldown_sec"), doc["weapon"]["ultimate_cooldown_sec"]
    )
    cls = str(weapon_data.get("class", "swing")).strip().lower()
    if cls not in WEAPON_CLASSES:
        cls = "swing"
    doc["weapon"]["class"] = cls
    # ``type`` is the parent directory name of the weapon JSON if known.
    path = weapon_data.get("_source_type")
    if isinstance(path, str) and path:
        doc["weapon"]["type"] = path

    pendulum = weapon_data.get("pendulum")
    if isinstance(pendulum, dict):
        if "length" in pendulum:
            doc["guides"]["length"] = max(1.0, _finite(pendulum.get("length"), doc["guides"]["length"]))
        if "collisionRadius" in pendulum:
            doc["guides"]["collision"]["radius"] = _clamp(
                _finite(pendulum.get("collisionRadius"), doc["guides"]["collision"]["radius"]), 0.0, 200.0
            )
    if "range" in weapon_data:
        doc["guides"]["attack"]["range"] = max(0.5, _finite(weapon_data.get("range"), doc["guides"]["attack"]["range"]))
    if "arc" in weapon_data:
        # Weapon JSON stores arc in radians; sketch guides use degrees.
        arc_rad = _finite(weapon_data.get("arc"), 0.0)
        if arc_rad > 0.0:
            doc["guides"]["attack"]["arc_deg"] = _clamp(math.degrees(arc_rad), 0.0, 360.0)
    doc["guides"]["attack"]["kind"] = "sector" if cls == "swing" else "line"
    doc["guides"]["attack"]["enabled"] = True

    if grip_style in GRIP_STYLES:
        doc["grip"]["style"] = grip_style


def load_weapon_json(path: str | Path) -> dict:
    p = Path(path)
    try:
        data = json.loads(p.read_text(encoding="utf-8"))
    except OSError as exc:
        raise ValueError(f"无法读取 {p}：{exc}") from exc
    except json.JSONDecodeError as exc:
        raise ValueError(f"{p} 中的 JSON 无效：{exc}") from exc
    if not isinstance(data, dict):
        raise ValueError(f"{p}：武器 JSON 根节点必须是对象")
    # The immediate parent folder is the weapon type (e.g. 刀剑 / 长棍).
    data["_source_type"] = p.parent.name
    return data


def create_doc_from_weapon(path: str | Path, grip_style: str | None = None) -> dict:
    data = load_weapon_json(path)
    doc = default_doc()
    chosen_grip = grip_style if grip_style in GRIP_STYLES else "one_hand"
    doc["grip"]["style"] = chosen_grip
    apply_weapon_json(doc, data)
    length = doc["guides"]["length"]
    offhand_x = -max(4.0, round(length * 0.3 / 4.0) * 4.0)
    doc["grip"]["offhand"] = [offhand_x, 0.0]
    return doc


# ---------------------------------------------------------------------------
# Scene construction (shared by canvas, SVG, PNG)
# ---------------------------------------------------------------------------


def _shape_commands(
    shape: dict,
    *,
    flip_y: bool = False,
    stroke_override: str | None = None,
    fill_override: str | None = None,
    fill_opacity_override: float | None = None,
    width_override: float | None = None,
    dash_override: list[float] | None = None,
) -> list[dict]:
    pts = [[p[0], (-p[1] if flip_y else p[1])] for p in shape["points"]]
    kind = shape["kind"]
    stroke = stroke_override if stroke_override is not None else shape["stroke"]
    width = width_override if width_override is not None else shape["stroke_width"]
    dash = dash_override if dash_override is not None else shape.get("dash")

    if kind == "polygon":
        fill = fill_override if fill_override is not None else shape.get("fill")
        opacity = (
            fill_opacity_override
            if fill_opacity_override is not None
            else shape.get("fill_opacity", 0.65)
        )
        return [
            {
                "type": "polygon",
                "points": pts,
                "fill": fill,
                "fill_opacity": opacity,
                "stroke": stroke,
                "width": width,
                "dash": dash,
            }
        ]
    return [
        {
            "type": "polyline",
            "points": pts,
            "stroke": stroke,
            "width": width,
            "dash": dash,
        }
    ]


def build_scene(doc: dict, *, show_guides: bool | None = None, mirror: bool | None = None) -> list[dict]:
    if show_guides is None:
        show_guides = doc["display"]["guides"]
    if mirror is None:
        mirror = doc["display"]["mirror"]

    guides = doc["guides"]
    length = max(1.0, float(guides["length"]))
    cmds: list[dict] = []
    labels: list[dict] = []

    def add_label(
        pos: list[float] | tuple[float, float],
        offset: tuple[float, float],
        text: str,
        color: str = COLOR_TEXT,
        anchor: str = "left",
        size: float = 12.0,
        weight: str = "normal",
    ) -> None:
        labels.append(
            {
                "type": "text",
                "pos": [float(pos[0]), float(pos[1])],
                "offset": [float(offset[0]), float(offset[1])],
                "text": text,
                "fill": color,
                "size": float(size),
                "anchor": anchor,
                "weight": weight,
            }
        )

    attack = guides["attack"]
    collision = guides["collision"]

    # --- 1) Attack range fill / sector (behind artwork) ---
    if show_guides and attack["enabled"]:
        kind = attack["kind"]
        attack_range = max(0.5, float(attack["range"]))
        angle = float(attack["angle_deg"])
        if kind == "sector":
            arc_deg = _clamp(float(attack["arc_deg"]), 0.0, 360.0)
            half = arc_deg * 0.5
            start = angle - half
            end = angle + half
            arc_pts = arc_points((0.0, 0.0), attack_range, start, end)
            if len(arc_pts) >= 2:
                fan = [[0.0, 0.0]] + arc_pts + [[0.0, 0.0]]
                cmds.append(
                    {
                        "type": "polygon",
                        "points": fan,
                        "fill": COLOR_ATTACK_FILL,
                        "fill_opacity": 0.10,
                        "stroke": None,
                        "width": 0.0,
                        "dash": None,
                    }
                )
                cmds.append(
                    {
                        "type": "polyline",
                        "points": arc_pts,
                        "stroke": COLOR_ATTACK,
                        "width": 1.6,
                        "dash": [6.0, 4.0],
                    }
                )
                for endpoint in (arc_pts[0], arc_pts[-1]):
                    cmds.append(
                        {
                            "type": "polyline",
                            "points": [[0.0, 0.0], endpoint],
                            "stroke": COLOR_ATTACK,
                            "width": 1.2,
                            "dash": [4.0, 4.0],
                        }
                    )
            if arc_deg > 0.0:
                # Put the label in the upper half of the sweep, away from the +X axis
                # and the tip / collision labels.
                label_angle = angle + half * 0.55
                lx, ly = dir_from_deg(label_angle)
                add_label(
                    [lx * attack_range * 0.82, ly * attack_range * 0.82],
                    (0, 0),
                    f"攻击 {fmt_num(attack_range)}u / {fmt_num(round(arc_deg, 1))}°",
                    COLOR_ATTACK,
                    "center",
                    weight="bold",
                )

    # --- 2) Artwork shapes ---
    for shape in doc["geometry"]:
        cmds.extend(_shape_commands(shape))

    # --- 3) Mirror preview across the weapon axis (Y -> -Y) ---
    if mirror:
        for shape in doc["geometry"]:
            cmds.extend(
                _shape_commands(
                    shape,
                    flip_y=True,
                    stroke_override=COLOR_MIRROR,
                    fill_override=COLOR_MIRROR_FILL if shape["kind"] == "polygon" else None,
                    fill_opacity_override=0.28,
                    width_override=max(1.1, min(1.8, float(shape["stroke_width"]))),
                    dash_override=[5.0, 4.0],
                )
            )

    # --- 4) Suggested collision band (after artwork so it stays visible) ---
    if show_guides and collision["enabled"]:
        radius = max(0.0, float(collision["radius"]))
        start_ratio = _clamp(float(collision["start_ratio"]), 0.0, 0.95)
        sample_count = max(2, int(collision["sample_count"]))
        s0 = length * start_ratio
        mid = (s0 + length) * 0.5
        if radius > 0.0:
            band = [[s0, -radius], [length, -radius], [length, radius], [s0, radius], [s0, -radius]]
            cmds.append(
                {
                    "type": "polygon",
                    "points": band[:-1],
                    "fill": COLOR_COLLISION,
                    "fill_opacity": 0.14,
                    "stroke": None,
                    "width": 0.0,
                    "dash": None,
                }
            )
            cmds.append(
                {
                    "type": "polyline",
                    "points": band,
                    "stroke": COLOR_COLLISION,
                    "width": 1.4,
                    "dash": [5.0, 4.0],
                }
            )
        else:
            cmds.append(
                {
                    "type": "polyline",
                    "points": [[s0, 0.0], [length, 0.0]],
                    "stroke": COLOR_COLLISION,
                    "width": 1.3,
                    "dash": [5.0, 4.0],
                }
            )
        dot_radius = max(0.45, min(0.8, radius * 0.22 if radius > 0.0 else 0.5))
        for i in range(sample_count):
            t = i / float(sample_count - 1)
            sx = length * (start_ratio + (1.0 - start_ratio) * t)
            cmds.append(
                {
                    "type": "circle",
                    "center": [sx, 0.0],
                    "radius": dot_radius,
                    "fill": COLOR_COLLISION,
                    "fill_opacity": 0.80,
                    "stroke": None,
                    "width": 0.0,
                    "dash": None,
                }
            )
        add_label(
            [mid, max(radius, 0.5)],
            (0, -12),
            f"碰撞半径 r={fmt_num(radius)}（{sample_count} 采样）",
            COLOR_COLLISION,
            "center",
        )

    # --- 5) Attack line guide (projectile / hitscan) ---
    if show_guides and attack["enabled"] and attack["kind"] == "line":
        attack_range = max(0.5, float(attack["range"]))
        angle = float(attack["angle_deg"])
        dx, dy = dir_from_deg(angle)
        end = [dx * attack_range, dy * attack_range]
        cmds.append(
            {
                "type": "arrow",
                "points": [[0.0, 0.0], end],
                "stroke": COLOR_ATTACK,
                "width": 1.6,
                "dash": [6.0, 4.0],
                "head_px": 10.0,
            }
        )
        add_label(
            end,
            (0, -13),
            f"攻击距离 {fmt_num(attack_range)}u",
            COLOR_ATTACK,
            "center",
            weight="bold",
        )

    # --- 6) Weapon forward direction / tip length ---
    if show_guides and guides["direction"]["enabled"]:
        cmds.append(
            {
                "type": "arrow",
                "points": [[0.0, 0.0], [length, 0.0]],
                "stroke": COLOR_DIRECTION,
                "width": 1.8,
                "dash": None,
                "head_px": 9.0,
            }
        )
        cmds.append(
            {
                "type": "polyline",
                "points": [[length, -1.3], [length, 1.3]],
                "stroke": COLOR_DIRECTION,
                "width": 1.6,
                "dash": None,
            }
        )
        add_label([length, 0.0], (8, 14), f"朝向 +X / 尖端 {fmt_num(length)}u", COLOR_DIRECTION, "left")

    # --- 7) Grip markers ---
    if show_guides:
        grip_pos = [0.0, 0.0]
        cmds.append(
            {
                "type": "circle",
                "center": grip_pos,
                "radius": 0.8,
                "fill": "#ffffff",
                "fill_opacity": 1.0,
                "stroke": COLOR_GRIP,
                "width": 2.0,
                "dash": None,
            }
        )
        cmds.append(
            {
                "type": "circle",
                "center": grip_pos,
                "radius": 0.28,
                "fill": COLOR_GRIP,
                "fill_opacity": 1.0,
                "stroke": None,
                "width": 0.0,
                "dash": None,
            }
        )
        add_label(grip_pos, (10, 16), "握点 (0,0)", COLOR_GRIP, "left", weight="bold")

        if doc["grip"]["style"] == "two_hand":
            off = doc["grip"]["offhand"]
            cmds.append(
                {
                    "type": "circle",
                    "center": off,
                    "radius": 0.8,
                    "fill": "#ffffff",
                    "fill_opacity": 1.0,
                    "stroke": COLOR_OFFHAND,
                    "width": 2.0,
                    "dash": None,
                }
            )
            cmds.append(
                {
                    "type": "circle",
                    "center": off,
                    "radius": 0.28,
                    "fill": COLOR_OFFHAND,
                    "fill_opacity": 1.0,
                    "stroke": None,
                    "width": 0.0,
                    "dash": None,
                }
            )
            if off[0] <= 0.0:
                add_label(
                    off, (-10, 16), f"辅手 ({fmt_num(off[0])}, {fmt_num(off[1])})",
                    COLOR_OFFHAND, "right",
                )
            else:
                add_label(
                    off, (10, 16), f"辅手 ({fmt_num(off[0])}, {fmt_num(off[1])})",
                    COLOR_OFFHAND, "left",
                )

    # --- 8) Labels on top ---
    cmds.extend(labels)
    return cmds


def command_bounds(cmds: list[dict]) -> tuple[float, float, float, float]:
    xs: list[float] = [0.0]
    ys: list[float] = [0.0]
    for cmd in cmds:
        ctype = cmd["type"]
        if ctype in ("polyline", "polygon", "arrow"):
            for p in cmd["points"]:
                xs.append(float(p[0]))
                ys.append(float(p[1]))
        elif ctype == "circle":
            cx, cy = cmd["center"]
            r = float(cmd["radius"])
            xs.extend([cx - r, cx + r])
            ys.extend([cy - r, cy + r])
        elif ctype == "text":
            xs.append(float(cmd["pos"][0]))
            ys.append(float(cmd["pos"][1]))
    return min(xs), max(xs), min(ys), max(ys)


def expand_bounds(
    bounds: tuple[float, float, float, float], min_span: float = 16.0
) -> tuple[float, float, float, float]:
    minx, maxx, miny, maxy = bounds
    if maxx - minx < min_span:
        mid = (minx + maxx) * 0.5
        minx, maxx = mid - min_span * 0.5, mid + min_span * 0.5
    if maxy - miny < min_span:
        mid = (miny + maxy) * 0.5
        miny, maxy = mid - min_span * 0.5, mid + min_span * 0.5
    return minx, maxx, miny, maxy


# ---------------------------------------------------------------------------
# Grid helpers
# ---------------------------------------------------------------------------


def choose_grid_step(grid_size: float, pixels_per_unit: float, min_px: float = 4.0) -> float:
    step = max(0.25, float(grid_size))
    guard = 0
    while step * pixels_per_unit < min_px and guard < 64:
        step *= 2.0
        guard += 1
    return step


def grid_segments(
    doc: dict,
    x0: float,
    x1: float,
    y0: float,
    y1: float,
    pixels_per_unit: float,
    min_px: float = 4.0,
) -> list[tuple[tuple[float, float], tuple[float, float], str, float]]:
    if not doc["grid"]["visible"]:
        return []
    step = choose_grid_step(doc["grid"]["size"], pixels_per_unit, min_px)
    major_every = max(2, int(doc["grid"]["major_every"]))
    segs: list[tuple[tuple[float, float], tuple[float, float], str, float]] = []

    def style(k: int) -> tuple[str, float]:
        if k == 0:
            return COLOR_GRID_AXIS, 1.4
        if k % major_every == 0:
            return COLOR_GRID_MAJOR, 1.0
        return COLOR_GRID_MINOR, 1.0

    kx0 = int(math.floor(x0 / step)) - 1
    kx1 = int(math.ceil(x1 / step)) + 1
    for k in range(kx0, kx1 + 1):
        x = k * step
        if x < x0 - 1e-6 or x > x1 + 1e-6:
            continue
        color, width = style(k)
        segs.append(((x, y0), (x, y1), color, width))
    ky0 = int(math.floor(y0 / step)) - 1
    ky1 = int(math.ceil(y1 / step)) + 1
    for k in range(ky0, ky1 + 1):
        y = k * step
        if y < y0 - 1e-6 or y > y1 + 1e-6:
            continue
        color, width = style(k)
        segs.append(((x0, y), (x1, y), color, width))
    return segs


# ---------------------------------------------------------------------------
# SVG export
# ---------------------------------------------------------------------------


class ExportView:
    def __init__(
        self,
        bounds: tuple[float, float, float, float],
        max_width: int = 1400,
        max_height: int = 900,
        margin_x: int = 240,
        margin_y: int = 56,
        min_scale: float = 4.5,
        hard_max_width: int = 3400,
        min_width: int = 420,
        min_height: int = 340,
    ) -> None:
        minx, maxx, miny, maxy = expand_bounds(bounds)
        span_x = max(1e-3, maxx - minx)
        span_y = max(1e-3, maxy - miny)
        self.minx, self.maxx, self.miny, self.maxy = minx, maxx, miny, maxy
        fit_scale = min(
            (max_width - 2 * margin_x) / span_x,
            (max_height - 2 * margin_y) / span_y,
        )
        # Very long guides (e.g. pistol range) would shrink the weapon to a few pixels.
        # Keep a readable minimum scale, widening the export up to hard_max_width.
        floor_scale = min(min_scale, (hard_max_width - 2 * margin_x) / span_x)
        self.scale = max(0.02, fit_scale, floor_scale)
        raw_w = span_x * self.scale
        raw_h = span_y * self.scale
        self.width = max(min_width, int(math.ceil(raw_w + 2 * margin_x)))
        self.height = max(min_height, int(math.ceil(raw_h + 2 * margin_y)))
        # Center the content inside the final canvas; every side keeps >= its margin.
        self.pad_x = (self.width - raw_w) * 0.5
        self.pad_y = (self.height - raw_h) * 0.5

    def doc_to_px(self, p: list[float] | tuple[float, float]) -> tuple[float, float]:
        return (
            self.pad_x + (float(p[0]) - self.minx) * self.scale,
            self.pad_y + (self.maxy - float(p[1])) * self.scale,
        )

    def px_to_doc(self, x: float, y: float) -> tuple[float, float]:
        return (
            self.minx + (x - self.pad_x) / self.scale,
            self.maxy - (y - self.pad_y) / self.scale,
        )


def _svg_dash_attr(dash: object) -> str:
    if isinstance(dash, (list, tuple)) and len(dash) >= 2:
        return f' stroke-dasharray="{dash[0]:.1f} {dash[1]:.1f}"'
    return ""


def _svg_points(points: list[list[float]], view: ExportView) -> str:
    parts = []
    for p in points:
        x, y = view.doc_to_px(p)
        parts.append(f"{x:.2f},{y:.2f}")
    return " ".join(parts)


def _arrow_geometry(
    p1: tuple[float, float], p2: tuple[float, float], head: float
) -> tuple[tuple[float, float], list[tuple[float, float]]]:
    dx = p2[0] - p1[0]
    dy = p2[1] - p1[1]
    length = math.hypot(dx, dy)
    if length < 1e-6:
        return p1, [p1, p1, p1]
    ux = dx / length
    uy = dy / length
    head = min(head, length)
    base = (p2[0] - ux * head, p2[1] - uy * head)
    nx = -uy * head * 0.45
    ny = ux * head * 0.45
    tri = [
        (p2[0], p2[1]),
        (base[0] + nx, base[1] + ny),
        (base[0] - nx, base[1] - ny),
    ]
    return base, tri


def export_svg(doc: dict, path: str | Path) -> None:
    doc = normalize_doc(doc)
    scene = build_scene(doc)
    bounds = command_bounds(scene)
    view = ExportView(bounds)
    W, H = view.width, view.height
    P = view.doc_to_px

    lines: list[str] = []
    lines.append('<?xml version="1.0" encoding="UTF-8"?>')
    lines.append(
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" '
        f'viewBox="0 0 {W} {H}">'
    )
    title = f"{doc['weapon']['id']} - {doc['weapon']['name']}"
    lines.append(f"  <title>{xml_escape(title)}</title>")
    lines.append(f'  <rect width="{W}" height="{H}" fill="{COLOR_BG}"/>')

    # Grid layer
    left, top = view.px_to_doc(0, 0)
    right, bottom = view.px_to_doc(W, H)
    segs = grid_segments(doc, left, right, bottom, top, view.scale)
    if segs:
        lines.append('  <g id="grid">')
        for a, b, color, width in segs:
            ax, ay = P(a)
            bx, by = P(b)
            lines.append(
                f'    <line x1="{ax:.2f}" y1="{ay:.2f}" x2="{bx:.2f}" y2="{by:.2f}" '
                f'stroke="{color}" stroke-width="{width:.2f}"/>'
            )
        lines.append("  </g>")

    lines.append('  <g id="scene">')
    for cmd in scene:
        ctype = cmd["type"]
        if ctype == "polyline":
            pts = _svg_points(cmd["points"], view)
            lines.append(
                f'    <polyline points="{pts}" fill="none" stroke="{cmd["stroke"]}" '
                f'stroke-width="{float(cmd["width"]):.2f}" stroke-linecap="round" '
                f'stroke-linejoin="round"{_svg_dash_attr(cmd.get("dash"))}/>'
            )
        elif ctype == "polygon":
            pts = _svg_points(cmd["points"], view)
            fill = cmd.get("fill")
            opacity = float(cmd.get("fill_opacity", 1.0))
            stroke = cmd.get("stroke")
            width = float(cmd.get("width", 0.0))
            fill_attr = f'fill="{fill}" fill-opacity="{opacity:.3f}"' if fill and opacity > 0 else 'fill="none"'
            stroke_attr = ""
            if stroke and width > 0:
                stroke_attr = (
                    f' stroke="{stroke}" stroke-width="{width:.2f}" stroke-linejoin="round"'
                    + _svg_dash_attr(cmd.get("dash"))
                )
            lines.append(f'    <polygon points="{pts}" {fill_attr}{stroke_attr}/>')
        elif ctype == "circle":
            cx, cy = P(cmd["center"])
            r = float(cmd["radius"]) * view.scale
            fill = cmd.get("fill")
            opacity = float(cmd.get("fill_opacity", 1.0))
            stroke = cmd.get("stroke")
            width = float(cmd.get("width", 0.0))
            fill_attr = f'fill="{fill}" fill-opacity="{opacity:.3f}"' if fill and opacity > 0 else 'fill="none"'
            stroke_attr = ""
            if stroke and width > 0:
                stroke_attr = (
                    f' stroke="{stroke}" stroke-width="{width:.2f}"'
                    + _svg_dash_attr(cmd.get("dash"))
                )
            lines.append(f'    <circle cx="{cx:.2f}" cy="{cy:.2f}" r="{max(0.01, r):.2f}" {fill_attr}{stroke_attr}/>')
        elif ctype == "arrow":
            p1 = P(cmd["points"][0])
            p2 = P(cmd["points"][1])
            base, tri = _arrow_geometry(p1, p2, float(cmd.get("head_px", 10.0)))
            tri_pts = " ".join(f"{x:.2f},{y:.2f}" for x, y in tri)
            lines.append(
                f'    <line x1="{p1[0]:.2f}" y1="{p1[1]:.2f}" x2="{base[0]:.2f}" y2="{base[1]:.2f}" '
                f'stroke="{cmd["stroke"]}" stroke-width="{float(cmd["width"]):.2f}" '
                f'stroke-linecap="round"{_svg_dash_attr(cmd.get("dash"))}/>'
            )
            lines.append(f'    <polygon points="{tri_pts}" fill="{cmd["stroke"]}" stroke="none"/>')
        elif ctype == "text":
            px, py = P(cmd["pos"])
            ox, oy = cmd["offset"]
            anchor = {"left": "start", "center": "middle", "right": "end"}.get(cmd["anchor"], "start")
            text = xml_escape(cmd["text"])
            weight = ' font-weight="bold"' if cmd.get("weight") == "bold" else ""
            lines.append(
                f'    <text x="{px + ox:.2f}" y="{py + oy:.2f}" fill="{cmd["fill"]}" '
                f'font-family="Microsoft YaHei UI, Microsoft YaHei, Segoe UI, Arial, sans-serif" '
                f'font-size="{float(cmd["size"]):.1f}" text-anchor="{anchor}" '
                f'dominant-baseline="central"{weight}>{text}</text>'
            )
    lines.append("  </g>")
    lines.append("</svg>")
    out = Path(path)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(lines) + "\n", encoding="utf-8")


# ---------------------------------------------------------------------------
# PNG export (pure standard library rasterizer)
# ---------------------------------------------------------------------------


def _hex_to_rgb(color: str) -> tuple[int, int, int]:
    c = color.lstrip("#")
    return int(c[0:2], 16), int(c[2:4], 16), int(c[4:6], 16)


def _dashed_segments(
    points: list[tuple[float, float]], pattern: list[float] | tuple[float, ...]
) -> list[tuple[tuple[float, float], tuple[float, float]]]:
    if not pattern or len(pattern) < 2:
        return [(points[i], points[i + 1]) for i in range(len(points) - 1)]
    segs: list[tuple[tuple[float, float], tuple[float, float]]] = []
    pat = [max(1e-3, float(v)) for v in pattern]
    idx = 0
    remaining = pat[0]
    on = True
    for i in range(len(points) - 1):
        p = points[i]
        q = points[i + 1]
        dx = q[0] - p[0]
        dy = q[1] - p[1]
        seg_len = math.hypot(dx, dy)
        if seg_len <= 1e-9:
            continue
        ux = dx / seg_len
        uy = dy / seg_len
        pos = 0.0
        while pos < seg_len - 1e-9:
            if remaining <= 1e-9:
                idx = (idx + 1) % len(pat)
                remaining = pat[idx]
                on = idx % 2 == 0
            step = min(remaining, seg_len - pos)
            if on and step > 1e-9:
                a = (p[0] + ux * pos, p[1] + uy * pos)
                b = (p[0] + ux * (pos + step), p[1] + uy * (pos + step))
                segs.append((a, b))
            pos += step
            remaining -= step
    return segs


# Compact 5x7 bitmap font for labels in the pure-Python PNG export.
_FONT_5X7: dict[str, list[str]] = {
    " ": [".....", ".....", ".....", ".....", ".....", ".....", "....."],
    "A": [".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "B": ["####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."],
    "C": [".###.", "#...#", "#....", "#....", "#....", "#...#", ".###."],
    "D": ["####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."],
    "E": ["#####", "#....", "#....", "####.", "#....", "#....", "#####"],
    "F": ["#####", "#....", "#....", "####.", "#....", "#....", "#...."],
    "G": [".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".###."],
    "H": ["#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "I": ["#####", "..#..", "..#..", "..#..", "..#..", "..#..", "#####"],
    "J": ["..###", "...#.", "...#.", "...#.", "...#.", "#..#.", ".##.."],
    "K": ["#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"],
    "L": ["#....", "#....", "#....", "#....", "#....", "#....", "#####"],
    "M": ["#...#", "##.##", "#.#.#", "#.#.#", "#...#", "#...#", "#...#"],
    "N": ["#...#", "##..#", "#.#.#", "#.#.#", "#..##", "#...#", "#...#"],
    "O": [".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "P": ["####.", "#...#", "#...#", "####.", "#....", "#....", "#...."],
    "Q": [".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#"],
    "R": ["####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"],
    "S": [".####", "#....", "#....", ".###.", "....#", "....#", "####."],
    "T": ["#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."],
    "U": ["#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "V": ["#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."],
    "W": ["#...#", "#...#", "#...#", "#.#.#", "#.#.#", "##.##", "#...#"],
    "X": ["#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"],
    "Y": ["#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."],
    "Z": ["#####", "....#", "...#.", "..#..", ".#...", "#....", "#####"],
    "0": [".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###."],
    "1": ["..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."],
    "2": [".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####"],
    "3": ["####.", "....#", "....#", ".###.", "....#", "....#", "####."],
    "4": ["...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."],
    "5": ["#####", "#....", "####.", "....#", "....#", "#...#", ".###."],
    "6": [".###.", "#....", "#....", "####.", "#...#", "#...#", ".###."],
    "7": ["#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..."],
    "8": [".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."],
    "9": [".###.", "#...#", "#...#", ".####", "....#", "....#", ".###."],
    ".": [".....", ".....", ".....", ".....", ".....", ".##..", ".##.."],
    ",": [".....", ".....", ".....", ".....", ".##..", ".##..", ".#..."],
    "-": [".....", ".....", ".....", "#####", ".....", ".....", "....."],
    "+": [".....", "..#..", "..#..", "#####", "..#..", "..#..", "....."],
    "/": ["....#", "...#.", "...#.", "..#..", ".#...", ".#...", "#...."],
    "(": ["...#.", "..#..", ".#...", ".#...", ".#...", "..#..", "...#."],
    ")": [".#...", "..#..", "...#.", "...#.", "...#.", "..#..", ".#..."],
    "_": [".....", ".....", ".....", ".....", ".....", ".....", "#####"],
    "=": [".....", ".....", "#####", ".....", "#####", ".....", "....."],
    "#": [".#.#.", ".#.#.", "#####", ".#.#.", "#####", ".#.#.", ".#.#."],
    "?": [".###.", "#...#", "....#", "...#.", "..#..", ".....", "..#.."],
}


class PngRaster:
    """Small RGB rasterizer with 2x supersampling (or 1x for huge exports)."""

    def __init__(self, width: int, height: int, bg: str, ss: int = 2) -> None:
        self.width = width
        self.height = height
        self.ss = ss
        self.iw = width * ss
        self.ih = height * ss
        bg_rgb = _hex_to_rgb(bg)
        self.buf = bytearray(bytes(bg_rgb) * (self.iw * self.ih))
        self._rgb_cache: dict[str, tuple[int, int, int]] = {}
        self._bytes_cache: dict[str, bytes] = {}

    def _rgb(self, color: str) -> tuple[int, int, int]:
        rgb = self._rgb_cache.get(color)
        if rgb is None:
            rgb = _hex_to_rgb(color)
            self._rgb_cache[color] = rgb
        return rgb

    def _color_bytes(self, color: str) -> bytes:
        cb = self._bytes_cache.get(color)
        if cb is None:
            cb = bytes(self._rgb(color))
            self._bytes_cache[color] = cb
        return cb

    def fill_rect(self, x0: int, y0: int, x1: int, y1: int, color: str) -> None:
        x0 = max(0, x0)
        y0 = max(0, y0)
        x1 = min(self.iw - 1, x1)
        y1 = min(self.ih - 1, y1)
        if x1 < x0 or y1 < y0:
            return
        count = x1 - x0 + 1
        span = self._color_bytes(color) * count
        row_len = self.iw * 3
        for y in range(y0, y1 + 1):
            off = y * row_len + x0 * 3
            self.buf[off:off + count * 3] = span

    def _blend_span(self, y: int, x0: int, x1: int, color: str, alpha: float) -> None:
        if y < 0 or y >= self.ih:
            return
        x0 = max(0, x0)
        x1 = min(self.iw - 1, x1)
        if x1 < x0:
            return
        count = x1 - x0 + 1
        off = (y * self.iw + x0) * 3
        if alpha >= 0.999:
            self.buf[off:off + count * 3] = self._color_bytes(color) * count
            return
        alpha = _clamp(alpha, 0.0, 1.0)
        if alpha <= 0.001:
            return
        ia = 1.0 - alpha
        r, g, b = self._rgb(color)
        buf = self.buf
        for _ in range(count):
            buf[off] = int(buf[off] * ia + r * alpha + 0.5)
            buf[off + 1] = int(buf[off + 1] * ia + g * alpha + 0.5)
            buf[off + 2] = int(buf[off + 2] * ia + b * alpha + 0.5)
            off += 3

    def fill_polygon(self, points: list[tuple[float, float]], color: str, alpha: float = 1.0) -> None:
        n = len(points)
        if n < 3 or alpha <= 0.001:
            return
        ys = [p[1] for p in points]
        y_start = max(0, int(math.ceil(min(ys) - 0.5)))
        y_end = min(self.ih - 1, int(math.ceil(max(ys) - 0.5)) - 1)
        if y_end < y_start:
            return
        edges = [(points[i], points[(i + 1) % n]) for i in range(n)]
        for y in range(y_start, y_end + 1):
            cy = y + 0.5
            xs: list[float] = []
            for (x1, y1), (x2, y2) in edges:
                if (y1 <= cy < y2) or (y2 <= cy < y1):
                    xs.append(x1 + (cy - y1) * (x2 - x1) / (y2 - y1))
            if len(xs) < 2:
                continue
            xs.sort()
            for i in range(0, len(xs) - 1, 2):
                xl = xs[i]
                xr = xs[i + 1]
                if xr <= xl:
                    continue
                xs_px = int(math.ceil(xl - 0.5))
                xe_px = int(math.ceil(xr - 0.5)) - 1
                if xe_px >= xs_px:
                    self._blend_span(y, xs_px, xe_px, color, alpha)

    def draw_segment(
        self,
        p1: tuple[float, float],
        p2: tuple[float, float],
        color: str,
        width: float,
        alpha: float = 1.0,
    ) -> None:
        dx = p2[0] - p1[0]
        dy = p2[1] - p1[1]
        length = math.hypot(dx, dy)
        if length <= 1e-7:
            return
        half = max(0.5, width * 0.5)
        nx = -dy / length * half
        ny = dx / length * half
        quad = [
            (p1[0] + nx, p1[1] + ny),
            (p2[0] + nx, p2[1] + ny),
            (p2[0] - nx, p2[1] - ny),
            (p1[0] - nx, p1[1] - ny),
        ]
        self.fill_polygon(quad, color, alpha)

    def fill_circle(
        self, cx: float, cy: float, radius: float, color: str, alpha: float = 1.0, segments: int = 24
    ) -> None:
        if radius <= 0.0:
            return
        pts = [
            (
                cx + math.cos(2.0 * math.pi * i / segments) * radius,
                cy + math.sin(2.0 * math.pi * i / segments) * radius,
            )
            for i in range(segments)
        ]
        self.fill_polygon(pts, color, alpha)

    def draw_polyline(
        self,
        points: list[tuple[float, float]],
        color: str,
        width: float,
        alpha: float = 1.0,
        closed: bool = False,
        dash: list[float] | None = None,
    ) -> None:
        if len(points) < 2:
            return
        pts = list(points)
        if closed:
            pts.append(pts[0])
        if dash:
            for a, b in _dashed_segments(pts, dash):
                self.draw_segment(a, b, color, width, alpha)
            return
        for i in range(len(pts) - 1):
            self.draw_segment(pts[i], pts[i + 1], color, width, alpha)
        if width >= 2.5:
            # Round joins for thicker strokes.
            join_pts = pts[:-1] if closed else pts[1:-1]
            half = width * 0.5
            for p in join_pts:
                self.fill_circle(p[0], p[1], half, color, alpha, segments=12)

    def draw_text(
        self,
        x: float,
        y: float,
        text: str,
        size: float,
        color: str,
        anchor: str = "left",
        weight: str = "normal",
    ) -> None:
        block = max(1, int(round(size / 7.0)))
        glyph_w = 5 * block
        glyph_h = 7 * block
        spacing = max(1, block)
        advance = glyph_w + spacing
        chars = [ch if ch in _FONT_5X7 else "?" for ch in text.upper()]
        total_w = len(chars) * advance - spacing if chars else 0
        if anchor == "center":
            start_x = x - total_w * 0.5
        elif anchor == "right":
            start_x = x - total_w
        else:
            start_x = x
        top = y - glyph_h * 0.5
        gx = int(round(start_x))
        gy = int(round(top))
        for ch in chars:
            rows = _FONT_5X7.get(ch, _FONT_5X7["?"])
            for ry, row in enumerate(rows):
                rx = 0
                while rx < 5:
                    if row[rx] == "#":
                        run_start = rx
                        while rx < 5 and row[rx] == "#":
                            rx += 1
                        x0 = gx + run_start * block
                        x1 = gx + rx * block - 1
                        y0 = gy + ry * block
                        y1 = y0 + block - 1
                        self.fill_rect(x0, y0, x1, y1, color)
                        if weight == "bold":
                            self.fill_rect(x0 + block, y0, x1 + block, y1, color)
                    else:
                        rx += 1
            gx += advance

    def finish_rgb(self) -> bytes:
        ss = self.ss
        if ss == 1:
            return bytes(self.buf)
        W, H = self.width, self.height
        iw = self.iw
        buf = self.buf
        out = bytearray(W * H * 3)
        out_off = 0
        if ss == 2:
            row_stride = iw * 3
            for y in range(H):
                row0 = (y * 2) * row_stride
                row1 = row0 + row_stride
                x_off0 = row0
                x_off1 = row1
                for _ in range(W):
                    b0 = x_off0
                    b1 = x_off1
                    out[out_off] = (buf[b0] + buf[b0 + 3] + buf[b1] + buf[b1 + 3] + 2) >> 2
                    out[out_off + 1] = (
                        buf[b0 + 1] + buf[b0 + 4] + buf[b1 + 1] + buf[b1 + 4] + 2
                    ) >> 2
                    out[out_off + 2] = (
                        buf[b0 + 2] + buf[b0 + 5] + buf[b1 + 2] + buf[b1 + 5] + 2
                    ) >> 2
                    out_off += 3
                    x_off0 += 6
                    x_off1 += 6
            return bytes(out)
        inv = 1.0 / (ss * ss)
        for y in range(H):
            for x in range(W):
                r = g = b = 0
                for yy in range(ss):
                    off = ((y * ss + yy) * iw + x * ss) * 3
                    for _ in range(ss):
                        r += buf[off]
                        g += buf[off + 1]
                        b += buf[off + 2]
                        off += 3
                out[out_off] = int(r * inv + 0.5)
                out[out_off + 1] = int(g * inv + 0.5)
                out[out_off + 2] = int(b * inv + 0.5)
                out_off += 3
        return bytes(out)


def _write_png(path: str | Path, width: int, height: int, rgb: bytes) -> None:
    stride = width * 3
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw.extend(rgb[y * stride:(y + 1) * stride])

    def chunk(tag: bytes, data: bytes) -> bytes:
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        )

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
        + chunk(b"IEND", b"")
    )
    Path(path).write_bytes(png)


# Windows GDI text overlay for the PNG export. This keeps Chinese labels crisp without
# requiring Pillow or any other third-party package. On non-Windows systems the tool falls
# back to the built-in ASCII 5x7 bitmap font.
try:
    if sys.platform == "win32":
        import ctypes
        from ctypes import wintypes as _wintypes

        class _BitmapInfoHeader(ctypes.Structure):
            _fields_ = [
                ("biSize", _wintypes.DWORD),
                ("biWidth", _wintypes.LONG),
                ("biHeight", _wintypes.LONG),
                ("biPlanes", _wintypes.WORD),
                ("biBitCount", _wintypes.WORD),
                ("biCompression", _wintypes.DWORD),
                ("biSizeImage", _wintypes.DWORD),
                ("biXPelsPerMeter", _wintypes.LONG),
                ("biYPelsPerMeter", _wintypes.LONG),
                ("biClrUsed", _wintypes.DWORD),
                ("biClrImportant", _wintypes.DWORD),
            ]

        class _GdiTextSize(ctypes.Structure):
            _fields_ = [("cx", ctypes.c_long), ("cy", ctypes.c_long)]

        _gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
        _user32 = ctypes.WinDLL("user32", use_last_error=True)
        _gdi32.CreateCompatibleDC.argtypes = [_wintypes.HDC]
        _gdi32.CreateCompatibleDC.restype = _wintypes.HDC
        _gdi32.DeleteDC.argtypes = [_wintypes.HDC]
        _gdi32.DeleteDC.restype = _wintypes.BOOL
        _gdi32.SelectObject.argtypes = [_wintypes.HDC, _wintypes.HGDIOBJ]
        _gdi32.SelectObject.restype = _wintypes.HGDIOBJ
        _gdi32.DeleteObject.argtypes = [_wintypes.HGDIOBJ]
        _gdi32.DeleteObject.restype = _wintypes.BOOL
        _gdi32.CreateDIBSection.argtypes = [
            _wintypes.HDC, ctypes.POINTER(_BitmapInfoHeader), _wintypes.UINT,
            ctypes.POINTER(ctypes.c_void_p), _wintypes.HANDLE, _wintypes.DWORD,
        ]
        _gdi32.CreateDIBSection.restype = _wintypes.HBITMAP
        _gdi32.CreateFontW.argtypes = [
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            _wintypes.DWORD, _wintypes.DWORD, _wintypes.DWORD, _wintypes.DWORD,
            _wintypes.DWORD, _wintypes.DWORD, _wintypes.DWORD, _wintypes.DWORD,
            _wintypes.LPCWSTR,
        ]
        _gdi32.CreateFontW.restype = _wintypes.HFONT
        _gdi32.SetTextColor.argtypes = [_wintypes.HDC, _wintypes.COLORREF]
        _gdi32.SetTextColor.restype = _wintypes.COLORREF
        _gdi32.SetBkMode.argtypes = [_wintypes.HDC, ctypes.c_int]
        _gdi32.SetBkMode.restype = ctypes.c_int
        _gdi32.TextOutW.argtypes = [
            _wintypes.HDC, ctypes.c_int, ctypes.c_int, _wintypes.LPCWSTR, ctypes.c_int,
        ]
        _gdi32.TextOutW.restype = _wintypes.BOOL
        _gdi32.GetTextExtentPoint32W.argtypes = [
            _wintypes.HDC, _wintypes.LPCWSTR, ctypes.c_int, ctypes.POINTER(_GdiTextSize),
        ]
        _gdi32.GetTextExtentPoint32W.restype = _wintypes.BOOL
        _user32.GetDC.argtypes = [_wintypes.HWND]
        _user32.GetDC.restype = _wintypes.HDC
        _user32.ReleaseDC.argtypes = [_wintypes.HWND, _wintypes.HDC]
        _user32.ReleaseDC.restype = ctypes.c_int
        _GDI_TEXT_OK = True
    else:
        _GDI_TEXT_OK = False
except Exception:
    _GDI_TEXT_OK = False


def _gdi_text_bitmap(
    text: str, size_px: int, bold: bool
) -> tuple[int, int, bytes] | None:
    """Render one line of text with GDI; returns cropped 8-bit coverage (ink alpha)."""
    if not _GDI_TEXT_OK or not text:
        return None
    screen_dc = _user32.GetDC(None)
    if not screen_dc:
        return None
    dc = None
    hfont = None
    hbmp = None
    old_font = None
    old_bmp = None
    try:
        dc = _gdi32.CreateCompatibleDC(screen_dc)
        if not dc:
            return None
        # ANTIALIASED_QUALITY (4) gives grayscale coverage without ClearType fringes.
        hfont = _gdi32.CreateFontW(
            -max(8, int(size_px)), 0, 0, 0, 700 if bold else 400,
            0, 0, 0, 1, 0, 0, 4, 0, "Microsoft YaHei",
        )
        if not hfont:
            return None
        old_font = _gdi32.SelectObject(dc, hfont)
        _gdi32.SetBkMode(dc, 1)  # TRANSPARENT
        _gdi32.SetTextColor(dc, 0)  # black on white background -> coverage
        extent = _GdiTextSize()
        if not _gdi32.GetTextExtentPoint32W(dc, text, len(text), ctypes.byref(extent)):
            return None
        w = max(1, int(extent.cx) + 8)
        h = max(1, int(extent.cy) + 8)
        bmi = _BitmapInfoHeader()
        bmi.biSize = ctypes.sizeof(_BitmapInfoHeader)
        bmi.biWidth = w
        bmi.biHeight = -h
        bmi.biPlanes = 1
        bmi.biBitCount = 32
        bmi.biCompression = 0
        bits = ctypes.c_void_p()
        hbmp = _gdi32.CreateDIBSection(
            dc, ctypes.byref(bmi), 0, ctypes.byref(bits), None, 0
        )
        if not hbmp or not bits.value:
            return None
        old_bmp = _gdi32.SelectObject(dc, hbmp)
        ctypes.memset(bits, 0xFF, w * h * 4)
        _gdi32.TextOutW(dc, 4, 4, text, len(text))
        raw = (ctypes.c_ubyte * (w * h * 4)).from_address(bits.value)
        coverage = bytearray(w * h)
        min_x, min_y = w, h
        max_x, max_y = -1, -1
        for yy in range(h):
            row = yy * w * 4
            for xx in range(w):
                off = row + xx * 4
                cov = 255 - (raw[off] + raw[off + 1] + raw[off + 2]) // 3
                if cov:
                    coverage[yy * w + xx] = cov
                    if xx < min_x:
                        min_x = xx
                    if xx > max_x:
                        max_x = xx
                    if yy < min_y:
                        min_y = yy
                    if yy > max_y:
                        max_y = yy
        if max_x < min_x or max_y < min_y:
            return None
        out_w = max_x - min_x + 1
        out_h = max_y - min_y + 1
        cropped = bytearray(out_w * out_h)
        for yy in range(out_h):
            src = (min_y + yy) * w + min_x
            dst = yy * out_w
            cropped[dst:dst + out_w] = coverage[src:src + out_w]
        return out_w, out_h, bytes(cropped)
    except Exception:
        return None
    finally:
        if dc:
            if old_bmp:
                _gdi32.SelectObject(dc, old_bmp)
            if hbmp:
                _gdi32.DeleteObject(hbmp)
            if old_font:
                _gdi32.SelectObject(dc, old_font)
            if hfont:
                _gdi32.DeleteObject(hfont)
            _gdi32.DeleteDC(dc)
        _user32.ReleaseDC(None, screen_dc)


def _apply_gdi_texts(
    rgb: bytearray, width: int, height: int, view: ExportView, cmds: list[dict]
) -> None:
    for cmd in cmds:
        size_px = max(10, int(round(float(cmd.get("size", 12.0)) * 1.15)))
        rendered = _gdi_text_bitmap(cmd["text"], size_px, cmd.get("weight") == "bold")
        if rendered is None:
            continue
        gw, gh, coverage = rendered
        px, py = view.doc_to_px(cmd["pos"])
        ox, oy = cmd["offset"]
        ax = px + ox
        ay = py + oy
        anchor = cmd.get("anchor", "left")
        if anchor == "center":
            left = int(round(ax - gw * 0.5))
        elif anchor == "right":
            left = int(round(ax - gw))
        else:
            left = int(round(ax))
        top = int(round(ay - gh * 0.5))
        r, g, b = _hex_to_rgb(cmd["fill"])
        for yy in range(gh):
            ty = top + yy
            if ty < 0 or ty >= height:
                continue
            row = yy * gw
            for xx in range(gw):
                cov = coverage[row + xx]
                if not cov:
                    continue
                tx = left + xx
                if tx < 0 or tx >= width:
                    continue
                off = (ty * width + tx) * 3
                if cov >= 250:
                    rgb[off] = r
                    rgb[off + 1] = g
                    rgb[off + 2] = b
                else:
                    a = cov / 255.0
                    ia = 1.0 - a
                    rgb[off] = int(rgb[off] * ia + r * a + 0.5)
                    rgb[off + 1] = int(rgb[off + 1] * ia + g * a + 0.5)
                    rgb[off + 2] = int(rgb[off + 2] * ia + b * a + 0.5)


def export_png(doc: dict, path: str | Path) -> None:
    doc = normalize_doc(doc)
    scene = build_scene(doc)
    bounds = command_bounds(scene)
    view = ExportView(bounds)
    W, H = view.width, view.height
    ss = 2 if W * H <= 2_200_000 else 1
    raster = PngRaster(W, H, COLOR_BG, ss)
    S = view.scale * ss
    use_gdi_text = _GDI_TEXT_OK
    text_cmds: list[dict] = []

    def P(p: list[float] | tuple[float, float]) -> tuple[float, float]:
        x, y = view.doc_to_px(p)
        return x * ss, y * ss

    # Grid
    left, top = view.px_to_doc(0, 0)
    right, bottom = view.px_to_doc(W, H)
    for a, b, color, width in grid_segments(doc, left, right, bottom, top, view.scale):
        raster.draw_segment(P(a), P(b), color, max(1.0, width * ss), 1.0)

    for cmd in scene:
        ctype = cmd["type"]
        if ctype == "polyline":
            pts = [P(p) for p in cmd["points"]]
            dash = [d * ss for d in cmd["dash"]] if cmd.get("dash") else None
            raster.draw_polyline(pts, cmd["stroke"], float(cmd["width"]) * ss, 1.0, False, dash)
        elif ctype == "polygon":
            pts = [P(p) for p in cmd["points"]]
            fill = cmd.get("fill")
            opacity = float(cmd.get("fill_opacity", 1.0))
            if fill and opacity > 0.0:
                raster.fill_polygon(pts, fill, opacity)
            stroke = cmd.get("stroke")
            width = float(cmd.get("width", 0.0))
            if stroke and width > 0.0:
                dash = [d * ss for d in cmd["dash"]] if cmd.get("dash") else None
                raster.draw_polyline(pts, stroke, width * ss, 1.0, True, dash)
        elif ctype == "circle":
            cx, cy = P(cmd["center"])
            r = float(cmd["radius"]) * S
            fill = cmd.get("fill")
            opacity = float(cmd.get("fill_opacity", 1.0))
            if fill and opacity > 0.0:
                raster.fill_circle(cx, cy, r, fill, opacity, segments=32)
            stroke = cmd.get("stroke")
            width = float(cmd.get("width", 0.0))
            if stroke and width > 0.0:
                pts = [
                    (cx + math.cos(2.0 * math.pi * i / 40) * r,
                     cy + math.sin(2.0 * math.pi * i / 40) * r)
                    for i in range(40)
                ]
                dash = [d * ss for d in cmd["dash"]] if cmd.get("dash") else None
                raster.draw_polyline(pts, stroke, width * ss, 1.0, True, dash)
        elif ctype == "arrow":
            p1 = P(cmd["points"][0])
            p2 = P(cmd["points"][1])
            head = float(cmd.get("head_px", 10.0)) * ss
            base, tri = _arrow_geometry(p1, p2, head)
            dash = [d * ss for d in cmd["dash"]] if cmd.get("dash") else None
            if dash:
                for a, b in _dashed_segments([p1, base], dash):
                    raster.draw_segment(a, b, cmd["stroke"], float(cmd["width"]) * ss, 1.0)
            else:
                raster.draw_segment(p1, base, cmd["stroke"], float(cmd["width"]) * ss, 1.0)
                raster.fill_circle(p1[0], p1[1], max(0.5, float(cmd["width"]) * ss * 0.5),
                                   cmd["stroke"], 1.0, segments=10)
            raster.fill_polygon(tri, cmd["stroke"], 1.0)
        elif ctype == "text":
            if use_gdi_text:
                text_cmds.append(cmd)
                continue
            px, py = P(cmd["pos"])
            ox, oy = cmd["offset"]
            raster.draw_text(
                px + ox * ss,
                py + oy * ss,
                cmd["text"],
                float(cmd["size"]) * ss,
                cmd["fill"],
                cmd["anchor"],
                cmd.get("weight", "normal"),
            )
    rgb = bytearray(raster.finish_rgb())
    if use_gdi_text and text_cmds:
        _apply_gdi_texts(rgb, W, H, view, text_cmds)
    out = Path(path)
    out.parent.mkdir(parents=True, exist_ok=True)
    _write_png(out, W, H, bytes(rgb))


# ---------------------------------------------------------------------------
# Tkinter application
# ---------------------------------------------------------------------------


def enable_windows_dpi_awareness() -> None:
    if sys.platform != "win32":
        return

    set_awareness = ctypes.WinDLL("user32", use_last_error=True).SetProcessDpiAwarenessContext
    set_awareness.argtypes = [ctypes.c_void_p]
    set_awareness.restype = ctypes.c_bool
    if set_awareness(ctypes.c_void_p(-4)) or ctypes.get_last_error() == 5:
        return
    error = ctypes.get_last_error()
    raise ctypes.WinError(error)


class WeaponSketchApp:
    def __init__(self, root: tk.Tk, doc: dict | None = None, path: str | Path | None = None) -> None:
        self.root = root
        self.doc = normalize_doc(doc if doc is not None else default_doc())
        self.path: Path | None = Path(path) if path else None
        self.dirty = False
        self.tool = "select"
        self.pending_points: list[list[float]] = []
        self.selected: tuple[int, int | None] | None = None
        self.cursor_raw: list[float] | None = None
        self.cursor_doc: list[float] | None = None
        self.cursor_screen: tuple[float, float] | None = None
        self.drag: dict | None = None
        self.pan: dict | None = None
        self.space_held = False
        self.undo_stack: list[str] = []
        self.redo_stack: list[str] = []
        self._refreshing = False
        self._refreshers: list = []
        self.vars: dict[str, tk.Variable] = {}
        self.dpi_scale = max(0.5, float(root.winfo_fpixels("1i")) / 96.0)

        root.title("武器草图")
        window_w = min(
            round(self._px(1240)),
            root.winfo_screenwidth() - round(self._px(40)),
        )
        window_h = min(
            round(self._px(800)),
            root.winfo_screenheight() - round(self._px(80)),
        )
        root.geometry(
            f"{window_w}x{window_h}"
            f"+{round(self._px(10))}+{round(self._px(10))}"
        )
        root.minsize(
            min(round(self._px(1000)), window_w),
            min(round(self._px(690)), window_h),
        )
        root.protocol("WM_DELETE_WINDOW", self.on_close)

        self._build_menu()
        self._build_toolbar()
        self._build_body()
        self._build_status()
        self._bind_events()
        self.refresh_fields()
        self.update_title()
        self.set_message(self.tool_hint())
        self.canvas.focus_set()
        root.after(50, self._initial_fit_if_needed)

    # ----- UI construction -----

    def _build_menu(self) -> None:
        menubar = tk.Menu(self.root)

        file_menu = tk.Menu(menubar, tearoff=False)
        file_menu.add_command(label="新建", accelerator="Ctrl+N", command=self.new_document)
        file_menu.add_command(label="打开...", accelerator="Ctrl+O", command=self.open_document)
        file_menu.add_command(label="保存", accelerator="Ctrl+S", command=self.save_document)
        file_menu.add_command(
            label="另存为...", accelerator="Ctrl+Shift+S", command=self.save_document_as
        )
        file_menu.add_separator()
        file_menu.add_command(
            label="导入武器基线...", command=self.import_weapon_baseline
        )
        file_menu.add_separator()
        file_menu.add_command(label="导出 PNG...", command=self.export_png_dialog)
        file_menu.add_command(label="导出 SVG...", command=self.export_svg_dialog)
        file_menu.add_separator()
        file_menu.add_command(label="退出", command=self.on_close)
        menubar.add_cascade(label="文件", menu=file_menu)

        edit_menu = tk.Menu(menubar, tearoff=False)
        edit_menu.add_command(label="撤销", accelerator="Ctrl+Z", command=self.undo)
        edit_menu.add_command(label="重做", accelerator="Ctrl+Y", command=self.redo)
        edit_menu.add_separator()
        edit_menu.add_command(label="删除所选", accelerator="Delete", command=self.delete_selected)
        menubar.add_cascade(label="编辑", menu=edit_menu)

        view_menu = tk.Menu(menubar, tearoff=False)
        view_menu.add_command(label="放大", accelerator="+", command=lambda: self.zoom_by(1.18))
        view_menu.add_command(label="缩小", accelerator="-", command=lambda: self.zoom_by(1 / 1.18))
        view_menu.add_command(label="适应内容", accelerator="F", command=self.fit_view)
        menubar.add_cascade(label="视图", menu=view_menu)

        help_menu = tk.Menu(menubar, tearoff=False)
        help_menu.add_command(label="快捷键与提示", command=self.show_help)
        menubar.add_cascade(label="帮助", menu=help_menu)

        self.root.config(menu=menubar)

    def _build_toolbar(self) -> None:
        bar = ttk.Frame(self.root, padding=(8, 5, 8, 4))
        bar.pack(side="top", fill="x")

        def add_btn(text: str, command, side: str = "left") -> ttk.Button:
            btn = ttk.Button(bar, text=text, command=command)
            btn.pack(side=side, padx=(0, 4))
            return btn

        add_btn("新建", self.new_document)
        add_btn("打开", self.open_document)
        add_btn("保存", self.save_document)
        ttk.Separator(bar, orient="vertical").pack(side="left", fill="y", padx=6)
        add_btn("导出 PNG", self.export_png_dialog)
        add_btn("导出 SVG", self.export_svg_dialog)
        ttk.Separator(bar, orient="vertical").pack(side="left", fill="y", padx=6)
        add_btn("撤销", self.undo)
        add_btn("重做", self.redo)
        ttk.Separator(bar, orient="vertical").pack(side="left", fill="y", padx=6)
        add_btn("适应", self.fit_view)
        add_btn("+", lambda: self.zoom_by(1.18))
        add_btn("-", lambda: self.zoom_by(1 / 1.18))

    def _build_body(self) -> None:
        body = ttk.Frame(self.root, padding=(8, 0, 8, 0))
        body.pack(side="top", fill="both", expand=True)

        side_outer = ttk.Frame(body, width=round(self._px(286)))
        side_outer.pack(side="left", fill="y", padx=(0, 8))
        side_outer.pack_propagate(False)

        side_canvas = tk.Canvas(side_outer, highlightthickness=0, width=round(self._px(272)))
        side_scroll = ttk.Scrollbar(side_outer, orient="vertical", command=side_canvas.yview)
        side_canvas.configure(yscrollcommand=side_scroll.set)
        side_scroll.pack(side="right", fill="y")
        side_canvas.pack(side="left", fill="both", expand=True)

        side = ttk.Frame(side_canvas, padding=(0, 2, 8, 6))
        side_window = side_canvas.create_window((0, 0), window=side, anchor="nw")
        side.bind(
            "<Configure>",
            lambda _e: side_canvas.configure(scrollregion=side_canvas.bbox("all")),
        )
        side_canvas.bind(
            "<Configure>",
            lambda e: side_canvas.itemconfigure(side_window, width=e.width),
        )

        def side_wheel(event) -> None:
            if getattr(event, "num", None) == 4:
                delta = -1
            elif getattr(event, "num", None) == 5:
                delta = 1
            else:
                delta = -1 if event.delta > 0 else 1
            side_canvas.yview_scroll(delta, "units")

        side_canvas.bind("<MouseWheel>", side_wheel)
        side_canvas.bind("<Button-4>", side_wheel)
        side_canvas.bind("<Button-5>", side_wheel)

        # --- Tools & display ---
        tools_frame = ttk.LabelFrame(side, text="工具与显示", padding=(8, 5))
        tools_frame.pack(fill="x", pady=(0, 6))
        self.tool_var = tk.StringVar(value=self.tool)
        tool_grid = ttk.Frame(tools_frame)
        tool_grid.pack(fill="x")
        for col, (value, label) in enumerate(
            (("select", "选择 (V)"), ("line", "线段 (1)"), ("polyline", "折线 (2)"), ("polygon", "多边形 (3)"))
        ):
            rb = ttk.Radiobutton(
                tool_grid, text=label, value=value, variable=self.tool_var,
                command=lambda v=value: self.set_tool(v),
            )
            rb.grid(row=col // 2, column=col % 2, sticky="w", padx=(0, 8), pady=1)

        self._make_bool_check(tools_frame, "吸附网格 (S)", lambda d: d["grid"]["snap"],
                              lambda d, v: d["grid"].update(snap=v))
        self._make_bool_check(tools_frame, "显示网格 (G)", lambda d: d["grid"]["visible"],
                              lambda d, v: d["grid"].update(visible=v))
        self._make_bool_check(tools_frame, "镜像预览 (M)", lambda d: d["display"]["mirror"],
                              lambda d, v: d["display"].update(mirror=v))
        self._make_bool_check(tools_frame, "显示标注 (H)", lambda d: d["display"]["guides"],
                              lambda d, v: d["display"].update(guides=v))
        grid_row = ttk.Frame(tools_frame)
        grid_row.pack(fill="x", pady=(3, 0))
        self._num_row(
            grid_row, 0, "网格大小", lambda: self.doc["grid"]["size"],
            self._set_grid_size, width=9
        )

        # --- Weapon metadata ---
        weapon_frame = ttk.LabelFrame(side, text="武器", padding=(8, 5))
        weapon_frame.pack(fill="x", pady=(0, 6))
        self._text_row(weapon_frame, 0, "id", lambda: self.doc["weapon"]["id"], self._set_weapon_id)
        self._text_row(weapon_frame, 1, "名称", lambda: self.doc["weapon"]["name"],
                       lambda v: self.doc["weapon"].update(name=v))
        self._text_row(weapon_frame, 2, "类型", lambda: self.doc["weapon"]["type"],
                       lambda v: self.doc["weapon"].update(type=v))
        self._combo_row(weapon_frame, 3, "类别", WEAPON_CLASSES,
                        lambda: self.doc["weapon"]["class"],
                        lambda v: self.doc["weapon"].update(**{"class": v}),
                        display=WEAPON_CLASS_LABELS)
        self._num_row(weapon_frame, 4, "武器伤害", lambda: self.doc["weapon"]["dmg"],
                      lambda v: self.doc["weapon"].update(dmg=_damage(v)), width=9)
        self._num_row(
            weapon_frame, 5, "小技能1 概率 (%)",
            lambda: self.doc["weapon"]["skills"][0]["probability"],
            lambda v: self.doc["weapon"]["skills"][0].update(
                probability=_clamp(v, 0.0, 100.0)
            ),
            width=9,
        )
        self._num_row(
            weapon_frame, 6, "小技能1 伤害",
            lambda: self.doc["weapon"]["skills"][0]["dmg"],
            lambda v: self.doc["weapon"]["skills"][0].update(dmg=_damage(v)),
            width=9,
        )
        self._num_row(
            weapon_frame, 7, "小技能2 概率 (%)",
            lambda: self.doc["weapon"]["skills"][1]["probability"],
            lambda v: self.doc["weapon"]["skills"][1].update(
                probability=_clamp(v, 0.0, 100.0)
            ),
            width=9,
        )
        self._num_row(
            weapon_frame, 8, "小技能2 伤害",
            lambda: self.doc["weapon"]["skills"][1]["dmg"],
            lambda v: self.doc["weapon"]["skills"][1].update(dmg=_damage(v)),
            width=9,
        )
        self._num_row(
            weapon_frame, 9, "大招伤害",
            lambda: self.doc["weapon"]["ultimate_dmg"],
            lambda v: self.doc["weapon"].update(ultimate_dmg=_damage(v)),
            width=9,
        )
        self._num_row(
            weapon_frame, 10, "小技能冷却 (秒)",
            lambda: self.doc["weapon"]["skill_cooldown_sec"],
            lambda v: self.doc["weapon"].update(
                skill_cooldown_sec=_cooldown_sec(v, DEFAULT_SKILL_COOLDOWN_SEC)
            ),
            width=9,
        )
        self._num_row(
            weapon_frame, 11, "大招冷却 (秒)",
            lambda: self.doc["weapon"]["ultimate_cooldown_sec"],
            lambda v: self.doc["weapon"].update(
                ultimate_cooldown_sec=_cooldown_sec(v, DEFAULT_ULTIMATE_COOLDOWN_SEC)
            ),
            width=9,
        )

        # --- Grip ---
        grip_frame = ttk.LabelFrame(side, text="握持", padding=(8, 5))
        grip_frame.pack(fill="x", pady=(0, 6))
        self._combo_row(grip_frame, 0, "方式", GRIP_STYLES,
                        lambda: self.doc["grip"]["style"],
                        self._set_grip_style, display=GRIP_STYLE_LABELS)
        self.offhand_x_entry = self._num_row(
            grip_frame, 1, "辅手 x", lambda: self.doc["grip"]["offhand"][0],
            lambda v: self.doc["grip"]["offhand"].__setitem__(0, v), width=9
        )
        self.offhand_y_entry = self._num_row(
            grip_frame, 2, "辅手 y", lambda: self.doc["grip"]["offhand"][1],
            lambda v: self.doc["grip"]["offhand"].__setitem__(1, v), width=9
        )

        # --- Guides ---
        guide_frame = ttk.LabelFrame(side, text="武器标注", padding=(8, 5))
        guide_frame.pack(fill="x", pady=(0, 6))
        self._num_row(guide_frame, 0, "握点到尖端长度", lambda: self.doc["guides"]["length"],
                      self._set_length, width=9)
        self._num_row(guide_frame, 1, "碰撞半径", lambda: self.doc["guides"]["collision"]["radius"],
                      lambda v: self.doc["guides"]["collision"].update(radius=max(0.0, v)), width=9)
        self._make_bool_check(guide_frame, "显示碰撞范围",
                              lambda d: d["guides"]["collision"]["enabled"],
                              lambda d, v: d["guides"]["collision"].update(enabled=v), pack=False,
                              grid_parent=guide_frame, row=2)
        self._combo_row(guide_frame, 3, "攻击类型", ATTACK_KINDS,
                        lambda: self.doc["guides"]["attack"]["kind"],
                        lambda v: self.doc["guides"]["attack"].update(kind=v),
                        display=ATTACK_KIND_LABELS)
        self._num_row(guide_frame, 5, "攻击范围", lambda: self.doc["guides"]["attack"]["range"],
                      lambda v: self.doc["guides"]["attack"].update(range=max(0.5, v)), width=9)
        self._num_row(guide_frame, 6, "扇形角 (°)", lambda: self.doc["guides"]["attack"]["arc_deg"],
                      lambda v: self.doc["guides"]["attack"].update(arc_deg=_clamp(v, 0.0, 360.0)), width=9)
        self._num_row(guide_frame, 7, "朝向角 (°)", lambda: self.doc["guides"]["attack"]["angle_deg"],
                      lambda v: self.doc["guides"]["attack"].update(angle_deg=v), width=9)
        self._make_bool_check(guide_frame, "显示攻击范围",
                              lambda d: d["guides"]["attack"]["enabled"],
                              lambda d, v: d["guides"]["attack"].update(enabled=v), pack=False,
                              grid_parent=guide_frame, row=4)

        # --- Canvas ---
        canvas_frame = ttk.Frame(body)
        canvas_frame.pack(side="left", fill="both", expand=True)
        self.canvas = tk.Canvas(
            canvas_frame, bg=COLOR_BG, highlightthickness=1,
            highlightbackground="#cbd5e1", takefocus=True,
        )
        self.canvas.pack(fill="both", expand=True)

    def _build_status(self) -> None:
        bar = ttk.Frame(self.root, padding=(8, 4, 8, 6))
        bar.pack(side="bottom", fill="x")
        self.message_var = tk.StringVar(value="")
        self.info_var = tk.StringVar(value="")
        ttk.Label(bar, textvariable=self.message_var).pack(side="left")
        ttk.Label(bar, textvariable=self.info_var).pack(side="right")

    # ----- Side panel row helpers -----

    def _register_refresher(self, fn) -> None:
        self._refreshers.append(fn)

    def _text_row(self, parent, row: int, label: str, getter, setter, width: int = 12):
        ttk.Label(parent, text=label).grid(row=row, column=0, sticky="w", pady=1)
        var = tk.StringVar()
        entry = ttk.Entry(parent, textvariable=var, width=width)
        entry.grid(row=row, column=1, sticky="ew", pady=1, padx=(6, 0))
        parent.columnconfigure(1, weight=1)

        def commit(_event=None):
            if self._refreshing:
                return
            text = var.get().strip()
            self._change(lambda: setter(text))

        entry.bind("<Return>", commit)
        entry.bind("<FocusOut>", commit)
        self._register_refresher(lambda: var.set(str(getter())))
        var.set(str(getter()))
        return entry

    def _num_row(self, parent, row: int, label: str, getter, setter, width: int = 9):
        ttk.Label(parent, text=label).grid(row=row, column=0, sticky="w", pady=1)
        var = tk.StringVar()
        entry = ttk.Entry(parent, textvariable=var, width=width)
        entry.grid(row=row, column=1, sticky="ew", pady=1, padx=(6, 0))
        parent.columnconfigure(1, weight=1)

        def commit(_event=None):
            if self._refreshing:
                return
            text = var.get().strip()
            try:
                value = float(text)
            except ValueError:
                self.set_message(f"{label}：无效数字 '{text}'")
                self.refresh_fields()
                return
            if not math.isfinite(value):
                self.set_message(f"{label}：数字必须是有限值")
                self.refresh_fields()
                return
            self._change(lambda: setter(value))

        entry.bind("<Return>", commit)
        entry.bind("<FocusOut>", commit)
        self._register_refresher(lambda: var.set(fmt_num(getter())))
        var.set(fmt_num(getter()))
        return entry

    def _combo_row(self, parent, row: int, label: str, values, getter, setter,
                   display: dict[str, str] | None = None):
        display = display or {}
        labels = [display.get(v, str(v)) for v in values]
        reverse = {display.get(v, str(v)): v for v in values}
        ttk.Label(parent, text=label).grid(row=row, column=0, sticky="w", pady=1)
        var = tk.StringVar()
        combo = ttk.Combobox(parent, textvariable=var, values=labels, state="readonly", width=18)
        combo.grid(row=row, column=1, sticky="ew", pady=1, padx=(6, 0))
        parent.columnconfigure(1, weight=1)

        def on_select(_event=None):
            if self._refreshing:
                return
            value = reverse.get(var.get(), var.get())
            self._change(lambda: setter(value))

        def refresh() -> None:
            current = str(getter())
            var.set(display.get(current, current))

        combo.bind("<<ComboboxSelected>>", on_select)
        self._register_refresher(refresh)
        refresh()
        return combo

    def _make_bool_check(
        self, parent, label: str, getter, setter, *, pack: bool = True, grid_parent=None,
        row: int | None = None,
    ):
        var = tk.BooleanVar()
        target_parent = grid_parent if grid_parent is not None else parent
        cb = ttk.Checkbutton(target_parent, text=label, variable=var)
        if pack:
            cb.pack(anchor="w", pady=1)
        else:
            if row is None:
                row = len(target_parent.grid_slaves(column=0))
            cb.grid(row=row, column=0, columnspan=2, sticky="w", pady=2)

        def on_toggle():
            if self._refreshing:
                return
            value = bool(var.get())
            self._change(lambda: setter(self.doc, value))

        cb.configure(command=on_toggle)
        self._register_refresher(lambda: var.set(bool(getter(self.doc))))
        var.set(bool(getter(self.doc)))
        return cb

    # ----- Field mutation helpers -----

    def _set_grid_size(self, value: float) -> None:
        self.doc["grid"]["size"] = _clamp(value, 0.25, 200.0)

    def _set_weapon_id(self, value: str) -> None:
        self.doc["weapon"]["id"] = value.strip() or "new_weapon"

    def _set_grip_style(self, value: str) -> None:
        if value in GRIP_STYLES:
            self.doc["grip"]["style"] = value

    def _set_length(self, value: float) -> None:
        self.doc["guides"]["length"] = max(1.0, value)

    def refresh_fields(self) -> None:
        self._refreshing = True
        try:
            for fn in self._refreshers:
                fn()
            two_hand = self.doc["grip"]["style"] == "two_hand"
            state = "normal" if two_hand else "disabled"
            self.offhand_x_entry.configure(state=state)
            self.offhand_y_entry.configure(state=state)
        finally:
            self._refreshing = False
        self.info_var.set(self._info_text())

    # ----- Undo / dirty state -----

    def _snapshot(self) -> str:
        d = copy.deepcopy(self.doc)
        d.pop("view", None)
        return json.dumps(d, ensure_ascii=False, sort_keys=True, separators=(",", ":"))

    def _restore_snapshot(self, snapshot: str) -> None:
        view = copy.deepcopy(self.doc["view"])
        self.doc = normalize_doc(json.loads(snapshot))
        self.doc["view"] = view
        self.pending_points = []
        self.selected = None
        self.drag = None
        self.pan = None
        self.dirty = True
        self.update_title()
        self.refresh_fields()
        self.redraw()

    def _change(self, fn) -> None:
        before = self._snapshot()
        fn()
        self.doc = normalize_doc(self.doc)
        after = self._snapshot()
        if after != before:
            self.undo_stack.append(before)
            if len(self.undo_stack) > MAX_UNDO:
                self.undo_stack.pop(0)
            self.redo_stack.clear()
            self.dirty = True
            self.update_title()
        self.refresh_fields()
        self.redraw()

    def undo(self) -> None:
        if not self.undo_stack:
            self.set_message("没有可撤销的操作")
            return
        self.redo_stack.append(self._snapshot())
        self._restore_snapshot(self.undo_stack.pop())
        self.set_message("已撤销")

    def redo(self) -> None:
        if not self.redo_stack:
            self.set_message("没有可重做的操作")
            return
        self.undo_stack.append(self._snapshot())
        self._restore_snapshot(self.redo_stack.pop())
        self.set_message("已重做")

    def update_title(self) -> None:
        name = self.path.name if self.path else self.doc["weapon"]["id"]
        star = " *" if self.dirty else ""
        self.root.title(f"武器草图 - {name}{star}")

    # ----- Status -----

    def set_message(self, text: str) -> None:
        self.message_var.set(text)

    def _info_text(self) -> str:
        parts = [f"缩放 {self.doc['view']['zoom']:.2f}x"]
        if self.cursor_doc is not None:
            parts.insert(
                0,
                f"x {fmt_num(self.cursor_doc[0])}  y {fmt_num(self.cursor_doc[1])}",
            )
        if self.pending_points:
            parts.append(f"已点 {len(self.pending_points)} 个点（Enter/右键完成，Esc 取消）")
        return "   |   ".join(parts)

    def _update_status(self) -> None:
        self.info_var.set(self._info_text())

    def tool_hint(self) -> str:
        return {
            "select": "选择：拖动图形/顶点，拖动尖端长度或辅手握点，Delete 删除所选。",
            "line": "线段：依次点击起点和终点（自动吸附网格），Esc 取消。",
            "polyline": "折线：点击添加点；Enter / 右键 / 双击完成；Backspace 删除最后一点。",
            "polygon": "多边形：点击至少 3 个点；Enter / 右键 / 双击完成；Backspace 删除最后一点。",
        }.get(self.tool, "")

    # ----- Coordinate transforms -----

    def _canvas_size(self) -> tuple[int, int]:
        w = self.canvas.winfo_width()
        h = self.canvas.winfo_height()
        return max(1, w), max(1, h)

    def _screen_zoom(self) -> float:
        return float(self.doc["view"]["zoom"]) * self.dpi_scale

    def _px(self, value: float) -> float:
        return value * self.dpi_scale

    def doc_to_screen(self, p: list[float] | tuple[float, float]) -> tuple[float, float]:
        w, h = self._canvas_size()
        center = self.doc["view"]["center"]
        zoom = self._screen_zoom()
        return (
            w * 0.5 + (float(p[0]) - center[0]) * zoom,
            h * 0.5 - (float(p[1]) - center[1]) * zoom,
        )

    def screen_to_doc(self, sx: float, sy: float) -> list[float]:
        w, h = self._canvas_size()
        center = self.doc["view"]["center"]
        zoom = self._screen_zoom()
        return [
            center[0] + (sx - w * 0.5) / zoom,
            center[1] - (sy - h * 0.5) / zoom,
        ]

    def event_raw_doc(self, event) -> list[float]:
        return self.screen_to_doc(event.x, event.y)

    def snap_enabled(self) -> bool:
        return bool(self.doc["grid"]["snap"])

    def snap(self, point: list[float] | tuple[float, float]) -> list[float]:
        if self.snap_enabled():
            return snap_point(point, float(self.doc["grid"]["size"]))
        return [float(point[0]), float(point[1])]

    # ----- View control -----

    def zoom_by(self, factor: float, anchor_screen: tuple[float, float] | None = None) -> None:
        w, h = self._canvas_size()
        if anchor_screen is None:
            anchor_screen = (w * 0.5, h * 0.5)
        sx, sy = anchor_screen
        before = self.screen_to_doc(sx, sy)
        zoom = _clamp(float(self.doc["view"]["zoom"]) * factor, 0.25, 50.0)
        self.doc["view"]["zoom"] = zoom
        screen_zoom = zoom * self.dpi_scale
        center = self.doc["view"]["center"]
        center[0] = before[0] - (sx - w * 0.5) / screen_zoom
        center[1] = before[1] + (sy - h * 0.5) / screen_zoom
        if self.cursor_screen is not None:
            self._update_cursor(self.cursor_screen[0], self.cursor_screen[1])
        self.redraw()

    def fit_view(self) -> None:
        cmds = build_scene(self.doc)
        bounds = command_bounds(cmds)
        minx, maxx, miny, maxy = expand_bounds(bounds)
        w, h = self._canvas_size()
        if w <= 2 or h <= 2:
            w, h = round(900 * self.dpi_scale), round(650 * self.dpi_scale)
        margin = self._px(48.0)
        span_x = max(1e-3, maxx - minx)
        span_y = max(1e-3, maxy - miny)
        zoom = min(
            (w - 2 * margin) / span_x,
            (h - 2 * margin) / span_y,
        ) / self.dpi_scale
        zoom = _clamp(zoom, 0.25, 30.0)
        self.doc["view"]["zoom"] = zoom
        self.doc["view"]["center"] = [(minx + maxx) * 0.5, (miny + maxy) * 0.5]
        self.redraw()

    def _initial_fit_if_needed(self) -> None:
        # Files opened from disk keep their saved view; only a fresh in-memory document is fitted.
        if self.path is None and self.doc["geometry"]:
            self.fit_view()

    # ----- Cursor & drawing preview -----

    def _update_cursor(self, sx: float, sy: float) -> None:
        raw = self.screen_to_doc(sx, sy)
        self.cursor_raw = raw
        self.cursor_doc = self.snap(raw)
        self.cursor_screen = (sx, sy)

    def _make_shape(self, kind: str, points: list[list[float]]) -> dict:
        shape = {
            "kind": kind,
            "points": [[float(p[0]), float(p[1])] for p in points],
            "stroke": COLOR_SHAPE_STROKE,
            "stroke_width": 2.2,
            "fill": COLOR_SHAPE_FILL if kind == "polygon" else None,
            "fill_opacity": 0.65,
        }
        return shape

    def finish_shape(self) -> None:
        pts = [[float(p[0]), float(p[1])] for p in self.pending_points]
        tool = self.tool
        if tool == "line":
            if len(pts) < 2 or pts[0] == pts[1]:
                self.set_message("线段需要两个不同的点")
                return
            shape = self._make_shape("line", pts[:2])
        elif tool == "polyline":
            # Drop a duplicated final point (double-click safety).
            while len(pts) >= 2 and pts[-1] == pts[-2]:
                pts.pop()
            if len(pts) < 2:
                self.set_message("折线至少需要 2 个点")
                return
            shape = self._make_shape("polyline", pts)
        elif tool == "polygon":
            while len(pts) >= 2 and pts[-1] == pts[-2]:
                pts.pop()
            if len(pts) < 3:
                self.set_message("多边形至少需要 3 个点")
                return
            shape = self._make_shape("polygon", pts)
        else:
            return
        self.pending_points = []
        self._change(lambda: self.doc["geometry"].append(shape))
        label = SHAPE_KIND_LABELS.get(shape["kind"], shape["kind"])
        self.set_message(f"已添加{label}（{len(shape['points'])} 个点）")

    def cancel_pending(self) -> None:
        if self.pending_points:
            self.pending_points = []
            self.set_message("已取消")
            self.redraw()

    # ----- Redraw -----

    def redraw(self) -> None:
        c = self.canvas
        c.delete("all")
        w, h = self._canvas_size()
        if w <= 2 or h <= 2:
            return
        c.create_rectangle(0, 0, w, h, fill=COLOR_BG, outline="")
        zoom = self._screen_zoom()

        # Grid
        if self.doc["grid"]["visible"]:
            left, top = self.screen_to_doc(0, 0)
            right, bottom = self.screen_to_doc(w, h)
            for a, b, color, width in grid_segments(
                self.doc, left, right, bottom, top, zoom, self._px(4.0)
            ):
                ax, ay = self.doc_to_screen(a)
                bx, by = self.doc_to_screen(b)
                c.create_line(ax, ay, bx, by, fill=color, width=self._px(width))

        # Scene commands
        for cmd in build_scene(self.doc):
            self._draw_command_tk(cmd)

        # Selection handles
        if self.selected is not None:
            idx, vidx = self.selected
            if 0 <= idx < len(self.doc["geometry"]):
                shape = self.doc["geometry"][idx]
                for i, p in enumerate(shape["points"]):
                    sx, sy = self.doc_to_screen(p)
                    active = vidx == i
                    c.create_rectangle(
                        sx - self._px(4), sy - self._px(4),
                        sx + self._px(4), sy + self._px(4),
                        fill=COLOR_SELECTION if active else "#ffffff",
                        outline=COLOR_SELECTION, width=self._px(1.5),
                    )

        # Guide drag handles in Select mode
        if self.tool == "select" and self.doc["display"]["guides"]:
            length = float(self.doc["guides"]["length"])
            tip_s = self.doc_to_screen([length, 0.0])
            c.create_rectangle(
                tip_s[0] - self._px(4), tip_s[1] - self._px(4),
                tip_s[0] + self._px(4), tip_s[1] + self._px(4),
                fill="#ffffff", outline=COLOR_DIRECTION, width=self._px(1.5),
            )
            if self.doc["grip"]["style"] == "two_hand":
                off_s = self.doc_to_screen(self.doc["grip"]["offhand"])
                c.create_rectangle(
                    off_s[0] - self._px(4), off_s[1] - self._px(4),
                    off_s[0] + self._px(4), off_s[1] + self._px(4),
                    fill="#ffffff", outline=COLOR_OFFHAND, width=self._px(1.5),
                )

        # In-progress shape preview
        if self.pending_points and self.tool != "select":
            preview_pts = list(self.pending_points)
            if self.cursor_doc is not None:
                preview_pts.append(self.cursor_doc)
            if len(preview_pts) >= 2:
                coords = []
                for p in preview_pts:
                    sx, sy = self.doc_to_screen(p)
                    coords.extend([sx, sy])
                c.create_line(
                    *coords, fill=COLOR_SELECTION, width=self._px(2.2),
                    dash=self._tk_dash((5, 3)),
                    capstyle="round", joinstyle="round",
                )
            if (
                self.tool == "polygon"
                and len(self.pending_points) >= 2
                and self.cursor_doc is not None
            ):
                s1 = self.doc_to_screen(self.pending_points[0])
                s2 = self.doc_to_screen(self.cursor_doc)
                c.create_line(
                    s1[0], s1[1], s2[0], s2[1],
                    fill=COLOR_SELECTION, width=self._px(1.4),
                    dash=self._tk_dash((3, 4)),
                )
            for p in self.pending_points:
                sx, sy = self.doc_to_screen(p)
                c.create_oval(
                    sx - self._px(3), sy - self._px(3),
                    sx + self._px(3), sy + self._px(3),
                    fill="#ffffff", outline=COLOR_SELECTION, width=self._px(1.5),
                )
            if self.cursor_doc is not None:
                sx, sy = self.doc_to_screen(self.cursor_doc)
                c.create_oval(
                    sx - self._px(3.5), sy - self._px(3.5),
                    sx + self._px(3.5), sy + self._px(3.5),
                    outline=COLOR_SELECTION, width=self._px(1.5),
                )

    def _tk_dash(self, dash) -> tuple[int, ...] | str:
        if isinstance(dash, (list, tuple)) and len(dash) >= 2:
            return (
                max(1, int(round(self._px(dash[0])))),
                max(1, int(round(self._px(dash[1])))),
            )
        return ""

    @staticmethod
    def _tk_stipple(opacity: float) -> str:
        if opacity >= 0.8:
            return ""
        if opacity >= 0.45:
            return "gray50"
        if opacity >= 0.2:
            return "gray25"
        return "gray12"

    def _draw_command_tk(self, cmd: dict) -> None:
        c = self.canvas
        ctype = cmd["type"]
        if ctype in ("polyline", "polygon"):
            pts = [self.doc_to_screen(p) for p in cmd["points"]]
            if not pts:
                return
            if ctype == "polygon":
                fill = cmd.get("fill")
                opacity = float(cmd.get("fill_opacity", 1.0))
                if fill and opacity > 0.0:
                    flat = [v for p in pts for v in p]
                    kwargs = {"fill": fill, "outline": ""}
                    stipple = self._tk_stipple(opacity)
                    if stipple:
                        kwargs["stipple"] = stipple
                    c.create_polygon(*flat, **kwargs)
                stroke = cmd.get("stroke")
                width = float(cmd.get("width", 0.0))
                if stroke and width > 0.0:
                    flat = [v for p in (pts + [pts[0]]) for v in p]
                    c.create_line(
                        *flat, fill=stroke, width=self._px(width),
                        dash=self._tk_dash(cmd.get("dash")),
                        joinstyle="round", capstyle="round",
                    )
            else:
                flat = [v for p in pts for v in p]
                if len(flat) >= 4:
                    c.create_line(
                        *flat, fill=cmd["stroke"], width=self._px(float(cmd["width"])),
                        dash=self._tk_dash(cmd.get("dash")),
                        joinstyle="round", capstyle="round",
                    )
        elif ctype == "circle":
            cx, cy = self.doc_to_screen(cmd["center"])
            r = max(self._px(1.0), float(cmd["radius"]) * self._screen_zoom())
            fill = cmd.get("fill")
            opacity = float(cmd.get("fill_opacity", 1.0))
            stroke = cmd.get("stroke")
            width = float(cmd.get("width", 0.0))
            if fill and opacity > 0.0:
                kwargs = {"fill": fill, "outline": ""}
                stipple = self._tk_stipple(opacity)
                if stipple:
                    kwargs["stipple"] = stipple
                c.create_oval(cx - r, cy - r, cx + r, cy + r, **kwargs)
            if stroke and width > 0.0:
                c.create_oval(
                    cx - r, cy - r, cx + r, cy + r, fill="", outline=stroke,
                    width=self._px(width), dash=self._tk_dash(cmd.get("dash")),
                )
        elif ctype == "arrow":
            p1 = self.doc_to_screen(cmd["points"][0])
            p2 = self.doc_to_screen(cmd["points"][1])
            base, tri = _arrow_geometry(p1, p2, self._px(float(cmd.get("head_px", 10.0))))
            c.create_line(
                p1[0], p1[1], base[0], base[1], fill=cmd["stroke"],
                width=self._px(float(cmd["width"])),
                dash=self._tk_dash(cmd.get("dash")),
                capstyle="round",
            )
            c.create_polygon(
                tri[0][0], tri[0][1], tri[1][0], tri[1][1], tri[2][0], tri[2][1],
                fill=cmd["stroke"], outline="",
            )
        elif ctype == "text":
            sx, sy = self.doc_to_screen(cmd["pos"])
            ox, oy = cmd["offset"]
            anchor = {"left": "w", "center": "center", "right": "e"}.get(cmd["anchor"], "w")
            font = (UI_FONT_FAMILY, -int(round(self._px(float(cmd["size"])))),
                    "bold" if cmd.get("weight") == "bold" else "normal")
            c.create_text(
                sx + self._px(ox), sy + self._px(oy), text=cmd["text"], fill=cmd["fill"],
                font=font, anchor=anchor,
            )

    # ----- Tools & selection -----

    def set_tool(self, tool: str) -> None:
        if tool not in ("select", "line", "polyline", "polygon"):
            return
        if self.tool != tool:
            self.pending_points = []
            self.selected = None
            self.drag = None
        self.tool = tool
        self.tool_var.set(tool)
        self.set_message(self.tool_hint())
        self.redraw()

    def hit_shape(self, point: tuple[float, float], tol_px: float = 8.0) -> tuple[int, int | None] | None:
        zoom = self._screen_zoom()
        tol = self._px(tol_px) / max(zoom, 1e-6)
        shapes = self.doc["geometry"]
        # Vertices first (topmost shape wins).
        for idx in range(len(shapes) - 1, -1, -1):
            for vi, p in enumerate(shapes[idx]["points"]):
                if math.hypot(point[0] - p[0], point[1] - p[1]) <= tol:
                    return idx, vi
        # Edges / fill.
        for idx in range(len(shapes) - 1, -1, -1):
            shape = shapes[idx]
            pts = shape["points"]
            if shape["kind"] == "polygon" and point_in_polygon(point, pts):
                return idx, None
            count = len(pts)
            limit = count if shape["kind"] == "polygon" else count - 1
            for i in range(limit):
                a = pts[i]
                b = pts[(i + 1) % count]
                if dist_point_segment(point, (a[0], a[1]), (b[0], b[1])) <= (
                    tol + self._px(1.0) / max(zoom, 1e-6)
                ):
                    return idx, None
        return None

    # ----- Event handlers -----

    def _bind_events(self) -> None:
        c = self.canvas
        c.bind("<Configure>", lambda _e: self.redraw())
        c.bind("<Motion>", self.on_mouse_move)
        c.bind("<ButtonPress-1>", self.on_left_press)
        c.bind("<B1-Motion>", self.on_left_drag)
        c.bind("<ButtonRelease-1>", self.on_left_release)
        c.bind("<Double-Button-1>", self.on_double_left)
        c.bind("<ButtonPress-3>", self.on_right_press)
        c.bind("<ButtonPress-2>", self.on_pan_press)
        c.bind("<B2-Motion>", self.on_pan_drag)
        c.bind("<ButtonRelease-2>", self.on_pan_release)
        c.bind("<MouseWheel>", self.on_mouse_wheel)
        c.bind("<Button-4>", lambda e: self.on_mouse_wheel(e, +1))
        c.bind("<Button-5>", lambda e: self.on_mouse_wheel(e, -1))
        c.bind("<Leave>", self.on_mouse_leave)

        self.root.bind("<KeyPress>", self.on_key_press)
        self.root.bind("<KeyRelease>", self.on_key_release)

    def _typing(self, event) -> bool:
        widget = event.widget
        if widget is None:
            return False
        try:
            cls = widget.winfo_class()
        except Exception:
            return False
        return cls in ("Entry", "TEntry", "Spinbox", "TSpinbox", "TCombobox", "Text")

    def on_mouse_leave(self, _event=None) -> None:
        self.cursor_screen = None
        self.cursor_doc = None
        if self.tool != "select" and self.pending_points:
            self.redraw()
        self._update_status()

    def on_mouse_move(self, event) -> None:
        self._update_cursor(event.x, event.y)
        if self.pan is not None:
            self._pan_to(event.x, event.y)
            return
        if self.drag is not None:
            self._drag_to(self.cursor_raw)
            return
        if self.tool in ("line", "polyline", "polygon") and self.pending_points:
            self.redraw()
        self._update_status()

    def _pan_press(self, sx: float, sy: float) -> None:
        center = self.doc["view"]["center"]
        self.pan = {
            "start_x": sx, "start_y": sy,
            "center_x": float(center[0]), "center_y": float(center[1]),
        }

    def _pan_to(self, sx: float, sy: float) -> None:
        if self.pan is None:
            return
        zoom = self._screen_zoom()
        dx = sx - self.pan["start_x"]
        dy = sy - self.pan["start_y"]
        self.doc["view"]["center"] = [
            self.pan["center_x"] - dx / zoom,
            self.pan["center_y"] + dy / zoom,
        ]
        self._update_cursor(sx, sy)
        self._update_status()
        self.redraw()

    def on_pan_press(self, event) -> None:
        self.canvas.focus_set()
        self._pan_press(event.x, event.y)
        self.canvas.configure(cursor="fleur")

    def on_pan_drag(self, event) -> None:
        self._pan_to(event.x, event.y)

    def on_pan_release(self, _event=None) -> None:
        self.pan = None
        self.canvas.configure(cursor="")

    def on_mouse_wheel(self, event, direction: int | None = None) -> str:
        if direction is None:
            delta = getattr(event, "delta", 0)
            direction = 1 if delta > 0 else -1 if delta < 0 else 0
        if direction:
            self.zoom_by(1.15 if direction > 0 else 1 / 1.15, (event.x, event.y))
        return "break"

    def _near_handle(self, point: tuple[float, float], target: list[float] | tuple[float, float],
                     tol_px: float = 9.0) -> bool:
        zoom = self._screen_zoom()
        tol = self._px(tol_px) / max(zoom, 1e-6)
        return math.hypot(point[0] - target[0], point[1] - target[1]) <= tol

    def on_left_press(self, event) -> None:
        self.canvas.focus_set()
        raw = self.event_raw_doc(event)
        self._update_cursor(event.x, event.y)
        if self.space_held:
            self._pan_press(event.x, event.y)
            self.canvas.configure(cursor="fleur")
            return
        if self.tool == "select":
            self._select_press(raw)
        else:
            self._draw_press()

    def _select_press(self, raw: list[float]) -> None:
        self.pending_points = []
        before = self._snapshot()
        # Handles first.
        if self.doc["display"]["guides"]:
            if self.doc["grip"]["style"] == "two_hand" and self._near_handle(
                (raw[0], raw[1]), self.doc["grip"]["offhand"]
            ):
                self.drag = {
                    "type": "offhand", "before": before, "undo_pushed": False,
                    "start": raw, "start_offhand": list(self.doc["grip"]["offhand"]),
                }
                return
            length = float(self.doc["guides"]["length"])
            if self._near_handle((raw[0], raw[1]), (length, 0.0)):
                self.drag = {
                    "type": "tip", "before": before, "undo_pushed": False,
                    "start": raw, "start_length": length,
                }
                self.set_message("拖动尖端手柄可修改握点到尖端的长度")
                return
        hit = self.hit_shape((raw[0], raw[1]))
        if hit is None:
            self.selected = None
            self.drag = None
            self.redraw()
            return
        idx, vidx = hit
        self.selected = (idx, vidx)
        shape = self.doc["geometry"][idx]
        if vidx is not None:
            self.drag = {
                "type": "vertex", "shape": idx, "vertex": vidx,
                "before": before, "undo_pushed": False,
                "start": raw,
                "orig_points": [[p[0], p[1]] for p in shape["points"]],
            }
        else:
            self.drag = {
                "type": "shape", "shape": idx,
                "before": before, "undo_pushed": False,
                "start": raw,
                "orig_points": [[p[0], p[1]] for p in shape["points"]],
            }
        self.redraw()

    def _drag_undo(self, drag: dict) -> None:
        if drag.get("undo_pushed"):
            return
        drag["undo_pushed"] = True
        self.undo_stack.append(drag["before"])
        if len(self.undo_stack) > MAX_UNDO:
            self.undo_stack.pop(0)
        self.redo_stack.clear()
        self.dirty = True
        self.update_title()

    def _drag_to(self, raw: list[float] | None) -> None:
        if self.drag is None or raw is None:
            return
        drag = self.drag
        dx = raw[0] - drag["start"][0]
        dy = raw[1] - drag["start"][1]
        step = float(self.doc["grid"]["size"])
        snap_on = self.snap_enabled()
        kind = drag["type"]
        changed = False
        if kind == "offhand":
            orig = drag["start_offhand"]
            cand = [orig[0] + dx, orig[1] + dy]
            new = snap_point(cand, step) if snap_on else cand
            if new != self.doc["grip"]["offhand"]:
                self.doc["grip"]["offhand"] = [float(new[0]), float(new[1])]
                changed = True
        elif kind == "tip":
            cand = max(1.0, drag["start_length"] + dx)
            new_len = snap_value(cand, step) if snap_on else cand
            new_len = max(1.0, new_len)
            if abs(new_len - self.doc["guides"]["length"]) > 1e-9:
                self.doc["guides"]["length"] = float(new_len)
                changed = True
        elif kind in ("vertex", "shape"):
            idx = drag["shape"]
            if not (0 <= idx < len(self.doc["geometry"])):
                return
            shape = self.doc["geometry"][idx]
            orig = drag["orig_points"]
            if kind == "vertex":
                vi = drag["vertex"]
                cand = [orig[vi][0] + dx, orig[vi][1] + dy]
                new = snap_point(cand, step) if snap_on else cand
                if new != shape["points"][vi]:
                    shape["points"][vi] = [float(new[0]), float(new[1])]
                    changed = True
            else:
                anchor = orig[0]
                if snap_on:
                    snapped_anchor = snap_point([anchor[0] + dx, anchor[1] + dy], step)
                    move_x = snapped_anchor[0] - anchor[0]
                    move_y = snapped_anchor[1] - anchor[1]
                else:
                    move_x, move_y = dx, dy
                new_pts = [[p[0] + move_x, p[1] + move_y] for p in orig]
                if new_pts != shape["points"]:
                    shape["points"] = new_pts
                    changed = True
        if changed:
            self._drag_undo(drag)
            self.redraw()
            self._update_status()

    def on_left_drag(self, event) -> None:
        if self.pan is not None:
            self._pan_to(event.x, event.y)
            return
        self._update_cursor(event.x, event.y)
        if self.drag is not None:
            # Uses the raw cursor: snapping is applied inside _drag_to.
            self._drag_to(self.cursor_raw)

    def on_left_release(self, event) -> None:
        if self.pan is not None:
            self.pan = None
            if not self.space_held:
                self.canvas.configure(cursor="")
            return
        if self.drag is None:
            return
        self._update_cursor(event.x, event.y)
        self._drag_to(self.cursor_raw)
        drag = self.drag
        self.drag = None
        if drag.get("undo_pushed"):
            self.doc = normalize_doc(self.doc)
            self.refresh_fields()
            self.redraw()
        else:
            self.refresh_fields()
            self.redraw()

    def _draw_press(self) -> None:
        if self.cursor_doc is None:
            return
        p = self.snap(self.cursor_raw if self.cursor_raw is not None else self.cursor_doc)
        if self.tool == "line":
            if not self.pending_points:
                self.pending_points = [p]
            else:
                if p == self.pending_points[0]:
                    self.set_message("线段需要两个不同的点")
                    return
                self.pending_points.append(p)
                self.finish_shape()
        else:
            if not self.pending_points or p != self.pending_points[-1]:
                self.pending_points.append(p)
        self.redraw()
        self._update_status()

    def on_double_left(self, event) -> None:
        if self.tool not in ("polyline", "polygon"):
            return
        raw = self.event_raw_doc(event)
        self._update_cursor(event.x, event.y)
        p = self.snap(raw)
        if self.pending_points:
            if p != self.pending_points[-1]:
                self.pending_points.append(p)
            self.finish_shape()
            self.redraw()

    def on_right_press(self, _event) -> None:
        if self.tool in ("polyline", "polygon") and self.pending_points:
            self.finish_shape()
            self.redraw()
        elif self.tool == "line" and self.pending_points:
            self.cancel_pending()

    def on_key_release(self, event) -> None:
        if event.keysym.lower() == "space":
            self.space_held = False
            if self.pan is None:
                self.canvas.configure(cursor="")

    def on_key_press(self, event) -> None:
        if self._typing(event):
            return
        key = event.keysym.lower()
        state = int(event.state)
        ctrl = (state & 0x4) != 0
        shift = (state & 0x1) != 0
        if ctrl:
            if key == "z":
                if shift:
                    self.redo()
                else:
                    self.undo()
            elif key == "y":
                self.redo()
            elif key == "s":
                if shift:
                    self.save_document_as()
                else:
                    self.save_document()
            elif key == "o":
                self.open_document()
            elif key == "n":
                self.new_document()
            return "break" if key in ("z", "y", "s", "o", "n") else None

        if key == "space":
            if not self.space_held:
                self.space_held = True
                self.canvas.configure(cursor="fleur")
            return "break"
        if key == "v":
            self.set_tool("select")
        elif key in ("1", "kp_1"):
            self.set_tool("line")
        elif key in ("2", "kp_2"):
            self.set_tool("polyline")
        elif key in ("3", "kp_3"):
            self.set_tool("polygon")
        elif key == "m":
            self._change(lambda: self.doc["display"].update(mirror=not self.doc["display"]["mirror"]))
        elif key == "g":
            self._change(lambda: self.doc["grid"].update(visible=not self.doc["grid"]["visible"]))
        elif key == "s":
            self._change(lambda: self.doc["grid"].update(snap=not self.doc["grid"]["snap"]))
        elif key == "h":
            self._change(lambda: self.doc["display"].update(guides=not self.doc["display"]["guides"]))
        elif key in ("f", "0", "home"):
            self.fit_view()
        elif key in ("plus", "equal", "kp_add"):
            self.zoom_by(1.18)
        elif key in ("minus", "kp_subtract"):
            self.zoom_by(1 / 1.18)
        elif key in ("return", "kp_enter"):
            if self.tool in ("polyline", "polygon") and self.pending_points:
                self.finish_shape()
                self.redraw()
            elif self.tool == "line" and len(self.pending_points) >= 2:
                self.finish_shape()
                self.redraw()
        elif key == "escape":
            if self.pending_points:
                self.cancel_pending()
            elif self.selected is not None:
                self.selected = None
                self.redraw()
        elif key == "backspace":
            if self.pending_points:
                self.pending_points.pop()
                self.set_message(f"已删除最后一点（剩余 {len(self.pending_points)} 个）")
                self.redraw()
        elif key == "delete":
            self.delete_selected()

    def delete_selected(self) -> None:
        if self.selected is None:
            return
        idx, _ = self.selected
        if not (0 <= idx < len(self.doc["geometry"])):
            self.selected = None
            return
        self.selected = None
        self._change(lambda: self.doc["geometry"].pop(idx))
        self.set_message("已删除所选图形")

    # ----- Dialogs & file commands -----

    def _default_dir(self) -> str:
        if self.path is not None and self.path.parent.exists():
            return str(self.path.parent)
        docs = Path("docs/weapons")
        if docs.exists():
            return str(docs)
        return str(Path.cwd())

    def _initial_export_name(self, suffix: str) -> str:
        base = self.path.stem if self.path is not None else self.doc["weapon"]["id"]
        return f"{base}{suffix}"

    def _confirm_discard(self) -> bool:
        if not self.dirty:
            return True
        answer = messagebox.askyesnocancel(
            "未保存的修改", "是否先保存当前修改？", parent=self.root
        )
        if answer is None:
            return False
        if answer:
            return self.save_document()
        return True

    def new_document(self) -> None:
        if not self._confirm_discard():
            return
        self.doc = default_doc()
        self.path = None
        self.dirty = False
        self.undo_stack.clear()
        self.redo_stack.clear()
        self.pending_points = []
        self.selected = None
        self.drag = None
        self.tool = "select"
        self.tool_var.set("select")
        self.doc["view"] = {"center": [20.0, 0.0], "zoom": 6.0}
        self.update_title()
        self.refresh_fields()
        self.redraw()
        self.set_message("新建草图")

    def open_document(self) -> None:
        if not self._confirm_discard():
            return
        filename = filedialog.askopenfilename(
            parent=self.root,
            title="打开武器草图",
            initialdir=self._default_dir(),
            filetypes=[("武器草图 JSON", "*.json"), ("所有文件", "*.*")],
        )
        if not filename:
            return
        try:
            doc = load_sketch(filename)
        except ValueError as exc:
            messagebox.showerror("打开失败", str(exc), parent=self.root)
            return
        self.doc = doc
        self.path = Path(filename)
        self.dirty = False
        self.undo_stack.clear()
        self.redo_stack.clear()
        self.pending_points = []
        self.selected = None
        self.tool = "select"
        self.tool_var.set("select")
        self.update_title()
        self.refresh_fields()
        self.redraw()
        self.set_message(f"已打开 {filename}")

    def save_document(self) -> bool:
        if self.path is None:
            return self.save_document_as()
        try:
            save_sketch(self.path, self.doc)
        except OSError as exc:
            messagebox.showerror("保存失败", str(exc), parent=self.root)
            return False
        self.dirty = False
        self.update_title()
        self.set_message(f"已保存 {self.path}")
        return True

    def save_document_as(self) -> bool:
        initial = self.path.name if self.path is not None else f"{self.doc['weapon']['id']}.json"
        filename = filedialog.asksaveasfilename(
            parent=self.root,
            title="武器草图另存为",
            initialdir=self._default_dir(),
            initialfile=initial,
            defaultextension=".json",
            filetypes=[("武器草图 JSON", "*.json"), ("所有文件", "*.*")],
        )
        if not filename:
            return False
        self.path = Path(filename)
        return self.save_document()

    def import_weapon_baseline(self) -> None:
        initialdir = Path("assets/data/weapons")
        filename = filedialog.askopenfilename(
            parent=self.root,
            title="从武器 JSON 导入数值基线",
            initialdir=str(initialdir if initialdir.exists() else Path.cwd()),
            filetypes=[("武器数据 JSON", "*.json"), ("所有文件", "*.*")],
        )
        if not filename:
            return
        try:
            data = load_weapon_json(filename)
        except ValueError as exc:
            messagebox.showerror("导入失败", str(exc), parent=self.root)
            return

        def apply() -> None:
            apply_weapon_json(self.doc, data)

        self._change(apply)
        self.fit_view()
        self.set_message(f"已从 {filename} 导入数值基线")

    def export_png_dialog(self) -> None:
        filename = filedialog.asksaveasfilename(
            parent=self.root,
            title="导出 PNG 预览",
            initialdir=self._default_dir(),
            initialfile=self._initial_export_name(".png"),
            defaultextension=".png",
            filetypes=[("PNG 图片", "*.png"), ("所有文件", "*.*")],
        )
        if not filename:
            return
        try:
            export_png(self.doc, filename)
        except Exception as exc:  # noqa: BLE001 - surface export failure to user
            messagebox.showerror("PNG 导出失败", str(exc), parent=self.root)
            return
        self.set_message(f"已导出 PNG -> {filename}")

    def export_svg_dialog(self) -> None:
        filename = filedialog.asksaveasfilename(
            parent=self.root,
            title="导出 SVG 预览",
            initialdir=self._default_dir(),
            initialfile=self._initial_export_name(".svg"),
            defaultextension=".svg",
            filetypes=[("SVG 图片", "*.svg"), ("所有文件", "*.*")],
        )
        if not filename:
            return
        try:
            export_svg(self.doc, filename)
        except Exception as exc:  # noqa: BLE001
            messagebox.showerror("SVG 导出失败", str(exc), parent=self.root)
            return
        self.set_message(f"已导出 SVG -> {filename}")

    def show_help(self) -> None:
        messagebox.showinfo(
            "快捷键与提示",
            "工具：V 选择，1 线段，2 折线，3 多边形\n"
            "绘制：点击添加点；Enter / 右键 / 双击完成；Backspace 删除最后一点；Esc 取消。\n"
            "选择：可拖动整条图形、顶点、尖端长度手柄或辅手握点。\n"
            "Delete 删除所选图形；Ctrl+Z / Ctrl+Y 撤销 / 重做。\n"
            "视图：滚轮以鼠标为中心缩放，中键拖动或 Space+左键拖动平移，F 适应内容。\n"
            "开关：M 镜像预览，G 网格，S 吸附，H 标注。\n"
            "文件：Ctrl+N 新建，Ctrl+O 打开，Ctrl+S 保存，Ctrl+Shift+S 另存为。\n"
            "武器面板：可编辑小技能/大招的概率、伤害与冷却（秒），也可从武器 JSON 导入数值基线。\n\n"
            "坐标：主握点固定为 (0,0)，+X 指向尖端，+Y 向上；"
            "镜像预览沿武器轴线上下翻转（Y -> -Y）。",
            parent=self.root,
        )

    def on_close(self) -> None:
        if not self._confirm_discard():
            return
        self.root.destroy()


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def _export_from_cli(doc: dict, png_path: str | None, svg_path: str | None) -> None:
    if svg_path:
        export_svg(doc, svg_path)
    if png_path:
        export_png(doc, png_path)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="StickFight D5 武器外观草图工具（独立 Tkinter 小工具）。"
    )
    parser.add_argument("sketch", nargs="?", help="要打开的武器草图 JSON")
    parser.add_argument(
        "--from-weapon",
        metavar="WEAPON_JSON",
        help="从 assets/data/weapons/<类型>/<武器名>.json 的数值基线新建草图",
    )
    parser.add_argument(
        "--grip",
        choices=GRIP_STYLES,
        help="配合 --from-weapon 指定握持方式（默认：单手）",
    )
    parser.add_argument("--export-png", metavar="PATH", help="导出 PNG 预览后退出（无界面）")
    parser.add_argument("--export-svg", metavar="PATH", help="导出 SVG 预览后退出（无界面）")
    parser.add_argument(
        "--edit",
        action="store_true",
        help="与导出参数一起使用时，导出后仍打开界面",
    )
    args = parser.parse_args(argv)

    if args.sketch and args.from_weapon:
        parser.error("不能同时指定草图文件路径和 --from-weapon")

    try:
        if args.sketch:
            doc = load_sketch(args.sketch)
            doc_path = args.sketch
        elif args.from_weapon:
            doc = create_doc_from_weapon(args.from_weapon, args.grip)
            doc_path = None
        else:
            doc = default_doc()
            doc_path = None
    except ValueError as exc:
        print(f"weapon_sketch: {exc}", file=sys.stderr)
        return 1

    headless_export = (args.export_png or args.export_svg) and not args.edit
    if headless_export:
        try:
            _export_from_cli(doc, args.export_png, args.export_svg)
        except Exception as exc:  # noqa: BLE001
            print(f"weapon_sketch: 导出失败：{exc}", file=sys.stderr)
            return 1
        return 0

    if args.export_png or args.export_svg:
        try:
            _export_from_cli(doc, args.export_png, args.export_svg)
        except Exception as exc:  # noqa: BLE001
            print(f"weapon_sketch: 导出失败：{exc}", file=sys.stderr)
            return 1

    enable_windows_dpi_awareness()
    root = tk.Tk()
    app = WeaponSketchApp(root, doc, doc_path)
    if args.from_weapon:
        app.dirty = True
        app.update_title()
        app.set_message(f"已从基线新建草图：{args.from_weapon}")
        if not app.doc["geometry"]:
            root.after(80, app.fit_view)
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
