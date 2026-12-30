"""Upgrade rehearsal 0.3.0 -> 0.4.0 on Windows (#1906). Temporary, never merged. Every step is recorded; none stops the rest."""
import hashlib, json, os, re, shutil, subprocess, sys, time, traceback
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path[:0] = [os.path.join(REPO, "tools"), os.path.join(REPO, "tools", "ci")]
from headless_mcp_smoke import PROTOCOL_VERSION, EditorSession, SmokeFailure, call_tool
import check_two_editors as two

OLD, NEW, WORK, OUT = (os.path.abspath(p) for p in sys.argv[1:5])
ROOTS = {"0.3.0": OLD, "0.4.0": NEW}
os.makedirs(WORK, exist_ok=True); os.makedirs(OUT, exist_ok=True)
rows = []
KEEP = ("SYSTEMROOT SYSTEMDRIVE WINDIR COMSPEC PATHEXT TEMP TMP USERNAME USERPROFILE APPDATA LOCALAPPDATA PROGRAMDATA "
        "ALLUSERSPROFILE PUBLIC PROGRAMFILES PROGRAMFILES(X86) PROGRAMW6432 COMMONPROGRAMFILES COMMONPROGRAMFILES(X86) "
        "COMMONPROGRAMW6432 NUMBER_OF_PROCESSORS PROCESSOR_ARCHITECTURE OS").split()
# A person's double click: no developer shell, the editor finds the compiler, CMake and its own SDK itself.
person = {k: v for k, v in os.environ.items() if k.upper() in KEEP}
person["PATH"] = r"C:\Windows\System32;C:\Windows;C:\Windows\System32\Wbem;C:\Windows\System32\WindowsPowerShell\v1.0"
git_env = dict(os.environ)
os.environ.clear(); os.environ.update(person)


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f: return f.read()

def note(name, ok, text=""):
    rows.append((name, ok, text)); print(f"[{'ok' if ok else 'FAIL' if ok is False else 'info'}] {name}: {text}", flush=True)

def step(name, fn):
    print(f"\n===== {name}", flush=True)
    try:
        out = fn(); note(name, True, out or ""); return True
    except Exception as e:
        note(name, False, f"{type(e).__name__}: {e}"[:1500])
        if not isinstance(e, SmokeFailure): traceback.print_exc()
        return False

def need(c, m):
    if not c: raise SmokeFailure(m)

def exe(v): return os.path.join(ROOTS[v], "bin", "editor.exe")

def run(v, label, *args, timeout=1800):
    log = os.path.join(OUT, f"{label}.log")
    with open(log, "wb") as e, open(log + ".out", "wb") as o:
        rc = subprocess.run([exe(v), "--headless", *args], cwd=WORK, stdout=o, stderr=e, timeout=timeout).returncode
    return rc, read(log) + read(log + ".out")

def errors(text): return [l for l in text.splitlines() if "[error]" in l or "[critical]" in l]

def git(p, *a):
    r = subprocess.run([GIT, "-c", "core.autocrlf=false", "-c", "core.safecrlf=false", "-c", "user.name=r", "-c", "user.email=r@r", *a], cwd=p, env=git_env, capture_output=True, text=True, encoding="utf-8", errors="replace")
    need(r.returncode == 0, f"git {a}: {r.stderr}"); return r.stdout

def commit(p, m): git(p, "add", "-A"); git(p, "commit", "-q", "--allow-empty", "-m", m)
def changed(p): return git(p, "status", "--porcelain").strip()

class Live:
    """An editor that stays open, driven over MCP."""
    def __init__(self, v, project, label, *more):
        self.log = os.path.join(OUT, f"{label}.log"); self.ids = iter(range(1, 10**6))
        answers = os.path.join(WORK, "answers.json")
        # An agent sees Build Game only when a person's own policy lets it ask.
        policy = os.path.join(SETTINGS, "Editor", "settings", "agent_policy.json"); os.makedirs(os.path.dirname(policy), exist_ok=True)
        if not os.path.isfile(policy):
            with open(policy, "w") as f: json.dump({"version": 1, "commands": {"build.game_module": "ask"}}, f)
        with open(answers, "w") as f: json.dump({"commands": {"build.game_module": "allow", "file.import_model": "allow"}}, f)
        self.s = EditorSession([exe(v), "--headless", "--mcp-stdio", "--project", project, "--trust-project", "--agent-policy", answers, *more], self.log, 180, 2400)
        self.s.request(next(self.ids), "initialize", {"protocolVersion": PROTOCOL_VERSION, "capabilities": {}, "clientInfo": {"name": "rehearsal", "version": "1"}})
        self.s.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
    def tool(self, name, args=None, busy=180):
        end = time.monotonic() + busy
        while True:
            bad, data, text = call_tool(self.s, next(self.ids), name, args)
            if not bad: return data
            if not text.startswith("busy") or time.monotonic() > end: raise SmokeFailure(f"{name}: {text}")
            time.sleep(1)
    def job(self, started, seconds=1500):
        end = time.monotonic() + seconds
        while True:
            j = self.tool("job_get", {"id": started["job"]})
            if j.get("status") != "running": return j
            need(time.monotonic() < end, "the job did not end"); time.sleep(1)
    def build(self): return self.job(self.tool("build_game_module", {}))
    def close(self):
        try: return self.s.close_and_wait(120)
        finally: self.s.kill(); self.s.close_files()

