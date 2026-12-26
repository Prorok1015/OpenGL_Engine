#!/usr/bin/env python3
"""Pictures of the Preview toggle on a prefab instance (#1474), on a temporary scene: the sandbox's robot imported as a prefab
and given a timeline player instead of the old animation collection. Run under Xvfb; this branch only."""
import glob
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
ROBOT = "Robot"


class Mcp:
    def __init__(self, args, log):
        self.log = os.path.join(OUT, log)
        self.session = EditorSession([EDITOR, *CONFIG, "--project", PROJECT, "--set", "editor/user_data_path",
                                      os.path.join(SCRATCH, "user"), *args, "--mcp-stdio"], self.log, 90, 420)
        self.id = 0
        self.session.request(self.next(), "initialize", {"protocolVersion": PROTOCOL_VERSION, "capabilities": {},
                                                         "clientInfo": {"name": "preview_shots", "version": "1"}})
        self.session.send({"jsonrpc": "2.0", "method": "notifications/initialized"})

    def next(self):
        self.id += 1
        return self.id

    def call(self, name, args=None, wait=0):
        deadline = time.monotonic() + wait
        while True:
            error, structured, text = call_tool(self.session, self.next(), name, args)
            if not error:
                return structured
            if time.monotonic() >= deadline:
                raise SmokeFailure(f"{name}: {text}")
            time.sleep(0.5)

    def close(self):
        self.session.kill()
        self.session.close_files()


def make_project():
    shutil.copytree(os.path.join(REPO, "tools", "headless", "card_glow"), PROJECT)
    source = os.path.join(SCRATCH, "source", "robot.glb")
    os.makedirs(os.path.dirname(source))
    shutil.copy(os.path.join(REPO, "projects", "sandbox", "res", "objects", "robot", "gen_robot.glb"), source)
    answers = os.path.join(SCRATCH, "answers", "agent_policy.json")
    os.makedirs(os.path.dirname(answers))
    with open(answers, "w", encoding="utf-8") as file:
        json.dump({"commands": {"file.import_model": "allow"}}, file)
    return source, answers


def import_robot(source, answers):
    mcp = Mcp(["--headless", "--agent-policy", answers], "import.log")
    try:
        started = mcp.call("file_import_model", {"path": source, "name": "robot", "folder": "robot"}, wait=60)
        print("import:", started)
        while True:
            job = mcp.call("job_get", {"id": started["job"]})
            if job["status"] != "running":
                break
            time.sleep(0.5)
        print("import job:", json.dumps(job)[:1500])
        if job["status"] != "done":
            raise SmokeFailure("the import did not end well")
    finally:
        mcp.close()


def res_tag(path):
    return "res://" + os.path.relpath(path, os.path.join(PROJECT, "res")).replace(os.sep, "/")


def write_scene():
    found = glob.glob(os.path.join(PROJECT, "res", "**", "robot*.prefab.desc"), recursive=True)
    clips = glob.glob(os.path.join(PROJECT, "res", "robot", "**", "*.anim.desc"), recursive=True)
    print("prefab:", found, "clips:", clips)
    with open(found[0], encoding="utf-8") as file:
        prefab = json.load(file)
    components = prefab["components"]
    for key in [key for key, value in components.items() if isinstance(value, dict)
                and value.get("__type") in ("animation_collection_desc", "animation_controller_desc")]:
        del components[key]
    components["timeline_player"] = {"__type": "timeline_player_desc", "clip": res_tag(clips[0]), "playing": True}
    with open(found[0], "w", encoding="utf-8") as file:
        json.dump(prefab, file, indent=4)

    with open(os.path.join(REPO, "projects", "sandbox", "res", "levels", "smoke_level.desc"), encoding="utf-8") as file:
        level = json.load(file)
    world = level["worlds"][0]
    old = ("scn::animation_controller_update", "scn::animation_system_node")
    first = world["systems"].index(old[0])
    world["systems"] = [name for name in world["systems"] if name not in old]
    world["systems"][first:first] = ["scn::timeline", "scn::timeline_trs"]
    level["name"] = "preview"
    for node in world["children"]:
        if node["name"] == "scene":
            node["name"] = ROBOT
            node["components"] = {"scene": res_tag(found[0])}
    with open(os.path.join(PROJECT, "res", "levels", "preview.desc"), "w", encoding="utf-8") as file:
        json.dump(level, file, indent=4)


def shot(name):
    path = os.path.join(OUT, name + ".png")
    subprocess.run(["import", "-window", "root", path], check=True)
    return path


def probed(log, area, name):
    """The centre of an item the editor drew (editor/ui_probe), as tools/run_headless.sh reads it."""
    with open(log, encoding="utf-8", errors="replace") as file:
        lines = [line for line in file if f"item {area} '{name}' " in line]
    print("probe:", lines[-1:] or "none")
    found = re.search(r" center (-?\d+) (-?\d+) size", lines[-1]) if lines else None
    if not found:
        raise SmokeFailure(f"the editor drew no item '{name}' of {area}")
    return int(found[1]), int(found[2])


def click(x, y):
    subprocess.run(["xdotool", "mousemove", str(int(x)), str(int(y))], check=True)
    time.sleep(0.3)
    subprocess.run(["xdotool", "click", "1"], check=True)
    time.sleep(0.3)
    subprocess.run(["xdotool", "mousemove", "960", "1060"], check=True)


def changed_box(before, after, left):
    """The box of what differs right of `left`: the tick of the checkbox."""
    text = subprocess.run(["convert", before, after, "-compose", "difference", "-composite", "-colorspace", "Gray", "-threshold", "15%",
                           "-crop", f"{1920 - left}x1080+{left}+0", "+repage", "-trim", "-format", "%w %h %X %Y", "info:"],
                          check=True, capture_output=True, text=True).stdout
    print("changed right of", left, ":", text)
    width, height, x, y = (int(float(value)) for value in text.split())
    return left + x + width / 2, y + height / 2, width, height


def take_shots():
    mcp = Mcp(["--set", "editor/startup_level", "levels/preview.desc", "editor/ui_probe", "true"], "editor.log")
    try:
        deadline = time.monotonic() + 120
        ref = None
        while ref is None:
            items = mcp.call("scene_query", {"filter": {"name_glob": ROBOT}}, wait=60).get("items", [])
            ref = next((item["ref"] for item in items if item.get("name") == ROBOT), None)
            if ref is None and time.monotonic() > deadline:
                raise SmokeFailure("no robot in the level")
            time.sleep(0.5)
        time.sleep(12)
        shot("0_start")
        click(*probed(mcp.log, "hierarchy", ROBOT))
        time.sleep(3)
        off = shot("1_preview_off")
        time.sleep(2)
        shot("1b_preview_off_2s_later")
        mcp.call("timeline_preview", {"ref": ref, "on": True}, wait=30)
        time.sleep(1.5)
        on = shot("2_preview_on_by_command")
        mcp.call("timeline_preview", {"ref": ref, "on": False})
        time.sleep(1.5)
        shot("3_preview_off_again")
        x, y, width, height = changed_box(off, on, 1535)
        if width > 40 or height > 40:
            print("::warning::no single tick found; see the pictures")
            return
        click(x, y)
        time.sleep(1.5)
        shot("4_preview_on_by_click")
        time.sleep(1.0)
        shot("5_preview_on_by_click_1s_later")
        click(x, y)
        time.sleep(1.5)
        shot("6_preview_off_by_click")
    finally:
        mcp.close()


def main():
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(SCRATCH)
    try:
        import_robot(*make_project())
        write_scene()
        take_shots()
    except SmokeFailure as failure:
        print(f"::error::{failure}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
