"""The items of acceptance/WINDOWS.md that need no eyes, on the archives given to the owner (#47)."""
import glob, json, os, shutil, struct, subprocess, sys, time
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
sys.path.insert(0, "tools")
import headless_mcp_smoke as mcp

KEEP = ("SYSTEMROOT", "SYSTEMDRIVE", "WINDIR", "COMSPEC", "PATHEXT", "TEMP", "TMP", "USERNAME", "USERPROFILE", "PROGRAMDATA", "PROGRAMFILES",
        "PROGRAMFILES(X86)", "PROGRAMW6432", "COMMONPROGRAMFILES", "NUMBER_OF_PROCESSORS", "PROCESSOR_ARCHITECTURE", "OS")
LOGS = os.path.abspath("logs")
os.makedirs(LOGS, exist_ok=True)
failures = []


def verdict(label, good, note=""):
    print(f"{'PASS' if good else 'FAIL'}  {label}  {note}", flush=True)
    if not good:
        failures.append(label)


def read(path):
    return open(path, encoding="utf-8", errors="backslashreplace").read()


def run(label, command, cwd, timeout=300):
    log = os.path.join(LOGS, label + ".log")
    with open(log, "wb") as f:
        try:
            code = subprocess.run(command, cwd=cwd, stdout=f, stderr=subprocess.STDOUT, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            code = "TIMEOUT"
    text = read(log)
    for line in [l for l in text.splitlines() if "[error]" in l or "[critical]" in l][:12]:
        print("     ", line[:300])
    return code, text


def glb(path):
    points = [(-.5, 0, 0), (.5, 0, 0), (0, 1, 0)]
    blob = b"".join(struct.pack("<3f", *p) for p in points) + struct.pack("<3f", 0, 0, 1) * 3 + struct.pack("<3H", 0, 1, 2) + b"\0\0"
    doc = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0, "name": "tri"}],
           "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2}]}], "buffers": [{"byteLength": len(blob)}],
           "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 36}, {"buffer": 0, "byteOffset": 36, "byteLength": 36}, {"buffer": 0, "byteOffset": 72, "byteLength": 6}],
           "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [-.5, 0, 0], "max": [.5, 1, 0]},
                         {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"}, {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"}]}
    text = json.dumps(doc).encode()
    text += b" " * (-len(text) % 4)
    with open(path, "wb") as f:
        f.write(struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(blob)) + struct.pack("<I4s", len(text), b"JSON") + text + struct.pack("<I4s", len(blob), b"BIN\0") + blob)


class Editor:
    def __init__(self, label, exe, project, elsewhere):
        policy = os.path.join(LOGS, "policy.json")
        with open(policy, "w", encoding="utf-8") as f:
            json.dump({"commands": {n: "allow" for n in ("file.open", "file.save", "file.save_as", "file.import_image", "file.import_model")}}, f)
        self.log = os.path.join(LOGS, label + ".log")
        os.chdir(elsewhere)
        self.session = mcp.EditorSession([exe, "--headless", "--mcp-stdio", "--project", project, "--agent-policy", policy], self.log, 90, 600)
        self.number = 1
        self.session.request(1, "initialize", {"protocolVersion": mcp.PROTOCOL_VERSION, "capabilities": {}, "clientInfo": {"name": "probe", "version": "1"}})
        self.session.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        time.sleep(8)

    def call(self, name, args):
        for _ in range(30):
            self.number += 1
            answer = self.session.request(self.number, "tools/call", {"name": name, "arguments": args})
            text = json.dumps(answer.get("structuredContent", answer.get("content")), ensure_ascii=False)
            if not (answer.get("isError") and "busy" in text):
                break
            time.sleep(1)
        print(f"      {name} {json.dumps(args, ensure_ascii=False)[:120]}: {text[:260]}", flush=True)
        return not answer.get("isError"), answer.get("structuredContent") or {}, text

    def job(self, name, args):
        ok, value, text = self.call(name, args)
        if not ok or "job" not in value:
            return False, text
        for _ in range(60):
            time.sleep(1)
            ok, state, text = self.call("job_get", {"id": value["job"]})
            if not ok or '"running"' not in text and '"queued"' not in text:
                break
        return ok and '"failed"' not in text, text

    def loaded(self, name):
        for _ in range(60):
            if f"level loaded: res://levels/{name}" in read(self.log):
                return True
            time.sleep(0.5)
        return False

    def close(self):
        return self.session.close_and_wait(90)


