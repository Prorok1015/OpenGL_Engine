"""Models with a skeleton under a plain node, in 0.3.0 and 0.4.0 (#2241). Temporary, never merged."""
import copy, json, os, shutil, sys, time, traceback
HERE = os.path.dirname(os.path.abspath(__file__)); REPO = os.path.dirname(HERE)
sys.path[:0] = [os.path.join(REPO, "tools"), os.path.join(REPO, "tools", "ci")]
from headless_mcp_smoke import PROTOCOL_VERSION, EditorSession, call_tool
from check_two_editors import read_text, wait_until
OUT = os.path.abspath(sys.argv[3]); os.makedirs(OUT, exist_ok=True)

def level_of(project):
    path = os.path.join(project, "res", "levels", "smoke_level.desc"); level = json.load(open(path, encoding="utf-8"))
    children = level["worlds"][0]["children"]; robot = next(c for c in children if c["name"] == "scene"); children.remove(robot)
    def made(name, ident, x):
        node = copy.deepcopy(robot); node.update(name=name, __id=ident); node["transform"] = {"position": [x, 0.0, 0.0]}; return node
    children.append(made("Alone", "00000000000000a1", -10.0))
    children.append({"__id": "00000000000000b0", "name": "Enemies", "children": [made("Left", "00000000000000b1", 10.0), made("Right", "00000000000000b2", 20.0)]})
    json.dump(level, open(path, "w", encoding="utf-8"), indent=4)

def check(version, root):
    project = os.path.join(OUT, "project_" + version); shutil.copytree(os.path.join(root, "projects", "sandbox"), project); level_of(project)
    log = os.path.join(OUT, version + ".log"); ids = iter(range(1, 10**6))
    s = EditorSession([os.path.join(root, "bin", "editor" + (".exe" if os.name == "nt" else "")), "--headless", "--mcp-stdio", "--project", project, "--trust-project", "--set", "editor/startup_level",
        "levels/smoke_level.desc", "app/fixed_frame_dt", "0.0166667", "app/freeze_after_frames", "1", "editor/user_data_path", os.path.join(OUT, "user_" + version)], log, 90, 900)
    def tool(name, args=None):
        bad, data, text = call_tool(s, next(ids), name, args)
        if bad: raise RuntimeError(f"{name}: {text}")
        return data
    try:
        s.request(next(ids), "initialize", {"protocolVersion": PROTOCOL_VERSION, "capabilities": {}, "clientInfo": {"name": "skeletons", "version": "1"}})
        s.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        wait_until("the level did not settle", 240, lambda: "deterministic scene settled" in read_text(log) or None)
        tool("play_start"); tool("app_advance", {"frames": 5}); time.sleep(2)
        def query(**what):
            out, cursor = [], None
            while True:
                page = tool("runtime_query", {"filter": what, "page_size": 100, **({"cursor": cursor} if cursor else {})})
                out += page["items"]; cursor = page.get("next_cursor")
                if not cursor: return out
        def get(entity, *components): return tool("runtime_get", {"entity": entity, "components": list(components)})
        tops = {n: next(i["entity"] for i in query(name_glob=n) if i["name"] == n) for n in ("Alone", "Enemies", "Left", "Right")}
        for c in ("scn.bone_matrices", "scn.skeleton", "scn.animation_controller", "scn.timeline_player"):
            try: print(f"RESULT {version} {c} is on: {[i['name'] for i in query(has_component=[c])][:12]}")
            except RuntimeError as e: print(f"   {e}")
        for n, e in tops.items(): print(f"   {n}: {json.dumps(get(e))[:900]}")
        nodes = {n: [i["entity"] for i in query(has_component=["scn.animated_node"], under=tops[n])] or [i["entity"] for i in query(has_component=["scn.bone"], under=tops[n])] for n in ("Alone", "Left", "Right")}
        def pose(): return {e: json.dumps(get(e, "scn.local_transform")["components"].get("scn.local_transform")) for group in nodes.values() for e in group}
        first = pose(); print("   a pose:", next(iter(first.values()), None))
        tool("app_advance", {"frames": 40}); time.sleep(3); second = pose()
        for name, group in nodes.items(): print(f"RESULT {version} {name}: {sum(first[e] != second[e] for e in group)} of {len(group)} nodes moved in 40 frames")
        tool("play_stop"); print("exit", s.close_and_wait(120))
    finally:
        s.kill(); s.close_files()

for v, r in (("0.3.0", sys.argv[1]), ("0.4.0", sys.argv[2])):
    if r == "-": continue
    try: check(v, os.path.abspath(r))
    except Exception: traceback.print_exc()
