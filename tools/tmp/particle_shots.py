#!/usr/bin/env python3
"""Temporary branch, never merged: pictures of the engine's particle effects (#2040), on a dark and on a light sky.

The editor runs under Xvfb with stepped time. The node "fx" is clicked in the Hierarchy, so the effect previews in Edit:
the window is shot at three moments, then Play once and the Game view captured.
"""
import base64
import json
import os
import re
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from headless_mcp_smoke import PROTOCOL_VERSION, EditorSession, call_tool  # noqa: E402

FRAME_DT = 1.0 / 60.0
# Frames after the click: the start, the middle and the fading of each effect.
MOMENTS = {"sparks": (6, 30, 120), "smoke": (10, 90, 240), "firework": (30, 72, 125)}
CAMERAS = {"sparks": [0.0, 1.0, 4.0], "smoke": [0.0, 1.3, 5.0], "firework": [0.0, 3.5, 13.0]}
SYSTEMS = ["scn::depth_system", "scn::transform_system", "scn::update_camera_matrix_system"]


def level(effect, light):
    children = [
        {"__id": "7b2e4d91c6a8035f", "name": "Game Camera", "transform": {"position": CAMERAS[effect]},
         "components": {"camera": {"__type": "camera_desc", "__version": 2, "fov": 45.0}}},
        {"__id": "5a1c9e0b7d2f4a63", "name": "fx", "components": {"ref": f"engine://particles/{effect}.prefab.desc"}},
    ]
    if light:
        children.append({"__id": "c3a85f1d6e274b90", "name": "Sky", "components": {
            "skybox_desc": {"__type": "skybox_desc", "__version": 1, "material": "res://skybox/sky_material.desc"}}})
    return {"__type": "level_desc", "__version": 2, "name": "main", "worlds": [
        {"__type": "world_desc", "__version": 6, "name": "fx_world", "systems": SYSTEMS, "__id": "cbf29ce484222325",
         "components": {"anchor": {"__type": "anchor_desc", "__version": 1}}, "children": children}]}


def read(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def prepare(effect, light, out):
    name = f"{effect}_{'light' if light else 'dark'}"
    project = os.path.join(out, "projects", name)
    shutil.copytree(os.path.join(ROOT, "Editor", "data", "templates", "projects", "empty"), project,
                    ignore=shutil.ignore_patterns("code"), dirs_exist_ok=True)
    with open(os.path.join(project, "res", "levels", "main.desc"), "w", encoding="utf-8") as handle:
        json.dump(level(effect, light), handle, indent=4)
    return name, project


class editor_run:
    def __init__(self, editor, config, project, out, name, extra):
        self.log = os.path.join(out, name + ".log")
        command = [editor, "--mcp-stdio", "--non-interactive", "--config", config, "--project", project,
                   "--allow-engine-version-mismatch", "--trust-project", "--set", "editor/show_game_view", "true",
                   "editor/ui_probe", "true", "editor/user_data_path", os.path.join(out, "user", name), *extra]
        self.session = EditorSession(command, self.log, request_timeout=180, overall_timeout=900)
        self.ids = iter(range(1, 100000))
        self.session.request(next(self.ids), "initialize", {"protocolVersion": PROTOCOL_VERSION, "capabilities": {},
                                                            "clientInfo": {"name": "particle_shots", "version": "1"}})
        self.session.send({"jsonrpc": "2.0", "method": "notifications/initialized"})

    def wait_log(self, pattern, seconds=300):
        deadline = time.monotonic() + seconds
        while True:
            found = re.findall(pattern, read(self.log))
            if found:
                return found[-1]
            if time.monotonic() > deadline:
                raise RuntimeError(f"no line matching {pattern} in {self.log}")
            time.sleep(0.5)

    def tool(self, tool_name, args=None):
        is_error, structured, text = call_tool(self.session, next(self.ids), tool_name, args)
        if is_error:
            raise RuntimeError(f"{tool_name}: {text}")
        return structured

    def game(self, path):
        result = self.session.request(next(self.ids), "tools/call",
                                      {"name": "viewport_capture", "arguments": {"viewport": "game"}})
        for block in result.get("content") or []:
            if block.get("type") == "image":
                with open(path, "wb") as picture:
                    picture.write(base64.b64decode(block["data"]))

    def close(self):
        self.session.kill()
        self.session.close_files()


def window(path):
    time.sleep(3.0)
    subprocess.run(["import", "-window", "root", path], check=True, timeout=60)


def shoot_play(editor, config, effect, light, out):
    name, project = prepare(effect, light, out)
    run = editor_run(editor, config, project, out, name + "_play",
                     ["app/fixed_frame_dt", f"{FRAME_DT:.7f}", "app/freeze_after_frames", "1"])
    try:
        run.wait_log("deterministic scene settled")
        run.tool("play_start")
        shown = 0
        for index, frames in enumerate(MOMENTS[effect]):
            run.tool("app_advance", {"frames": frames - shown})
            shown = frames
            time.sleep(3.0)
            run.game(os.path.join(out, f"{name}_game{index + 1}_frame{frames}.png"))
        window(os.path.join(out, f"{name}_play_window.png"))
        run.tool("play_stop")
    finally:
        run.close()


def shoot_edit(editor, config, effect, light, out):
    name, project = prepare(effect, light, out)
    run = editor_run(editor, config, project, out, name + "_edit", [])
    try:
        x, y = run.wait_log(r"item hierarchy 'fx' center (\d+) (\d+)")
        time.sleep(5.0)
        subprocess.run(["xdotool", "mousemove", x, y, "click", "1"], check=True, timeout=30)
        window(os.path.join(out, f"{name}_edit_window.png"))
    finally:
        run.close()


def main():
    editor, out = sys.argv[1], os.path.abspath(sys.argv[2])
    config = os.path.abspath(sys.argv[3]) if len(sys.argv) > 3 else os.path.join(ROOT, "Editor", "config", "editor.cfg")
    os.makedirs(out, exist_ok=True)
    failed = []
    for effect in MOMENTS:
        for light in (False, True):
            for shoot in (shoot_play, shoot_edit):
                try:
                    shoot(editor, config, effect, light, out)
                except Exception as error:  # every other picture is still wanted
                    failed.append(f"{effect} {'light' if light else 'dark'} {shoot.__name__}: {error}")
    shutil.rmtree(os.path.join(out, "projects"), ignore_errors=True)
    shutil.rmtree(os.path.join(out, "user"), ignore_errors=True)
    print("\n".join(failed))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
