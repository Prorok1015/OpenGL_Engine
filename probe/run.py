import glob, json, os, shutil, subprocess, sys, time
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


def patch_in_place(base, page):
    for name in ("editor", "snk_model_decoder"):
        exe = os.path.join(base, "bin", name + ".exe")
        original = os.path.join(base, "bin", name + ".original")
        if not os.path.exists(original):
            shutil.copy2(exe, original)
        shutil.copy2(original, exe)
        shutil.copy2(with_page(exe, page), exe)
        os.remove(os.path.join(base, "bin", f"{name}_{page}.exe"))


def talk(label, base, project, calls):
    sys.path.insert(0, "tools")
    import headless_mcp_smoke as mcp
    policy = os.path.abspath("policy.json")
    with open(policy, "w", encoding="utf-8") as f:
        json.dump({"commands": {n: "allow" for n in ("file.open", "file.save", "file.save_as", "file.import_image", "asset.rename")}}, f)
    log = os.path.abspath(f"logs/{label}.log")
    print(f"==== {label}")
    session = mcp.EditorSession([os.path.join(base, "bin", "editor.exe"), "--config", os.path.join(base, "config", "editor.cfg"), "--headless", "--mcp-stdio",
        "--project", project, "--agent-policy", policy, "--set", "editor/startup_level", "levels/smoke_level.desc"], log, 60, 300)
    number = 1
    try:
        session.request(number, "initialize", {"protocolVersion": mcp.PROTOCOL_VERSION, "capabilities": {}, "clientInfo": {"name": "probe", "version": "1"}})
        session.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        time.sleep(8)
        for name, args in calls:
            for attempt in range(20):
                number += 1
                answer = session.request(number, "tools/call", {"name": name, "arguments": args})
                text = json.dumps(answer.get("structuredContent", answer.get("content")), ensure_ascii=False)
                if not (answer.get("isError") and "busy" in text):
                    break
                time.sleep(1)
            print(f"    {name} {json.dumps(args, ensure_ascii=False)}: {'ERROR ' if answer.get('isError') else ''}{text[:400]}")
            time.sleep(3)
        print("    exit", session.close_and_wait(60))
    except Exception as error:
        time.sleep(2)
        print("    FAILED", error, "exit", session.process.poll())
    session.kill()
    for l in open(log, encoding="utf-8", errors="backslashreplace").read().splitlines():
        if "[error]" in l or "[critical]" in l or "level loaded" in l:
            print("   ", l[:400])
    sys.stdout.flush()


def editor():
    base = root()
    drive = "D:\\" if os.path.isdir("D:\\") else "C:\\"
    for page in ("1251", "utf8"):
        patch_in_place(base, page)
        exe = os.path.join(base, "bin", "editor.exe")
        ascii_project = os.path.join(drive, f"probe_{page}", "proj")
        russian_project = os.path.join(drive, f"Игры_{page}", "proj")
        for place in (ascii_project, russian_project):
            shutil.copytree(os.path.join(base, "projects", "sandbox"), place)
            for name in ("Игра.desc", "Арена.desc"):
                add_level(place, name)
        picture = os.path.join(drive, f"Игры_{page}", "Картинка.png")
        shutil.copy2(os.path.join(base, "projects", "sandbox", "res", "ui", "textures", "art_00.png"), picture)
        run(f"editor_{page}_control", editor_command(exe, base, ascii_project, "smoke_level.desc"), base)
        run(f"editor_{page}_project_Igry", editor_command(exe, base, russian_project, "smoke_level.desc"), base)
        calls = [("file_open", {"path": "levels/Игра.desc"}), ("file_save", {}), ("file_save_as", {"path": "levels/Проба.desc"}),
                 ("file_open", {"path": "levels/Арена.desc"}), ("file_open", {"path": "levels/Проба.desc"}),
                 ("file_import_image", {"path": picture}), ("job_get", {"job": 1}), ("problems_list", {})]
        talk(f"mcp_{page}_ascii_project", base, ascii_project, calls)
        talk(f"mcp_{page}_project_Igry", base, russian_project, calls)
        manifest = os.path.join(ascii_project, "project.snkproj")
        with open(manifest, encoding="utf-8") as f:
            data = json.load(f)
        data["start_scene"] = "res://levels/Игра.desc"
        with open(manifest, "w", encoding="utf-8") as f:
            json.dump(data, f, ensure_ascii=False, indent=4)
        run(f"editor_{page}_start_scene_Igra", [exe, "--config", os.path.join(base, "config", "editor.cfg"), "--headless", "--project", ascii_project,
            "--set", "editor/exit_after_level_loaded", "true", "app/exit_after_frames", "20000", "app/headless_target_fps", "1000"], base)
    for name in ("editor", "snk_model_decoder"):
        shutil.copy2(os.path.join(base, "bin", name + ".original"), os.path.join(base, "bin", name + ".exe"))


def editor_command(exe, base, project, level):
    return [exe, "--config", os.path.join(base, "config", "editor.cfg"), "--headless", "--project", project, "--set", "editor/startup_level", f"levels/{level}",
            "editor/exit_after_level_loaded", "true", "app/exit_after_frames", "20000", "app/headless_target_fps", "1000"]


