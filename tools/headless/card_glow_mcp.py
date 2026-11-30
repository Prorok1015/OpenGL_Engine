#!/usr/bin/env python3
"""Drives one capture of the card glow check (#1473) over MCP: the editor with a window (run it under Xvfb) serves MCP
on stdin/stdout (--mcp-stdio without --headless), so the commands and the Scene view's picture come from one run.

    tools/headless/card_glow_mcp.py --editor <editor> --level levels/glow_cards.desc --out scene.png \
        [--preview "Glow card" [--preview-time 0.333]] --stderr editor.log -- --config Editor/config/editor.cfg

Steps, each with a timeout:
  1. scene_query until the level's node "Glow card" is there (the level loaded);
  2. with --preview NAME: timeline_preview {ref, on: true} on that node (EPIC-83 section 9.1: in Edit only a preview
     writes), with --preview-time also {time}: the preview holds the pose of that moment, so a moving clip still gives a
     still picture; `not_found` (its player is not spawned yet) is asked again, any other error fails;
  3. viewport_capture of the Scene view until two shots a second apart are the same (the clip has loaded and the
     preview wrote, the materials are compiled), never before --min-wait seconds after step 2.
Any MCP error reply fails the run. The editor is killed at the end: without --headless closing stdin does not end it.
The project is tools/headless/card_glow; --editor-args after -- come first, the script adds --project, the level and
--mcp-stdio. Standard library only, plus tools/headless_mcp_smoke.py for the JSON-RPC session.
"""
import argparse
import base64
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from headless_mcp_smoke import PROTOCOL_VERSION, EditorSession, SmokeFailure  # noqa: E402

PROJECT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "card_glow")


class Driver:
    def __init__(self, session):
        self.session = session
        self.next_id = 0

    def request(self, method, params):
        self.next_id += 1
        return self.session.request(self.next_id, method, params)

    def call(self, name, args=None):
        """tools/call: (is_error, structured, content)."""
        result = self.request("tools/call", {"name": name, "arguments": args or {}})
        return bool(result.get("isError")), result.get("structuredContent"), result.get("content") or []


def text_of(content):
    return " ".join(block.get("text", "") for block in content if isinstance(block, dict) and block.get("type") == "text")


def find_node(driver, name, timeout):
    deadline = time.monotonic() + timeout
    last = ""
    while time.monotonic() < deadline:
        error, structured, content = driver.call("scene_query", {"filter": {"name_glob": name}})
        if not error and isinstance(structured, dict):
            for item in structured.get("items", []):
                if item.get("name") == name:
                    print(f"scene_query: '{name}' is {item['ref']}")
                    return item["ref"]
            last = f"no node '{name}' in {structured.get('world')!r}"
        else:
            last = text_of(content)
        time.sleep(0.5)
    raise SmokeFailure(f"the level did not show the node '{name}' within {timeout} s (last: {last})")


def start_preview(driver, ref, timeout, at_time=None):
    deadline = time.monotonic() + timeout
    last = ""
    args = {"ref": ref, "on": True}
    if at_time is not None:
        args["time"] = at_time
    while time.monotonic() < deadline:
        error, structured, content = driver.call("timeline_preview", args)
        if not error:
            print(f"timeline_preview: {structured}")
            return
        last = text_of(content)
        if "not_found" not in last:
            raise SmokeFailure(f"timeline_preview failed: {last}")
        time.sleep(0.5)
    raise SmokeFailure(f"the node has no live timeline player within {timeout} s (last: {last})")


def capture(driver, max_side):
    error, structured, content = driver.call("viewport_capture", {"viewport": "scene", "max_side": max_side})
    if error:
        raise SmokeFailure(f"viewport_capture failed: {text_of(content)}")
    for block in content:
        if isinstance(block, dict) and block.get("type") == "image":
            return block["data"], structured
    raise SmokeFailure(f"viewport_capture answered without an image: {structured}")


def settled_capture(driver, max_side, timeout):
    deadline = time.monotonic() + timeout
    previous, _ = capture(driver, max_side)
    while time.monotonic() < deadline:
        time.sleep(1.0)
        current, info = capture(driver, max_side)
        if current == previous:
            print(f"viewport_capture: the same twice, {info}")
            return base64.b64decode(current)
        previous = current
    raise SmokeFailure(f"the Scene view did not hold still within {timeout} s")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--editor", required=True)
    parser.add_argument("--level", required=True, help="the level of the card_glow project, e.g. levels/glow_cards.desc")
    parser.add_argument("--out", required=True, help="PNG of the Scene view")
    parser.add_argument("--preview", help="name of the node whose timeline player previews")
    parser.add_argument("--preview-time", type=float, help="with --preview: the clip's time in seconds the preview holds")
    parser.add_argument("--node", default="Glow card", help="the node that says the level loaded")
    parser.add_argument("--stderr", help="file for the editor's log")
    parser.add_argument("--max-side", type=int, default=1600)
    parser.add_argument("--min-wait", type=float, default=2.0, help="seconds after the preview before the first shot")
    parser.add_argument("--load-timeout", type=float, default=120.0)
    parser.add_argument("--settle-timeout", type=float, default=60.0)
    parser.add_argument("--request-timeout", type=float, default=90.0)
    parser.add_argument("--overall-timeout", type=float, default=280.0)
    parser.add_argument("editor_args", nargs=argparse.REMAINDER)
    arguments = parser.parse_args()
    if arguments.preview_time is not None and not arguments.preview:
        parser.error("--preview-time goes with --preview")
    editor_args = arguments.editor_args[1:] if arguments.editor_args[:1] == ["--"] else arguments.editor_args

    command = [arguments.editor, *editor_args, "--project", PROJECT, "--set", "editor/startup_level", arguments.level, "--mcp-stdio"]
    print("$ " + " ".join(command))
    session = EditorSession(command, arguments.stderr, arguments.request_timeout, arguments.overall_timeout)
    try:
        driver = Driver(session)
        init = driver.request("initialize", {"protocolVersion": PROTOCOL_VERSION, "capabilities": {},
                                             "clientInfo": {"name": "card_glow_mcp", "version": "1"}})
        print(f"initialize: {init.get('serverInfo')}")
        session.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        names = {tool.get("name") for tool in driver.request("tools/list", {}).get("tools", [])}
        missing = {"scene_query", "timeline_preview", "viewport_capture"} - names
        if missing:
            raise SmokeFailure(f"tools/list lacks {sorted(missing)}")

        ref = find_node(driver, arguments.node, arguments.load_timeout)
        if arguments.preview:
            target = ref if arguments.preview == arguments.node else find_node(driver, arguments.preview, arguments.load_timeout)
            start_preview(driver, target, arguments.load_timeout, arguments.preview_time)
        time.sleep(arguments.min_wait)
        png = settled_capture(driver, arguments.max_side, arguments.settle_timeout)
        os.makedirs(os.path.dirname(os.path.abspath(arguments.out)), exist_ok=True)
        with open(arguments.out, "wb") as out:
            out.write(png)
        print(f"captured the Scene view to {arguments.out} ({len(png)} bytes)")
        return 0
    except SmokeFailure as failure:
        print(f"::error::card glow over MCP: {failure}")
        return 1
    finally:
        session.kill()
        session.close_files()


if __name__ == "__main__":
    sys.exit(main())
