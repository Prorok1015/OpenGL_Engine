#!/usr/bin/env python3
"""One project, the installed editor and the build tree's editor (PRJ06, #1813).

Each editor gets its own copy of the same project, made from the project template. It builds the game module itself
(Build Game, Ctrl+B, against the SDK it finds by itself), then runs headless over MCP: Play, a fixed number of frames of a
fixed step, the state of the template's `game.spin` component, Stop, an edit of its speed and Save. Both must succeed without
an error in the log, write the edit and nothing of Play into the level, and give the same component state and the same
project files, byte for byte.

With `--picture` the installed editor also plays with a window (DISPLAY set, e.g. under xvfb-run; needs ImageMagick): the
Game view of the new project shows the orange cube in at least two shades, and it moves (#1837, #1876).

    tools/ci/check_two_editors.py --installed-prefix PREFIX --build-editor PATH --build-config PATH --work DIR

Where there is no build tree (the Windows package check) the installed editor runs alone, over the same checks; where
Build Game cannot be pressed (tools/run_headless.sh is Linux's), `--build-with cmake` builds the module against the
installed SDK as Build Game would:

    tools/ci/check_two_editors.py --installed-prefix PREFIX --build-with cmake --work DIR

Needs cmake, ninja and the engine's compiler on PATH; `--build-with editor` also a display-less Linux with what
tools/run_headless.sh needs.
"""
import argparse
import base64
import collections
import filecmp
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from headless_mcp_smoke import PROTOCOL_VERSION, EditorSession, SmokeFailure, call_tool  # noqa: E402

TEMPLATE = os.path.join(ROOT, "Editor", "data", "templates", "projects", "empty")
FRAME_DT = 1.0 / 60.0
SPIN_SPEED = 90.0
EDITED_SPEED = 45.0
# What the editor and the build write for this machine; the rest of a project is what its team shares.
PERSONAL = {"build", ".cache", ".snk", "logs", "layout_settings.ini"}
BUILD_STARTED = "building the game module"
BUILD_ENDED = "game module built:|the game module was not built|The game build failed"
EXE = ".exe" if os.name == "nt" else ""
MODULE_FILE = "game.dll" if os.name == "nt" else "libgame.so"