COPIES = os.path.join(os.environ["LOCALAPPDATA"], "snk", "decoder", "snk_model_decoder")
SETTINGS = os.path.join(os.environ["APPDATA"], "Snake")
def copies(): return sorted(n[:8] for n in os.listdir(COPIES) if os.path.isdir(os.path.join(COPIES, n))) if os.path.isdir(COPIES) else []
def tree(root):
    out = {}
    for d, _, fs in os.walk(root):
        for f in fs:
            p = os.path.join(d, f)
            with open(p, "rb") as h: out[os.path.relpath(p, root)] = hashlib.sha256(h.read()).hexdigest()[:12]
    return out

def cache_sdk(project, preset="debuggame"):
    text = read(os.path.join(project, "build", preset, "CMakeCache.txt"))
    return re.search(r"^snake_sdk_DIR:\w+=(.*)$", text, re.M)[1]

def built_by(v, project, label, from_scratch):
    def go():
        live = Live(v, project, label, "--allow-engine-version-mismatch")
        try: result = live.build()
        finally: live.close()
        text = read(live.log)
        need("game module built:" in text, f"not built: {json.dumps(result)[:900]}")
        need(ROOTS[v].replace("\\", "/").lower() in cache_sdk(project).replace("\\", "/").lower(), f"the cache names {cache_sdk(project)}")
        notice = [l.split("] ")[-1] for l in text.splitlines() if "configuring from scratch" in l]
        need(bool(notice) == from_scratch, f"configuring from scratch: expected {from_scratch}, said {notice}")
        return f"SDK {cache_sdk(project)}; {notice[:1]}"
    return go

def opens(v, project, label, levels, *more):
    def go():
        for level in levels:
            rc, text = run(v, f"{label}-{level}", "--project", project, "--trust-project", "--set", "editor/startup_level", f"levels/{level}.desc",
                "editor/exit_after_level_loaded", "true", "app/exit_after_frames", "20000", "app/headless_target_fps", "1000", *more, timeout=300)
            need(rc == 0 and f"level loaded: " in text, f"{level}: code {rc}")
            need(not errors(text), f"{level}: {errors(text)[:4]}")
        return f"{len(levels)} levels, no errors"
    return go

def migrate(v, project, label, codes, *more):
    rc, text = run(v, label, "--project", project, "--trust-project", "--migrate", *more)
    need(rc in codes, f"code {rc}, expected {codes}: {text[-1500:]}"); return rc, text

def package(v, project, label, name):
    def go():
        rc, text = run(v, label, "--project", project, "--trust-project", "--package")
        need(rc == 0, f"code {rc}: {text[-1500:]}")
        clean = os.path.join(WORK, "clean", label); shutil.copytree(os.path.join(project, "build", "package", name), clean)
        log = os.path.join(OUT, label + "-game.log")
        with open(log, "wb") as h:
            rc = subprocess.run([os.path.join(clean, name + ".exe"), "--headless", "--set", "game/exit_after_level_loaded", "true", "resource/user_path", os.path.join(WORK, "clean", label + "_user")], cwd=clean, stderr=h, stdout=h, timeout=180).returncode
        need(rc == 0 and not errors(read(log)), f"the game: code {rc}, {errors(read(log))[:3]}"); return "packaged and ran"
    return go

