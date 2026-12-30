# Как упаковать игру

Пакет — папка, которую можно скопировать на другой компьютер и запустить без движка, SDK и проекта. Внутри исполняемый файл с движком и кодом игры, рядом пак со всеми ресурсами.

Устройство и причины решений: [EPIC-71](../epics/infrastructure/EPIC-71.md).

## В редакторе

**Build > Package Game...** Редактор собирает модуль и игру, проверяет данные, делает пак и пробует запустить результат. Ошибки попадают в Problems.

## Одним файлом

Галочка **Archive** в окне Package Game (или `--archive` в командной строке) кладёт рядом с папкой игры архив `<имя>-<версия>-<платформа>`: `.zip` на Windows, `.tar.gz` на Linux, где программа остаётся запускаемой. Без `package.version` версии в имени нет. Игроку отдавайте этот файл: он распаковывается в папку `<имя>`.

В архиве ровно то, что в папке игры. Отчётов и файлов отладки в нём нет. Прежний архив этой игры с тем же именем заменяется, чужой файл с таким именем — отказ. С `--cook-only` архива не бывает. Пакет больше 2 ГиБ в архив не складывается.

## Из командной строки

```bash
editor --headless --project <папка проекта> --trust-project --package [--output <папка>]
```

- `--trust-project` обязателен: упаковка запускает CMake проекта и собранную игру.
- Нужен установленный редактор с SDK, в котором есть статический движок, и компилятор, как для Build Game.
- На Windows упаковывайте установленным редактором. У его Debug-сборки есть только отладочная среда C++, отдавать её игрокам нельзя, поэтому упаковка откажет.
- Без `--output` пакет ложится в `<проект>/build/package/<имя проекта>`. Папка не может лежать внутри `res/`.
- Прежний пакет заменяется, только когда новый собран и сам запустился. При ошибке прежний остаётся как был.

- `--cook-only` делает только пак, без сборки игры: так быстрее проверить данные.
- `--allow-outdated` переносит устаревшие данные на новый формат в копии проекта и упаковывает её. Сам проект не меняется.

Проект должен быть версии этого движка. Для старого сначала `editor --headless --project <папка> --trust-project --migrate`.

## Что получится

| Файл | Что это |
|---|---|
| `<имя>` (`<имя>.exe`) | движок и код игры |
| `<имя>.pak` | ресурсы игры и движка, до которых дошла упаковка |
| `THIRD_PARTY_NOTICES.md` | лицензии |
| `msvcp140*.dll`, `vcruntime140*.dll`, `concrt140.dll` | библиотеки Microsoft C++, только Windows |

Имя исполняемого файла и пака должно совпадать: игра ищет пак рядом с собой по своему имени.

Рядом с папкой пакета лежит отчёт `report.md` и `report.json`: ошибки, размеры, какой файл откуда попал в пак.

## Коды выхода

| Код | Что случилось | Что делать |
|---|---|---|
| 0 | пакет готов | |
| 2 | отказ до начала или нельзя заменить папку | причина в последней строке лога |
| 4 | ошибки в данных | открыть `report.md` |
| 5 | не собрался код | ошибки компилятора в логе |
| 6 | пакет собран, но игра не запустилась | хвост лога игры в сообщении |

## Старый проект без `shipping`

Игру собирает пресет `shipping` из `code/CMakePresets.json`. В проектах из шаблонов 0.3.0 и новее он есть. Если его нет, упаковка откажет до сборки. Добавьте три вещи, как в новом проекте этого редактора.

В `code/CMakePresets.json`, в `configurePresets` (`inherits` — ваш общий пресет с генератором и `binaryDir`):

```json
{
    "name": "shipping",
    "displayName": "Shipping",
    "inherits": "base",
    "cacheVariables": { "CMAKE_BUILD_TYPE": "Release", "SNK_SHIPPING": "ON" }
}
```

Туда же, в `buildPresets`:

```json
{ "name": "shipping", "configurePreset": "shipping" }
```