def utf8():
    base = root()
    for name in ("editor", "snk_model_decoder"):
        exe = os.path.join(base, "bin", name + ".exe")
        shutil.copy2(with_page(exe, "utf8"), exe)
    subprocess.run(["icacls", base, "/grant", "*S-1-15-2-1:(OI)(CI)RX", "/T", "/Q"], check=True)
    project = os.path.abspath("game_project")
    shutil.copytree("Editor/data/templates/projects/empty", project)
    manifest = os.path.join(project, "project.snkproj")
    subprocess.run([sys.executable, "probe/icon.py", manifest], check=True)
    os.environ["SNAKE_SDK_DIR"] = os.path.join(base, "lib", "cmake", "snake_sdk")
    code = os.path.join(project, "code")
    # The released SDK's host function has no manifest of its own: the one of the fix, so the packager's stamping is tried on it.
    shutil.copy2("probe/SnkGameHost.cmake", os.path.join(base, "lib", "cmake", "snake_sdk", "SnkGameHost.cmake"))
    subprocess.run(["cmake", "--preset", "debuggame"], cwd=code, check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["cmake", "--build", "--preset", "debuggame"], cwd=code, check=True, stdout=subprocess.DEVNULL)
    tail = [os.path.join(base, "bin", "editor.exe"), "--config", "config/editor.cfg", "--headless", "--project", project, "--trust-project"]
    run("migrate", tail + ["--migrate"], base, 600)
    if run("package", tail + ["--package"], base, 2400) != 0:
        sys.exit(1)
    with open("base.txt", "w", encoding="utf-8") as f:
        f.write(base.replace("\\", "/"))


def person():
    base = root()
    for name in ("editor", "snk_model_decoder"):
        exe = os.path.join(base, "bin", name + ".exe")
        shutil.copy2(with_page(exe, "utf8"), exe)
    shutil.copy2("probe/SnkGameHost.cmake", os.path.join(base, "lib", "cmake", "snake_sdk", "SnkGameHost.cmake"))
    # Nobody may write into the editor's folder, as in Program Files.
    subprocess.run(["icacls", base, "/deny", "*S-1-1-0:(OI)(CI)(WD,AD,WEA,WA,DE,DC)", "/T", "/Q"], check=True)
    developer = dict(os.environ)
    developer["SNAKE_SDK_DIR"] = os.path.join(base, "lib", "cmake", "snake_sdk")
    cmake = shutil.which("cmake")
    keep = ("SYSTEMROOT", "SYSTEMDRIVE", "WINDIR", "COMSPEC", "PATHEXT", "TEMP", "TMP", "USERNAME", "USERPROFILE", "PROGRAMDATA", "PROGRAMFILES",
            "PROGRAMFILES(X86)", "PROGRAMW6432", "COMMONPROGRAMFILES", "NUMBER_OF_PROCESSORS", "PROCESSOR_ARCHITECTURE", "OS")
    env = {k: v for k, v in os.environ.items() if k.upper() in keep}
    env["PATH"] = r"C:\Windows\System32;C:\Windows;C:\Windows\System32\Wbem"
    user = r"C:\Пользователи\Иван"
    env["APPDATA"] = user + r"\Roaming"
    env["LOCALAPPDATA"] = user + r"\Local"
    os.environ.clear()
    os.environ.update(env)
    for label, project in {"latin": r"C:\games\empty", "cyrillic": r"C:\Мои игры\Новая игра"}.items():
        shutil.copytree("Editor/data/templates/projects/empty", project)
        manifest = os.path.join(project, "project.snkproj")
        with open(manifest, encoding="utf-8") as f:
            data = json.load(f)
        data["package"] = {"version": "1.2.3"}
        with open(manifest, "w", encoding="utf-8") as f:
            json.dump(data, f, indent=4)
        # Build Game has no console form: the module comes from a developer shell, the migration reads its types.
        for step in (["--preset", "debuggame"], ["--build", "--preset", "debuggame"]):
            built = subprocess.run([cmake] + step, cwd=os.path.join(project, "code"), env=developer, capture_output=True)
            if built.returncode:
                print(f"==== {label}: cmake {step} failed", built.stdout.decode("utf-8", "replace")[-3000:], built.stderr.decode("utf-8", "replace")[-2000:])
        # Relative --config: the released editor needs it for Package (#2030).
        tail = [os.path.join(base, "bin", "editor.exe"), "--config", "config/editor.cfg", "--headless", "--project", project, "--trust-project"]
        run(f"person_{label}_migrate", tail + ["--migrate"], base, 900)
        run(f"person_{label}_package", tail + ["--package"], base, 2400)
        print(open(f"logs/person_{label}_package.log", encoding="utf-8", errors="backslashreplace").read()[-3500:])
        game = os.path.join(project, "build", "package", "Empty Project", "Empty Project.exe")
        if os.path.exists(game):
            run(f"person_{label}_game", [game, "--headless", "--set", "game/exit_after_level_loaded", "true"], "C:\\")


if __name__ == "__main__":
    {"person": person, "std": std, "editor": editor, "utf8": utf8}[sys.argv[1]]()