# ---------------------------------------------------------------- two versions side by side
def side_by_side():
    base = {}
    for v in ROOTS:
        base[v] = os.path.join(WORK, "side", v); shutil.copytree(os.path.join(ROOTS[v], "projects", "sandbox"), base[v])
    gltf = read(os.path.join(HERE, "walker.gltf"))
    step("side: 0.3.0 alone opens its sandbox", opens("0.3.0", base["0.3.0"], "side-old", ["smoke_level"]))
    first = tree(SETTINGS); note("side: settings after 0.3.0", None, json.dumps(first)); note("side: decoder copies after 0.3.0", None, str(copies()))
    step("side: 0.4.0 alone opens its sandbox", opens("0.4.0", base["0.4.0"], "side-new", ["smoke_level"]))
    second = tree(SETTINGS); note("side: settings after 0.4.0", None, json.dumps({k: v for k, v in second.items() if first.get(k) != v})); note("side: decoder copies after 0.4.0", None, str(copies()))
    step("side: 0.3.0 again, after 0.4.0", opens("0.3.0", base["0.3.0"], "side-old-again", ["smoke_level"]))
    live = {}
    def both():
        for v in ROOTS: live[v] = Live(v, base[v], f"side-live-{v}")
        return "both editors are open"
    if not step("side: both open at once", both): return
    for turn in range(3):
        for v in ROOTS:
            def imported():
                source = os.path.join(WORK, f"walker_{v}_{turn}.gltf")
                with open(source, "w") as f: f.write(gltf + " " * (turn * 2 + (v == "0.4.0")))
                j = live[v].job(live[v].tool("file_import_model", {"path": source, "name": f"walker{turn}", "folder": f"tests/{turn}"}), 300)
                need(j.get("status") == "done" and os.path.isfile(os.path.join(base[v], "res", "tests", str(turn), f"walker{turn}.prefab.desc")), json.dumps(j)[:900])
                return f"copies now {copies()}"
            step(f"side: import {turn + 1} in {v} while both are open", imported)
    for v in live:
        step(f"side: {v} closes", lambda: need(live[v].close() == 0, "exit code") or "code 0")
        lines = [l for l in read(live[v].log).splitlines() if re.search(r"\[(warning|error|critical)\]", l) and "GPU timer" not in l]
        note(f"side: warnings of {v}", None, "\n".join(lines[:12]))
        text = read(live[v].log)
        note(f"side: {v} runs its own files", ROOTS[v].replace("\\", "/").lower() in text.replace("\\", "/").lower(), "; ".join(re.findall(r"config: .*", text)[:1]))

