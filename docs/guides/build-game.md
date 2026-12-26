# Как собрать игру

Код игры — модуль: библиотека `game.dll`, которую редактор загружает и перезагружает на ходу. Исходники лежат в папке `code/` проекта, сборку запускает редактор. Как упаковать готовую игру для игрока — в [отдельном руководстве](package-game.md).

## Что установить

**Windows 10/11 x64:**

- Visual Studio 2022 версии **17.14** или новее с набором **Desktop development with C++**. Подойдут и Build Tools.
- В том же установщике — **C++ CMake tools for Windows**: в нём CMake и Ninja. Можно поставить их отдельно и добавить в `PATH`.

Больше ничего: SDK движка лежит рядом с редактором, и редактор находит его сам.

**Почему такая версия.** Движок собран MSVC 14.44. Модуль можно собрать этой же версией или более новой, но не более старой.

**Linux** (редактор, собранный из исходников): CMake и Ninja в `PATH`, компилятор той же основной версии, что у редактора.

## Собрать и запустить

1. File > New Project... или откройте свой проект.
2. **Build > Build Game** (Ctrl+B).
3. Первый раз редактор спросит **Trust this project?**, потому что сборка выполняет код проекта. Соглашайтесь, только если знаете, откуда проект. Ответ меняется в Project > Trust Project Modules...
4. После сборки модуль перезагружается сам. Нажмите Play.

