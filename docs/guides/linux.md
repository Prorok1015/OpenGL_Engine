# Игра на Linux, в том числе без экрана

Нужен только пакет Linux из выпуска. Проверено на Ubuntu 24.04; экран и видеокарта не обязательны, так что подходит и облачная машина.

## 1. Поставить

```bash
sudo apt-get install -y gcc-13 g++-13 cmake ninja-build xvfb libgl1-mesa-dri
mkdir -p ~/snake && tar -xzf Snake-<версия>-linux-x64.tar.gz -C ~/snake
export SNAKE=~/snake/Snake/<версия>
export SNAKE_SDK_DIR=$SNAKE/lib/cmake/snake_sdk CC=gcc-13 CXX=g++-13
```

- **Компилятор только GCC 13.** Модуль, собранный другой основной версией GCC или Clang, редактор не загрузит.
- `export` нужны в каждой новой оболочке. SDK и компилятор CMake запоминает при первой настройке; чтобы сменить их, добавьте `--fresh`.

## 2. Создать проект

```bash
cp -r $SNAKE/data/templates/projects/empty mygame
```

В `mygame/project.snkproj` поменяйте `name`: так будут называться игра и её файлы. Затем соберите модуль (шаг 3) и один раз выполните:

```bash
$SNAKE/bin/editor --headless --project mygame --trust-project --migrate
```

Команда записывает в проект версию движка. Код 0 — готово. С чего начать код и сцену, написано в `mygame/README.md`. `build/`, `.cache/` и ключи агента уже в `.gitignore`.

## 3. Собрать модуль игры

```bash
(cd mygame/code && cmake --preset debuggame && cmake --build --preset debuggame)
```

**Разрешение на сборку.** Собирайте так, из оболочки: отдельного разрешения редактора не нужно, хватает того, что сессии можно запускать команды. Через MCP сборки нет: команда `build_game_module` агенту запрещена и в списке инструментов её не видно. Файл `--agent-policy` этот запрет не снимает, снять его может только человек в окне редактора. Обходить запрет не надо.

**Доверие к проекту.** `--trust-project` разрешает редактору загрузить собранный модуль. Ставьте его только своему проекту.

После пересборки запустите редактор заново.

## 4. Проверить без окна

```bash
$SNAKE/bin/editor --headless --project mygame --trust-project \
  --set editor/startup_level levels/main.desc editor/exit_after_level_loaded true \
  app/exit_after_frames 20000 app/headless_target_fps 1000 2> editor.log
grep -E "module 'game' loaded|level loaded|\[(error|critical)\]" editor.log
```

Хорошо, когда код выхода 0, есть строки `module 'game' loaded` и `level loaded`, а `[error]` нет. Лог идёт в stderr.

## 5. Агент в редакторе (MCP) и снимок экрана

`--mcp-stdio` открывает MCP на stdin/stdout: одна строка — одно сообщение JSON-RPC. Список команд даёт `tools/list`: сцена, компоненты, ресурсы, Play, Problems, лог.

- **С `--headless`** картинки нет, остальное работает. Закрытый stdin завершает редактор, несохранённое пропадает.
- **Снимок** требует окна, поэтому редактор запускают под Xvfb, без `--headless`.
- Часть команд спрашивает человека: правка кода, переименование и перенос файлов. Отвечать некому, и будет отказ. Код правьте прямо в файлах.

Сохраните скрипт как `shot.py`:

```python
import base64, json, os, subprocess, sys, time
editor, project, level, out = sys.argv[1:5]
play = "--play" in sys.argv
start = ["--game", level] if play else ["--set", "editor/startup_level", level]
p = subprocess.Popen([editor, "--project", project, "--trust-project", "--mcp-stdio", *start],
                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open("editor.log", "w"), text=True)
last = 0
def ask(method, params):
    global last
    last += 1
    p.stdin.write(json.dumps({"jsonrpc": "2.0", "id": last, "method": method, "params": params}) + "\n"); p.stdin.flush()
    for line in p.stdout:
        reply = json.loads(line)
        if reply.get("id") == last:
            if "error" in reply: raise SystemExit(reply["error"])
            return reply["result"]
    raise SystemExit("the editor closed, see editor.log")
def tool(name, **arguments):
    result = ask("tools/call", {"name": name, "arguments": arguments})
    if result.get("isError"): raise RuntimeError(result["content"])
    return result
try:
    ask("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "shot", "version": "1"}})
    p.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n'); p.stdin.flush()
    print(*sorted(t["name"] for t in ask("tools/list", {})["tools"]))
    deadline = time.time() + 180
    while "level loaded:" not in open("editor.log").read():
        if time.time() > deadline: raise SystemExit("the level did not load in 180 s, see editor.log")
        time.sleep(1)
    time.sleep(5)
    shot = tool("viewport_capture", viewport="game" if play else "scene", max_side=1600)
    open(out, "wb").write(base64.b64decode([c["data"] for c in shot["content"] if c["type"] == "image"][0]))
    print("picture:", out)
finally:
    p.kill()
```

```bash
# вид сцены в редакторе
xvfb-run -a -s "-screen 0 1600x900x24" python3 shot.py $SNAKE/bin/editor mygame res://levels/main.desc scene.png
# игра во время Play, глазами её камеры
xvfb-run -a -s "-screen 0 1600x900x24" python3 shot.py $SNAKE/bin/editor mygame res://levels/main.desc play.png --play
```

Уровень пишите с `res://`, иначе `--play` его не примет. Снимок делается через 5 секунд после загрузки уровня; тяжёлой сцене увеличьте паузу. Рисует процессор, поэтому о скорости игры по такому запуску судить нельзя.

## 6. Упаковать игру

```bash
$SNAKE/bin/editor --headless --project mygame --trust-project --package 2> package.log; echo $?
"mygame/build/package/<имя>/<имя>" --headless --set game/exit_after_level_loaded true; echo $?
```

Два нуля — игра собрана и загружает стартовый уровень. Готовая папка — `mygame/build/package/<имя>`, рядом отчёт `report.md`. Другие коды выхода и «забытые теги» разобраны в [«Как собрать игру для игроков»](package-game.md). Игру для Windows надо упаковывать на Windows.

## Если не получается

| Что видно | Причина |
|---|---|
| `module 'game' refused` | модуль собран не GCC 13 или другим SDK; причина в той же строке, соберите с `--fresh` |
| `viewport 'game' has no render target yet` | снимок игры без `--game`: возьмите `--play` скрипта |
| `denied` от команды MCP | команда ждёт разрешения человека |
| `is not in the pack` в логе игры | файл назван только в коде: `package_asset(...)` в `register_content` |

Об ошибках движка заведите задачу в репозитории игры: версия и файл `COMMIT` пакета, шаги, `editor.log` или `crash.log`.
