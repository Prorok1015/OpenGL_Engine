"""Three builds of unit_tests with one compiler cache on MSVC (#2226). Temporary, never merged."""
import collections, os, re, subprocess, sys, time
tool, build = sys.argv[1], sys.argv[2]
EXT = (".h", ".hpp", ".inl", ".inc", ".cpp", ".cc", ".c", ".cxx")

def run(*a, check=True, quiet=False):
    print("$", " ".join(a), flush=True)
    r = subprocess.run(a, capture_output=quiet, text=True, errors="replace")
    if check and r.returncode: print((r.stdout or "") + (r.stderr or "")); sys.exit(f"{a[0]} failed: {r.returncode}")
    return r.stdout if quiet else None

def stats(): return run(tool, "--show-stats" if tool == "sccache" else "-svv", quiet=True)

def build_once(name):
    if tool == "sccache":
        run("sccache", "--stop-server", check=False, quiet=True); run("sccache", "--start-server", quiet=True)
    run(tool, "--zero-stats", quiet=True)
    start = time.time(); log = f"trial_{tool}_{name}.log"
    with open(log, "wb") as f:
        p = subprocess.Popen(["cmake", "--build", build, "--target", "unit_tests", "--parallel"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        files_done = 0.0
        for raw in p.stdout:
            f.write(b"%7.1f " % (time.time() - start) + raw)
            if b"Building C" in raw: files_done = time.time() - start
    if p.wait(): print(open(log, errors="replace").read()[-6000:]); sys.exit(f"{name}: the build failed")
    print(f"\n######## {tool} {name}: all {(time.time() - start) / 60:.1f} min, files {files_done / 60:.1f} min\n{stats()}", flush=True)

def fresh_checkout():
    run("cmake", "--build", build, "--target", "clean", quiet=True)
    now = time.time(); n = 0
    for top in ("core", "Editor", "tests", "tools", "projects", "lib3dparty", ".fetchcontent-cache"):
        for d, _, fs in os.walk(top):
            for f in fs:
                if f.endswith(EXT): os.utime(os.path.join(d, f), (now, now)); n += 1
    print(f"new dates on {n} files"); time.sleep(5)

def includers():
    out = run("ninja", "-C", build, "-t", "deps", quiet=True); users = collections.defaultdict(set); obj = None
    for line in out.splitlines():
        if line and not line[0].isspace(): obj = line.split(":")[0]
        elif line.strip(): users[os.path.normcase(os.path.abspath(os.path.join(build, line.strip())))].add(obj)
    return users

build_once("1-empty")
users = includers()
fresh_checkout()
build_once("2-again")
root = os.path.normcase(os.path.abspath("core"))
pick = sorted((len(o), h) for h, o in users.items() if h.startswith(root) and h.endswith(".h") and "include" in h and 25 <= len(o) <= 45)
count, header = pick[len(pick) // 2]
text = open(header, "rb").read()
assert b"#pragma once" in text
fresh_checkout()
open(header, "wb").write(text.replace(b"#pragma once", b"#pragma once\ninline constexpr int snk_cache_trial = 1;", 1))
print(f"\nchanged {header}: {count} files include it")
build_once(f"3-header-of-{count}")