# ---------------------------------------------------------------- one project, 0.3.0 -> 0.4.0 -> back
def upgrade(kind, source, levels, name, has_shipping):
    p = os.path.join(WORK, "up", kind); shutil.copytree(source, p); T = f"{kind}: "
    git(p, "init", "-q"); commit(p, "from the 0.3.0 package")
    if not step(T + "0.3.0 builds the game", built_by("0.3.0", p, f"{kind}-1-build-old", False)): return
    if kind == "template":
        step(T + "0.3.0 gives ids and its version, as New Project does", lambda: f"code {migrate('0.3.0', p, f'{kind}-1-stamp', (0,))[0]}")
        step(T + "0.3.0 plays, edits and saves", play("0.3.0", p, kind + "-play-old", 90.0, 45.0))
        note(T + "version", None, json.loads(read(os.path.join(p, "project.snkproj")))["engine_version"])
    step(T + "0.3.0 opens the levels", opens("0.3.0", p, f"{kind}-1-open-old", levels))
    if has_shipping: step(T + "0.3.0 packages the game", package("0.3.0", p, f"{kind}-1-package-old", name))
    commit(p, "the project of 0.3.0")
    def refused():
        rc, text = migrate("0.4.0", p, f"{kind}-2-old-module", (2,), "--dry-run"); need(not changed(p), changed(p))
        return next((l for l in text.splitlines() if re.search("module|modul", l) and re.search("API|SDK|build|key", l)), text[-500:])
    step(T + "0.4.0 refuses the module of 0.3.0", refused)
    step(T + "0.4.0 builds over the build folder of 0.3.0", built_by("0.4.0", p, f"{kind}-3-build-new", True))
    need(not changed(p), f"the build changed files of the project: {changed(p)}")
    def dry():
        rc, text = migrate("0.4.0", p, f"{kind}-4-dry", (0, 1), "--dry-run"); need(not changed(p), changed(p)); return f"code {rc}"
    step(T + "dry run writes nothing", dry)
    def apply():
        rc, _ = migrate("0.4.0", p, f"{kind}-5-migrate", (0,)); return f"code {rc}\n{git(p, 'diff', '--stat')}"
    if not step(T + "migrate", apply): return
    with open(os.path.join(OUT, f"{kind}.diff"), "w", encoding="utf-8") as f: f.write(git(p, "diff"))
    ids = sorted(os.listdir(os.path.join(p, ".snk", "migrations")))
    note(T + "version now", None, json.loads(read(os.path.join(p, "project.snkproj")))["engine_version"] + f", migrations {ids}")
    after = git(p, "diff")
    def again():
        rc, _ = migrate("0.4.0", p, f"{kind}-6-again", (0,)); need(git(p, "diff") == after, "the second run changed files"); return f"code {rc}"
    step(T + "a second migration changes nothing", again)
    step(T + "0.4.0 opens the levels", opens("0.4.0", p, f"{kind}-7-open-new", levels))
    # Play, saving and packaging in a copy: the rollback wants the files as the migration left them.
    q = os.path.join(WORK, "used", kind); shutil.copytree(p, q)
    step(T + "0.4.0 builds a copy made with its build folder", built_by("0.4.0", q, f"{kind}-8-build-copy", True))
    if kind == "template":
        step(T + "0.4.0 plays, edits and saves", play("0.4.0", q, kind + "-play-new", 45.0, 30.0))
    step(T + "0.4.0 packages the game", package("0.4.0", q, f"{kind}-9-package-new", name))
    def back():
        run_ids = [i for i in sorted(os.listdir(os.path.join(p, ".snk", "migrations"))) if os.path.isfile(os.path.join(p, ".snk", "migrations", i, "report.json")) and i.endswith("0.4.0")]
        rc, text = run("0.4.0", f"{kind}-10-rollback", "--project", p, "--trust-project", "--migrate-rollback", run_ids[-1])
        need(rc == 0, f"code {rc}: {text[-1200:]}"); need(not changed(p), changed(p)); return f"{run_ids[-1]}: byte for byte the project of 0.3.0"
    step(T + "rollback", back)
    step(T + "0.3.0 builds over the build folder of 0.4.0", built_by("0.3.0", p, f"{kind}-11-build-old", True))
    step(T + "0.3.0 opens the levels again", opens("0.3.0", p, f"{kind}-12-open-old", levels))
    def quiet():
        rc, _ = migrate("0.3.0", p, f"{kind}-13-old-dry", (0,), "--dry-run"); need(not changed(p), changed(p)); return f"code {rc}, no file changed"
    step(T + "0.3.0 has nothing to migrate", quiet)
    if kind == "template":
        step(T + "0.3.0 plays again", play("0.3.0", p, kind + "-play-back", 45.0, 30.0))

def play(v, project, label, speed, edited):
    def go():
        two.SPIN_SPEED, two.EDITED_SPEED = speed, edited
        state = two.play_and_save(exe(v), os.path.join(ROOTS[v], "config", "editor.cfg"), project, scratch(label), 60)
        two.check_saved_level(project); return str(state)
    return go

def scratch(n): d = os.path.join(OUT, n); os.makedirs(d, exist_ok=True); return d

GIT = shutil.which("git", path=git_env["PATH"])
for v, root in ROOTS.items():
    note(f"{v}: SDK version", None, re.search(r'PACKAGE_VERSION "([^"]+)"', read(os.path.join(root, "lib", "cmake", "snake_sdk", "snake_sdkConfigVersion.cmake")))[1])
for fn in (side_by_side,
           lambda: upgrade("template", os.path.join(OLD, "data", "templates", "projects", "empty"), ["main"], "Empty Project", True),
           lambda: upgrade("sandbox", os.path.join(OLD, "projects", "sandbox"),
               sorted(f[:-5] for f in os.listdir(os.path.join(OLD, "projects", "sandbox", "res", "levels")) if f.endswith(".desc") and not f.startswith("bench_")), "Sandbox", False)):
    try: fn()
    except Exception as e: traceback.print_exc(); note("section", False, str(e)[:1500])
with open(os.path.join(OUT, "report.md"), "w", encoding="utf-8") as f:
    for n, ok, t in rows: f.write(f"- **{'OK' if ok else 'FAIL' if ok is False else 'info'}** {n}: {t}\n")
print("\n\n######## SUMMARY")
for n, ok, t in rows: print(f"{'OK  ' if ok else 'FAIL' if ok is False else 'info'} {n}: {t}")
sys.exit(any(ok is False for _, ok, _ in rows))