def read_text(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def require(condition, message):
    if not condition:
        raise SmokeFailure(message)


def require_module(project):
    path = os.path.join(project, "build", "bin", MODULE_FILE)
    require(os.path.isfile(path), f"no build/bin/{MODULE_FILE} in {project}")


def build_with_cmake(sdk, project):
    code = os.path.join(project, "code")
    env = {**os.environ, "SNAKE_SDK_DIR": sdk}
    subprocess.run(["cmake", "--preset", "debuggame"], cwd=code, env=env, check=True, timeout=600)
    subprocess.run(["cmake", "--build", "--preset", "debuggame"], cwd=code, env=env, check=True, timeout=900)
    require_module(project)


def build_in_editor(editor, config, project, scratch):
    actions = os.path.join(scratch, "build_actions.txt")
    with open(actions, "w", encoding="utf-8") as handle:
        handle.write(f"press_until 3 15 ctrl+b {BUILD_STARTED}\nwait_log 900 {BUILD_ENDED}\n")
    shot = os.path.join(scratch, "build", "final.png")
    subprocess.run(
        [os.path.join(ROOT, "tools", "run_headless.sh"), "--editor", editor, "--config", config, "--frames", "5",
         "--actions", actions, "--shot", shot, "--",
         "--project", project, "--allow-engine-version-mismatch", "--trust-project"],
        check=True, timeout=1500, env={**os.environ, "HEADLESS_USER_DIR": os.path.join(scratch, "user")})
    log = read_text(os.path.join(scratch, "build", "editor.log"))
    require("game module built:" in log, f"{editor} did not build the game module, see its log in {scratch}/build")
    require_module(project)


def tool(session, request_id, name, args=None):
    is_error, structured, text = call_tool(session, request_id, name, args)
    require(not is_error, f"{name}: {text}")
    return structured


def wait_until(what, seconds, probe):
    deadline = time.monotonic() + seconds
    while True:
        found = probe()
        if found is not None:
            return found
        require(time.monotonic() < deadline, f"{what} did not happen within {seconds} s")
        time.sleep(0.2)


def play_and_save(editor, config, project, scratch, frames):
    log_path = os.path.join(scratch, "play.log")
    command = [editor, "--headless", "--mcp-stdio", "--config", config, "--project", project,
               "--allow-engine-version-mismatch", "--trust-project", "--set", "app/fixed_frame_dt", f"{FRAME_DT:.7f}",
               "app/freeze_after_frames", "1", "editor/user_data_path", os.path.join(scratch, "user")]
    print("$ " + " ".join(command))
    session = EditorSession(command, log_path, request_timeout=60, overall_timeout=600)
    ids = iter(range(1, 100000))
    try:
        session.request(next(ids), "initialize", {
            "protocolVersion": PROTOCOL_VERSION, "capabilities": {},
            "clientInfo": {"name": "check_two_editors", "version": "1"}})
        session.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        wait_until("the level did not settle", 240, lambda: "deterministic scene settled" in read_text(log_path) or None)

        tool(session, next(ids), "play_start")
        tool(session, next(ids), "app_advance", {"frames": frames})
        items = tool(session, next(ids), "runtime_query", {"filter": {"has_component": ["game.spin"]}})["items"]
        require(len(items) == 1, f"expected one entity with game.spin, found {items!r}")

        def advanced():
            got = tool(session, next(ids), "runtime_get", {"entity": items[0]["entity"], "components": ["game.spin"]})
            return got if got["world_time"] >= frames * FRAME_DT - 1e-4 else None

        got = wait_until(f"Play did not run {frames} frames", 60, advanced)
        state = {"world_time": round(got["world_time"], 4), "name": got["name"], "components": got["components"]}
        angle = got["components"]["game.spin"]["angle"]
        require(abs(angle - SPIN_SPEED * frames * FRAME_DT) < 0.01, f"game.spin turned {angle} degrees in {frames} frames")

        tool(session, next(ids), "play_stop")
        nodes = tool(session, next(ids), "scene_query", {"filter": {"has_component": ["spin"]}})["items"]
        require(len(nodes) == 1, f"expected one node with a spin component, found {nodes!r}")
        tool(session, next(ids), "component_set",
             {"ref": nodes[0]["ref"], "key": "spin", "patch": {"speed": EDITED_SPEED}})
        tool(session, next(ids), "file_save")
        code = session.close_and_wait(exit_timeout=120)
        require(code == 0, f"{editor} exited with {code}")
    finally:
        session.kill()
        session.close_files()
    log = read_text(log_path)
    require("module 'game' loaded" in log, f"the game module was not loaded, see {log_path}")
    errors = [line for line in log.splitlines() if "[error]" in line or "[critical]" in line]
    require(not errors, f"errors in {log_path}:\n" + "\n".join(errors[:20]))
    return state


def capture_game(session, request_id, path):
    result = session.request(request_id, "tools/call", {"name": "viewport_capture", "arguments": {"viewport": "game"}})
    for block in result.get("content") or []:
        if block.get("type") == "image":
            with open(path, "wb") as picture:
                picture.write(base64.b64decode(block["data"]))
            return path
    return None


def differing_pixels(first, second):
    out = subprocess.run(["compare", "-metric", "AE", first, second, "null:"], capture_output=True, text=True, timeout=60)
    require(out.returncode in (0, 1), f"compare of {first} and {second}: {out.stderr}")
    return float(out.stderr.split()[0])


def cube_shades(picture):
    """The share of the picture the orange cube takes, and the red levels of its larger flat areas."""
    pixels = subprocess.run(["convert", picture, "-alpha", "off", "-depth", "8", "rgb:-"],
                            check=True, capture_output=True, timeout=60).stdout
    # Orange is the only thing with far more red than blue: the sky and its clouds are not.
    reds = [red for red, blue in zip(pixels[0::3], pixels[2::3]) if red - blue > 40]
    levels = collections.Counter(red // 8 for red in reds)
    return len(reds) * 3 / max(len(pixels), 1), [level * 8 for level, count in levels.items() if count > len(reds) * 0.08]


def check_picture(editor, config, project, scratch):
    log_path = os.path.join(scratch, "picture.log")
    command = [editor, "--mcp-stdio", "--non-interactive", "--config", config, "--project", project,
               "--allow-engine-version-mismatch", "--trust-project", "--set", "app/fixed_frame_dt", f"{FRAME_DT:.7f}",
               "app/freeze_after_frames", "1", "editor/show_game_view", "true", "editor/user_data_path",
               os.path.join(scratch, "picture_user")]
    print("$ " + " ".join(command))
    session = EditorSession(command, log_path, request_timeout=90, overall_timeout=600)
    ids = iter(range(1, 100000))
    try:
        session.request(next(ids), "initialize", {
            "protocolVersion": PROTOCOL_VERSION, "capabilities": {},
            "clientInfo": {"name": "check_two_editors", "version": "1"}})
        session.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        wait_until("the level did not settle", 240, lambda: "deterministic scene settled" in read_text(log_path) or None)
        tool(session, next(ids), "play_start")
        shots = [os.path.join(scratch, f"game_{index}.png") for index in range(2)]

        def drawn():
            return capture_game(session, next(ids), shots[0]) and cube_shades(shots[0])[0] > 0.05 or None

        # The first frames may come before the shader and the box are loaded.
        wait_until(f"the cube was not drawn in {shots[0]}", 90, drawn)
        # An eighth of a turn at the template's speed: a cube looks the same after a quarter.
        tool(session, next(ids), "app_advance", {"frames": 30})
        time.sleep(2.0)
        wait_until("the Game view gave no picture", 90, lambda: capture_game(session, next(ids), shots[1]))
        tool(session, next(ids), "play_stop")
    finally:
        session.kill()
        session.close_files()
    share, shades = cube_shades(shots[0])
    require(shades and max(shades) - min(shades) >= 40,
            f"the cube in {shots[0]} looks flat: its faces have the red levels {sorted(shades)}")
    moved = differing_pixels(shots[0], shots[1])
    require(moved > 200, f"the picture did not move between {shots[0]} and {shots[1]}: {moved:.0f} pixels differ")
    print(f"picture: the cube takes {share:.0%} with red levels {sorted(shades)}, {moved:.0f} pixels moved")


def check_saved_level(project):
    path = os.path.join(project, "res", "levels", "main.desc")
    with open(path, encoding="utf-8") as handle:
        level = json.load(handle)
    spinners = [node for world in level["worlds"] for node in world.get("children", []) if node.get("name") == "Spinner"]
    require(len(spinners) == 1, f"{path}: expected one Spinner node, found {len(spinners)}")
    spin = spinners[0]["components"]["spin"]
    require(spin.get("speed") == EDITED_SPEED, f"{path}: the saved speed is {spin.get('speed')!r}, not {EDITED_SPEED}")
    turned = spinners[0].get("transform", {}).get("rotation", [0, 0, 0])
    require("angle" not in spin and not any(turned), f"{path}: the turn of Play was saved: {spinners[0]!r}")


def shared_files(project):
    found = []
    for folder, names, files in os.walk(project):
        if folder == project:
            names[:] = [name for name in names if name not in PERSONAL]
            files = [name for name in files if name not in PERSONAL]
        found += [os.path.relpath(os.path.join(folder, name), project) for name in files]
    return sorted(found)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--installed-prefix", required=True, help="cmake --install prefix with the editor and snake_sdk")
    parser.add_argument("--build-editor", help="the build tree's editor; without it the installed one runs alone")
    parser.add_argument("--build-config")
    parser.add_argument("--build-with", choices=["editor", "cmake"], default="editor")
    parser.add_argument("--work", required=True, help="an empty folder outside the repository")
    parser.add_argument("--frames", type=int, default=60)
    parser.add_argument("--picture", action="store_true", help="also check the drawn Game view; needs a display")
    arguments = parser.parse_args()
    if bool(arguments.build_editor) != bool(arguments.build_config):
        parser.error("--build-editor and --build-config go together")
    if arguments.build_editor and arguments.build_with == "cmake":
        parser.error("--build-with cmake builds against the installed SDK: the build tree's editor has its own")

    prefix = os.path.abspath(arguments.installed_prefix)
    editors = {"installed": (os.path.join(prefix, "bin", "editor" + EXE), os.path.join(prefix, "config", "editor.cfg"))}
    if arguments.build_editor:
        editors["build"] = (os.path.abspath(arguments.build_editor), os.path.abspath(arguments.build_config))
    work = os.path.abspath(arguments.work)
    pristine = os.path.join(work, "pristine")
    shutil.copytree(TEMPLATE, pristine)
    states, projects = {}, {}
    try:
        for name, (editor, config) in editors.items():
            scratch = os.path.join(work, name)
            projects[name] = os.path.join(scratch, "project")
            shutil.copytree(pristine, projects[name])
            print(f"== the {name} editor: {editor}")
            os.makedirs(scratch, exist_ok=True)
            if arguments.build_with == "cmake":
                build_with_cmake(os.path.join(prefix, "lib", "cmake", "snake_sdk"), projects[name])
            else:
                build_in_editor(editor, config, projects[name], scratch)
            if arguments.picture and name == "installed":
                check_picture(editor, config, projects[name], scratch)
            states[name] = play_and_save(editor, config, projects[name], scratch, arguments.frames)
            check_saved_level(projects[name])
            print(f"{name}: {states[name]}")

        if "build" not in editors:
            print("check_two_editors: the installed editor alone passed")
            return 0
        require(states["installed"] == states["build"], f"the worlds differ: {states}")
        files = shared_files(projects["installed"])
        require(files == shared_files(projects["build"]),
                f"the projects have other files: {files} / {shared_files(projects['build'])}")
        _, different, errors = filecmp.cmpfiles(projects["installed"], projects["build"], files, shallow=False)
        require(not different and not errors, f"the saved files differ: {different + errors}")
    except (SmokeFailure, subprocess.SubprocessError) as failure:
        print(f"::error::check_two_editors: {failure}")
        return 1
    print(f"check_two_editors: the same state and the same {len(files)} files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