Ошибки компилятора попадают в Problems, весь вывод сборки — в [лог](crash-recovery.md#где-логи).

**Build > Live Mode** пересобирает игру сам после каждого сохранения исходников.

**Новый файл `.cpp`** добавьте в `add_library(game SHARED ...)` в `code/CMakeLists.txt`, и в `add_library(game_objects OBJECT ...)` там же: по второму списку собирается игра для игрока. Как добавить свой компонент и систему, написано в `README.md` нового проекта.

## Конфигурации

| Пресет | Для чего | Что получится |
|---|---|---|
| `debuggame` | обычная работа: код игры без оптимизации, с отладкой; движок обычный, быстрый | `build/bin/game.dll` |
| `release` | проверить скорость | `build/bin/game.dll` |
| `shipping` | игра без редактора: движок и код в одном файле | `build/shipping/game.exe` |

По умолчанию собирается `debuggame`. Другую конфигурацию, число потоков и свои `#define` задаёт Build > Build Settings... Пресет `shipping` кнопка Build Game не собирает.

**Из командной строки** — в `x64 Native Tools Command Prompt for VS 2022`, из папки `code`:

```bat
set SNAKE_SDK_DIR=C:\Snake\v0.3.0\lib\cmake\snake_sdk
cmake --preset debuggame
cmake --build --preset debuggame
```

`SNAKE_SDK_DIR` — папка, где лежит `snake_sdkConfig.cmake`. CMake запоминает её при первой настройке. Чтобы сменить SDK, добавьте к первой команде `--fresh`; редактор делает это сам.

Exe, собранный через `snk_add_game_host`, работает в UTF-8 (Windows 10 1903 и новее), поэтому открывает файлы и папки с русскими именами. Своему exe без `snk_add_game_host` вызовите `snk_utf8_code_page(<цель>)` или добавьте в манифест `activeCodePage` со значением `UTF-8`.

**Сборка с отладочным движком** (`/MDd`) нужна редко: чтобы шагать отладчиком внутри движка. Для неё распакуйте архив `…-windows-x64-debug.zip` поверх основного. Такой модуль загрузится только в отладочную сборку редактора, а в архивах её нет.

## Кнопка «Выход»

Игра закрывает себя функцией `scn::request_quit` из `<snk/scene/level/scn_scene_switch.h>`. Вызывайте её с главного потока из системы или обработчика кнопки, передав реестр мира:

```cpp
void quit_on_exit_button(entt::registry& world)
{
	if (exit_pressed(world)) scn::request_quit(world);
}
```

`exit_pressed` здесь — ваша проверка нажатия. Текущий кадр доиграет до конца. Упакованная игра закроется с кодом 0, как при закрытии окна; в редакторе остановится Play, сам редактор останется открытым. Для уровня, который вы редактируете, вызов ничего не делает и возвращает `false`.

## Экран «Управление»

Клавиши игрока меняет `gs::player_bindings` из `<snk/game/gs_player_bindings.h>`. Возьмите его из хранилища модуля в `register_content` и вызывайте с главного потока:

```cpp
auto& bindings = data.require<gs::player_bindings>();
// позже, когда игрок выбрал клавишу:
const inp::rebind_result result = bindings.rebind("Jump", 0, inp::KEYBOARD_BUTTONS::K, false);
if (!result.ok()) show_conflict(result.conflict_with);
```

`show_conflict` здесь — ваш код. `reset` и `reset_all` возвращают клавиши проекта. Пока `actions.desc` не загружен, `map()` пуст, а `rebind` отвечает `unknown_action`. Выбор сохраняется сразу; `saved()` равно `false`, если записать его не удалось. В Play редактора он пишется в тот же файл, что и панель Input Actions, и остаётся после Stop.

## Громкость

Движок сам заводит настройки игрока для звука: `audio/master`, `audio/music`, `audio/sfx`, `audio/ui`, `audio/voice` (от 0 до 1) и `audio/mute_in_background`. Они сохраняются в файл игрока, как и ваши. Ползунок в меню меняет их по имени:

```cpp
// settings — gs::game_settings из хранилища модуля
const gs::setting_float music{ gs::find_setting(settings, "audio/music") };
settings.set(music, 0.5f);
settings.save();
```

Вызывайте это во время игры, а не в `register_content`: движок заводит настройки после него. `music.get()` здесь не работает, потому что настройку объявили не вы; текущее значение даёт `settings.copy_value(music.id, text, sizeof(text))`.

- Усиление — квадрат значения, так ползунок ощущается ровнее. 0,5 на ползунке — это четверть усиления.
- Нужны проценты, своя подпись или своё значение по умолчанию — объявите настройку сами в `register_content`: `settings.declare_int("audio/music", 80, { .label = "Музыка", .min = 0, .max = 100 })`. Диапазон обязателен: по нему движок понимает, где тишина, а где полная громкость.
- Своё меню может пройти по всем настройкам: `count()` и `describe()`. Звук — это группа `audio`.
- Упакованная игра молчит, пока её окно не в фокусе. Игрок может это выключить.
- Тихо в Play? Посмотрите в журнал: при общей громкости 0 там есть строка `the sound is off: game/audio/master is 0`, а если звук выключен кнопкой в окне Game View (или Play → Mute Sound) — `the sound is off: Game View`. Кнопка запоминается и действует после перезапуска редактора.

## Если не собирается

| Сообщение | Что делать |
|---|---|
| `No Visual Studio 2022 17.14 or later with 'Desktop development with C++' was found` | обновить Visual Studio или добавить этот набор в её установщике |
| `Ninja was not found` или `CMake was not found` | поставить компонент C++ CMake tools for Windows |
| `this compiler is MSVC …, older than the MSVC … the engine of this SDK was built with` | обновить Visual Studio до 17.14 |
| `The engine SDK was not found` | папка редактора неполная: нужна `lib/cmake/snake_sdk` рядом с `bin`. Распакуйте архив заново |
| `This SDK has no Debug engine` | собрать `debuggame` или распаковать отладочный архив |
| Предупреждение `C4819` или вместо русского текста в игре мусор | проект создан до появления ключа `/utf-8` в шаблоне, [добавьте его](#русский-текст-в-коде) |
| `The project has no code/CMakePresets.json` | в проекте нет кода. Возьмите папку `code` из нового проекта |

**Нестандартные пути** задаются при запуске редактора:

```bat
bin\editor.exe --project <папка> --set build/vs_path "D:\VS2022" build/cmake "D:\cmake\bin\cmake.exe"
```

`build/sdk_dir` так же указывает другой SDK.

### Русский текст в коде

Сохраняйте исходники в UTF-8. MSVC узнаёт об этом из ключа `/utf-8`: в новом проекте он уже есть, в старый `code/CMakeLists.txt` добавьте его сами.

Сразу после `project(...)`, до первого `add_library`:

```cmake
if(MSVC)
	add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>)
endif()
```

Одной вставки хватает на модуль игры, модуль редактора и сборку `shipping`. Если исходники в другой кодировке, ключ не добавляйте.

## Если модуль собрался, но не загрузился

В Problems появится строка `The module '…' of the project was not loaded`. В её меню по правой кнопке есть **Rebuild**. Причина — в [логе](crash-recovery.md#где-логи), после слов `module '…' refused`.

| Сообщение | Что делать |
|---|---|
| `the module was built against an older engine` или `whose types have another layout` | модуль от другой версии движка. Build > Build Game. После смены редактора: [Как обновить проект](upgrade-project.md) |
| `built with the static C runtime (/MT or /MTd)` | вернуть в `code/CMakeLists.txt` строку `set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)` |
| `build flags differ … debug/release` | модуль собран с отладочной библиотекой, а редактор — нет. Собрать `debuggame` или `release` |
| `the project is not trusted: its build of '…' is not loaded` | Project > Trust Project Modules... |

**Игра без редактора** (`shipping` или упакованная) с отвергнутым модулем не запускается: код выхода 6, в логе `game modules of the project did not load in this game: …`, причина строкой выше, после `module '…' refused`. Чаще всего код и движок собраны в разных конфигурациях: соберите игру заново пресетом `shipping`.

Устройство: [DISTRIBUTION.md](../roadmap/design/DISTRIBUTION.md), [MODULE_LAYER.md](../roadmap/design/MODULE_LAYER.md).
