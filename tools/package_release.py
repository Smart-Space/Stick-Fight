#!/usr/bin/env python3
"""将 StickFight Release 构建打包为 Windows 64 位发行 zip。

用法（先完成 `cmake --build --preset release`）：
    python tools/package_release.py
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
GAME_NAME = "StickFight"

# 随发行版分发的第三方组件及其在 build/_deps 中的许可证文件。
THIRD_PARTY_LICENSES = [
    ("raylib 5.5", "zlib/libpng license", "https://github.com/raysan5/raylib",
     "raylib-src/LICENSE"),
    ("GLFW 3.4 (bundled in raylib)", "zlib/libpng license", "https://github.com/glfw/glfw",
     "raylib-src/src/external/glfw/LICENSE.md"),
    ("Dear ImGui v1.92.7-docking", "MIT license", "https://github.com/ocornut/imgui",
     "imgui-src/LICENSE.txt"),
    ("rlImGui (RL55ImGui19207)", "zlib/libpng license", "https://github.com/raylib-extras/rlImGui",
     "rlimgui-src/LICENSE"),
    ("nlohmann/json v3.11.3", "MIT license", "https://github.com/nlohmann/json",
     "nlohmann_json-src/LICENSE.MIT"),
]

THIRD_PARTY_HEADER = """StickFight third-party notices
==============================

StickFight is licensed under the GNU General Public License v3.0 (see LICENSE).
The following third-party components are distributed with StickFight under
their own licenses; full license texts are reproduced below. raylib also
contains permissively licensed single-header libraries (miniaudio, stb,
cgltf, glad, dr_libs, etc.) whose notices remain in the raylib source tree.
"""


def fail(message: str) -> None:
    print(f"[error] {message}", file=sys.stderr)
    raise SystemExit(1)


def read_version() -> str:
    info_path = REPO_ROOT / "config" / "default" / "app_info.json"
    try:
        data = json.loads(info_path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as exc:
        fail(f"cannot read {info_path}: {exc}")
    version = str(data.get("version", "")).strip()
    if not version:
        fail(f"missing version in {info_path}")
    return version if version.lower().startswith("v") else "v" + version


def check_gui_subsystem(exe_path: Path) -> None:
    """确认 Release exe 为 Windows GUI 子系统（不弹出控制台黑框）。"""
    try:
        with exe_path.open("rb") as f:
            f.seek(0x3C)
            (pe_offset,) = struct.unpack("<I", f.read(4))
            f.seek(pe_offset)
            if f.read(4) != b"PE\0\0":
                fail(f"{exe_path} is not a valid PE executable")
            f.seek(pe_offset + 24)
            if struct.unpack("<H", f.read(2))[0] not in (0x10B, 0x20B):
                fail(f"unknown PE optional header in {exe_path}")
            f.seek(pe_offset + 24 + 68)
            subsystem = struct.unpack("<H", f.read(2))[0]
    except OSError as exc:
        fail(f"cannot inspect {exe_path}: {exc}")
    if subsystem != 2:  # IMAGE_SUBSYSTEM_WINDOWS_GUI
        fail(f"{exe_path} is not a GUI-subsystem executable; rebuild Release")


def build_third_party_notices(build_dir: Path) -> str:
    sections = [THIRD_PARTY_HEADER]
    for name, license_name, url, rel_path in THIRD_PARTY_LICENSES:
        path = build_dir / "_deps" / rel_path
        if not path.is_file():
            fail(f"missing third-party license file: {path}\nrun cmake --preset vs2026 and build Release first")
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError as exc:
            fail(f"cannot read {path}: {exc}")
        sections.append(f"----- {name} | {license_name} | {url} -----\n\n{text.strip()}\n")
    return "\n".join(sections)


def write_package(out_zip: Path, build_dir: Path, notices: str) -> None:
    release_dir = build_dir / "bin" / "Release"
    exe_path = release_dir / "StickFight.exe"
    bot_dlls = (
        release_dir / "bots" / "default_bot.dll",
        release_dir / "bots" / "bot_advance2.dll",
        release_dir / "bots" / "bot_master.dll",
    )
    assets_dir = REPO_ROOT / "assets"
    config_dir = REPO_ROOT / "config" / "default"
    license_path = REPO_ROOT / "LICENSE"
    readme_path = REPO_ROOT / "README.md"
    map_editor_path = REPO_ROOT / "tools" / "map_editor.py"
    map_guide_path = REPO_ROOT / "docs" / "地图制作流程.md"

    for path in (exe_path, *bot_dlls, assets_dir, config_dir, license_path,
                 readme_path, map_editor_path, map_guide_path):
        if not path.exists():
            fail(f"missing required file or directory: {path}")
    check_gui_subsystem(exe_path)

    top = GAME_NAME
    with zipfile.ZipFile(out_zip, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        zf.write(exe_path, f"{top}/StickFight.exe")
        for bot_dll in bot_dlls:
            zf.write(bot_dll, f"{top}/bots/{bot_dll.name}")
        for folder, src_dir in (("assets", assets_dir), ("config/default", config_dir)):
            for path in sorted(src_dir.rglob("*")):
                if path.is_file():
                    zf.write(path, f"{top}/{folder}/{path.relative_to(src_dir).as_posix()}")
        # 预留空的用户配置目录，不打包本机 config/user 内容。
        info = zipfile.ZipInfo(f"{top}/config/user/")
        info.external_attr = 0o40755 << 16
        zf.writestr(info, b"")
        zf.write(map_editor_path, f"{top}/tools/map_editor.py")
        zf.write(map_guide_path, f"{top}/docs/地图制作流程.md")
        zf.write(license_path, f"{top}/LICENSE")
        zf.writestr(f"{top}/THIRD-PARTY-NOTICES.txt", notices.encode("utf-8"))
        zf.write(readme_path, f"{top}/README.md")


def main() -> int:
    parser = argparse.ArgumentParser(description="Package a StickFight Release build into a zip archive.")
    parser.add_argument("--build-dir", type=Path, default=REPO_ROOT / "build")
    parser.add_argument("--output-dir", type=Path, default=REPO_ROOT / "dist")
    parser.add_argument("--version", help="override version from config/default/app_info.json")
    args = parser.parse_args()

    build_dir = args.build_dir.expanduser().resolve()
    output_dir = args.output_dir.expanduser().resolve()
    version = args.version.strip() if args.version else read_version()
    if not version.lower().startswith("v"):
        version = "v" + version
    if any(ch in version for ch in '<>:"/\\|?*'):
        fail(f"invalid version string: {version!r}")

    notices = build_third_party_notices(build_dir)
    output_dir.mkdir(parents=True, exist_ok=True)
    out_zip = output_dir / f"{GAME_NAME}-{version}-win64.zip"
    write_package(out_zip, build_dir, notices)
    print(f"package: {out_zip} ({out_zip.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
