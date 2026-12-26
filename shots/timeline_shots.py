#!/usr/bin/env python3
"""Pictures of the timeline window (#1989) on a clip with six tracks on two nodes. Run under Xvfb; this branch only.
Usage: timeline_shots.py <install prefix> <out dir>. CLICKS: "x,y x,y ..." clicks made after the window opened, a picture
after each."""
import json
import os
import re
import shutil
import subprocess
import sys
import time

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path.insert(0, os.path.join(REPO, "tools"))
from headless_mcp_smoke import PROTOCOL_VERSION, EditorSession, SmokeFailure, call_tool  # noqa: E402

PREFIX, OUT = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
EDITOR = os.path.join(PREFIX, "bin", "editor")
CONFIG = ["--config", os.path.join(PREFIX, "config", "editor.cfg"), "--non-interactive"]
SCRATCH = os.path.join(OUT, "scratch")
PROJECT = os.path.join(SCRATCH, "project")
CHILD = "00000000000000b1"


def track(target, path, kind, times, values):
    return {"target": target, "component": "transform", "path": path, "type": kind, "times": times, "values": values}


def make_project():
    shutil.copytree(os.path.join(REPO, "tools", "headless", "card_glow"), PROJECT)
    tracks = []
    for target in ([], [CHILD]):
        tracks.append(track(target, "/position", "vec3", [0.0, 0.4, 1.1, 2.0], [0, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0]))
        tracks.append(track(target, "/rotation", "quat", [0.0, 1.0, 2.0], [1, 0, 0, 0, 0.7071, 0, 0.7071, 0, 1, 0, 0, 0]))
        tracks.append(track(target, "/scale", "vec3", [0.5, 1.5], [1, 1, 1, 2, 2, 2]))
    clip = {"__type": "timeline_desc", "duration": 2.0, "wrap": "loop", "tracks": tracks,
            "events": [{"time": 0.5, "name": "step"}, {"time": 1.5, "name": "land"}]}
    with open(os.path.join(PROJECT, "res", "shot.anim.desc"), "w", encoding="utf-8") as file:
        json.dump(clip, file, indent=4)


def shot(name):
    subprocess.run(["import", "-window", "root", os.path.join(OUT, name + ".png")], check=True)


def click(x, y, button="1"):
    subprocess.run(["xdotool", "mousemove", str(x), str(y)], check=True)
    time.sleep(0.5)
    subprocess.run(["xdotool", "mousedown", button], check=True)
    time.sleep(0.3)
    subprocess.run(["xdotool", "mouseup", button], check=True)
    time.sleep(1.0)


def probed(name, area="asset_browser"):
    with open(os.path.join(OUT, "editor.log"), encoding="utf-8", errors="replace") as file:
        lines = [line for line in file if f"item {area} '" in line]
    for line in reversed(lines):
        found = re.search(f"item {area} '(" + name + r"[^']*)'.* center (-?\d+) (-?\d+) size", line)
        if found:
            print("probe:", line.strip())
            return int(found[2]), int(found[3])
    return None


def double_click(x, y):
    subprocess.run(["xdotool", "mousemove", str(x), str(y)], check=True)
    time.sleep(0.5)
    subprocess.run(["xdotool", "click", "--repeat", "2", "--delay", "150", "1"], check=True)


def drag(x1, y1, x2, y2):
    subprocess.run(["xdotool", "mousemove", str(x1), str(y1)], check=True)
    time.sleep(0.5)
    subprocess.run(["xdotool", "mousedown", "1"], check=True)
    time.sleep(0.3)
    for step in range(1, 6):
        subprocess.run(["xdotool", "mousemove", str(x1 + (x2 - x1) * step // 5), str(y1 + (y2 - y1) * step // 5)], check=True)
        time.sleep(0.2)
    subprocess.run(["xdotool", "mouseup", "1"], check=True)
    time.sleep(1.0)


def main():
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(SCRATCH)
    make_project()
    session = EditorSession([EDITOR, *CONFIG, "--project", PROJECT, "--set", "editor/user_data_path", os.path.join(SCRATCH, "user"),
                             "--set", "editor/startup_level", "levels/flip_cards.desc", "--set", "editor/ui_probe", "true", "--mcp-stdio"],
                            os.path.join(OUT, "editor.log"), 90, 420)
    try:
        session.request(1, "initialize", {"protocolVersion": PROTOCOL_VERSION, "capabilities": {},
                                          "clientInfo": {"name": "timeline_shots", "version": "1"}})
        session.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        time.sleep(15)
        files = probed("levels")
        if not files:
            shot("0_no_item")
            raise SmokeFailure("the asset browser drew no folder")
        subprocess.run(["xdotool", "mousemove", str(files[0]), str(files[1])], check=True)
        time.sleep(0.5)
        for _ in range(30):
            subprocess.run(["xdotool", "click", "5"], check=True)
            time.sleep(0.1)
        time.sleep(3)
        place = probed("shot")
        if not place:
            shot("0_no_item")
            raise SmokeFailure("the asset browser drew no item for the clip")
        double_click(*place)
        time.sleep(3)
        shot("0_open")
        for number, place in enumerate(os.environ.get("CLICKS", "").split(), 1):
            if place.startswith("d"):
                drag(*map(int, place[1:].split(",")))
                shot(f"{number}_after_click")
                continue
            button = "3" if place.startswith("r") else "1"
            click(*map(int, place.lstrip("r").split(",")), button=button)
            shot(f"{number}_after_click")
    except SmokeFailure as failure:
        print(f"::error::{failure}")
        return 1
    finally:
        session.kill()
        session.close_files()
    return 0


if __name__ == "__main__":
    sys.exit(main())