def main():
    here = os.getcwd()
    programs, games = r"C:\Программы", r"C:\Мои игры"
    os.makedirs(programs), os.makedirs(games)
    for archive, place in ((glob.glob("dist/Snake-*-windows-x64.zip")[0], programs), (glob.glob("dist/Snake-acceptance-*.zip")[0], games)):
        size = os.path.getsize(archive)
        subprocess.run(["powershell", "-NoProfile", "-Command", f"Expand-Archive -LiteralPath '{os.path.abspath(archive)}' -DestinationPath '{place}'"], check=True)
        print(f"{os.path.basename(archive)}: {size} bytes")
    root = glob.glob(programs + r"\Snake\*")[0]
    exe = os.path.join(root, "bin", "editor.exe")
    env = {k: v for k, v in os.environ.items() if k.upper() in KEEP}
    env["PATH"] = r"C:\Windows\System32;C:\Windows;C:\Windows\System32\Wbem;C:\Windows\System32\WindowsPowerShell\v1.0"
    env["APPDATA"], env["LOCALAPPDATA"] = r"C:\Пользователи\Иван\Roaming", r"C:\Пользователи\Иван\Local"
    os.environ.clear()
    os.environ.update(env)

    code, text = run("1_editor", [exe, "--headless", "--project", r"projects\sandbox", "--set", "editor/exit_after_level_loaded", "true",
                     "app/exit_after_frames", "20000", "app/headless_target_fps", "1000"], root)
    verdict("1 the editor opens the sandbox", code == 0 and "level loaded" in text and "[error]" not in text, f"exit {code}")
    verdict("1 no warning about UTF-8", "cannot run the editor in UTF-8" not in text)

    game = os.path.join(games, "Acceptance game")
    before = sorted(os.listdir(game))
    for turn in (1, 2):
        code, text = run(f"2_game_{turn}", [os.path.join(game, "Acceptance.exe"), "--headless", "--set", "game/exit_after_level_loaded", "true"], "C:\\")
        verdict(f"2 the ready game, run {turn}", code == 0 and "level loaded" in text, f"exit {code}")
    verdict("2 no new files in the game's folder", sorted(os.listdir(game)) == before)

    broken = os.path.join(games, "Без ресурсов")
    shutil.copytree(game, broken)
    for pak in glob.glob(broken + r"\*.pak"):
        os.remove(pak)
    process = subprocess.Popen([os.path.join(broken, "Acceptance.exe")], cwd=broken)
    time.sleep(8)
    script = ("Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes; $w=[Windows.Automation.AutomationElement]::RootElement.FindFirst('Children',"
              f"(New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::ProcessIdProperty,{process.pid}))); if($w){{$w.Current.Name; "
              "$w.FindAll('Descendants',[Windows.Automation.Condition]::TrueCondition)|%{$_.Current.Name}}")
    seen = subprocess.run(["powershell", "-NoProfile", "-Command", "[Console]::OutputEncoding=[Text.Encoding]::UTF8; " + script], capture_output=True).stdout.decode("utf-8", "replace")
    print("      window:", " | ".join(seen.split("\r\n"))[:500])
    verdict("3 the window of a game without its .pak", "Error" in seen and "resource file is missing" in seen)
    path = seen.split("Log: ")[-1].splitlines()[0].strip() if "Log: " in seen else ""
    verdict("3 the log it names exists", bool(path) and os.path.isfile(path), path)
    process.kill()

    project = os.path.join(games, "Acceptance")
    files = os.path.join(games, "Файлы")
    os.makedirs(files)
    glb(os.path.join(files, "Башня.glb"))
    shutil.copy2(glob.glob(root + r"\projects\sandbox\res\ui\textures\art_00.png")[0], os.path.join(files, "Картинка.png"))
    editor = Editor("6_import", exe, project, files)
    ok, text = editor.job("file_import_image", {"path": os.path.join(files, "Картинка.png"), "folder": "materials"})
    verdict("6 import of a picture", ok and os.path.isfile(project + r"\res\materials\Картинка.png"))
    ok, text = editor.job("file_import_model", {"path": os.path.join(files, "Башня.glb")})
    verdict("6 import of a model", ok and bool(glob.glob(project + r"\res\assets\**\*.prefab.desc", recursive=True)))

    shader = project + r"\res\shaders\pulse.frag"
    original = open(shader, "rb").read()
    with open(shader, "ab") as f:
        f.write("\nошибка\n".encode())
    time.sleep(6)
    _, _, text = editor.call("problems_list", {})
    print("      shader rows with the error:", text.count("pulse.frag"), "(the null renderer compiles nothing: report only)")
    with open(shader, "wb") as f:
        f.write(original)
    time.sleep(3)
    verdict("7 the editor lives after a broken shader", editor.session.process.poll() is None)

    editor.call("file_save_as", {"path": "levels/Игра.desc"})
    ok, _, _ = editor.call("file_open", {"path": "levels/main.desc"})
    verdict("8 main.desc opens again", ok and editor.loaded("main.desc"))
    time.sleep(2)
    ok, _, _ = editor.call("file_open", {"path": "levels/Игра.desc"})
    verdict("8 the level with a Russian name opens", ok and editor.loaded("Игра.desc"))
    verdict("6-8 the editor closes", editor.close() == 0)

    code, text = run("8_package", [exe, "--headless", "--project", project, "--trust-project", "--package"], files, 2400)
    verdict("8 Package Game", code == 0 and "the game is packaged" in text, f"exit {code}")
    made = project + r"\build\package\Acceptance\Acceptance.exe"
    if os.path.isfile(made):
        code, text = run("8_game", [made, "--headless", "--set", "game/exit_after_level_loaded", "true"], "C:\\")
        verdict("8 the packaged game runs", code == 0 and "level loaded" in text, f"exit {code}")

    code, text = run("8_migrate", [exe, "--headless", "--project", project, "--trust-project", "--migrate", "--dry-run"], files, 900)
    verdict("6 no migration is offered", code == 0 and "Nothing to do" in text, f"exit {code}")

    with open("C:\\page.cmd", "w") as f:
        f.write(f'@chcp 866 >nul\r\n@chcp > C:\\before.txt\r\n@call "%~1" --help > C:\\help.txt 2>&1\r\n@chcp > C:\\after.txt\r\n')
    subprocess.run(["cmd", "/c", "C:\\page.cmd", exe], creationflags=subprocess.CREATE_NEW_CONSOLE, timeout=120)
    pages = [open(p, "rb").read().split()[-1] for p in ("C:\\before.txt", "C:\\after.txt")]
    verdict("the console's code page comes back after --help", pages == [b"866", b"866"], str(pages))
    os.chdir(here)
    print("FAILED:" if failures else "all passed", ", ".join(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
