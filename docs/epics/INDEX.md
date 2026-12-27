# Epics Index

> Задачи ведутся в GitHub Issues: https://github.com/Prorok1015/OpenGL_Engine/issues (номер эпика указан как `(#N)`). Полный манифест: [`../agent/tracker/manifest.json`](../agent/tracker/manifest.json). Эпики без номера EPIC (этапы C/D фазы 0) перечислены в [ARCHITECTURE_REVIEW.md](../roadmap/ARCHITECTURE_REVIEW.md) §7, эпики «Химеры» — в [CHIMERA_ROADMAP.md](../roadmap/CHIMERA_ROADMAP.md) §5.

## Themes

| Theme | Folder | Описание |
|---|---|---|
| Editor Features | [editor/](editor/) | UI-панели, инструменты, pipeline ассетов (первое поколение) |
| Desc-Driven Architecture | [desc-driven/](desc-driven/) | Переход к world_desc как источнику правды |
| Prefab-First | [prefab-first/](prefab-first/) | Замена prototype-десков на prefab-иерархию; type-safe редактор |
| Render Migration | [render-migration/](render-migration/) | Переход к data-driven конвейеру: экстракторы → render pass'ы → удаление renderer_3d |
| Render | [render/](render/) | Вид игры из коробки: тени, частицы, свет, материалы |
| Infrastructure | [infrastructure/](infrastructure/) | Логгер, профайлер, сборка, инструменты разработки |
| Runtime | [runtime/](runtime/) | Рантайм-системы игры: анимация и таймлайны |

---

## All Epics

### Editor Features

