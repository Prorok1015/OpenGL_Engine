# Handoff: Фаза 0 (подготовка движка к ТЗ «Химера») — статус

**Обновлено:** 2026-12-30 (§0; §0.1 — состояние на 2026-11-17, §3–§5 — история до 2026-10-20) · **Ветка:** `main` (с 2026-11-17; `aibranch` влит в `main` и будет удалён) · **Трекер:** [GitHub Issues](https://github.com/Prorok1015/OpenGL_Engine/issues), [milestones](https://github.com/Prorok1015/OpenGL_Engine/milestones)

Этот файл — точка входа для новой сессии: прочитав его, можно продолжить работу.

## 0. Состояние на 2026-12-30

**Выпуски.** Владелец принял 0.3.0 и 0.4.0 30.12.2026 без прохождения списка; замеры и звук на слух он проверит на последней версии ([#47](https://github.com/Prorok1015/OpenGL_Engine/issues/47)). Черновики публикует владелец.

| Версия | Тег на коммите | Ночь |
|---|---|---|
| 0.3.0 | `1f9999a50bc1cf3feba25b3c2ac42f56c34fe3fe` (`release/0.3.0`) | [зелёная](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52218025568) |
| 0.4.0 | `326fc25baecc4eeb3f8097f20c869e0da2359b2f` (`main`) | [зелёная](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52716695560) |

**Дальше** (порядок утверждён, таблица — [CHIMERA_ROADMAP.md, §10](../../roadmap/CHIMERA_ROADMAP.md)): 0.4.1 — исправления и лаунчер [#226](https://github.com/Prorok1015/OpenGL_Engine/issues/226); 0.5 — чего не хватает первой игре на движке, в том числе собранная игра с UI в браузере [#2281](https://github.com/Prorok1015/OpenGL_Engine/issues/2281); 0.6 — 3D в браузере [#2280](https://github.com/Prorok1015/OpenGL_Engine/issues/2280); затем сеть [#571](https://github.com/Prorok1015/OpenGL_Engine/issues/571). Состав — в [вехах](https://github.com/Prorok1015/OpenGL_Engine/milestones).

**Договорённости.**
- Сессии не ставят теги и не меняют выпуски: облачная среда отвечает 403. Это делает владелец.
- Кандидаты выходят предварительными выпусками `vX.Y.Z-rc.N`, публикует их владелец ([#226](https://github.com/Prorok1015/OpenGL_Engine/issues/226)).
- Чек-лист выпуска — [docs/releases/CHECKLIST.md](../../releases/CHECKLIST.md).

## 0.1. Состояние на 2026-11-17

**Фаза 0 закрыта по коду.** Этап D закрыт 2026-11-17: #123 (glslang/SPIRV-Reflect) перенесена в веху «Позже: второй графический API». Открыт только этап C: #57 (переписать историю git при переезде `aibranch` → `main`) и эпик #4, который закрывается вместе с ней. Решение владельца 2026-11-17: #57 выполняется в момент переезда в `main`, после вливания текущих PR и зелёного nightly; список путей и сам force-push — только после отдельного «да» владельца.

| Веха | Закрыто / открыто | Что идёт |
|---|---|---|
| M1 Проект и игровой модуль | 45 / 5 | модульный ABI 4.0, `layout_revision` = 15 (#1073) |
| M2 Данные | 23 / 31 | EPIC-79 бинарные данные desc (#1068: PR1–PR3b влиты, дальше кэш SHA-256 #1126 → PR4–PR6); EPIC-57, EPIC-58 |
| M3 Документный редактор | 5 / 18 | EPIC-25 префабы (#148, #149 влиты; #150 Apply to Prefab, #151 варианты); #1004 разбиение редактора закрыт; #1109 вид редактора (темы) |
| M4 Runtime | 2 / 2 | EPIC-65, EPIC-66 |
| M5 UI в 3D-мире и пайплайн из данных | 0 / 3 | не начато: EPIC-67 #42 (UI-поверхности, ADR — `docs/roadmap/design/UI_SURFACES.md`), EPIC-68 #43, пайплайн #1615; #44, #45 закрыты 2026-12-01 |
| M6 Выпуск этапа А | 0 / 8 | не начато (Shipping #594, упаковка, установщик, лаунчер, EPIC-71–73) |
| Этап Б (ТЗ) | 0 / 4 | не начато |

**Импорт моделей (#1108, закрыт 2026-11-16):** один импортёр в модуле `core/model_import` — единственный владелец assimp; без `SNK_WITH_ASSIMP` модуля нет и адаптер не регистрируется. Декодер работает в изолированном процессе (Linux — #1078; Windows AppContainer — #1054), настройка `import/decoder_sandbox` (on по умолчанию / off / required).

**Будущее (не цель, но не удорожать):** веб-сборка (wasm + `net://`) — CONSTRAINT_22–25 в `docs/agent/CONSTRAINTS.toon`; игровой код в песочнице wasm — EPIC-80 (#1084); большие миры (#1103).

**Параллельная дорожка — безопасность и надёжность.** Аудиты (агентская поверхность, исчерпание ресурсов, конкурентность, модульный ABI) дали issues #908–#941 и далее; большая часть влита. Открытые: #921, #931 (vcs агента и `code/`/CMake), #975, #902, #977, #988 (гонка реестра миграций desc, нашёл ночной TSan), #996.

**Модульный ABI.** `SNK_MODULE_API_VERSION` 4.0; окно 4.0 открыто до конца этапа 3. PR, меняющий раскладку, ставит `gs::detail::layout_revision` = значение в `main` + 1 в момент мержа (сейчас 11).

**Дополнения 2026-11-15 (вечер).**
- **Команды.** Сессии названы по командам: Редактора (EPIC-36), Ядра и данных (EPIC-52), Рендера и ресурсов, Качества, Моделлера (новая, Sonnet), «Архитектура и безопасность» (Fable, только по вызову).
- **Разбиение редактора** на компоненты (#1004): каждая область — своя папка и `<area>_component` с одной регистрацией; `edt_editor_system.*` только создаёт и связывает. Шаги: prefab → play → live+доверие → vcs → assets → build → level → panels → import → migration → agent → desc_layout.
- **Префабы и формы.** Простой редактор префабов готов (#147 закрыт). Простые формы (#746): готовые меши в `core/res` (размер — масштабом) + генератор параметрических форм в редакторе (запекание в обычный меш); рантайм формы не генерирует.
- **Полноценный моделлер** — EPIC-77 (#1007, `docs/epics/editor/EPIC-77.md`): чисто редакторская функция, сохраняет в существующий `*.geom.desc`; работа в интеграционной ветке `wip/prefab-editor` (PR в неё, aibranch вливается регулярно). В ядре только K1 (#1009, обновление геометрии на лету) и библиотека `edt::mesh` (#1010) — в aibranch.
- **Шейдеры под несколько API** — EPIC-78 (#1029): переопределения исходника по бэкенду в `shader_desc` (EPIC-26 #36 закрыт; формат — US-26-E #1203, рантайм их пока не выбирает), не отдельный протокол; только при втором бэкенде.
- **Модульный ABI:** `layout_revision` = 12 (#992); #922 PR 3 (#1025) → 13, #993 → 14. Папка модульного слоя — `core/engine/game` (переименована из `game_system`, #1026; цель CMake `game_system`, alias `snk::game`).
- **Протоколы ресурсов:** данные `.desc` ссылаются только на `res://`, `engine://`, `memory://` и свой протокол (`res::reference_problem`); `user://`, `cache://`, `code://`, `edt://` — только из кода.


**Организация работы (с 2026-11-13).** Тимлид-оркестратор ведёт пять облачных сессий Claude Code по зонам: редактор/префабы (EPIC-36), ECS/данные/ABI (EPIC-52), рендер/ресурсы (PR-6), баги, и сессию на модели Fable. Тимлид утверждает DISCOVER/PLAN в issue, решает технические развилки, продуктовые выносит владельцу, ревьюит каждый нетривиальный PR сабагентом, мержит и закрывает issues.
- **Fable (решение владельца 2026-11-15)** — дорогая модель, только по вызову: аудиты безопасности (результат — issues), ревью рискованных PR (безопасность, гонки, модульный ABI, формат данных на диске), планы архитектурных задач и разбор трудных багов. Реализация, доработки по ревью, вливание `main`, CI, доки — более дешёвые модели; обычные PR ревьюит Sonnet.
- **Мерж:** быстрый CI зелёный → снять draft → полный CI зелёный (CI summary) → `git merge-tree` с `main` чистый → если после базы CI (проверка «Base <sha>») в `main` пришли коммиты, трогающие те же файлы кода, — ветка вливает `main` merge-коммитом и CI повторяется (пересечение только по докам допустимо) → smoke в базовой линии → обычный merge-коммит, не squash (решение владельца 2026-12-23: squash заставлял заново проверять каждый PR, стоящий на слитом), заголовок `… (closes #N) (#PR)` → проверить, что issue закрылся, и отметить AC.
- Ветки только `wip/*`, только merge-коммиты (без rebase и force-push), CRLF в файлах сохранять, эталоны smoke меняются только по решению владельца, не больше одного перезапуска CI и только при сбое инфраструктуры.
- Nightly на `main` — по расписанию (23:37 UTC), вручную — перед релизом (см. §6).

## 1. Контекст и ключевые документы

| Документ | Что в нём |
|---|---|
| [docs/roadmap/CHIMERA_ROADMAP.md](../../roadmap/CHIMERA_ROADMAP.md) | Разрывы между ТЗ «Химера» и движком, ADR-01…13, вехи M1–M6 и этап Б, эпики EPIC-50…76 |
| [docs/roadmap/ARCHITECTURE_REVIEW.md](../../roadmap/ARCHITECTURE_REVIEW.md) | Оценка архитектурных решений, баги, легаси, план фазы 0 (§7), **принятые решения владельца (§9)** |
| [docs/roadmap/LEGACY_TEMPLATES.md](../../roadmap/LEGACY_TEMPLATES.md) | Инвентаризация шаблонных шейдеров/уровней/ассетов — ждёт решений владельца |
| [docs/agent/tracker/manifest.json](../tracker/manifest.json) | Исходный набор issues (ключ → номер) |
| [docs/epics/INDEX.md](../../epics/INDEX.md) | Дизайн-документы эпиков (статус — в Issues) |

## 2. Принятые решения (кратко, подробно — ARCHITECTURE_REVIEW §9)

- Платформа сейчас Windows + OpenGL; RHI проектируется так, что новый графический API = новый бэкенд. Проверка — null/validation-бэкенд.
- GLFW остаётся, но за интерфейсом `platform::window`; GL-контекст переезжает в `drv_opengl`.
- Только собственные графические бэкенды (без SDL_GPU и подобных).
- Шейдеры — GLSL с правилами переносимости (`#version 450`, только блоки, `SNK_BINDING(set,slot)`, явные ключи вариантов). Slang — пересмотреть при не-GL бэкенде.
- Явные фазы ECS по схеме §9.5 (фаза — свойство системы в коде, набор систем — в `world_desc`, tie-break по порядку desc, `run_in_edit`).
- Приватные члены — префикс `m_`.
- GitHub Issues — основной трекер; `refs #N` / `closes #N` в коммитах.
- Тестовые модели — в сабмодуле `projects/sandbox/res/samples` ([OpenGL_Engine_samples](https://github.com/Prorok1015/OpenGL_Engine_samples), `update = none`); `robot.glb` остаётся в движке. CI берёт из него только папку `card/` (#1197): job «Editor visual smoke (Linux)» делает sparse-fetch по закреплённому SHA, снимает `samples/card/card_demo.desc` и проверяет снимок `tools/headless/check_card.sh`. История git переписывается один раз при мерже `aibranch` → `main`.

## 3. Что сделано

**Этап A (расчистка):** −1100 строк легаси, исправлена документация агентов (`CLAUDE.md`, `docs/agent/*.toon`), `guidelines.md` удалён, CI (GitHub Actions), инвентаризация шаблонов.

**Этап B (корректность):** планировщик ECS (топологический порядок, системы всех миров при reload), потокобезопасность ресурсов (BL-006), ошибки загрузки desc вместо падений, ассерты на `NDEBUG` + `ENGINE_VERIFY`, периметр исключений (BL-002/004), аллокатор и сброс кадра (BL-005), баги редактора (commit по отпусканию, Save & Continue).

**Инфраструктура качества:**
- CI: Windows MSVC Debug/Release, Linux GCC/Clang (все блокирующие), ASan+UBSan, TSan, coverage (неблокирующий, HTML-артефакт). Релиз редактора: `release.yml` вручную по SHA и версии, тег ставит GitHub при публикации черновика (#226).
- Тесты: `tests/` (было `unittests/`), ~596 кейсов, покрытие строк 16% → 35%.
- Headless-запуск редактора без GPU: `tools/run_headless.sh` (Xvfb + Mesa llvmpipe, xdotool, скриншоты), сценарии `tools/headless/*.actions`, уровень `projects/sandbox/res/levels/smoke_level.desc`, опция `--set editor/startup_level levels/smoke_level.desc`.
- Ручной чек-лист рендера после EPIC-49 пройден headless (9/9).

**Баги, найденные тестами/QA:** исправлены №3–15, №17 (и race логгера). Открыты: №1, №2 (sentinel-трансформы, поверхностный merge — решаются эпиком «Форматы данных»), №16, A (правка света в инспекторе гасит свет), B (сохранение теряет transform glb-узла — потеря данных), C (редкий краш при старте), D (мультимир показывает чужой мир).

## 4. Этап C — прогресс (2026-10-18)

**Сделано (в `aibranch`):**
- Баги #81–#84, #169, #171, #173, #175, #177, #178, #179, #181, #182; краш Clang 18; закрытие файла в резолвере до сигнала (Windows).
- EPIC-29 (#6) целиком: #58, #60 (+#170), #61, #62, #59 (PIC/visibility/shared `snk_engine`). Дизайн: `docs/roadmap/design/EPIC-29_SERVICES_DLL.md`.
- EPIC-50 (#8) явные фазы ECS: #89–#95, #79; камера в `pre_update` (#179).
- Форматы данных (#7): #86, #87, #63, #88, #85 (записи overrides + глубокое слияние, prefab/world v3, флаг `has_transform`) → #64, #65. Дизайн: `docs/roadmap/design/DATA_FORMATS_V2.md`.
- Ресурсы слоями #176 (+#53): `core/res` → `Editor/res`.
- CMake/CI (#11): #107, #106, #108 SDK `snake_sdk` (find_package, сторонние внутри, static+shared, CI-потребитель), #180 ускорение (ccache/sccache, PCH, `SNK_ASSIMP_FORMATS`, пресеты `ci-*`: CI ~21 мин → единицы минут), #54, #56 визуальный smoke в CI.
- Хвосты A/B (#4): `LEGACY_TEMPLATES` решены, `CMakeUserPresets.json` удалён, чек-лист Windows в #55.

- Форматы данных (#7) закрыт целиком: + #192 редактор по `node_id`, инспектор пишет override-записи («Reset to base»), #172; #195 база инспектора при вложенных инстансах (кэш `override_edit::view_cache`: `shared_ptr<const T>`, ключ мир/owner node_id/цель + `shared_state::desc_generation`).
- #9 цикл кадра (#96–#100): именованные стадии, один `app::loop_service`, цель рендера камеры. #190 Game view в редакторе.
- #186 hot reload сохраняет миры, созданные в редакторе (редактор ресинхронизируется после любой перезагрузки); #196 уровень без миров (`active_world_idx = -1` допустим).
- #198 Windows MSVC shared в CI (`snk_engine.dll`; imgui экспортируется из DLL через `IMGUI_API`; Boost.JSON/assimp статически в editor — безопасно при `/MD`).
- #10 платформенный шов, дизайн утверждён: `docs/roadmap/design/PLATFORM_SEAM.md` (свой ImGui-бэкенд на событиях `wnd`, swap/vsync/glad в драйвере через `wnd::gl_surface`, курсор в координатах framebuffer). Шаги #101 (интерфейсы `wnd` без GLFW, `null_window_system`), #102 (swap/vsync/glad в драйвере через `wnd::gl_surface`, `gl::swapchain`), #103 (события char/framebuffer/scale, курсор в координатах framebuffer, `edt::make_input_area`, пересборка шрифта по смене scale, cursor shape/clipboard у окна) и #104 (своя ImGui-платформа `gui::platform_backend` на событиях `wnd`, `imgui_impl_glfw` удалён, геймпад-навигация снята) — сделаны; **эпик #10 закрыт**.
- #201 SDK shared на Windows (CI: `SDK package (Windows shared)`, `Windows MSVC Shared Release`; `IMGUI_API=dllimport` для потребителей пакета).
- #202 браузер ассетов по слоям ресурсов (`resource_system::get_resource_layers`, `edt::list_merged_directory`; нижние слои приглушены) + отказ смены мира оставляет прежний активный мир.

- #211 планировщик уровня (фазы по id, сброс fixed-аккумулятора, контракт reload: per-world экземпляры пересоздаются); #207 viewport в пикселях framebuffer.
- #109 подготовка: PR-0 (`snk_component_headers`, install двух раскладок, `tools/ci/check_sdk_headers.sh`) и инструмент `tools/header_split/` (дизайн `docs/roadmap/design/HEADER_SPLIT.md`, утверждён).

- **#109 разделение заголовков выполнено** (#228 #234 #235 #237 #238): публичные заголовки в `<component>/include/snk/<component>/`, включать `#include <snk/...>`; SDK 0.2.0; проверка SDK-заголовков в CI блокирующая; самодостаточность 163 заголовков; `.git-blame-ignore-revs`. Хвосты: #236 снят (`scene_material_desc_api` удалён: описание материала живёт в render), #239 (абсолютные пути glfw в SDK, SameMinorVersion).
- #216 std140 в UBO исправлен (#231). Дизайны волны 0 этапа D утверждены: `TASK_SYSTEM.md`, `EDITOR_FRAMEWORK.md`, `DESC_SCHEMA.md` (новые issues #232, #233; EPIC-28 #166–#168 перенесён в этап D до #134).

**Этап D, волна 1 (влито 2026-10-18/19):** S0 #233 (#242, desc_resave --check в CI); EPIC-28 #166–#168 (#243, кеш по {tag,type}); RHI R0a/R0b/R0c (#244 null-бэкенд, #248 validation_driver + CI-проверка GL вне драйвера, #249 бенчмарк extract + эталонные PNG); R1 #127 (#251, ключи вариантов шейдеров и кеш материалов: ExtractRenderData 0.25 → 0.08 мс); task_system #132 (#245) и lifetime #133 (#247); схема desc #128 (#246) и generic ops #129 (#250, copy_to без UB).

**Этап D, волна 1–2 (влито 2026-10-19):** WORLD_CONTEXT PR-1 #110 (#253 `world_context`), PR-2 (#255 время в каждом контексте, level state удалён), PR-3 #111 (#261 `context_manager` и наборы, `level_manager` удалён); RHI R2 #115a (#254 usage-флаги, `render_targets::ensure`); ресурсы #134a (#252 адаптеры на `lane::compute`, колбэки на главном) и #134b (#262 граф зависимостей, `when_all`, циклы; `require_sync` только на главном); EDITOR_FRAMEWORK PR-1/PR-2 #136 (#256 `editor_context`/`editor_events`, #259 `selection_service`). Закрыты #111, #134.

**Влито далее (2026-10-19):** WORLD_CONTEXT PR-4 #113 (#264 `input_router`) и PR-5 #112 (#266 превью префаба — набор `preview:<tag>`); детерминированные снимки visual-smoke (#260: фиксированный dt, заморозка; эталоны пересняты, diff 0.000%); RHI R3 #115 (#257 render pass + кеш FBO; PNG 0.000%); SDK без абсолютных путей #239 (#265). Закрыты #112, #113, #115, #239. Дизайн обмена между мирами `docs/roadmap/design/WORLD_MESSAGING.md` утверждён (#268; W1–W5 = #269–#273).

**Влито 2026-10-19 (после W1):** W1 #269 (#274 канал набора), EDITOR PR-3 `dialog_service` (#267), RHI R4 #116 (#275 `pipeline_desc`), EDITOR PR-4 `job_service` на `ds::task_system` (#279), RHI R5a (#282 bind groups, `SNK_*`, кольцо UBO, SSBO костей), EDITOR PR-5 (#281 реестры панелей/действий), AI A0 (#285 схемы и `invoke(args)`), visual smoke блокирующий (#295), AI A1 #287 (#297 модуль `snk::command`), зависание тестов #300 (#303), EDITOR PR-6 #138 (#301 реестры инспектора и видов ассетов). Дизайн `AI_INTEGRATION.md` (#284) утверждён, stories #287–#294. Правило «агенты не собирают локально, только PR + CI» — `docs/agent/workflow/CI_PR.toon`.

**Влито 2026-10-19 (вечер):** WORLD_CONTEXT PR-6 (#278: убраны `scn::level`, `bind_res`, `scn::world`; API — `context_manager::level_set()`), W2 #270 (#309 «мир целиком»), W3 #271 (#312 слои ввода и области захвата UI), клавиши/раскладки #209 (#298), RHI R5b (#296: `MaterialParams` set 2, `render_context`; закрыты #117 #121 #212), Save/крестик #276 #286 (#299), hot reload по графу #263 #232 (#304), инспектор из схемы #130 (#308; эталон `checklist.png` обновлён по решению владельца), AI A2 #288 (#305: журнал лога, `log.read`, `job.*`, `dialog.list/answer`), CI-уровни (#310: draft — 5 быстрых проверок, ready/push — полный набор; см. `CI_PR.toon`).

**Влито 2026-10-20:** документы редактора #137 (#316), EPIC-55 light (#315) и camera (#329) через схему (2/3), #140 (#320), RHI R6b #125 (#318, вариант из экземпляра материала), AI A3 #289 (#317 захват кадра, лимиты 8192/32 Мп), граф ресурсов #311 (#324 обрезка рёбер), #314 (#323), W4 #272 (#319 цели камер по мирам), W5 #273 (#327 экранные якоря), RHI R7a (#328 `handle_pool`, хендлы текстур), R7b1 (#330 текстуры принадлежат драйверу, `destroy(handle)`, id драйвера в хендле), AI A6a #292 (#325 MCP-сервер только для чтения; #292 открыт до ручной проверки на демо — шаг 16 `DEMO.md`), гонка теста task_system #331 (#332). Новое правило в `CI_PR.toon`: публичные функции, которые зовут тесты/редактор, — с `SNK_API` (shared-сборки только в полном наборе CI).

**Влито 2026-10-20 (день):** эталон `checklist.png` с полями камеры (#336); RHI R7b2 (#335 `texture_id`), R7b3 (#334 реестр render targets), R7c (#339 `to_imgui(handle)`, мосты убраны, строгий pattern-scoped GL-гейт) — **R7 завершён, закрыты #118 #119**; схема desc: расширение (#337 null/never/`desc_ref`), material (#338, shininess пишется — закрыт #321), skybox (#340) — **EPIC-55 закрыт (#131)**; AI A4 (#341 команды чтения `scene.query`/`node.get`/`component.schema`/`asset.query`/`selection.get`, два security-ревью — закрыт #290); GLSL (#342 guard'ы include, ошибки, пин хеша вариантов — закрыты #120 #122; «явные ключи вариантов» отложены с #123). Новые issues: #343 (hot reload include-файлов шейдеров).

**Влито 2026-10-20 (вечер):** «предупреждения как ошибки» (#344, `SNK_WARNINGS_AS_ERRORS`, закрыт #258); хвосты: core (#345, #307; #306 — дубликат #331), ресурсы (#346, #326: рёбра вытесненных тегов, троттлинг; адаптеры бросают вместо null), рендер (#348: hot reload include-файлов #343, один enum режимов + wireframe в pipeline #277, `material_desc` переехал в render #236), редактор (#347: MCP-лимиты #333, отмена/ошибки задач #280 частично, одно поколение на правку #322 частично). Новые issues: #349 (освобождать заменённые программы), #350 (зацикливание `build_remap`), #351 (`resource_system::erase` + утечка при отмене импорта).

**Влито 2026-10-20 (поздно):** аудит этапа D — закрыты #229 #136 #139 #135 #110 и эпики #12–#18; стабилизация #5 закрыта (краш C не воспроизводится, санитайзеры зелёные). `editor_services` во владении `editor_system` (#353, вариант B — закрыт #322); wireframe — debug-вид вьюпорта редактора, кнопка на тулбаре, только камера редактора (#354, закрыт #352); алиас ресурса — ребро графа `original -> alias`, сигнал исходника снимает алиас и заново запускает импортёр (#356, вариант Б — закрыт #302); assimp опционален: `SNK_WITH_ASSIMP` (по умолчанию ON), CI job «Linux GCC no Assimp» (#355, закрыт #105); освобождение программ после hot reload (#359, закрыт #349); экспорт с пустым именем исходника (#358, закрыты #350 и #280); бенчмарк: ложный `-Warray-bounds` GCC 13 (#357). Эталоны visual smoke не менялись: кнопка Wireframe даёт 0.10–0.14 % на полных снимках редактора (порог 2 %), сцена 0.000 %.

**Влито 2026-10-20 (вечер, финал кода Фазы 0):** безопасность `vfs_resolver` — ограничение sandbox (`safe_path`), импортёр читает файлы модели только внутри её папки (#362, закрыт #361); `resource_system::erase` и откат отменённого импорта только по созданным им тегам (#360, закрыт #351); физический split заголовков: редактор (#364), драйверы и ImGui GL-бэкенд (#365, `snk_component_headers(SDK_INTERNAL)` — в SDK не ставятся) — **эпик #11 закрыт**, правило CONSTRAINT_21; нестабильный тест task_system (#367, закрыт #366). Новые issues: #363 (пути сохранения редактора мимо `safe_path`, P2).

**Код Фазы 0 завершён.** Этап C: открыты только задачи владельца — #55 (демо, включая шаг 16 — MCP #292), #57 (переписать историю git перед мержем в `main`; до этого замер размера и список путей), эпик #4 над ними. Этап D: #123 отложен до не-GL бэкенда. Хвосты вне этапов: #283 п.6 (кольцо per-view, под Vulkan), #363, A5 #291 ждёт undo #29 (M3). **Демо — по команде владельца**; перед ним запустить Release на `main`. Сценарий — `docs/agent/handoff/DEMO.md`.

**Осталось по этапу C:** #174; #209 клавиши; тест ключей кэша инспектора; #105 (ждёт EPIC-34); #239.

**Решение владельца — ресурсы слоями:** в ядре (`core/res`) базовые ресурсы, чтобы модели рисовались «из коробки» в любом новом проекте; редактор и игра добавляют шаблоны и переопределения; `res://` ищется проект → редактор → ядро.

**Этап D подготовлен:** план `docs/roadmap/STAGE_D_PLAN.md` (утверждён, §5); дизайны `RHI.md` и `WORLD_CONTEXT.md` утверждены (#114, #126 закрыты как выполненные; #119 разделён → #229). Код D — после #174 (волна 1: R0 null-бэкенд, #132/#133, S0 #233, EPIC-28).

**Дистрибуция:** эпик #217 (дизайн `docs/roadmap/design/DISTRIBUTION.md`, утверждён): игра как библиотека (`find_package(snake_sdk)`) и как `game.dll`-модуль редактора; DebugGame; только Windows; MSVC ≥ 14.44; долгосрочно — wasm-слой игрового кода (§7, spike #230). Первая story — spike EnTT между DLL #218.

Затем этап D (#12–#18) и вехи M1–M6 по ТЗ.

## 5. Ключевые issues

Всего заведено #4–#170 (полный список «ключ → номер» — `docs/agent/tracker/manifest.json`): 49 эпиков, 95+ stories, баги. Ссылки `**Issue:** #N` проставлены в `docs/epics/**/EPIC-*.md`, таблицы — в ARCHITECTURE_REVIEW §7 и CHIMERA_ROADMAP §5.

| Что | Issues |
|---|---|
| Хвосты этапов A/B | #4 |
| Стабилизация: баги фазы 0 (группирующий эпик) | #5 — исправленные закрыты со ссылкой на коммит; открытые: #79 (бывш. №16, ребро графа систем), #81 (A, свет в инспекторе), #82 (B, save теряет transform — потеря данных), #83 (C, редкий краш старта), #84 (D, мультимир), #169 (RT-теги без протокола) |
| Баги №1, №2 (merge overrides) | #64, #65 → эпик «Форматы данных» #7 |
| Этап C | #6 EPIC-29 сервисы/DLL (+#170 skinning_manager), #7 форматы данных, #8 EPIC-50 явные фазы ECS, #9 цикл кадра и player, #10 платформенный шов, #11 остаток EPIC-41 (#105–107) |
| Этап D | #12 world_context, #13 RHI шаги 1–4, #14 правила GLSL, #15 POD-пакеты рендера, #16 EPIC-55 схема desc, #17 EPIC-64 task_system, #18 каркас редактора |
| M1 Проект и игровой модуль | #19 EPIC-42, #20 EPIC-36, #21–#23 (EPIC-52/53/54) |
| M2 Данные | #24–#28 |
| M3 Документный редактор | #29–#38 |
| M4 / M5 / M6 / Этап Б | #39–#41 / #42–#45 / #46–#49 / #50–#52 |

Замороженные эпики (EPIC-31, 32, 33, 35, 40, 46, 47, 48) в Issues не заведены — помечены `frozen` в `docs/epics/INDEX.md`.

## 6. Как работать (договорённости)

- Процесс: DISCOVER → PLAN → CONFIRM (явное «да» владельца) → IMPLEMENT → VERIFY → REPORT (`docs/agent/workflow/`).
- Оркестрация (история до 2026-11-13; текущая — §0): реализацию отдавать Sonnet-агентам (эксперимент с Haiku завершён — владелец выбрал Sonnet); крупную работу делегировать в отдельных git worktree; **агент первым шагом делает `git switch -c <branch> aibranch`** (worktree по умолчанию стартует от `origin/main`). Изменения в основное дерево — cherry-pick/fast-forward после сборки и тестов.
- Корректность/конкурентность — отдельное ревью вторым агентом.
- Файлы с CRLF правятся только инструментом Edit (не python/sed с перезаписью).
- `closes #N` закрывает issue при мерже в `main` (PR теперь идут в `main`); до 2026-11-17 в `aibranch` закрывали вручную.
- Проверка через CI (решение владельца 2026-10-18): агент пишет код в ветке `wip/<issue>-<slug>` от `main`, пушит её и открывает **draft PR в `main`** (PR-прогоны берут кэш компиляции из `main`). Локально не собирает. Оркестратор следит за CI PR, ревьюит, затем переводит PR из draft в ready и сливает его в `main` через GitHub **обычным merge-коммитом, не squash** (решение владельца 2026-12-23; ветка удаляется автоматически настройкой репозитория). Удалять ветки из сессии нельзя — git-прокси обрывает push с удалением. CI покрывает Linux GCC/Clang/ASan/TSan/shared, Windows MSVC Debug/Release, headless smoke с проверкой кадра (`check_smoke.sh`).
- Ревью и мерж (владелец 2026-10-18): заметные PR — независимое ревью вторым агентом (только `git show/diff`, без checkout в общем дереве), находки — обратно автору-агенту; PR с чистым ревью и зелёным CI мержится. CodeRabbit не используется (решение владельца: ревью делают сабагенты оркестратора; бесплатный CodeRabbit — ≤1 ревью/час, вручную). Если PR тестировался на старой базе и пересекается с новыми мержами — вмержить `main` в ветку и дождаться CI. CI теперь покрывает и Windows MSVC Shared.
- CI (#830, подробно — `CI_PR.toon`): на каждом PR — Plan + 6 быстрых job'ов + CI summary (required: Plan, CI summary, 6 быстрых); Linux GCC Shared — только на не-draft PR, меняющих заголовки/CMake/`.github`, и на push; Windows MSVC Shared+PCH — на push и на не-draft PR, меняющих CMake/пресеты/`.github` (#2066). TSan, SDK-пакеты, Windows package и бенчмарк — `nightly.yml`. Расписание срабатывает только из ветки по умолчанию (`main`); владелец её не меняет (2026-11-13). С переездом на `main` (2026-11-17) ночной прогон идёт по расписанию (23:37 UTC); вручную (Actions → Nightly → Run workflow, по умолчанию `main`) — перед релизом. Красный прогон — тот же P0-issue «Nightly CI red».
- Проверка перед пушем в `main` (если что-то правится прямо там): сборка + `unit_tests` + headless-запуск `smoke_level`.
- Коммиты оканчиваются строками `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>` и `Claude-Session: <url сессии>`.

## 7. Окружение облачной сессии (контейнер эфемерный — восстанавливать)

```bash
git submodule update --init --depth 1            # кроме projects/sandbox/res/samples (update = none; CI берёт из него только card/, #1197)
sudo apt-get install -y libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl-dev \
     ccache xvfb libgl1-mesa-dri xdotool imagemagick
cmake --preset ci-linux-gcc-debug                 # build/ci-linux-gcc-debug; ccache и PCH включены самим CMake (#180)
cmake --build build/ci-linux-gcc-debug --target editor unit_tests && build/ci-linux-gcc-debug/unit_tests
tools/run_headless.sh --editor build/ci-linux-gcc-debug/Editor/editor --seconds 25 --shot headless_out/smoke.png -- --set editor/startup_level levels/smoke_level.desc
```
Скорость сборки (#180) — опции CMake, поэтому одинаково для локальной сборки, IDE и CI: `SNK_COMPILER_CACHE=AUTO|ON|OFF`
(ccache, на Windows sccache; свой `CMAKE_<LANG>_COMPILER_LAUNCHER` имеет приоритет) и `SNK_PCH=AUTO|ON|OFF` (общий PCH
`cmake/pch/snk_pch.h`; AUTO = ON, кроме MSVC с кэшем — sccache не кэширует `/Yu`). Пресеты `ci-*` в `CMakePresets.json` — ровно
конфигурации из `.github/workflows/build.yml` (`ci-linux-{gcc-debug,clang-debug,asan,tsan,coverage,shared}`,
`ci-windows-msvc-{debug,release}`); `ci-linux-clang-debug` собирается с `SNK_PCH=OFF` (ловит include, спрятанные PCH).
Лёгкая проверка без PCH: `cmake --preset dev-debug -DSNK_PCH=OFF`. Каталог кэша контейнера: `CCACHE_DIR=/home/user/.ccache`.
Старые сборки без пресетов (`cmake -S . -B build/linux ...`) работают как раньше.
Санитайзеры: пресеты `ci-linux-asan` / `ci-linux-tsan` (или `-DSNK_SANITIZE=address|thread`). Покрытие — job `coverage` в `.github/workflows/build.yml` (пресет `ci-linux-coverage`).