`binaryDir` этого пресета должен быть `${sourceDir}/../build/shipping`: там редактор ищет готовую игру.

В `code/CMakeLists.txt`, после `find_package(snake_sdk ...)` и до первого `add_library`:

```cmake
option(SNK_SHIPPING "Build a game executable with the module and the static engine compiled in" OFF)
if(SNK_SHIPPING)
	if(NOT snake_sdk_HAS_STATIC)
		message(FATAL_ERROR "The SDK has no static engine: a shipping build compiles the engine into the game executable.")
	endif()
	add_library(game_objects OBJECT src/game_module.cpp)
	if(MSVC)
		target_compile_options(game_objects PRIVATE /utf-8)
	endif()
	snk_add_game_host(game MODULE game_objects NAME game SHIPPING)
	set_target_properties(game PROPERTIES OUTPUT_NAME "game")
	return()
endif()
```

`game` здесь — имя модуля из `project.snkproj`, `src/game_module.cpp` — файлы игры (перечислите все).

## Настройки в `project.snkproj`

```json
"platforms": ["windows", "linux"],
"package": { "icon": "icon.ico", "version": "1.2.0" }
```

- `platforms`: где игру можно упаковать. Пустой список или нет поля — везде.
- `package.icon`: файл `.ico` от корня проекта, `package.version`: `a.b.c` или `a.b.c.d`. Оба видны в свойствах файла в Windows.
- `package.include`: ресурсы, которые надо взять, даже если на них никто не ссылается.

## Забытые теги

Упаковка идёт по ссылкам в данных: от стартового уровня к префабам, материалам, текстурам. **Тег, который написан только в коде, она не видит.**

```cpp
m_resources.require<game_config>(res::tag{ "res://config/game.desc" });  // в данных ссылки нет
```

**Как это выглядит.** В редакторе всё работает: файл лежит в папке проекта. В пакете ресурс не загружается, а в логе игры строка

```text
'res://config/game.desc' is not in the pack: the cook found no reference to it
```

Пробный запуск упаковки этого не поймает, если код просит файл позже: он идёт только до загрузки стартового уровня.

**Как исправить.** Объявить файл в `register_content` модуля:

```cpp
data.require<gs::module_context>().package_asset("res://config/game.desc");
data.require<gs::module_context>().package_asset("res://dialogs/");  // папка целиком
```

Файлы, на которые ссылается объявленный, попадут в пак сами. Если объявленного файла нет, упаковка остановится с кодом 4.

**Как проверить.**
- `report.json`, поле `files`: у объявленного файла `"reached_by": "module <имя>"`.
- `report.json`, поле `unreached`: файлы проекта, которые в пак не вошли. Просмотрите список перед выпуском: нужное здесь и есть забытый тег.

**Тег, собранный по частям** (`"res://cards/" + name + ".desc"`), не найти ни поиском, ни упаковкой. Объявите папку.

## Если игра не запускается

- `resource pack '...': the manifest does not match its hash` — пак повреждён, скопируйте пакет заново. Проверяется список файлов пака, а не содержимое каждого файла.
- `was made for engine ...` — исполняемый файл и пак от разных сборок.
- `game modules of the project did not load in this game: ...`, код выхода 6 — движок отверг код игры. Причина строкой выше, после `module '...' refused`; чаще всего код и движок собраны в разных конфигурациях. Упакуйте игру заново.
- Игра с окном ничего не пишет в консоль. Её лог — `logs/engine.log` в папке игрока, причина падения — `crash.log` рядом ([как его прочитать](crash-recovery.md#как-прочитать-crashlog); для этого храните `.pdb` или `.debug` каждой выпущенной сборки). Если запуск сорвался раньше, лог — `startup.log` в `%LOCALAPPDATA%\Snake` (Linux: `~/.local/state/snake`).
- Лог в консоли, без окна: `<имя> --headless --set game/exit_after_level_loaded true`. Код 0 значит, что стартовый уровень загрузился.