| ID | Title | Status |
|---|---|---|
| [EPIC-01](editor/EPIC-01.md) | Gizmo — трансформация объектов в вьюпорте | done |
| [EPIC-02](editor/EPIC-02.md) | Inspector — динамическая инспекция компонентов | done |
| [EPIC-03](editor/EPIC-03.md) | Asset Browser — просмотр и импорт ассетов | done |
| [EPIC-04](editor/EPIC-04.md) | Scene Save/Load — сохранение и управление сценами | done |
| [EPIC-05](editor/EPIC-05.md) | Entity Management — продвинутые операции над сущностями | done |
| [EPIC-06](editor/EPIC-06.md) | Рефакторинг и чистка кодовой базы редактора | done |
| [EPIC-07](editor/EPIC-07.md) | Material & Shader Editor (#35) | in progress |
| [EPIC-15](editor/EPIC-15.md) | Command Pattern — Undo/Redo (#29) | done |
| [EPIC-22](editor/EPIC-22.md) | Asset Import Pipeline — импорт 3D-моделей в проект | done |
| [EPIC-24](editor/EPIC-24.md) | Async Editor Operations — асинхронные операции редактора | done |
| [EPIC-25](editor/EPIC-25.md) | Prefab Editor — автономное редактирование prefab-ассетов (#30) | in_progress |
| [EPIC-26](editor/EPIC-26.md) | Shader Desc — шейдеры как desc-ресурсы (#36) | done |
| [EPIC-27](editor/EPIC-27.md) | Texture Desc — полноценная система текстурных дескрипторов (#37) | planned |
| [EPIC-30](editor/EPIC-30.md) | Editor Code Review — баги, производительность, реорганизация | done |
| [EPIC-34](editor/EPIC-34.md) | Editor Model Importer — расширение и упрощение (#38) | planned |
| [EPIC-36](editor/EPIC-36.md) | Editor VFS Protocol — `edt://` для ресурсов редактора (#20) | planned |
| [EPIC-40](editor/EPIC-40.md) | Icon Font Integration — иконочный шрифт для UI редактора | frozen — низкий приоритет для «Химеры» |
| [EPIC-42](editor/EPIC-42.md) | Workspace & Game Project System — разделение движка и игровых данных (#19, переработан по ADR-02) | planned |
| [EPIC-60](editor/EPIC-60.md) | Autosave & Recovery — автосохранение несохранённых документов в `cache://autosave/` и восстановление после сбоя (#32: #1186, #1187, #1188) | in_progress |
| [EPIC-62](editor/EPIC-62.md) | Import Settings: `.resource` importer/settings (#34: #1193) | in_progress |
| [EPIC-77](editor/EPIC-77.md) | Mesh Modeller — полноценный моделлер в редакторе: полигональный меш, инструменты, сохранение в `*.geom.desc` (#1007) | design |
| [EPIC-82](editor/EPIC-82.md) | Nested Editing — редактор из контекста правит экземпляр, из браузера ассетов — ассет; крошки, верхняя панель, override'ы материала (#1397) | design |
| [EPIC-84](editor/EPIC-84.md) | Поиск по редактору и камера агента — один индекс поиска с источниками, поле поиска, команды агента, камера агента (#1509) | design |

### Desc-Driven Architecture

| ID | Title | Status |
|---|---|---|
| [EPIC-08](desc-driven/EPIC-08.md) | Desc-Driven Core Infrastructure | done |
| [EPIC-09](desc-driven/EPIC-09.md) | Scene Editing Operations | done |
| [EPIC-10](desc-driven/EPIC-10.md) | Inspector & Hierarchy Redesign | done |
| [EPIC-11](desc-driven/EPIC-11.md) | Editor Camera & Render Targets | done |
| [EPIC-56](desc-driven/EPIC-56.md) | Data Documents & Schema Inspector — документы данных `is_document`, инспектор из схемы, словари, reorder, типизированный пикер ссылок (#26) | done |
| [EPIC-58](desc-driven/EPIC-58.md) | Data Versioning & Migration — версии форматов, явная миграция проекта с бэкапом и отчётом (#28) | design |
| [EPIC-79](desc-driven/EPIC-79.md) | Desc Binary Data — большие числовые данные desc (вершины, индексы) в двоичном файле рядом с desc (#1068) | design |

### Prefab-First

| ID | Title | Status |
|---|---|---|
| [EPIC-12](prefab-first/EPIC-12.md) | Model Importer → Prefab Output | done |
| [EPIC-13](prefab-first/EPIC-13.md) | Remove Prototype Descs | done |
| [EPIC-14](prefab-first/EPIC-14.md) | Component UI Registry — type-safe editor | done |
| [EPIC-33](prefab-first/EPIC-33.md) | Skinning & Animation Refactoring — префаб-совместимая архитектура | frozen — функциональная часть готова, остальное заморожено: карточной игре не нужен skinning v2 |

### Infrastructure

| ID | Title | Status |
|---|---|---|
| [EPIC-23](infrastructure/EPIC-23.md) | Logger Migration — spdlog Integration | done |
| [EPIC-28](infrastructure/EPIC-28.md) | Resource Cache — кеш по тегу + типу ресурса (#25) | planned |
| [EPIC-29](infrastructure/EPIC-29.md) | Service Layer Refactoring — удаление game_system, единый паттерн сервисов (#6, переопределён: «сервисы и готовность к DLL») | planned |
| [EPIC-31](infrastructure/EPIC-31.md) | Assert System — информативные ассерты с диалогом и стек-трейсом | frozen — ассерты выполнены в фазе 0 (этап B), диалог заморожен |
| [EPIC-32](infrastructure/EPIC-32.md) | External Assert Dialog — отдельный процесс для ассерт-диалога (lowest priority) | frozen — низкий приоритет для «Химеры» |
| [EPIC-35](infrastructure/EPIC-35.md) | Engine Model Importer Adapter — модернизация для runtime/mods | frozen — низкий приоритет для «Химеры» |
| [EPIC-37](infrastructure/EPIC-37.md) | Unit Test Coverage — аудит, исправления, расширение | done |
| [EPIC-38](infrastructure/EPIC-38.md) | res::tag — std::formatter и ostream support | done |
| [EPIC-39](infrastructure/EPIC-39.md) | Performance Profiling Infrastructure — замеры производительности | done |
| [EPIC-41](infrastructure/EPIC-41.md) | CMake Build System — продакшн-качество сборки (#11, остаток) | planned |
| [EPIC-43](infrastructure/EPIC-43.md) | Memory Allocators — система управления памятью движка | done |
| [EPIC-44](infrastructure/EPIC-44.md) | Memory Profiling & Container Aliases — трекинг памяти и удобные контейнеры (#49) | planned |
| [EPIC-46](infrastructure/EPIC-46.md) | Tracy Profiler Integration — внешний профайлер для детального анализа | frozen — низкий приоритет для «Химеры» |
| [EPIC-47](infrastructure/EPIC-47.md) | ds::string_id — хешированные идентификаторы строк | frozen — низкий приоритет для «Химеры» |
| [EPIC-49](infrastructure/EPIC-49.md) | Engine Componentization & Module Wiring — чистое разделение на компоненты | done |
| [EPIC-57](infrastructure/EPIC-57.md) | Asset Identity & Database — постоянный ID ассета (`.resource`), база ассетов, обратные зависимости (#27) | design |
| [EPIC-71](infrastructure/EPIC-71.md) | Cook & Package — обход и проверка ресурсов, пак, упаковка игры (#46) | design |
| [EPIC-72](infrastructure/EPIC-72.md) | SDK & Project Upgrade — пример расширения, обновление проекта, установленный и локальный редактор (#47) | design |
| [EPIC-73](infrastructure/EPIC-73.md) | Diagnostics & Docs — метрики кадра, памяти и задач в редакторе, контекст операции в логах (#48, часть #49) | design |
| [EPIC-80](infrastructure/EPIC-80.md) | Game Code in wasm Sandbox — один исходник игры: песочница wasm / нативная DLL / нативный статический (#1084) | idea |

### Runtime

| ID | Title | Status |
|---|---|---|
| [EPIC-65](runtime/EPIC-65.md) | Runtime Images & Texture Budget — учёт памяти текстур, предел загрузок в кадр, LRU-бюджет видеопамяти, общая заглушка, изображения во время работы, уменьшенные варианты (#40) | design |
| [EPIC-68](runtime/EPIC-68.md) | Fonts & Text — FreeType + SDF: шрифт как ресурс, SDF-атлас, текст на экране и в 3D, перенос строк, многоточие, DPI 100/150 % (#43) | design |
| [EPIC-75](runtime/EPIC-75.md) | Audio — звук на miniaudio: короткие звуки, музыка без дублирования, категории громкости в настройках игрока, импорт и прослушивание в редакторе (#51) | design |
| [EPIC-76](runtime/EPIC-76.md) | Localization — строковые таблицы как desc, выбор языка без перезапуска, подстановки и множественные числа, привязка в UI, диагностика (#52) | design |
| [EPIC-83](runtime/EPIC-83.md) | Универсальная анимационная система — таймлайн с дорожками «адрес поля + ключи + интерполяция» для любых полей, события, tween'ы; поглощает EPIC-74 (#1471) | design |
| [EPIC-67](../roadmap/design/UI_SURFACES.md) | UI-поверхности — миры и связки вывода в 3D-мире: `world_display` выводит мир оверлеем или на материал меша, атлас камер в общей цели, `embedded_world`, ввод курсор / луч → UV → viewport, якоря, 9-slice, списки 1000 карт; ADR-09 ред. 2 (#42) | design |

### Render

| ID | Title | Status |
|---|---|---|
| [EPIC-86](render/EPIC-86.md) | Визуал из коробки — тени, частицы, освещение, базовые шейдеры (#569) | planned |

### Render Migration

| ID | Title | Status |
|---|---|---|
| [EPIC-16](render-migration/EPIC-16.md) | Data Contracts — контракты данных рендера | done |
| [EPIC-17](render-migration/EPIC-17.md) | Extractor Layer — слой экстракторов | done |
| [EPIC-18](render-migration/EPIC-18.md) | Render Passes — конкретные проходы рендеринга | done |
| [EPIC-19](render-migration/EPIC-19.md) | Pipeline Wiring — подключение конвейера | done |
| [EPIC-20](render-migration/EPIC-20.md) | Game Loop Migration — миграция игрового цикла | done |
| [EPIC-21](render-migration/EPIC-21.md) | Legacy Renderer Removal — удаление renderer_3d | done |
| [EPIC-45](render-migration/EPIC-45.md) | Render Pipeline Optimization — оптимизация экстракции и рендер пассов (поглощён #15) | planned |
| [EPIC-48](render-migration/EPIC-48.md) | Skeleton & Skinning Pipeline v2 — desc-driven скелет + GPU batching | frozen — низкий приоритет для «Химеры» (карточной игре skinning v2 не нужен) |
| [EPIC-85](render-migration/EPIC-85.md) | Пайплайн рендера из данных проекта — `*.pipeline.desc`: проходы, цели, порядок, фильтр; виды {мир, камера, пайплайн, цель} для UI-поверхностей (#1615) | design |

---

## Dependency graph

```
EPIC-08 (Core Infra)
  ├── EPIC-09 (Scene Editing Ops)
  │     └── EPIC-05 (Entity Management)
  │     └── EPIC-15 (Undo/Redo)
  ├── EPIC-10 (Inspector/Hierarchy)
  │     └── EPIC-07 (Material Editor)
  ├── EPIC-11 (Editor Camera)
  └── EPIC-06 (Refactoring)  ← после 08-11

EPIC-08 + EPIC-09 (Prefab Infra)
  └── EPIC-12 (Model Importer → Prefab)
        └── EPIC-13 (Remove Prototype Descs)
EPIC-08 + EPIC-10 (Inspector)
  └── EPIC-14 (Component UI Registry)

EPIC-23 (Logger → spdlog)  ← standalone, no deps

EPIC-24 (Async Editor Ops)  ← standalone

EPIC-12 + EPIC-13 (Prefab Model)
  └── EPIC-33 (Skinning & Animation Refactoring)

EPIC-82 step (c) #1403 (instance materials)  ← related, not a dependency
EPIC-33 / EPIC-48 (frozen)
  └── EPIC-83 (Universal Animation, #1471)  ← US-83-C moves the skeleton onto it
        └── UI tweens come for free on EPIC-67 (#42) elements (prefabs)

EPIC-22 (Asset Import Pipeline)
  └── EPIC-34 (Editor Model Importer — расширение и упрощение)
        └── EPIC-35 (Engine Model Importer Adapter — модернизация)

EPIC-36 (Editor VFS Protocol edt://)  ← standalone, no deps
  └── EPIC-42 (Workspace & Game Project System)  ← depends on EPIC-36

EPIC-37 (Unit Test Coverage)  ← standalone, no deps

EPIC-38 (res::tag formatter)  ← standalone, no deps

EPIC-39 (Performance Profiling)  ← depends on EPIC-23 (Logger) — done
  └── EPIC-46 (Tracy Profiler Integration)  ← depends on EPIC-39

EPIC-40 (Icon Font)  ← standalone, no deps

EPIC-41 (CMake Build System)  ← standalone, no deps
  └── US-41-7 координируется с EPIC-34 US-34-8 (assimp_importer)

EPIC-43 (Memory Allocators)  ← standalone, мотивация из EPIC-39 (Profiling)
  ├── EPIC-44 (Memory Profiling & Container Aliases)  ← depends on EPIC-43
  └── EPIC-45 (Render Pipeline Optimization)  ← depends on EPIC-43, EPIC-39

EPIC-47 (ds::string_id)  ← standalone, no deps

EPIC-49 (Componentization & Module Wiring)  ← координируется с EPIC-41 (CMake) + EPIC-29 (Service Layer)
  net-new: public/private границы, scene↔render развязка, тяжёлые заголовки, depends_on/топосорт, frame-stage реестр

EPIC-33 (Skinning & Animation Refactoring)
  └── EPIC-48 (Skeleton & Skinning Pipeline v2)  ← depends on EPIC-33, EPIC-45

EPIC-25 (Prefab Editor)  ← после EPIC-12, 13, 14, 22
EPIC-26 (Shader Desc)    ← после EPIC-08
  └── EPIC-07 (Material Editor)  ← после EPIC-26

EPIC-16 (Data Contracts)
  └── EPIC-17 (Extractor Layer)
        └── EPIC-18 (Render Passes)
              └── EPIC-19 (Pipeline Wiring)
                    └── EPIC-20 (Game Loop Migration)
                          └── EPIC-21 (Legacy Renderer Removal)
```
