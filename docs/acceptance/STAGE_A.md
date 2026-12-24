# Приёмка этапа А: протокол AC01–AC06

**Issue:** [#48](https://github.com/Prorok1015/OpenGL_Engine/issues/48) (EPIC-73)
**Срез:** main @7b04d396, 2026-12-23. Статусы верны для этого среза; при изменении кода их нужно пересматривать.
**Основание:** `docs/roadmap/CHIMERA_ROADMAP.md` §3 (требования), §5 (вехи), `docs/roadmap/design/UI_SURFACES.md` §13 (GUI01–05, AC04). Исходного текста ТЗ в репозитории нет, поэтому требование здесь — это его пересказ в этих документах. Статусы из §3 роадмапа устарели и не использовались.

## 1. Итог

| Критерий | Статус | Что осталось |
|---|---|---|
| AC01 внешний проект, модуль, стартовая сцена | частично | одного прогона «редактор + внешний проект + система модуля работает в стартовой сцене» нет (#1826) |
| AC02 карты, пак, правила без ручного JSON | частично | сценарий не проверен целиком, типов карты, пака и правил в тестах нет (#1826) |
| AC03 стол, камера, префаб карты, два экземпляра | частично | базовый префаб в редакторе создать нечем (#1824); сценарий не проверен целиком (#1826) |
| AC04 набор UI-префабов и тестовая сцена в sandbox | нет на main | #1638, PR #1798 открыт |
| AC05 игровая сессия с генератором | частично | пример есть (`levels/generator.desc`, #1825), руками в редакторе не пройден |
| AC06 упакованная игра в чистом каталоге | нет | упаковки игры нет (#46, #224, #1819–#1821) |

Требования этапа А: 39. Закрыто 25, частично 13, нет 1.

| Группа | Закрыто | Частично | Нет |
|---|---|---|---|
| Проект и поставка | PRJ03, PRJ04, PRJ05 | PRJ01, PRJ02, PRJ06, BLD01 | BLD02 |
| Данные и расширения | DSC01, DSC02, DSC04, DSC05, DSC06, DAT01 | DSC03 | — |
| Редактор | EDT01, EDT02, AST02, AST03, SCN01, SCN03, SCN04, SCN06 | EDT03, AST01, SCN02, SCN05 | — |
| Runtime | RUN01, RUN02, RUN03, SAV01 | TSK01, IMG01, DIA01 | — |
| Игровой UI | GUI01, GUI02, GUI03, GUI05 | GUI04 | — |

## 2. Как читать доказательства

- **Закрыто** — поведение проверяет тест или шаг CI. Код без теста — не больше чем «частично». Ручные шаги из §5 статус не меняют, но без них этап не принят.
- Тесты лежат в `tests/`, имя файла дано без папки. Номер строки верен для среза, при расхождении искать по имени теста. Файлы `module_dll/…` собираются только с общей библиотекой движка.
- Метки шагов CI:
  - **PR** — шесть быстрых задач `build.yml` на каждом PR, кроме PR только из документации. Юнит-тесты идут в пяти из них, в том числе на Windows MSVC Debug.
  - **ABI** — Linux GCC Shared и Windows MSVC Shared+PCH: пуш в main и готовые к ревью PR, которые трогают заголовки, CMake или `.github`.
  - **ночь** — `nightly.yml`; пакет Windows (`windows-package.yml`) собирается ночью и при выпуске.
- Почти все тесты работают без окна, на нулевом рендере. Настоящий GL в CI — программный Mesa под Linux. Реальные видеокарта, мышь и окно Windows не проверены нигде.
- **Состояние CI на срезе:** последняя ночь (d896f7e5) красная, #1800. Проверка пакета Windows в ней пропущена, поэтому доказательства с меткой «ночь» относятся к последней зелёной ночи cf8b41f3, а не к текущему main. До приёмки нужна зелёная ночь на принимаемом коммите.

## 3. Критерии приёмки

### AC01. Внешний проект, игровой модуль, стартовая сцена (source-сборка) — частично

- Проект вне репозитория открывается в редакторе, картинка сверяется с эталоном: `build.yml:1361` «Smoke run (project outside the repository)», PR. Модуля в этом проекте нет.
- Шаблон проекта собирается отдельно от движка, редактор загружает `game` и `game_editor`: `build.yml:658` «Build the project template's game module against the build tree SDK», `build.yml:676` «The editor loads the template's game module», ABI, Linux.
- Модуль, манифест и стартовая сцена вместе, система модуля отработала: `build.yml:563` «Static game module headless run», PR. Модуль вкомпилирован в хост игры, а не загружен редактором.
- Модуль из папки проекта и его системы в мире: `module_dll/app_module_dll_tests.cpp:708` a_project_module_runs_from_a_copy_and_its_build_output_stays_free, `module_dll/app_module_dll_tests.cpp:230` a_module_library_fills_its_layer_and_its_worlds_run.

**Осталось:** один прогон, где редактор открывает внешний проект, загружает `game` и в журнале есть и загрузка стартового уровня, и работа системы модуля. Стартовый уровень шаблона не называет ни одной системы модуля. Такого прогона нет и на Windows. Задача: #1826.

### AC02. Карты, пак и правила как данные — частично

- Тип модуля открывается как документ, правка сохраняется и доходит до игры: `module_dll/edt_game_config_dll_tests.cpp:124` a_save_of_the_config_document_reaches_the_game_and_a_dropped_edit_does_not. Исходный файл в тесте написан вручную, правка сделана из кода, поле одно.
- Файл документа создаёт редактор: `edt_data_document_tests.cpp:1932` DocumentCreator_Create_WritesTheTypeAndTheVersionOnly_AndTheFileOpensAsADocument.
- Правка мышью в инспекторе: `edt_schema_inspector_tests.cpp:1524` TheRowsButtons_MoveAnItem_AsOneEdit, `edt_schema_inspector_tests.cpp:1633` ThePickerButton_ListsTheFilesTheFieldAccepts_APickWritesTheReference. На диск эти тесты не пишут.

**Осталось:** тест «создать → править в инспекторе → сохранить → открыть заново» для типов модуля: карта, пак (список ссылок на карты), правила. Кнопки «+ Add» и «x» списка не проверены (DSC03). Задача: #1826.

### AC03. Стол, камера, префаб карты, два экземпляра — частично

| Звено | Проверка |
|---|---|
| Стол | `edt_scene_commands_tests.cpp:702` shape_add_base_creates_a_node_with_the_mesh_of_a_ready_made_shape_and_its_scale |
| Камера | `edt_scene_commands_tests.cpp:225` create_adds_a_node_the_agent_owns_in_the_history |
| Префаб карты: правка и Apply | `edt_prefab_document_edit_tests.cpp:288` Apply_WritesTheFile_AndTheDocumentIsCleanAgain, `edt_prefab_document_edit_tests.cpp:1554` AddShape_ThenApply_WritesTheMeshNode_AndARevertReadsItBack |
| Префаб карты: создание | нет (SCN02) |
| Второй экземпляр с правками | `edt_scene_commands_tests.cpp:834` a_copy_of_an_instance_keeps_its_overrides_on_the_prefab |
| Разные правки экземпляров | `edt_scene_commands_tests.cpp:850` values_written_inside_an_instance_and_back |
| Отмена и повтор | `edt_document_history_tests.cpp:434` every_kind_of_edit_undoes_and_redoes |
| Сохранение и чтение | `edt_instance_material_tests.cpp:848` Acceptance_ALevelSavedWithAnInstanceMaterial_IsReadBackToTheSameBytesAndTheSameMaterial |

**Осталось:** создание базового префаба человеком (#1824); один тест или прогон через MCP, который проходит всю цепочку, сохраняет уровень командой `file.save` и открывает его снова (#1826).

### AC04. Набор UI-префабов и тестовая сцена в sandbox — нет на main

Объём изменён владельцем 2026-12-23: вместо экранов коллекции и скрещивания «Химеры» — базовый набор UI-префабов в SDK и тестовая UI-сцена в `projects/sandbox`; экраны «Химеры» собираются позже в проекте игры (#1638). Текст AC04 в `UI_SURFACES.md` §13 на срезе ещё старый.

На main нет ни папки `core/res/ui/`, ни UI-сцены в `projects/sandbox`. Составные части проверены отдельно (GUI01–05).

**Осталось:** #1638, PR #1798.

### AC05. Игровая сессия с генератором — частично

- Меню, раунд, результат, новый раунд игры из DLL в Play: `module_dll/edt_play_reload_dll_tests.cpp:279` a_game_goes_menu_round_result_and_a_new_round_through_request_level_in_play.
- Профиль игрока не тронут: `edt_play_session_tests.cpp:1850` user_is_a_fresh_play_profile_while_playing, `edt_play_session_tests.cpp:1929` a_save_made_through_gs_saves_in_play_stays_in_the_play_profile_and_its_tickets_end_with_the_session.
- Документ после Play прежний: `edt_play_session_tests.cpp:605` stop_brings_the_editor_back_as_it_was_before_play. Файлы проекта сверяются по хешу только у хоста игры, не вокруг Play: `build.yml:456` «Game host headless run», PR.
- Долгая операция модуля: `module_context::run` даёт прогресс, ошибку и отмену (TSK01).
- Пример с тестовым генератором: уровень `projects/sandbox/res/levels/generator.desc`, где взять настоящий генератор — `projects/sandbox/README.md`. Ожидание, результат, ошибка, повтор: `ui_sandbox_generator_tests.cpp`. Конец уровня посреди запроса: там же, TheEndOfTheLevelWhileItWaits_DropsTheRequestAndThePicture.
- Файлы проекта и профиль игрока прежние после Play с генератором, сверка по хешу: `build.yml`, «A Play session with the generator changes no project file and no profile», job Linux GCC Shared.

**Осталось:** пройти уровень руками в редакторе, шаг 14 раздела 5. Сети в этапе А нет: AC05 проходит с тестовым генератором без неё, сетевой слой #571 — после этапа А (решение ведущего 2026-12-23).

### AC06. Упакованная игра в чистом каталоге — нет

Проверить нечего: команды упаковки и cook нет (BLD02). «Пакет» в CI — это zip редактора и SDK. Ближайшее: zip распаковывается в новую папку, `editor.exe` открывает из неё sandbox (`tools/ci/check_windows_package.sh`, шаг `windows-package.yml:212` «Unpack and check the package», ночь). На машинах CI стоит Visual Studio, поэтому работа без неё не доказана и для редактора.

**Осталось:** #46 (#1819–#1821), #224, #594, #771.

## 4. Требования

### Проект и поставка

**PRJ01 создать, открыть, закрыть, недавние — частично**
- Создание: `prj_create_tests.cpp:56` Create_FromTheShippedTemplate_OpensWithItsNameAndThisEngine, `edt_project_menu_tests.cpp:267` NewProject_IsMadeFromTheTemplateAndOpened.
- Открытие: `edt_project_menu_tests.cpp:145` OpenProject_StartsAnEditorOnTheManifestAndExits, `edt_project_menu_tests.cpp:182` OpenProject_WithUnsavedChanges_NeedsTheirFate. Запуск второго редактора в тестах подменён.
- Недавние: `edt_recent_projects_tests.cpp:47` Remember_IsReadBackMostRecentFirst, `edt_project_menu_tests.cpp:363` RecentProject_StartsAnEditorOnItAndExits.
- Осталось: команды «закрыть проект» нет. Сейчас проект меняют через Open Project или выходом из редактора.

**PRJ02 манифест — частично**
- Все поля: `prj_manifest_tests.cpp:49` Parse_FullManifest. Стартовая сцена: `prj_manifest_tests.cpp:261` Parse_StartSceneMustBeAResTagInsideTheProject. Корни: `prj_manifest_tests.cpp:168` Parse_ContentRootsMustStayInsideTheProject. Версия движка: `prj_project_tests.cpp:129` Open_ComparesTheEngineVersion. Модули: `core_project_modules_tests.cpp:448` a_compiled_in_module_named_by_the_manifest_is_loaded.
- Осталось: поле `platforms` читается, но нигде не используется (#224).

**PRJ03 каталоги user, cache, build, save — закрыто**
- `res_mount_tests.cpp:153` ProjectMountTable_EngineUnderTheContentRootsFirstOnTop, `res_mount_tests.cpp:210` CacheAndUser_ResolveAndStoreInTheirDirectories, `res_mount_tests.cpp:262` ShippingMounts_RefuseWritesToTheProjectAndTheEngine_AcceptUserAndMemory, `edt_data_protocol_tests.cpp:97` ShippedEditorData_HoldsIconsAndTemplates_ResRootDoesNot.
- Игра не меняет защищённую от записи папку проекта: `build.yml:456` «Game host headless run», PR, Linux.

**PRJ04 слой движка и SDK — закрыто**
- Слой ресурсов: `res_mount_tests.cpp:90` ProjectLayer_OverridesEngineAndFallsBack, `res_mount_tests.cpp:108` ReadOnlyMount_RefusesStoreAndKeepsServing.
- Установленный SDK, сборка потребителя: `nightly.yml:535` «Build and run the consumer against each engine», ночь; Windows — `tools/ci/check_windows_package.sh`, ночь.
- Чужая раскладка типов отклоняется: `module_dll/app_module_dll_tests.cpp:977` a_library_built_against_other_layouts_is_not_loaded.
- Замечание: собранный в проверке пакета `game.dll` в редактор из пакета не загружается.

**PRJ05 версии движка и форматов — закрыто**
- `prj_version_tests.cpp:74` Action_PerMatchWithAndWithoutTheMismatchFlag, `edt_engine_version_prompt_tests.cpp:123` OpenAnyway_IsNotOfferedForANewerProject, `prj_manifest_tests.cpp:145` Parse_Format2_KnowsTheMigrationStamp_Format1StillReads.
- Более новый проект отклоняется процессом редактора: `build.yml:1229` «Non-interactive run refuses a newer project (exit 3)», PR.
- Замечание: обновление между двумя выпущенными версиями не проверено, выпусков пока нет (#47).

**PRJ06 один проект в готовом и локальном редакторе — частично**
- Sandbox открывает и установленный редактор (`build.yml:745` «The installed editor opens a project without --config», ABI; Windows — `check_windows_package.sh`, ночь), и собранный из исходников (`build.yml:1246` «Headless run (no display)», PR).
- Осталось: проект со своим игровым модулем в обоих редакторах (US-72-3, план в #1808); две версии SDK рядом (#47).

**BLD01 игра без редактора — частично**
- Хост запускает стартовую сцену: `build.yml:456` «Game host headless run», PR; Windows — `windows-package.yml:85` «Game host headless run (static engine)», ночь. Модуль внутри хоста: `build.yml:563` «Static game module headless run», PR.
- Кода редактора в нём нет: `build.yml:547` «Game host dependency check», PR.
- Осталось: `game.exe` шаблона собирается, но не запускается ни разу; хосту нужны `--config` и `--project`, двойным щелчком игра не запустится (US-71-A #1819, US-71-E #1821); все прогоны без окна; профиль Shipping — #594.

**BLD02 проверка, cook, упаковка — нет**
- Кода нет. Есть заготовки: флаги `editor_only` и `no_pack` хранятся (`res_asset_meta_tests.cpp:120` read_fills_every_field), но на них никто не смотрит.
- Осталось: #46 (#1819–#1821), #224, #771.

### Данные и расширения

**DSC01 типы и системы из модуля — закрыто**
- `module_dll/app_module_dll_tests.cpp:230` a_module_library_fills_its_layer_and_its_worlds_run, `module_dll/app_module_dll_tests.cpp:391` a_component_the_library_registers_by_its_schema_spawns_and_goes_with_it, `module_dll/app_module_dll_tests.cpp:486` a_module_marks_its_types_as_data_documents_and_they_go_with_it, `app_game_module_tests.cpp:583` unloading_leaves_the_root_and_the_base_as_they_were.

**DSC02 любой тип-документ открывается, `__parent` — шаблон — закрыто**
- `edt_data_document_tests.cpp:176` Open_ShowsTheInheritedValuesUnderTheOwnOnes, `edt_data_document_tests.cpp:195` Save_AfterOneEdit_WritesOnlyThatFieldAndKeepsTheParentAndTheGuid, `module_dll/edt_game_config_dll_tests.cpp:117` a_config_type_of_the_module_is_a_document_the_editor_sees.
- Замечание: двойной щелчок по такому файлу в браузере ассетов тестом не покрыт.

**DSC03 схема и инспектор — частично**
- Чтение и запись по схеме: `desc_schema_ops_tests.cpp:385` RoundTripNeedsNoHandwrittenCode. Поля: `edt_schema_inspector_tests.cpp:341` Draw_ShowsTheFieldsOfTheSchema. Порядок списка: `edt_schema_inspector_tests.cpp:1524` TheRowsButtons_MoveAnItem_AsOneEdit. Необязательное поле: `edt_schema_inspector_tests.cpp:1208` TheMarksMenu_Unset_WritesANullOverAnInheritedValue.
- Осталось: добавление и удаление элементов списка и словаря кнопками, ввод строки, выбор значения enum — код есть (`edt_schema_inspector.cpp`), теста на сами элементы управления нет (#1826).

**DSC04 ссылки, наследование, сброс — закрыто**
- `edt_asset_picker_tests.cpp:92` Judge_AskedForADescType_AcceptsThatTypeOnly_AndSaysWhy, `edt_schema_inspector_tests.cpp:1633` ThePickerButton_ListsTheFilesTheFieldAccepts_APickWritesTheReference, `edt_data_document_tests.cpp:1645` TheSourceOfAnInheritedValue_IsTheLevelOfTheChainThatSetsIt, `edt_schema_inspector_tests.cpp:1134` TheMarksMenu_Reset_TakesTheRecordOutOfTheOwnData, `edt_data_document_tests.cpp:1546` AReset_TakesTheRecordsOut_InOneRecord_AndAnUndoPutsThemBack.

**DSC05 ошибки данных без падений — закрыто**
- `res_diagnostics_tests.cpp:76` AnUnknownTypeIsAnErrorAtTheTypeField, `res_hardening_tests.cpp:251` Desc_MissingType_IsLoadError, `res_diagnostics_tests.cpp:88` AMissingParentIsAnErrorAtTheParentField, `res_diagnostics_tests.cpp:101` AParentCycleIsAnErrorOfEveryMember, `res_diagnostics_tests.cpp:139` ASchemaWarningOfAnInlineDescIsAtTheOwnersFieldPath.
- В Problems: `edt_desc_problems_tests.cpp:51` ADiagnostic_IsARowWithTheResourceItsKindAndThePointerAsTheFirstNote.

**DSC06 расширения редактора — закрыто**
- `edt_editor_extension_tests.cpp:320` LoadingAModule_RegistersThroughItsContext_AndUnloadingLeavesTheEditorAsItWas, `edt_editor_extension_tests.cpp:582` AGameEditorLoadedThroughTheHost_RegistersAfterTheGame_AndUnloadsToTheSameEditor. Из настоящей библиотеки проверена только панель: `edt_editor_api_module_tests.cpp:91` AModule_RegistersAPanelThroughTheApi_AndLeavesNoTraceWhenItDropsIt.

**DAT01 версии форматов и миграция — закрыто**
- `prj_migration_fixture_tests.cpp:76` EveryOldDesc_MigratesToTheCurrentVersions, `pmg_apply_tests.cpp:111` TheFixture_MigratesToTheCurrentVersions_WithABackupAndAReport, `pmg_apply_tests.cpp:175` AFailedWrite_RollsBack_EveryFileIsAsItWas, `pmg_apply_tests.cpp:233` ARollback_RestoresTheBackup_AndDeletesTheCreatedFiles.
- Командная строка: `build.yml:691` «Migration from the command line», ABI. Через MCP: `build.yml:1340` «Headless MCP project migration», PR.

### Редактор

EDT, AST и SAV в списке задачи не названы, но на них стоят AC02, AC03 и AC05.

**EDT01 документы — закрыто**
- `edt_document_tests.cpp:197` OpenPrefab_ASecondOneIsOpenedNextToTheFirst, `edt_document_tests.cpp:442` PreviewDocument_IsNotDirtiedByTheScenesCommits, `edt_prefab_document_edit_tests.cpp:1514` SaveAll_TwoOpenDirtyPrefabs_AreBothWritten_AndACleanOneIsLeftAlone, `edt_agent_invariant_tests.cpp:1938` RequestCloseOfADirtyTab_AsksFirst_CancelKeepsThePrefabAndItsEdits.

**EDT02 отмена и повтор — закрыто**
- `edt_document_history_tests.cpp:434` every_kind_of_edit_undoes_and_redoes, `edt_document_history_tests.cpp:517` undo_to_the_save_point_makes_the_scene_clean, `edt_edit_menu_tests.cpp:88` undo_and_redo_go_through_the_active_document, `edt_data_document_tests.cpp:1189` ADragIsOneRecord_WhateverNumberOfFramesItTook.
- Замечание: «одно перетаскивание 3D-гизмо — одна запись» есть в коде, теста нет.

**EDT03 автосохранение, восстановление, внешние правки — частично**
- Внешняя правка: `edt_level_disk_change_tests.cpp:204` F28_AnOutsideEditOfTheOpenCleanLevel_IsTaken, `edt_level_disk_change_tests.cpp:337` SaveWithTheFlag_AsksAPerson_AndRefusesAnAgent. Автосохранение: `edt_autosave_tests.cpp:186` ADirtyDocument_IsWrittenAfterTheInterval_ACleanOneNever. Восстановление: `edt_autosave_recovery_tests.cpp:494` AnUnheldLock_IsDead_AndOffered, `edt_autosave_recovery_tests.cpp:807` ALevelWithASource_IsRestoredDirty_ItsFileUnchanged.
- Осталось: если файл уровня изменился после автосохранения, восстановление принимает новый файл за известный (`edt_level_load_component.cpp`, `begin`), и следующий Save затрёт чужую правку без вопроса. Предупреждает только текст вопроса о восстановлении. Вывод из чтения кода, не воспроизведено: #1823. Для шейдера такой случай обработан: `edt_autosave_recovery_tests.cpp:974` AShaderSource_WhoseFileChangedSinceTheAutosave_IsRestoredAsADiskConflict. Настоящее падение процесса ни один тест не проверяет.

**AST01 браузер ассетов — частично**
- Виды и фильтры: `edt_asset_filter_tests.cpp:27` AFileHasOneKind_ByItsSuffix, `edt_asset_filter_tests.cpp:373` OneOrSeveralKinds_FilterTheFiles_FoldersStayVisible. Миниатюры: `edt_thumbnail_tests.cpp:343` AFileIsAskedFor_DecodedOnAWorker_UploadedOnTheMainThread_AndThenShown. Создание: `edt_data_document_tests.cpp:2142` DocumentCreator_TheForm_CreatesWhenTheNameIsGood_AndSaysWhatIsWrongBefore. Поиск и перетаскивание мышью: `build.yml:1448` «Smoke run (drag-drop from the Asset Browser)», PR.
- Осталось: миниатюры только у картинок, у материалов, моделей и префабов их нет (#1384); меню самой панели тестами не покрыты.

**AST02 идентичность и операции — закрыто**
- `edt_asset_database_tests.cpp:1782` an_own_new_file_gets_an_id_at_once_and_keeps_it, `edt_asset_usages_tests.cpp:153` EveryReferenceToTheAsset_IsFoundWithItsFileAndPointer, `edt_asset_ops_tests.cpp:407` ARename_KeepsEveryFormOfReference_AndTheReportListsWhatWasRewritten, `edt_asset_ops_tests.cpp:744` ADeleteWithReferrersAndNoForce_IsRefusedWithTheirList, `edt_asset_ops_tests.cpp:834` AnUndo_PutsEveryFileAndEveryByteBack. Файлы репозитория: `build.yml:255` «Check the .resource files of the repository's resource trees», каждый PR.

**AST03 импорт и повторный импорт — закрыто**
- `edt_image_import_tests.cpp:366` AnImport_WritesBothSidecarsThePictureAndTheTextureDesc, `edt_image_import_tests.cpp:869` AReimport_ReplacesTheBytes_BothSidecarsKeepTheirIds, `edt_model_import_meta_tests.cpp:424` AReimport_KeepsThePrefabsGuidAndFlags_AndWritesItsSidecarAfterThePrefab, `scn_import_golden_tests.cpp:465` TheEditorImporter_WritesTheSnapshotOfEachModel.
- Замечание: sRGB и сжатие текстур вынесены в #1371.

**SCN01 иерархия, инспектор, выбор щелчком — закрыто**
- `edt_viewport_picker_tests.cpp:91` OfTwoOverlappingNodes_TheNearerToTheCameraWins, `edt_selection_tests.cpp:365` ApplyViewportPick_BoxSingleClickAndEmptySpace_TakeTheirOwnBranches, `scn_node_id_tests.cpp:384` Editor_SameNamedNodesAreEditedIndependently, `edt_scene_commands_tests.cpp:275` delete_duplicate_rename_and_reparent.
- Замечание: путь от щелчка в окне сцены до выбора проверен по частям, не целиком.

**SCN02 редактирование префаба — частично**
- `edt_prefab_preview_tests.cpp:229` Open_CreatesASetOfItsOwnAndLeavesTheLevelAlone, `edt_prefab_document_edit_tests.cpp:288` Apply_WritesTheFile_AndTheDocumentIsCleanAgain, `edt_prefab_document_edit_tests.cpp:406` Revert_PutsWhatTheFileHoldsBack_AndNothingIsWritten, `edt_agent_invariant_tests.cpp:1545` ApplyingAPrefab_ReloadsItsInstanceInTheLevel_AndTheLevelStaysClean, `edt_prefab_document_edit_tests.cpp:1168` CreateVariant_WritesOnlyTheParent_NextToTheBase.
- Осталось: человек не может создать новый базовый префаб или сделать префаб из узлов сцены. Есть вариант существующего префаба, импорт модели и команда агента `desc.create`. Задача: #1824.

**SCN03 экземпляры и overrides — закрыто**
- `scn_node_id_tests.cpp:444` Override_ComponentEditIsOneRecordAndResetRemovesIt, `scn_node_id_tests.cpp:476` Override_RecordsSurviveSaveAndLoad, `scn_prefab_merge_tests.cpp:726` HotReload_InstanceKeepsItsRecordsWhenTheBaseChanges, `edt_prefab_document_edit_tests.cpp:1138` ApplyOverrideRecords_IsAllOrNone_AFailingRecordLeavesTheFileAlone.
- Замечание: кнопки окна Overrides и сохранение связи при перетаскивании префаба в сцену тестом не покрыты.

**SCN04 независимые миры — закрыто**
- `scn_context_manager_tests.cpp:665` Preview_HasItsOwnTime, `scn_context_manager_tests.cpp:725` Preview_LevelReloadKeepsItIntactEvenWithANameOfTheLevel, `scn_level_scheduler_tests.cpp:175` ReloadWorld_KeepsOtherWorldsSystems, `scn_level_scheduler_tests.cpp:291` AcquireFreeWorldId_ReusesGapInsteadOfCount.

**SCN05 точечное обновление — частично**
- Правка поля меняет ту же сущность: `edt_node_patch_tests.cpp:241` AFieldEdit_GivesWhatARebuildGives_OnTheSameEntity. Выбор по пути id: `edt_selection_tests.cpp:111` Service_FindsTheEntityByItsPath.
- Осталось: мир пересобирается целиком при структурной правке (`edt_node_patch_tests.cpp:720` AStructuralEdit_IsNeverPatched), при правке узла-экземпляра (`edt_node_patch_tests.cpp:743` ANodeThatInstantiatesAPrefab_IsAlwaysRebuilt_EvenForItsTransform) и при отмене (`edt_node_patch_tests.cpp:836` UndoOfAnEditThatIsNotAMaterialEdit_StillRebuilds). Структурная правка и отмена снимают выделение. Это принятые границы, а не ошибки.

**SCN06 материал карты, ошибки шейдеров — закрыто**
- `edt_material_window_model_tests.cpp:137` TheWindowEditsAlbedo_AndWritesOnlyItIntoTheMaterial, `edt_texture_slot_model_tests.cpp:246` ASlot_IsWrittenAtItsPlace_UndoneAsOneRecord_AndSavedAsMaterialDescReadsIt, `edt_shader_problems_tests.cpp:47` ARowIsAnErrorAtTheFileAndLineWithTheProgramAsItsNote, `rnd_shader_problems_tests.cpp:504` AFailedRebuildKeepsTheProgramAndReportsAndAFixClearsTheProblems. Карта с лицом, рубашкой и рамкой: `build.yml:1518` «Capture run (card)», PR.
- Замечание: журналы драйверов NVIDIA и AMD проверены только как строки.

### Runtime

**RUN01 Play, Stop, Pause, Step — закрыто**
- `edt_play_session_tests.cpp:747` pause_resume_and_step_map_to_the_play_set, `edt_play_session_tests.cpp:605` stop_brings_the_editor_back_as_it_was_before_play, `scn_level_scheduler_tests.cpp:454` Mode_StepRunsExactlyOneFrameThenPauses. Процесс редактора: `build.yml:1326` «Headless MCP over stdio», `build.yml:1408` «Smoke run (game mode)», PR.

**RUN02 Play отдельно от редактируемого мира, 10 циклов — закрыто**
- `edt_play_session_tests.cpp:500` start_builds_the_play_set_from_copies_hides_the_level_and_changes_nothing_of_the_document, `edt_play_session_tests.cpp:854` ten_start_stop_cycles_leave_nothing_behind, `edt_play_session_tests.cpp:2894` ten_cycles_over_real_frames_do_not_grow_the_frame_allocator, `edt_play_session_tests.cpp:795` edits_during_play_are_refused_but_saving_is_allowed.
- Замечание: считаются ресурсы и миры, а не память процесса и видеопамять.

**RUN03 порядок систем, фиксированный шаг, seed — закрыто**
- `scn_level_scheduler_tests.cpp:110` Diamond_EachSystemRunsOnceAndInOrder, `scn_level_scheduler_tests.cpp:361` FixedUpdate_StepsFollowTheAccumulator, `scn_level_scheduler_tests.cpp:399` FixedUpdate_HugeFrameIsClampedAndStepCountIsCapped, `scn_level_scheduler_tests.cpp:482` Rng_SameSeedReplaysTheSameSequenceThroughTheResource.

**TSK01 задачи — частично**
- `ds_task_system_tests.cpp:100` ProgressAndTextAreReported, `ds_task_system_tests.cpp:119` ExceptionBecomesErrorValue, `ds_task_system_tests.cpp:539` CallbackIsSkippedAfterOwnerDestroyed, `ds_task_system_tests.cpp:967` ThenMainRunsOnTheMainThreadAfterCompletion, `edt_job_service_tests.cpp:105` Cancel_DuringRun_StopsTheBodyAndDiscardsTheResult, `edt_job_service_tests.cpp:512` FailedJob_IsShownAsAnErrorDialogWithItsLabelAndError, `app_game_module_tests.cpp:862` a_task_started_by_a_system_of_a_set_stops_with_that_set_and_not_with_another.
- Осталось: обещанной EPIC-64 панели задач нет. `task_system::snapshot()` в редакторе никто не вызывает; список есть только командой `job.list`. Задача: #1815.

**IMG01 картинки в игре — частично**
- Замена на месте: `rnd_runtime_image_tests.cpp:118` TheSameTagAgain_KeepsItsId_AndItsGenerationGrows. Декодирование в задачах: `rnd_runtime_image_tests.cpp:138` AnEncodedPicture_DecodesOnTheTasks_AndIsUploadedInAFrame. Бюджет: `rnd_texture_budget_tests.cpp:118` OverBudget_TheTexturesDrawnLongestAgoGo_TheTotalFits. Заглушка: `rnd_texture_placeholder_tests.cpp:66` ASlotWithoutATexture_BindsTheLoadingPlaceholder. Лимит загрузок: `rnd_texture_upload_limit_tests.cpp:82` AFrameUploadsAtMostTheCountOfItsLimit_TheRestComeLater.
- Из модуля игры: `gs::module_context::register_image` и `register_pixels` (`gs_module_images_tests.cpp`, `module_dll/gs_image_dll_tests.cpp`), пример — `projects/sandbox/res/levels/generator.desc`.
- `render_system` от модуля скрыт намеренно: `gs_module_render_reach_tests.cpp:99` AGameModule_ReachesNoFrameContext_NorWhatHandsItOut.
- Осталось: пройти пример руками вместе с AC05.

**SAV01 сохранения — закрыто**
- `res_save_service_tests.cpp:177` AWriteThatStopsAtAnyStage_LeavesTheSlotOrItsBackupWhole_AndTheBackupIsNeverTheNewestCopy, `res_save_service_tests.cpp:416` ADamagedSlotFile_IsSetAside_AndTheBackupIsRead, `res_save_service_tests.cpp:275` ARefusedWriteIsAValue_AndWritesNothing, `res_save_service_tests.cpp:240` EachWriteOfASlot_HasATempFileOfItsOwn_AndLeavesNone. Из DLL: `module_dll/gs_saves_dll_tests.cpp:157` AModuleSavesAndLoadsThroughTheExportsIntoItsOwnBuffer.
- Замечание: сохранение уровня редактором пишется без fsync, #417.

**DIA01 диагностика — частично**
- Problems: `edt_problem_list_tests.cpp:55` Set_ReplacesTheProblemsOfOneSourceOnly, `edt_problems_panel_tests.cpp:110` ADoubleClickOnARow_HandsItOverWithItsSource. Журнал: `engine_log_tests.cpp:470` Journal_FiltersByLevelAndCategoryBranch. Откат при ошибке запуска: `app_module_loader_tests.cpp:44` ThrowingInitializeRollsBackInReverseAndRethrows. Проверки в Release: `eng_assert_tests.cpp:6` VerifyEvaluatesConditionExactlyOnce.
- Осталось:
  - контекста операции в журнале нет: в записи только время, уровень, категория и текст (#1817);
  - время кадра и FPS в редакторе есть, теста нет; профайлер в пресете `release` выключен (#1815);
  - памяти и задач в интерфейсе редактора нет (#1815, #1816);
  - обработчика падений нет (#594).

### Игровой UI

**GUI01 миры UI на экране и на объектах — закрыто**
- `scn_world_display_tests.cpp:263` AMonitorOfAPrefab_ShowsTheCameraOfItsEmbeddedWorld, `scn_world_display_tests.cpp:1014` AHudMovedFromTheScreenToAMonitor_KeepsItsWorld, `scn_screen_input_tests.cpp:1484` AWorldShownOnTheScreenAndOnAMonitor_TakesTheCursorFromTheOneItIsOver. GL: `app_engine_gl_picture_tests.cpp:437` TwoMonitors_ShowTheirWorldsUprightFromOneAtlas.

**GUI02 раскладка и масштаб — закрыто**
- `scn_ui_layout_tests.cpp:192` anchors_hold_across_aspect_ratios_and_scales, `scn_world_display_tests.cpp:908` AResizingDisplay_SizesItsCameraAndLayoutOnceAndFollowsTheView.
- Замечание: масштаб интерфейса игры задаёт поле `player_scale`. С масштабом Windows его ничто не связывает: #1827.

**GUI03 текст — закрыто**
- Кириллица и латиница: `fnt_sdf_tests.cpp:328` RasterizeSdf_MakesTheGlyphsOfNotoSans. Перенос: `rnd_text_layout_tests.cpp:210` WordWrap_BreaksAtSpaces_TrailingSpacesDoNotCount. Многоточие: `rnd_text_layout_tests.cpp:318` EllipsisByWidth_CutsWholeClusters_DropsTheSpacesBeforeIt. Эталоны на GL: `fnt_text_golden_tests.cpp:446` TextGolden_Screen150, `fnt_text_golden_tests.cpp:516` TextGolden_Monitor150.

**GUI04 списки, 1000 карт — частично**
- `scn_ui_grid_tests.cpp:230` a_thousand_items_scroll_with_ninety_elements, `scn_ui_grid_tests.cpp:899` a_warm_scroll_takes_nothing_from_the_heap, `scn_screen_input_tests.cpp:879` TheWheelOverAList_ScrollsItToItsEnds_AndDoesNotReachTheWorldBelow. GL: `app_engine_gl_picture_tests.cpp:753` AScrolledList_IsCutAtItsContainer_PanelsAndTextsAlike.
- Осталось: «без фризов» не доказано. Время меряет только `nightly.yml:372` «Run UI grid benchmark», ночь, нулевой рендер, без порога, который роняет CI.

**GUI05 ввод — закрыто**
- `scn_screen_input_tests.cpp:397` AButtonHearsTheCursorComeAndClick_AndNoClickWhenReleasedElsewhere, `scn_screen_input_tests.cpp:1044` ADraggableElement_SaysStartMoveAndDropOnATarget_AndGivesNoClick, `scn_screen_input_tests.cpp:723` ADisabledElement_StopsThePointerAndHearsNothing_AlsoUnderADisabledPanel, `scn_screen_input_tests.cpp:1309` AClickOnAMonitor_GoesToItsWorldWhereTheRayMeetsIt, `scn_screen_input_tests.cpp:348` AModalDisplay_BlocksTheWorldBelowEverywhere, `scn_screen_input_tests.cpp:1661` APressOnAFocusableElement_GivesItsWorldTheKeyboard_AndEscapeTakesItBack.
- Замечание: перетаскивание между мирами — #1806.

## 5. Ручная приёмка на Windows

Две машины: **чистая** (Windows 10/11 x64, без Visual Studio) и **рабочая** (Visual Studio 2022 17.14 или новее). Шаги с пометкой «ждёт» пройти пока нельзя.

| № | Машина | Что сделать | Что должно получиться |
|---|---|---|---|
| 1 | чистая | Распаковать zip редактора, выполнить `bin\editor.exe --project projects\sandbox` | Редактор открылся, сцена нарисована, ошибки про недостающие DLL нет |
| 2 | рабочая | File → New Project..., указать пустую папку | Открылся редактор с новым проектом, прежний закрылся |
| 3 | рабочая | В меню Build собрать игру, согласиться доверять проекту, нажать Play | Сборка прошла, модуль загружен, игра идёт; Stop возвращает сцену как была |
| 4 | рабочая | В браузере ассетов Create Document..., заполнить строку, список (добавить, удалить, переставить), ссылку; сохранить, перезапустить редактор, открыть файл | Все значения на месте, JSON руками не правился |
| 5 | рабочая | Собрать сцену AC03: стол, камера, префаб карты, два экземпляра, у каждого своя правка; Ctrl+Z и Ctrl+Y; сохранить, перезапустить. Ждёт #1824, пока взять импортированную модель | Правки не смешались, отмена вернула всё по шагам, после перезапуска сцена та же |
| 6 | рабочая | Щёлкать по объектам и выделять рамкой при масштабе Windows 100 и 150 %, двигать гизмо | Выделяется то, что под курсором; одно перетаскивание отменяется одним Ctrl+Z |
| 7 | рабочая | Изменить уровень, подождать автосохранения, снять редактор через Диспетчер задач, запустить снова | Предложено восстановление, правки вернулись, файл на диске прежний. Если до запуска изменить файл другой программой, Save должен спросить (#1823) |
| 8 | рабочая | Импортировать PNG и glTF, изменить исходник, сделать Re-import... | Картинка и модель обновились, ссылки в сцене целы |
| 9 | рабочая | Сделать ошибку в шейдере проекта | Объект рисуется прежним шейдером, в Problems строка с файлом и номером строки, щелчок ведёт к ней |
| 10 | рабочая | Десять раз Play и Stop на своём проекте, смотреть память в Диспетчере задач | После первых циклов память не растёт |
| 11 | рабочая | Тестовая UI-сцена: прокрутить 1000 карт, перетащить карту, открыть диалог, навести на монитор; 100 и 150 %, два разрешения. Ждёт #1638 | Рывков нет, текст читается, ввод идёт туда, куда смотрит курсор |
| 12 | чистая | Запустить упакованную игру из новой папки, поиграть, закрыть, запустить снова. Ждёт #224, #1821 | Игра идёт без редактора и Visual Studio, сохранение на месте, в папке игры ничего не изменилось |
| 14 | рабочая | В sandbox собрать модуль игры, открыть `levels/generator.desc`, нажать Play; «Создать»; включить «Отказ», «Создать», «Повторить»; выключить «Отказ», «Повторить»; «Создать» и сразу Stop | Во время ожидания видны проценты; картинка сменилась; отказ назван в строке состояния, прежняя картинка осталась; повтор без отказа дал новую; Stop не ждёт заметно, после него и нового Play ошибок нет |

## 6. Какой документации не хватает

Список для #48. Сами документы пишутся после cook. Место — предложение.

| Документ | Для кого | Что есть сейчас | Куда |
|---|---|---|---|
| Сборка игры и toolchain: версия MSVC, пресеты, типичные ошибки | разработчик игры на Windows | `Editor/package/README.txt` (версия MSVC), комментарии в `CMakeLists.txt` шаблона | `docs/user/BUILD.md`, коротко в README шаблона проекта |
| Сборка движка из исходников на Windows | разработчик движка | `README.md` без шагов для Windows; `CLAUDE.md` написан для агентов | `README.md` |
| Восстановление после сбоя: где автосохранения, журналы, резервные копии сохранений | автор контента | только дизайн, `docs/epics/editor/EPIC-60.md` | `docs/user/RECOVERY.md` |
| Обновление движка и проекта: копия, миграция, откат | владелец проекта | дизайн, `docs/epics/desc-driven/EPIC-58.md`; справка `editor --help` | `docs/user/UPGRADE.md` (вместе с #47) |
| Упаковка игры: что входит, как проверить, что отдать игроку | разработчик игры | только дизайн, `docs/roadmap/design/DISTRIBUTION.md` | `docs/user/PACKAGE.md` (вместе с #46, #224) |

Исправить сразу: `Editor/package/README.txt` говорит, что журналы пишутся в `logs\` рабочей папки. После #713 они в `<project>/.cache/logs` или в папке пользователя.
