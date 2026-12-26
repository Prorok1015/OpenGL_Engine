"""What the 0.3.0 candidate wrote on a Russian Windows, read by the editor with the fix; Russian text in the console and the log (#2023)."""
import ctypes, glob, os, shutil, subprocess, sys, time
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
sys.path.insert(0, "probe")
sys.path.insert(0, "tools")

if sys.argv[1:2] == ["console"]:
    k = ctypes.windll.kernel32
    k.GetStdHandle.restype = ctypes.c_void_p
    out = ctypes.c_void_p(k.GetStdHandle(-11))
    k.SetConsoleOutputCP(866)
    k.SetConsoleScreenBufferSize(out, ctypes.c_ulong(200 | (2000 << 16)))
    code = subprocess.call(sys.argv[3:])
    text = ctypes.create_unicode_buffer(200 * 2000 + 1)
    got = ctypes.c_ulong()
    k.ReadConsoleOutputCharacterW(out, text, 200 * 2000, ctypes.c_ulong(0), ctypes.byref(got))
    with open(sys.argv[2], "w", encoding="utf-8") as f:
        f.write(f"exit {code}\n" + "\n".join(text[i:i + 200].rstrip() for i in range(0, got.value, 200)))
    sys.exit(0)

import owner, run as old_probe

failed = []


def verdict(label, good, note=""):
    print(f"{'PASS' if good else 'FAIL'}  {label}  {note}", flush=True)
    if not good:
        failed.append(label)


def files_of(*roots):
    found = {}
    for top in roots:
        for path in glob.glob(top + r"\**\*", recursive=True) + glob.glob(top + r"\**\.*\**\*", recursive=True):
            if os.path.isfile(path):
                found[path] = os.path.getmtime(path)
    return found


def use(exe, label, project, files, first):
    editor = owner.Editor(label, exe, project, files)
    good = True
    if first:
        for name, args in (("file_import_image", {"path": files + r"\Картинка.png", "folder": "materials"}), ("file_import_model", {"path": files + r"\Башня.glb"})):
            ok, _ = editor.job(name, args)
            good &= ok
    else:
        for name in ("Игра.desc", "Проба.desc"):
            ok, _, _ = editor.call("file_open", {"path": f"levels/{name}"})
            good &= ok and editor.loaded(name)
            time.sleep(1)
    if first:
        for name in ("Игра.desc", "Проба.desc"):
            good &= editor.call("file_save_as", {"path": f"levels/{name}"})[0]
            time.sleep(1)
    editor.call("problems_list", {})
    good &= editor.close() == 0
    log = owner.read(editor.log)
    for line in [l for l in log.splitlines() if "[error]" in l or "[critical]" in l or "[warning]" in l][:20]:
        print("     ", line[:300])
    return good, log


def main():
    here = os.getcwd()
    probe = os.path.abspath(__file__)
    editors = {}
    for name in ("old", "new"):
        subprocess.run(["7z", "x", "-y", f"-o{name}", glob.glob(f"dist_{name}/Snake-*-windows-x64.zip")[0]], check=True, stdout=subprocess.DEVNULL)
        editors[name] = os.path.abspath(glob.glob(f"{name}/Snake/*")[0])
    old_probe.patch_in_place(editors["old"], "1251")
    env = {k: v for k, v in os.environ.items() if k.upper() in owner.KEEP}
    env["PATH"] = r"C:\Windows\System32;C:\Windows;C:\Windows\System32\Wbem;C:\Windows\System32\WindowsPowerShell\v1.0"
    env["APPDATA"], env["LOCALAPPDATA"] = r"C:\Пользователи\Иван\Roaming", r"C:\Пользователи\Иван\Local"
    os.environ.clear()
    os.environ.update(env)
    project, files = r"C:\Игры\Проект", r"C:\Игры\Файлы"
    shutil.copytree(editors["old"] + r"\projects\sandbox", project)
    os.makedirs(files)
    owner.glb(files + r"\Башня.glb")
    shutil.copy2(glob.glob(editors["new"] + r"\projects\sandbox\res\ui\textures\art_00.png")[0], files + r"\Картинка.png")

    before = files_of(project)
    good, _ = use(editors["old"] + r"\bin\editor.exe", "old", project, files, True)
    verdict("the old editor wrote its files", good)
    written = [p for p, when in files_of(project, r"C:\Пользователи").items() if before.get(p) != when]
    print(f"      {len(written)} files written")
    for path in sorted(written):
        data = open(path, "rb").read()
        try:
            data.decode("utf-8")
            kind = "utf-8" if any(b > 127 for b in data) else "ascii"
        except UnicodeDecodeError:
            kind = "binary" if b"\0" in data else "NOT UTF-8"
        print(f"      {kind:10} {path}")

    good, log = use(editors["new"] + r"\bin\editor.exe", "new", project, files, False)
    verdict("the new editor opens the old levels", good and "[error]" not in log and "[critical]" not in log)
    recent = [p for p in files_of(r"C:\Пользователи") if "recent" in os.path.basename(p).lower()]
    for path in recent:
        print("      ", path, open(path, "rb").read()[:600])
    code, text = owner.run("migrate", [editors["new"] + r"\bin\editor.exe", "--headless", "--project", project, "--trust-project", "--migrate", "--dry-run"], files, 900)
    print("\n".join("      " + l[:200] for l in text.splitlines()[-6:]))
    verdict("--migrate --dry-run on the old project", code == 0, f"exit {code}")

    screen = os.path.join(owner.LOGS, "console.txt")
    subprocess.run([sys.executable, probe, "console", screen, editors["new"] + r"\bin\editor.exe", "--headless", "--project", project, "--set",
                    "editor/startup_level", "levels/Игра.desc", "editor/exit_after_level_loaded", "true", "app/exit_after_frames", "20000",
                    "app/headless_target_fps", "1000"], cwd=files, creationflags=subprocess.CREATE_NEW_CONSOLE, timeout=300)
    shown = open(screen, encoding="utf-8").read()
    print("\n".join("      " + l for l in shown.splitlines() if any("а" <= c.lower() <= "я" for c in l))[:3000])
    verdict("the console shows Russian names", "levels/Игра.desc" in shown and "Игры" in shown)
    logs = [p for p in files_of(r"C:\Пользователи", project) if p.lower().endswith((".log", ".txt"))]
    verdict("a log file has the Russian name in UTF-8", any("levels/Игра.desc".encode() in open(p, "rb").read() for p in logs), str(logs[:6]))
    os.chdir(here)
    print("FAILED: " + ", ".join(failed) if failed else "all passed")
    return 1 if failed else 0


sys.exit(main())
