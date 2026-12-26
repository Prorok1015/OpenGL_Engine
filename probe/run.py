import glob, os, shutil, subprocess, sys
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
PAGES = {"1252": None, "1251": "ru-RU", "utf8": "UTF-8"}
os.makedirs("logs", exist_ok=True)


def with_page(exe, page):
    out = f"{exe[:-4]}_{page}.exe"
    shutil.copy2(exe, out)
    value = PAGES[page]
    if value is None:
        return out
    text = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">'
            '<application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings><activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">'
            f'{value}</activeCodePage></windowsSettings></application></assembly>\n')
    with open("page.manifest", "w", encoding="utf-8") as f:
        f.write(text)
    merged = subprocess.run(["mt", "-nologo", "-manifest", "page.manifest", f"-inputresource:{out};#1", f"-outputresource:{out};#1"])
    if merged.returncode:
        print("no manifest to merge with, writing one")
        subprocess.run(["mt", "-nologo", "-manifest", "page.manifest", f"-outputresource:{out};#1"], check=True)
    return out


def run(label, command, cwd=None, timeout=240):
    log = os.path.abspath(f"logs/{label}.log")
    with open(log, "wb") as f:
        try:
            code = subprocess.run(command, cwd=cwd, stdout=f, stderr=subprocess.STDOUT, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            code = "TIMEOUT"
    lines = open(log, encoding="utf-8", errors="backslashreplace").read().splitlines()
    print(f"==== {label}: exit {code if isinstance(code, str) else hex(code & 0xffffffff)}")
    marked = [l for l in lines if "[error]" in l or "[critical]" in l or "level loaded" in l or "opened project" in l or "xception" in l]
    for l in marked[-14:] or lines[-8:]:
        print("   ", l[:400])
    sys.stdout.flush()
    return code


def std():
    for page in PAGES:
        exe = with_page(os.path.abspath("std_path.exe"), page)
        print(subprocess.run([exe], capture_output=True).stdout.decode("utf-8", "replace"))


def root():
    return os.path.abspath(glob.glob("main/Snake/*")[0])


def add_level(project, name):
    levels = os.path.join(project, "res", "levels")
    shutil.copy2(os.path.join(levels, "smoke_level.desc"), os.path.join(levels, name))


def editor():
    base = root()
    drive = "D:\\" if os.path.isdir("D:\\") else "C:\\"
    places = {"ascii": os.path.join(drive, "probe_games", "proj"), "igry": os.path.join(drive, "Игры", "proj"),
              "arena": os.path.join(drive, "Арена", "proj")}
    for place in places.values():
        shutil.copytree(os.path.join(base, "projects", "sandbox"), place)
    for name in ("Игра.desc", "Арена.desc"):
        add_level(places["ascii"], name)
    installed = os.path.join(drive, "Игры", "Snake")
    for page in PAGES:
        exe = with_page(os.path.join(base, "bin", "editor.exe"), page)
        cases = {"control": (places["ascii"], "smoke_level.desc"), "level_Igra": (places["ascii"], "Игра.desc"),
                 "level_Arena": (places["ascii"], "Арена.desc"), "project_Igry": (places["igry"], "smoke_level.desc"),
                 "project_Arena": (places["arena"], "smoke_level.desc")}
        for label, (project, level) in cases.items():
            run(f"editor_{page}_{label}", editor_command(exe, base, project, level), base)
        run(f"editor_{page}_project_Igry_relative", editor_command(exe, base, ".", "smoke_level.desc"), places["igry"])
    shutil.copytree(base, installed)
    for page in PAGES:
        run(f"editor_{page}_installed_in_Igry", editor_command(os.path.join(installed, "bin", f"editor_{page}.exe"), installed, places["ascii"], "smoke_level.desc"), installed)


def editor_command(exe, base, project, level):
    return [exe, "--config", os.path.join(base, "config", "editor.cfg"), "--headless", "--project", project, "--set", "editor/startup_level", f"levels/{level}",
            "editor/exit_after_level_loaded", "true", "app/exit_after_frames", "20000", "app/headless_target_fps", "1000"]


def game():
    base = root()
    project = os.path.abspath("game_project")
    shutil.copytree("Editor/data/templates/projects/empty", project)
    os.environ["SNAKE_SDK_DIR"] = os.path.join(base, "lib", "cmake", "snake_sdk")
    code = os.path.join(project, "code")
    subprocess.run(["cmake", "--preset", "debuggame"], cwd=code, check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["cmake", "--build", "--preset", "debuggame"], cwd=code, check=True, stdout=subprocess.DEVNULL)
    editor_exe = os.path.join(base, "bin", "editor.exe")
    common = [editor_exe, "--config", os.path.join(base, "config", "editor.cfg"), "--headless", "--project", project, "--trust-project"]
    run("game_migrate", common + ["--migrate"], base, 600)
    if run("game_package", common + ["--package"], base, 2400) != 0:
        sys.exit(1)
    made = os.path.join(project, "build", "package", "Empty Project")
    drive = "D:\\" if os.path.isdir("D:\\") else "C:\\"
    for page in PAGES:
        with_page(os.path.join(made, "Empty Project.exe"), page)
    for label, place in {"ascii": "probe_game", "Igry": "Игры_игра"}.items():
        there = os.path.join(drive, place)
        shutil.copytree(made, there)
        for page in PAGES:
            exe = os.path.join(there, f"Empty Project_{page}.exe")
            shutil.copy2(os.path.join(there, "Empty Project.pak"), os.path.join(there, f"Empty Project_{page}.pak"))
            run(f"game_{page}_{label}", [exe, "--headless", "--set", "game/exit_after_level_loaded", "true",
                "resource/user_path", os.path.abspath("user")], there)
            run(f"game_{page}_{label}_user", [exe, "--headless", "--set", "game/exit_after_level_loaded", "true",
                "resource/user_path", os.path.join(there, "Игрок")], there)


{"std": std, "editor": editor, "game": game}[sys.argv[1]]()
