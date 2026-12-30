# Приёмка этапа А: протокол AC01–AC06

**Issue:** [#48](https://github.com/Prorok1015/OpenGL_Engine/issues/48) (EPIC-73)
**Срез:** main @b41f5bbc, 2026-12-24. AC01, AC06, PRJ06, BLD01, BLD02 и SAV01 пересмотрены на коммите выпуска 0.3.0, main @9c34b686, 2026-12-25. Статусы и номера строк верны для своего среза; при изменении кода их нужно пересматривать.
**Основание:** `docs/roadmap/CHIMERA_ROADMAP.md` §3 (требования), §5 (вехи), `docs/roadmap/design/UI_SURFACES.md` §13 (GUI01–05, AC04). Исходного текста ТЗ в репозитории нет, поэтому требование здесь — это его пересказ в этих документах. Статусы из §3 роадмапа устарели и не использовались.

## 1. Итог

| Критерий | Статус | Что осталось |
|---|---|---|
| AC01 внешний проект, модуль, стартовая сцена | закрыто | — |
| AC02 карты, пак, правила без ручного JSON | закрыто | — |
| AC03 стол, камера, префаб карты, два экземпляра | закрыто | — |
| AC04 набор UI-префабов и тестовая сцена в sandbox | закрыто | — |
| AC05 игровая сессия с генератором | закрыто | — |
| AC06 упакованная игра в чистом каталоге | закрыто | компьютер без Visual Studio — вручную, §5 |

Требования этапа А: 39. Закрыто 37, частично 2, нет 0.

| Группа | Закрыто | Частично | Нет |
|---|---|---|---|
| Проект и поставка | PRJ02, PRJ03, PRJ04, PRJ05, PRJ06, BLD01, BLD02 | PRJ01 | — |
| Данные и расширения | DSC01, DSC02, DSC03, DSC04, DSC05, DSC06, DAT01 | — | — |
| Редактор | EDT01, EDT02, EDT03, AST02, AST03, SCN01, SCN02, SCN03, SCN04, SCN05, SCN06 | AST01 | — |
| Runtime | RUN01, RUN02, RUN03, TSK01, IMG01, SAV01, DIA01 | — | — |
| Игровой UI | GUI01, GUI02, GUI03, GUI04, GUI05 | — | — |

## 2. Как читать доказательства

- **Закрыто** — поведение проверяет тест или шаг CI. Код без теста — не больше чем «частично». Ручные шаги из §5 статус не меняют, но без них этап не принят.
- Тесты лежат в `tests/`, имя файла дано без папки. Номер строки верен для среза, при расхождении искать по имени теста. Файлы `module_dll/…` собираются только с общей библиотекой движка: это Windows MSVC Debug, Coverage, ASan+UBSan и no Assimp на каждом PR и обе задачи ABI, но не Linux Clang Debug.
- Метки шагов CI:
  - **PR** — шесть быстрых задач `build.yml` на каждом PR, кроме PR только из документации. Юнит-тесты идут в пяти из них, в том числе на Windows MSVC Debug.
  - **ABI** — Linux GCC Shared и Windows MSVC Shared+PCH: пуш в main и готовые к ревью PR, которые трогают заголовки, CMake, `.github` или шаблон проекта.
  - **ночь** — `nightly.yml`; пакет Windows (`windows-package.yml`) собирается ночью и при выпуске.
- Почти все тесты работают без окна, на нулевом рендере. Настоящий GL в CI — программный Mesa под Linux. Реальные видеокарта, мышь и окно Windows не проверены нигде.
- **Состояние CI:** на коммите выпуска 0.3.0 (9c34b686) зелёная вся [ночь 51712782704](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/51712782704), вместе с проверкой пакета Windows и упаковкой игры на Linux.
- **Условие выпуска:** выпуск делается с коммита, на котором ночь зелёная. `release.yml` этого сам не проверяет, проверяет тот, кто выпускает.

## 3. Критерии приёмки

### AC01. Внешний проект, игровой модуль, стартовая сцена (source-сборка) — закрыто

- Весь сценарий на Linux: `build.yml:1005` «One project in the installed editor and in the build tree's editor», ABI (`tools/ci/check_two_editors.py`). Проект из шаблона лежит вне репозитория. Редактор собирает `game` (Build Game), загружает его и стартовый уровень; в Play за 60 кадров система `game::spin` поворачивает узел на 90°. Правка сохраняется, поворот из Play в файл не попадает, ошибок в журнале нет. Так проходят и установленный редактор, и собранный из исходников.
- Проект вне репозитория, картинка сверяется с эталоном: `build.yml:1637` «Smoke run (project outside the repository)», PR. Модуля в этом проекте нет.
- Модуль sandbox собирается против SDK, редактор загружает его и уровень без ошибок: `build.yml:818` «The sandbox's game module against the build tree SDK», ABI, Linux.
- Модуль из папки проекта: `module_dll/app_module_dll_tests.cpp:708` a_project_module_runs_from_a_copy_and_its_build_output_stays_free. Отклонённая сборка модуля не роняет редактор: `module_dll/edt_play_reload_dll_tests.cpp:652` a_refused_build_leaves_an_editor_that_plays_a_level_without_it_and_goes_away.

- Windows: редактор из пакета, модуль из шаблона, собранный `cmake`, Play, правка, сохранение: `tools/ci/check_windows_package.sh`, раздел 7, ночь ([51712782704](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/51712782704)).

**Вручную:** Build Game на Windows, §5, шаг 3. Первый Play нового проекта показывает вращающийся куб (#1837).

### AC02. Карты, пак и правила как данные — закрыто

- Весь сценарий: `module_dll/edt_game_data_dll_tests.cpp:168` cards_a_pack_and_rules_are_made_in_the_inspector_saved_and_read_back. Типы объявляет игровой модуль: карта (строка, число, enum), пак (список ссылок на карты), правила (словарь чисел). Файлы создаёт редактор, значения вводятся щелчками и клавиатурой в инспекторе, после сохранения новый документ читает те же данные. JSON руками не пишется.
- Карту удалили или переименовали вне редактора: `module_dll/edt_game_data_dll_tests.cpp:204` a_pack_whose_card_is_deleted_or_renamed_outside_the_editor_shows_the_problem_at_the_card.
- Правка документа модуля доходит до игры: `module_dll/edt_game_config_dll_tests.cpp:124` a_save_of_the_config_document_reaches_the_game_and_a_dropped_edit_does_not.
- Где идут: все задачи с общей библиотекой движка (§2), в том числе Windows MSVC Debug на каждом PR.
- Замечания:
  - список файлов в окне выбора — тестовый каталог, собранный с диска, а не настоящая база ассетов;
  - ошибка о пропавшей карте проверена в окне документа, не в Problems;
  - словарь может быть только у типа, описанного в C++: схема без C++-типа с полем-словарём отклоняется с понятной ошибкой.

### AC03. Стол, камера, префаб карты, два экземпляра — закрыто

- Весь сценарий одним тестом: `edt_agent_invariant_tests.cpp:2011` Acceptance_ATableACameraAndTwoCards_SurviveUndoSaveReopenAndPlay, PR: пять задач с юнит-тестами. Целый редактор с проектом в папке, команды те же, что у меню и агента: стол, камера, карта; префаб карты из узла сцены; второй экземпляр; у каждого своя правка. Отмена до пустого уровня и повтор до конца, `file.save`, открыть другой уровень и вернуться, Play и Stop. В Play каждая карта стоит на своём месте со своей правкой; файл после Play не изменился.
- Создание префаба: SCN02. Разные правки экземпляров: `edt_scene_commands_tests.cpp:850` values_written_inside_an_instance_and_back. Правка префаба и Apply: `edt_prefab_document_edit_tests.cpp:288` Apply_WritesTheFile_AndTheDocumentIsCleanAgain.
- Замечание: картинку этой сцены и работу мышью в окне сцены тест не проверяет, это шаг 5 в §5. Перезапуска процесса в тесте нет: уровень открывается заново в том же редакторе.

### AC04. Набор UI-префабов и тестовая сцена в sandbox — закрыто

Объём изменён владельцем 2026-12-23: вместо экранов коллекции и скрещивания «Химеры» — базовый набор UI-префабов в SDK и тестовая UI-сцена в `projects/sandbox`; экраны «Химеры» собираются позже в проекте игры (#1638, `UI_SURFACES.md` §13).

- Набор `core/res/ui/` (`engine://ui/…`): `ui_kit_prefab_tests.cpp:64` EveryPrefabOfTheKit_IsBuiltThroughTheEngineProtocol_AndLaidOutWithoutProblems, PR.
- Сцена `ui_scene.desc` на 1920×1080 и 1280×800 при 100 и 150 %: `ui_sandbox_scene_tests.cpp:42` TheScene_FitsBothResolutions_AtBothScales, PR. Эталонные картинки: `fnt_ui_scene_golden_tests.cpp:162` UiScene_1920x1080_100, `fnt_ui_scene_golden_tests.cpp:177` UiScene_1280x800_150 и ещё две, шаг `build.yml:383` «Run the GL picture tests», PR, Linux, программный GL.
- Ввод: `ui_sandbox_scene_tests.cpp:233` TheGrid_ScrollsByTheWheel_WithAFewLiveCards, `ui_sandbox_scene_tests.cpp:198` TheDialog_OpensFromItsButton_KeepsThePointer_AndCloses, `ui_sandbox_scene_tests.cpp:113` ButtonStates_FocusMovesByPresses_AndEscapeTakesItAway, PR.
- Монитор и HUD на одной сцене (`ui_room.desc`), у каждого свой ввод: `ui_sandbox_scene_tests.cpp:281` APressOnTheMonitorsSlot_PutsTheCardChosenInTheHudThere, `ui_sandbox_scene_tests.cpp:297` ACardDraggedOnTheMonitor_FollowsTheCursor_GoesIntoTheSlot_AndReturnsHome, `ui_sandbox_scene_tests.cpp:341` UnderAHudDialog_TheMonitorHearsNothing, PR.
- Замечания: перетаскивание между мирами — #1806; плавность прокрутки 1000 карт в настоящем окне — вручную, §5, шаг 11.

### AC05. Игровая сессия с генератором — закрыто

- Меню, раунд, результат, новый раунд игры из DLL в Play: `module_dll/edt_play_reload_dll_tests.cpp:285` a_game_goes_menu_round_result_and_a_new_round_through_request_level_in_play.
- Профиль игрока не тронут: `edt_play_session_tests.cpp:2000` user_is_a_fresh_play_profile_while_playing, `edt_play_session_tests.cpp:2079` a_save_made_through_gs_saves_in_play_stays_in_the_play_profile_and_its_tickets_end_with_the_session.
- Документ после Play прежний: `edt_play_session_tests.cpp:755` stop_brings_the_editor_back_as_it_was_before_play.
- Уровень с тестовым генератором, `projects/sandbox/res/levels/generator.desc`: ожидание и результат — `ui_sandbox_generator_tests.cpp:73` Create_Waits_ThenPutsTheNewPictureInThePlaceOfTheOld, ошибка и повтор — `ui_sandbox_generator_tests.cpp:94` ARefusal_IsToldAndKeepsThePicture_AndRetryAsksForTheSameOne, конец уровня посреди запроса — `ui_sandbox_generator_tests.cpp:119` TheEndOfTheLevelWhileItWaits_DropsTheRequestAndThePicture.
- Play этого уровня в редакторе: картинка показана, файлы проекта и профиль игрока прежние по хешу: `build.yml:809` «A Play session with the generator changes no project file and no profile», ABI, Linux.

- Замечания: сети в этапе А нет, AC05 проходит с тестовым генератором без неё; сетевой слой #571 — после этапа А (решение ведущего 2026-12-23). Уровень руками — §5, шаг 14.

### AC06. Упакованная игра в чистом каталоге — закрыто

- Игру упаковывает редактор: Build → Package Game... или `editor --headless --package` (BLD02).
- Windows: редактор из пакета упаковывает проект из шаблона, игра запускается из новой папки без окна: `tools/ci/check_windows_package.sh`, раздел 8, шаг `windows-package.yml:298` «Unpack and check the package», ночь ([51712782704](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/51712782704)).
- Linux: установленный редактор упаковывает игру, она работает из новой папки с настоящим GL (Mesa), картинка проверяется, игра сама закрывается через `scn::request_quit`: `nightly.yml:656` «Package a game with the installed editor and run it», `tools/ci/check_linux_package.sh`, ночь.
- Игра, в которой модуль отвергнут, завершается с ошибкой, и упаковка её не принимает (#1870).
- На машинах CI стоит Visual Studio, поэтому компьютер без неё — только вручную, §5, шаг 12.

**Вручную:** чистый компьютер, окно и картинка на Windows, сохранение между запусками, §5, шаги 12, 13 и 16.

## 4. Требования

### Проект и поставка

**PRJ01 создать, открыть, закрыть, недавние — частично**
- Создание: `prj_create_tests.cpp:56` Create_FromTheShippedTemplate_OpensWithItsNameAndThisEngine, `edt_project_menu_tests.cpp:267` NewProject_IsMadeFromTheTemplateAndOpened.
- Открытие: `edt_project_menu_tests.cpp:145` OpenProject_StartsAnEditorOnTheManifestAndExits, `edt_project_menu_tests.cpp:182` OpenProject_WithUnsavedChanges_NeedsTheirFate. Запуск второго редактора в тестах подменён.
- Недавние: `edt_recent_projects_tests.cpp:47` Remember_IsReadBackMostRecentFirst, `edt_project_menu_tests.cpp:363` RecentProject_StartsAnEditorOnItAndExits.
- Осталось: команды «закрыть проект» нет (#1908). Сейчас проект меняют через Open Project или выходом из редактора.

**PRJ02 манифест — закрыто**
- Все поля: `prj_manifest_tests.cpp:49` Parse_FullManifest. Стартовая сцена: `prj_manifest_tests.cpp:261` Parse_StartSceneMustBeAResTagInsideTheProject. Корни: `prj_manifest_tests.cpp:168` Parse_ContentRootsMustStayInsideTheProject. Версия движка: `prj_project_tests.cpp:129` Open_ComparesTheEngineVersion. Модули: `core_project_modules_tests.cpp:448` a_compiled_in_module_named_by_the_manifest_is_loaded.
- Платформы: упаковка отказывает, если текущей нет в `platforms`: `edt_game_package_tests.cpp:206` RefusalsBeforeAnythingIsBuilt.

**PRJ03 каталоги user, cache, build, save — закрыто**
- `res_mount_tests.cpp:153` ProjectMountTable_EngineUnderTheContentRootsFirstOnTop, `res_mount_tests.cpp:210` CacheAndUser_ResolveAndStoreInTheirDirectories, `res_mount_tests.cpp:262` ShippingMounts_RefuseWritesToTheProjectAndTheEngine_AcceptUserAndMemory, `edt_data_protocol_tests.cpp:97` ShippedEditorData_HoldsIconsAndTemplates_ResRootDoesNot.
- Игра не меняет защищённую от записи папку проекта: `build.yml:468` «Game host headless run», PR, Linux.

**PRJ04 слой движка и SDK — закрыто**
- Слой ресурсов: `res_mount_tests.cpp:90` ProjectLayer_OverridesEngineAndFallsBack, `res_mount_tests.cpp:108` ReadOnlyMount_RefusesStoreAndKeepsServing.
- Установленный SDK, сборка потребителя: `nightly.yml:549` «Build and run the consumer against each engine», ночь; Windows — `tools/ci/check_windows_package.sh`, ночь.
- Установленный редактор сам находит свой SDK, собирает против него игровой модуль и загружает его: `build.yml:964` «One project in the installed editor and in the build tree's editor», ABI, Linux.
- Чужая раскладка типов отклоняется: `module_dll/app_module_dll_tests.cpp:977` a_library_built_against_other_layouts_is_not_loaded.
- Замечание: то же на Windows проходит в проверке пакета, ночь ([51712782704](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/51712782704)).

**PRJ05 версии движка и форматов — закрыто**
- `prj_version_tests.cpp:74` Action_PerMatchWithAndWithoutTheMismatchFlag, `edt_engine_version_prompt_tests.cpp:123` OpenAnyway_IsNotOfferedForANewerProject, `prj_manifest_tests.cpp:145` Parse_Format2_KnowsTheMigrationStamp_Format1StillReads.
- Более новый проект отклоняется процессом редактора: `build.yml:1463` «Non-interactive run refuses a newer project (exit 3)», PR.
- Обновление проекта новым редактором: сборка модуля, перезагрузка, миграция с копией — `edt_project_upgrade_tests.cpp:198` AFailedStepChangesNothing_AndTheWholeFlowMigratesWithABackup; отказ ничего не меняет — `edt_project_upgrade_tests.cpp:105` ADeclinedProjectIsNotBuiltNorAskedAbout; старый SDK в кэше CMake — `edt_game_builder_tests.cpp:630` SdkPath_ACacheOfAnotherSdkConfiguresFresh.
- Обновление 0.3.0 → 0.4.0 и откат проверены вручную 30.12.2026 на пакетах Windows (0.4.0 — ночь main @30bf82a0): шаблон с модулем C++ и песочница, откат байт в байт, 0.3.0 снова собирает и открывает проект ([отчёт](https://github.com/Prorok1015/OpenGL_Engine/issues/1906#issuecomment-8212699926)). Окно редактора на Windows не пройдено.

**PRJ06 один проект в готовом и локальном редакторе — закрыто**
- Sandbox открывает и установленный редактор (`build.yml:966` «The installed editor opens a project without --config», ABI; Windows — `check_windows_package.sh`, ночь), и собранный из исходников (`build.yml:1522` «Headless run (no display)», PR).
- Проект с игровым модулем: каждый редактор собирает модуль сам, состояние мира после 60 кадров и файлы проекта совпадают побайтно: `build.yml:1005` «One project in the installed editor and in the build tree's editor», ABI, Linux.
- На Windows установленный редактор проходит то же один: `check_windows_package.sh`, раздел 7, ночь ([51712782704](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/51712782704)). Сравнение двух редакторов делается только на Linux (#1813).
- Две версии рядом, 0.3.0 и 0.4.0, проверены вручную 30.12.2026 на Windows: свой SDK и декодер у каждой, папка сборки другой версии настраивается заново ([отчёт](https://github.com/Prorok1015/OpenGL_Engine/issues/1906#issuecomment-8212699926)). Настройки пользователя у версий общие.

**BLD01 игра без редактора — закрыто**
- Хост запускает стартовую сцену: `build.yml:468` «Game host headless run», PR; Windows — `windows-package.yml:91` «Game host headless run (static engine)», ночь. Модуль внутри хоста: `build.yml:621` «Static game module headless run», PR.
- Кода редактора в нём нет: `build.yml:559` «Game host dependency check», PR.
- Игра из одного пака рядом с исполняемым файлом: `build.yml:575` «Packed game headless run», PR; `game_host_pack_tests.cpp:9` ThePackHasTheNameOfTheExecutable, `res_pack_tests.cpp:526` AGameIsMountedFromThePackAndWritesOnlyToItsUserFolder.
- Игра из шаблона, упакованная редактором, запускается без него: AC06, ночь ([51712782704](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/51712782704)); на Linux картинка проверяется.

**BLD02 проверка, cook, упаковка — закрыто**
- Cook идёт по ссылкам от стартовой сцены: `gck_cook_tests.cpp:219` WhatTheStartSceneReachesGoesInTheRestIsListed, `gck_cook_tests.cpp:247` TwoCooksGiveTheSameBytes. Ошибки данных: `gck_cook_tests.cpp:255` AMissingFileIsAnErrorWithTheWayToIt, `gck_cook_tests.cpp:342` AnEditorOnlyFileIsAnError, `gck_cook_tests.cpp:596` OutdatedDataIsRefusedWithTheCommandThatMigratesIt. Настоящие проекты: `gck_cook_tests.cpp:820` TheSandboxCooks, `edt_new_project_cook_tests.cpp:48` ANewProjectCooksWithoutAMigration.
- Упаковка: `edt_game_package_tests.cpp:125` APackageIsTheGameItsPackAndWhatGoesBesideIt, `edt_game_package_tests.cpp:143` AFailureOrACancelAtAnyStepKeepsThePreviousPackage, `edt_game_package_tests.cpp:237` WhatIsNotThisCommandsOwnInTheOutputIsNeverTouched, `edt_game_package_tests.cpp:361` SourcesThatMovedWhileTheGameWasBuiltAreRefused.
- В редакторе и для агента: `edt_game_package_component_tests.cpp:138` OneJobBuildsTheModuleAndPackages_AndTheAnswerNamesIt, `edt_game_package_component_tests.cpp:115` TheCommandIsDeniedByDefaultAsBuildGameIs, `edt_game_package_component_tests.cpp:187` CompilerErrorsAreRowsWithTheirFileAndLine.
- Настоящая сборка, пак и пробный запуск, Windows и Linux: AC06, ночь ([51712782704](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/51712782704)); в тестах выше сборка игры подменена.

### Данные и расширения

**DSC01 типы и системы из модуля — закрыто**
- `module_dll/app_module_dll_tests.cpp:230` a_module_library_fills_its_layer_and_its_worlds_run, `module_dll/app_module_dll_tests.cpp:391` a_component_the_library_registers_by_its_schema_spawns_and_goes_with_it, `module_dll/app_module_dll_tests.cpp:486` a_module_marks_its_types_as_data_documents_and_they_go_with_it, `app_game_module_tests.cpp:620` unloading_leaves_the_root_and_the_base_as_they_were.

**DSC02 любой тип-документ открывается, `__parent` — шаблон — закрыто**
- `edt_data_document_tests.cpp:176` Open_ShowsTheInheritedValuesUnderTheOwnOnes, `edt_data_document_tests.cpp:195` Save_AfterOneEdit_WritesOnlyThatFieldAndKeepsTheParentAndTheGuid, `module_dll/edt_game_config_dll_tests.cpp:117` a_config_type_of_the_module_is_a_document_the_editor_sees.
- Замечание: двойной щелчок по такому файлу в браузере ассетов тестом не покрыт.

**DSC03 схема и инспектор — закрыто**
- Чтение и запись по схеме: `desc_schema_ops_tests.cpp:385` RoundTripNeedsNoHandwrittenCode. Поля: `edt_schema_inspector_tests.cpp:329` Draw_ShowsTheFieldsOfTheSchema. Порядок списка: `edt_schema_inspector_tests.cpp:1484` TheRowsButtons_MoveAnItem_AsOneEdit. Необязательное поле: `edt_schema_inspector_tests.cpp:1168` TheMarksMenu_Unset_WritesANullOverAnInheritedValue.
- Щелчками и клавиатурой: `edt_schema_inspector_tests.cpp:1515` TheListsButtons_AddAnItemAtTheEnd_AndRemoveTheOneOfTheRow, `edt_schema_inspector_tests.cpp:1527` TheMapsRow_AddsAKeyByEnterAndByTheButton_RefusesATakenOne_RenamesAndRemoves, `edt_schema_inspector_tests.cpp:1554` ATypedString_AndATypedNumber_AreWritten, `edt_schema_inspector_tests.cpp:1566` AnItemOfTheEnumsList_IsPickedByAClick.

**DSC04 ссылки, наследование, сброс — закрыто**
- `edt_asset_picker_tests.cpp:92` Judge_AskedForADescType_AcceptsThatTypeOnly_AndSaysWhy, `edt_schema_inspector_tests.cpp:1674` ThePickerButton_ListsTheFilesTheFieldAccepts_APickWritesTheReference, `edt_data_document_tests.cpp:1645` TheSourceOfAnInheritedValue_IsTheLevelOfTheChainThatSetsIt, `edt_schema_inspector_tests.cpp:1094` TheMarksMenu_Reset_TakesTheRecordOutOfTheOwnData, `edt_data_document_tests.cpp:1546` AReset_TakesTheRecordsOut_InOneRecord_AndAnUndoPutsThemBack.

**DSC05 ошибки данных без падений — закрыто**
- `res_diagnostics_tests.cpp:76` AnUnknownTypeIsAnErrorAtTheTypeField, `res_hardening_tests.cpp:251` Desc_MissingType_IsLoadError, `res_diagnostics_tests.cpp:88` AMissingParentIsAnErrorAtTheParentField, `res_diagnostics_tests.cpp:101` AParentCycleIsAnErrorOfEveryMember, `res_diagnostics_tests.cpp:139` ASchemaWarningOfAnInlineDescIsAtTheOwnersFieldPath.
- В Problems: `edt_desc_problems_tests.cpp:51` ADiagnostic_IsARowWithTheResourceItsKindAndThePointerAsTheFirstNote.

**DSC06 расширения редактора — закрыто**
- `edt_editor_extension_tests.cpp:320` LoadingAModule_RegistersThroughItsContext_AndUnloadingLeavesTheEditorAsItWas, `edt_editor_extension_tests.cpp:582` AGameEditorLoadedThroughTheHost_RegistersAfterTheGame_AndUnloadsToTheSameEditor. Из настоящей библиотеки проверена только панель: `edt_editor_api_module_tests.cpp:91` AModule_RegistersAPanelThroughTheApi_AndLeavesNoTraceWhenItDropsIt.

**DAT01 версии форматов и миграция — закрыто**
- `prj_migration_fixture_tests.cpp:76` EveryOldDesc_MigratesToTheCurrentVersions, `pmg_apply_tests.cpp:111` TheFixture_MigratesToTheCurrentVersions_WithABackupAndAReport, `pmg_apply_tests.cpp:175` AFailedWrite_RollsBack_EveryFileIsAsItWas, `pmg_apply_tests.cpp:233` ARollback_RestoresTheBackup_AndDeletesTheCreatedFiles.
- Командная строка: `build.yml:838` «Migration from the command line», ABI. Через MCP: `build.yml:1574` «Headless MCP project migration», PR.

### Редактор

EDT, AST и SAV в списке задачи не названы, но на них стоят AC02, AC03 и AC05.

**EDT01 документы — закрыто**
- `edt_document_tests.cpp:197` OpenPrefab_ASecondOneIsOpenedNextToTheFirst, `edt_document_tests.cpp:442` PreviewDocument_IsNotDirtiedByTheScenesCommits, `edt_prefab_document_edit_tests.cpp:1514` SaveAll_TwoOpenDirtyPrefabs_AreBothWritten_AndACleanOneIsLeftAlone, `edt_agent_invariant_tests.cpp:2144` RequestCloseOfADirtyTab_AsksFirst_CancelKeepsThePrefabAndItsEdits.

**EDT02 отмена и повтор — закрыто**
- `edt_document_history_tests.cpp:434` every_kind_of_edit_undoes_and_redoes, `edt_document_history_tests.cpp:517` undo_to_the_save_point_makes_the_scene_clean, `edt_edit_menu_tests.cpp:88` undo_and_redo_go_through_the_active_document, `edt_data_document_tests.cpp:1189` ADragIsOneRecord_WhateverNumberOfFramesItTook.
- Замечание: «одно перетаскивание 3D-гизмо — одна запись» есть в коде, теста нет.

**EDT03 автосохранение, восстановление, внешние правки — закрыто**
- Внешняя правка: `edt_level_disk_change_tests.cpp:204` F28_AnOutsideEditOfTheOpenCleanLevel_IsTaken, `edt_level_disk_change_tests.cpp:337` SaveWithTheFlag_AsksAPerson_AndRefusesAnAgent. Автосохранение: `edt_autosave_tests.cpp:186` ADirtyDocument_IsWrittenAfterTheInterval_ACleanOneNever. Восстановление: `edt_autosave_recovery_tests.cpp:542` AnUnheldLock_IsDead_AndOffered, `edt_autosave_recovery_tests.cpp:855` ALevelWithASource_IsRestoredDirty_ItsFileUnchanged.
- Файл изменился после автосохранения: Save после восстановления спрашивает и не затирает чужую правку. Уровень — `edt_autosave_recovery_tests.cpp:875` ALevel_WhoseFileChangedSinceTheAutosave_IsNotSavedOverIt, префаб — `edt_autosave_recovery_tests.cpp:1284` APrefab_WhoseFileChangedSinceTheAutosave_IsNotSavedOverIt, данные — `edt_autosave_recovery_tests.cpp:1592` ADataDocument_WhoseFileChangedSinceTheAutosave_IsNotSavedOverIt, шейдер — `edt_autosave_recovery_tests.cpp:1405` AShaderSource_WhoseFileChangedSinceTheAutosave_IsRestoredAsADiskConflict; Save All — `edt_autosave_recovery_tests.cpp:914` SaveAll_AsksAboutTheRestoredDocuments_WhoseFilesChanged_AndWritesNone; агент получает отказ — `edt_autosave_recovery_tests.cpp:1165` AnAgent_IsRefusedTheSaveOfARestoredLevel_WhoseFileChanged.
- Замечание: упавший редактор в тестах — это блокировка, которую никто не держит. Настоящее падение процесса — вручную, §5, шаг 7.

**AST01 браузер ассетов — частично**
- Виды и фильтры: `edt_asset_filter_tests.cpp:27` AFileHasOneKind_ByItsSuffix, `edt_asset_filter_tests.cpp:373` OneOrSeveralKinds_FilterTheFiles_FoldersStayVisible. Миниатюры: `edt_thumbnail_tests.cpp:343` AFileIsAskedFor_DecodedOnAWorker_UploadedOnTheMainThread_AndThenShown. Создание: `edt_data_document_tests.cpp:2142` DocumentCreator_TheForm_CreatesWhenTheNameIsGood_AndSaysWhatIsWrongBefore. Поиск и перетаскивание мышью: `build.yml:1682` «Smoke run (drag-drop from the Asset Browser)», PR.
- Контекстные меню файла и папки, мышью ImGui без окна: `edt_asset_browser_menu_tests.cpp:270` RenameMoveAndDelete_AskForTheRowOfTheMenu, `edt_asset_browser_menu_tests.cpp:286` OfSeveralPickedRows_MoveAndDeleteTakeThemAll_AndTheMenuOfAnotherRowOnlyThatRow, `edt_asset_browser_menu_tests.cpp:225` NewPrefab_GoesIntoTheFolderWhoseMenuWasUsed, `edt_asset_browser_menu_tests.cpp:310` AFolderOfALowerLayer_IsNotRenamedMovedOrDeleted.
- Осталось: миниатюры только у картинок. Миниатюры материалов, моделей и префабов — Polish, #1384, принято ведущим.

**AST02 идентичность и операции — закрыто**
- `edt_asset_database_tests.cpp:1782` an_own_new_file_gets_an_id_at_once_and_keeps_it, `edt_asset_usages_tests.cpp:153` EveryReferenceToTheAsset_IsFoundWithItsFileAndPointer, `edt_asset_ops_tests.cpp:407` ARename_KeepsEveryFormOfReference_AndTheReportListsWhatWasRewritten, `edt_asset_ops_tests.cpp:744` ADeleteWithReferrersAndNoForce_IsRefusedWithTheirList, `edt_asset_ops_tests.cpp:834` AnUndo_PutsEveryFileAndEveryByteBack. Файлы репозитория: `build.yml:256` «Check the .resource files of the repository's resource trees», каждый PR.

**AST03 импорт и повторный импорт — закрыто**
- `edt_image_import_tests.cpp:366` AnImport_WritesBothSidecarsThePictureAndTheTextureDesc, `edt_image_import_tests.cpp:869` AReimport_ReplacesTheBytes_BothSidecarsKeepTheirIds, `edt_model_import_meta_tests.cpp:424` AReimport_KeepsThePrefabsGuidAndFlags_AndWritesItsSidecarAfterThePrefab, `scn_import_golden_tests.cpp:465` TheEditorImporter_WritesTheSnapshotOfEachModel.
- Замечание: sRGB и сжатие текстур вынесены в #1371.

**SCN01 иерархия, инспектор, выбор щелчком — закрыто**
- `edt_viewport_picker_tests.cpp:91` OfTwoOverlappingNodes_TheNearerToTheCameraWins, `edt_selection_tests.cpp:610` ApplyViewportPick_BoxSingleClickAndEmptySpace_TakeTheirOwnBranches, `scn_node_id_tests.cpp:384` Editor_SameNamedNodesAreEditedIndependently, `edt_scene_commands_tests.cpp:275` delete_duplicate_rename_and_reparent.
- Замечание: путь от щелчка в окне сцены до выбора проверен по частям, не целиком.

**SCN02 редактирование префаба — закрыто**
- `edt_prefab_preview_tests.cpp:229` Open_CreatesASetOfItsOwnAndLeavesTheLevelAlone, `edt_prefab_document_edit_tests.cpp:288` Apply_WritesTheFile_AndTheDocumentIsCleanAgain, `edt_prefab_document_edit_tests.cpp:406` Revert_PutsWhatTheFileHoldsBack_AndNothingIsWritten, `edt_agent_invariant_tests.cpp:1549` ApplyingAPrefab_ReloadsItsInstanceInTheLevel_AndTheLevelStaysClean, `edt_prefab_document_edit_tests.cpp:1168` CreateVariant_WritesOnlyTheParent_NextToTheBase.
- Новый префаб: `edt_prefab_from_node_tests.cpp:609` ABlankPrefab_LoadsWithOneNode_AndIsNeverWrittenOverAFile. Из узла сцены: `edt_prefab_from_node_tests.cpp:208` TheNodeGoesIntoTheFile_AndAnInstanceTakesItsPlace, `edt_prefab_from_node_tests.cpp:238` TheWorldBuiltFromTheLevel_IsTheSame_NodeByNode, `edt_prefab_from_node_tests.cpp:255` AnUndoBringsTheNodeBack_TheFileStays_AndARedoPutsTheInstanceBack.
- Замечание: сами два окна создания тестом не покрыты, проверены их форма и команды. Путь внутрь экземпляра, чей префаб не загружен, отвечает «no node at that path»: #1842.

**SCN03 экземпляры и overrides — закрыто**
- `scn_node_id_tests.cpp:444` Override_ComponentEditIsOneRecordAndResetRemovesIt, `scn_node_id_tests.cpp:476` Override_RecordsSurviveSaveAndLoad, `scn_prefab_merge_tests.cpp:844` HotReload_InstanceKeepsItsRecordsWhenTheBaseChanges, `edt_prefab_document_edit_tests.cpp:1138` ApplyOverrideRecords_IsAllOrNone_AFailingRecordLeavesTheFileAlone.
- Замечание: кнопки окна Overrides и сохранение связи при перетаскивании префаба в сцену тестом не покрыты.

**SCN04 независимые миры — закрыто**
- `scn_context_manager_tests.cpp:665` Preview_HasItsOwnTime, `scn_context_manager_tests.cpp:725` Preview_LevelReloadKeepsItIntactEvenWithANameOfTheLevel, `scn_level_scheduler_tests.cpp:175` ReloadWorld_KeepsOtherWorldsSystems, `scn_level_scheduler_tests.cpp:291` AcquireFreeWorldId_ReusesGapInsteadOfCount.

**SCN05 точечное обновление — закрыто**
- Правка поля меняет ту же сущность: `edt_node_patch_tests.cpp:241` AFieldEdit_GivesWhatARebuildGives_OnTheSameEntity. Выбор по пути id: `edt_selection_tests.cpp:225` Service_FindsTheEntityByItsPath.
- Выделение переживает правку, отмену и повтор: `edt_selection_tests.cpp:257` Edit_ClearsTheSelectionBeforeTheDescChanges_AndSelectsTheNodeAgainAfter, `edt_selection_tests.cpp:306` UndoAndRedo_KeepTheNodeThatStays, `edt_selection_tests.cpp:324` AMovedNode_StaysSelectedUnderItsNewParent_AndAfterTheUndo. Удалённый узел выделения не оставляет: `edt_selection_tests.cpp:343` ANodeThatIsGone_LeavesNothingSelected_AndTheUndoDoesNotGuess. Правка агента не трогает выделение человека: `edt_agent_invariant_tests.cpp:2093` AnAgentsEdits_LeaveThePersonsSelection_AlsoOfANodeThatGoesIntoAPrefab.
- Замечание: мир пересобирается целиком при структурной правке (`edt_node_patch_tests.cpp:720` AStructuralEdit_IsNeverPatched), при правке узла-экземпляра (`edt_node_patch_tests.cpp:743` ANodeThatInstantiatesAPrefab_IsAlwaysRebuilt_EvenForItsTransform) и при отмене (`edt_node_patch_tests.cpp:836` UndoOfAnEditThatIsNotAMaterialEdit_StillRebuilds). Это принятая граница, а не ошибка.

**SCN06 материал карты, ошибки шейдеров — закрыто**
- `edt_material_window_model_tests.cpp:137` TheWindowEditsAlbedo_AndWritesOnlyItIntoTheMaterial, `edt_texture_slot_model_tests.cpp:246` ASlot_IsWrittenAtItsPlace_UndoneAsOneRecord_AndSavedAsMaterialDescReadsIt, `edt_shader_problems_tests.cpp:47` ARowIsAnErrorAtTheFileAndLineWithTheProgramAsItsNote, `rnd_shader_problems_tests.cpp:504` AFailedRebuildKeepsTheProgramAndReportsAndAFixClearsTheProblems. Карта с лицом, рубашкой и рамкой: `build.yml:1752` «Capture run (card)», PR.
- Замечание: журналы драйверов NVIDIA и AMD проверены только как строки.

### Runtime

**RUN01 Play, Stop, Pause, Step — закрыто**
- `edt_play_session_tests.cpp:897` pause_resume_and_step_map_to_the_play_set, `edt_play_session_tests.cpp:755` stop_brings_the_editor_back_as_it_was_before_play, `scn_level_scheduler_tests.cpp:454` Mode_StepRunsExactlyOneFrameThenPauses. Процесс редактора: `build.yml:1560` «Headless MCP over stdio», `build.yml:1642` «Smoke run (game mode)», PR.

**RUN02 Play отдельно от редактируемого мира, 10 циклов — закрыто**
- `edt_play_session_tests.cpp:650` start_builds_the_play_set_from_copies_hides_the_level_and_changes_nothing_of_the_document, `edt_play_session_tests.cpp:1004` ten_start_stop_cycles_leave_nothing_behind, `edt_play_session_tests.cpp:3081` ten_cycles_over_real_frames_do_not_grow_the_frame_allocator, `edt_play_session_tests.cpp:945` edits_during_play_are_refused_but_saving_is_allowed.
- Замечание: считаются ресурсы и миры, а не память процесса и видеопамять.

**RUN03 порядок систем, фиксированный шаг, seed — закрыто**
- `scn_level_scheduler_tests.cpp:110` Diamond_EachSystemRunsOnceAndInOrder, `scn_level_scheduler_tests.cpp:361` FixedUpdate_StepsFollowTheAccumulator, `scn_level_scheduler_tests.cpp:399` FixedUpdate_HugeFrameIsClampedAndStepCountIsCapped, `scn_level_scheduler_tests.cpp:482` Rng_SameSeedReplaysTheSameSequenceThroughTheResource.

**TSK01 задачи — закрыто**
- `ds_task_system_tests.cpp:100` ProgressAndTextAreReported, `ds_task_system_tests.cpp:119` ExceptionBecomesErrorValue, `ds_task_system_tests.cpp:539` CallbackIsSkippedAfterOwnerDestroyed, `ds_task_system_tests.cpp:967` ThenMainRunsOnTheMainThreadAfterCompletion, `edt_job_service_tests.cpp:105` Cancel_DuringRun_StopsTheBodyAndDiscardsTheResult, `edt_job_service_tests.cpp:512` FailedJob_IsShownAsAnErrorDialogWithItsLabelAndError, `app_game_module_tests.cpp:899` a_task_started_by_a_system_of_a_set_stops_with_that_set_and_not_with_another.
- Панель View → Tasks: работы редактора и задачи движка с состоянием и прогрессом, отмена только там, где она есть: `edt_task_list_model_tests.cpp:51` AJobIsListedOnce_AndAnEngineTaskHasNoCancel, `edt_task_list_model_tests.cpp:69` ACancelledJob_IsShownCancelledForAWhile_ADoneOneIsNot, `edt_task_list_model_tests.cpp:93` AVetoedJob_HasNoCancel.
- Замечание: тесты проверяют модель панели, само окно они не рисуют.

**IMG01 картинки в игре — закрыто**
- Замена на месте: `rnd_runtime_image_tests.cpp:118` TheSameTagAgain_KeepsItsId_AndItsGenerationGrows. Декодирование в задачах: `rnd_runtime_image_tests.cpp:138` AnEncodedPicture_DecodesOnTheTasks_AndIsUploadedInAFrame. Бюджет: `rnd_texture_budget_tests.cpp:118` OverBudget_TheTexturesDrawnLongestAgoGo_TheTotalFits. Заглушка: `rnd_texture_placeholder_tests.cpp:66` ASlotWithoutATexture_BindsTheLoadingPlaceholder. Лимит загрузок: `rnd_texture_upload_limit_tests.cpp:82` AFrameUploadsAtMostTheCountOfItsLimit_TheRestComeLater.
- Из модуля игры, `gs::module_context::register_image` и `register_pixels`: `gs_module_images_tests.cpp:78` AnImageRegisteredByASetsCode_GoesWithTheSet, `gs_module_images_tests.cpp:277` ABadFileOverAPicture_FailsAndKeepsThePicture_UntilAGoodOne. Из DLL: `module_dll/gs_image_dll_tests.cpp:76` ThePicturesOfALoadedModule_AreDrawn_AndGoWithIt. Пример — уровень с генератором (AC05).
- `render_system` от модуля скрыт намеренно: `gs_module_render_reach_tests.cpp:99` AGameModule_ReachesNoFrameContext_NorWhatHandsItOut.

**SAV01 сохранения — закрыто**
- `res_save_service_tests.cpp:177` AWriteThatStopsAtAnyStage_LeavesTheSlotOrItsBackupWhole_AndTheBackupIsNeverTheNewestCopy, `res_save_service_tests.cpp:416` ADamagedSlotFile_IsSetAside_AndTheBackupIsRead, `res_save_service_tests.cpp:275` ARefusedWriteIsAValue_AndWritesNothing, `res_save_service_tests.cpp:240` EachWriteOfASlot_HasATempFileOfItsOwn_AndLeavesNone. Из DLL: `module_dll/gs_saves_dll_tests.cpp:157` AModuleSavesAndLoadsThroughTheExportsIntoItsOwnBuffer.
- Модуль берёт сервис так, как игра, из хранилища своего слоя: `gs_saves_tests.cpp:336` ALoadedGameModule_TakesTheSavesFromItsOwnStorage_AndNotTheServiceUnderThem. До #1901 сервис был там закрыт, и сохраняться не могла ни одна игра: прежние тесты передавали модулю готовый указатель.
- Замечание: сохранение уровня редактором пишется без fsync, #417.

**DIA01 диагностика — закрыто**
- Problems: `edt_problem_list_tests.cpp:55` Set_ReplacesTheProblemsOfOneSourceOnly, `edt_problems_panel_tests.cpp:110` ADoubleClickOnARow_HandsItOverWithItsSource. Журнал: `engine_log_tests.cpp:470` Journal_FiltersByLevelAndCategoryBranch. Откат при ошибке запуска: `app_module_loader_tests.cpp:44` ThrowingInitializeRollsBackInReverseAndRethrows. Проверки в Release: `eng_assert_tests.cpp:6` VerifyEvaluatesConditionExactlyOnce.
- Предупреждение и ошибка называют операцию, в которой случились: `engine_log_operation_tests.cpp:63` AWarning_NamesTheOperationsAroundIt_TheInnermostFirst, `engine_log_operation_tests.cpp:141` ASystem_IsNamedWithItsWorld.
- Панель View → Metrics и команда `metrics.get`: кадр по стадиям и системам, проходы GPU, рисования, задачи; работают и без профайлера: `eng_frame_metrics_tests.cpp:58` AWindow_GivesTheAverageAndTheWorstFrame, `eng_frame_metrics_tests.cpp:154` TheCommand_StartsTheMeasuringAndAnswersTheWindow, `rnd_pass_times_tests.cpp:53` EveryPassOfTheFrame_IsTimedByItsName_HoweverMany, `edt_metrics_model_tests.cpp:9` TheModel_AsksTheCommandTwiceASecond_NoMatterHowOftenItIsDrawn.
- Память по модулям и видеопамять по видам там же: `eng_memory_report_tests.cpp:163` TheCommand_AnswersTheMemory_AndSaysWhatItDoesNotKnow, `eng_memory_report_tests.cpp:150` WhatNobodyAccountsFor_IsTheProcessWithoutTheRows, `rnd_memory_report_tests.cpp:84` EveryTexture_IsInOneKind.
- Падение игры для игрока: причина в `crash.log`, строки перед ним в `engine.log`: `build.yml:646` «Shipping host log and crash reports», PR, Linux; Windows — `windows-package.yml:200` «Shipping host crash report (static engine)», ночь.
- Замечание: у самого редактора обработчика падений нет, после падения помогает автосохранение (EDT03).

### Игровой UI

**GUI01 миры UI на экране и на объектах — закрыто**
- `scn_world_display_tests.cpp:267` AMonitorOfAPrefab_ShowsTheCameraOfItsEmbeddedWorld, `scn_world_display_tests.cpp:1134` AHudMovedFromTheScreenToAMonitor_KeepsItsWorld, `scn_screen_input_tests.cpp:1518` AWorldShownOnTheScreenAndOnAMonitor_TakesTheCursorFromTheOneItIsOver. GL: `app_engine_gl_picture_tests.cpp:437` TwoMonitors_ShowTheirWorldsUprightFromOneAtlas.

**GUI02 раскладка и масштаб — закрыто**
- `scn_ui_layout_tests.cpp:192` anchors_hold_across_aspect_ratios_and_scales, `scn_world_display_tests.cpp:914` AResizingDisplay_SizesItsCameraAndLayoutOnceAndFollowsTheView.
- Масштаб монитора (Windows 150 %) умножается на `player_scale`, до 1,5 (#1827): `scn_world_display_tests.cpp:988` TheScaleOfTheMonitor_MakesAUiUnitLarger_FromTheNextFrame. Настоящее окно и перенос между мониторами — вручную, §5, шаг 15.

**GUI03 текст — закрыто**
- Кириллица и латиница: `fnt_sdf_tests.cpp:328` RasterizeSdf_MakesTheGlyphsOfNotoSans. Перенос: `rnd_text_layout_tests.cpp:210` WordWrap_BreaksAtSpaces_TrailingSpacesDoNotCount. Многоточие: `rnd_text_layout_tests.cpp:318` EllipsisByWidth_CutsWholeClusters_DropsTheSpacesBeforeIt. Эталоны на GL: `fnt_text_golden_tests.cpp:446` TextGolden_Screen150, `fnt_text_golden_tests.cpp:516` TextGolden_Monitor150.

**GUI04 списки, 1000 карт — закрыто**
- `scn_ui_grid_tests.cpp:230` a_thousand_items_scroll_with_ninety_elements, `scn_ui_grid_tests.cpp:899` a_warm_scroll_takes_nothing_from_the_heap, `scn_screen_input_tests.cpp:913` TheWheelOverAList_ScrollsItToItsEnds_AndDoesNotReachTheWorldBelow. GL: `app_engine_gl_picture_tests.cpp:753` AScrolledList_IsCutAtItsContainer_PanelsAndTextsAlike.
- Время: `nightly.yml:373` «Run UI grid benchmark», ночь. Замер падает, если медиана кадра в трёх прогонах подряд больше 0,3 мс (первый показ — 2,4 мс). Замеры 23 и 24 декабря (прогоны 51283416200 и 51502497612): кадр 0,05–0,08 мс, первый показ 0,45–0,62 мс.
- Замечание: замер идёт на нулевом рендере. Плавность в настоящем окне — вручную, §5, шаг 11.

**GUI05 ввод — закрыто**
- `scn_screen_input_tests.cpp:398` AButtonHearsTheCursorComeAndClick_AndNoClickWhenReleasedElsewhere, `scn_screen_input_tests.cpp:1078` ADraggableElement_SaysStartMoveAndDropOnATarget_AndGivesNoClick, `scn_screen_input_tests.cpp:757` ADisabledElement_StopsThePointerAndHearsNothing_AlsoUnderADisabledPanel, `scn_screen_input_tests.cpp:1343` AClickOnAMonitor_GoesToItsWorldWhereTheRayMeetsIt, `scn_screen_input_tests.cpp:349` AModalDisplay_BlocksTheWorldBelowEverywhere, `scn_screen_input_tests.cpp:1695` APressOnAFocusableElement_GivesItsWorldTheKeyboard_AndEscapeTakesItBack.
- Замечание: перетаскивание между мирами — #1806.

## 5. Ручная приёмка на Windows

Две машины: **чистая** (Windows 10/11 x64, без Visual Studio) и **рабочая** (Visual Studio 2022 17.14 или новее).

| № | Машина | Что сделать | Что должно получиться |
|---|---|---|---|
| 1 | чистая | Распаковать zip редактора, выполнить `bin\editor.exe --project projects\sandbox` | Редактор открылся, сцена нарисована, ошибки про недостающие DLL нет |
| 2 | рабочая | File → New Project..., указать пустую папку | Открылся редактор с новым проектом, прежний закрылся |
| 3 | рабочая | В меню Build собрать игру, согласиться доверять проекту, нажать Play | Сборка прошла, модуль загружен, игра идёт; Stop возвращает сцену как была |
| 4 | рабочая | В браузере ассетов Create Document..., заполнить строку, список (добавить, удалить, переставить), ссылку; сохранить, перезапустить редактор, открыть файл | Все значения на месте, JSON руками не правился |
| 5 | рабочая | Собрать сцену AC03: стол, камера, префаб карты, два экземпляра, у каждого своя правка; Ctrl+Z и Ctrl+Y; сохранить, перезапустить. Префаб — Create Prefab from Node... в иерархии | Правки не смешались, отмена вернула всё по шагам, после перезапуска сцена та же |
| 6 | рабочая | Щёлкать по объектам и выделять рамкой при масштабе Windows 100 и 150 %, двигать гизмо | Выделяется то, что под курсором; одно перетаскивание отменяется одним Ctrl+Z |
| 7 | рабочая | Изменить уровень, подождать автосохранения, снять редактор через Диспетчер задач, запустить снова | Предложено восстановление, правки вернулись, файл на диске прежний. Если до запуска изменить файл другой программой, Save должен спросить (#1823) |
| 8 | рабочая | Импортировать PNG и glTF, изменить исходник, сделать Re-import... | Картинка и модель обновились, ссылки в сцене целы |
| 9 | рабочая | Сделать ошибку в шейдере проекта | Объект рисуется прежним шейдером, в Problems строка с файлом и номером строки, щелчок ведёт к ней |
| 10 | рабочая | Десять раз Play и Stop на своём проекте, смотреть память в Диспетчере задач | После первых циклов память не растёт |
| 11 | рабочая | Открыть `projects/sandbox`, Build Game, уровни `ui_scene` и `ui_room`: прокрутить 1000 карт, перетащить карту, открыть диалог, навести на монитор; 100 и 150 %, два разрешения. | Рывков нет, текст читается, ввод идёт туда, куда смотрит курсор |
| 12 | чистая | Запустить упакованную игру из новой папки, поиграть, закрыть, запустить снова. | Игра идёт без редактора и Visual Studio, сохранение на месте, в папке игры ничего не изменилось |
| 13 | рабочая | Собрать игру пресетом `shipping` (#594) и запустить `build\shipping\game.exe` из проводника без аргументов | Окна консоли нет; окно с причиной, по которой игра не запустилась, и путь к журналу; файл по этому пути есть |
| 14 | рабочая | В sandbox собрать модуль игры, открыть `levels/generator.desc`, нажать Play; «Создать»; включить «Отказ», «Создать», «Повторить»; выключить «Отказ», «Повторить»; «Создать» и сразу Stop | Во время ожидания видны проценты; картинка сменилась; отказ назван в строке состояния, прежняя картинка осталась; повтор без отказа дал новую; Stop не ждёт заметно, после него и нового Play ошибок нет |
| 15 | рабочая | К AC04 (#1827). Запустить sandbox хостом игры, не в редакторе, с экранным интерфейсом `display_fit: resize`: а) сменить масштаб Windows 100 → 150 % при запущенной игре; б) перенести окно на монитор с другим масштабом; в) повторить на 4K при 200 %; г) нажать кнопку до переноса и отпустить после; д) полный экран | а, б: интерфейс становится крупнее в 1,5 раза без перезапуска, текст чёткий; в: не крупнее, чем при 150 %, меню помещается; щелчок попадает в нарисованную кнопку; мониторы в мире не меняются. В Play редактора масштаб интерфейса от Windows не зависит |
| 16 | чистая | Упаковать игру с кнопкой «Выход» (`scn::request_quit`), запустить, нажать её. | Игра закрылась сама, без сообщения об ошибке; следующий запуск находит сохранение |

## 6. Какой документации не хватает

Список для #48.

| Документ | Для кого | Что есть сейчас | Куда |
|---|---|---|---|
| Сборка игры и toolchain: версия MSVC, пресеты, типичные ошибки | разработчик игры на Windows | `docs/guides/build-game.md` (#1863) | готово |
| Сборка движка из исходников на Windows | разработчик движка | `README.md` без шагов для Windows; `CLAUDE.md` написан для агентов | `README.md` (#1907) |
| Восстановление после сбоя: где автосохранения, журналы, резервные копии сохранений | автор контента | `docs/guides/crash-recovery.md` (#1863) | готово |
| Обновление движка и проекта: копия, миграция, откат | владелец проекта | `docs/guides/upgrade-project.md` (#1863) | готово |
| Упаковка игры: что входит, как проверить, что отдать игроку | разработчик игры | `docs/guides/package-game.md` (#1821) | готово |
