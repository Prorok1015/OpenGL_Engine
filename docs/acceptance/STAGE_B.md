# Приёмка этапа Б (0.4.0): обещание и чем доказано

**Черновик.** Веха: [Этап Б](https://github.com/Prorok1015/OpenGL_Engine/milestone/9). Основание: критерии задач вехи и `docs/releases/v0.4.0.md` (срез main @e69d0ef3, 2026-12-28).
**Слито после среза:** #2169 (карты при смене шейдера), #2174 (стартовый уровень), #2177 (материалы из glTF), #2178 (небо светит), #2186 (металл отражает небо). Проверено на общих сборках, §5.1 и §5.2.

## 1. Итог

- Правила данных, поведение в Play и команды проверяют тесты и шаги CI. Картинку проверяет программный Mesa под Linux.
- **Не проверено нигде:** звук на слух, вид и скорость на настоящей видеокарте. Это делает владелец: [WINDOWS-0.4.0.md](WINDOWS-0.4.0.md).
- Отмеченных критериев без полного доказательства: 1 (§3). Обещаний заметок без доказательства не осталось.
- **Зелёной ночи на main нет с 26 декабря** (3e735d9a). Ночь 28 декабря красная: тесты Windows Release, исправлено в #2162, новой ночи ещё не было. Пакет Windows проверен отдельным прогоном [52341424095](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52341424095): main @4b99411e с исправлением #2213. Тесты Windows Release в нём не запускались, последний раз они прошли на main @ab91e569 с #2162. Выпуск делается только с зелёного коммита.

## 2. Обещание → доказательство

Как читать:
- **Имя теста** — `tests/`, прошёл на main @2abb474a, [прогон 52261931034](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52261931034) (Coverage, Clang Debug, Windows MSVC Debug, GCC Shared). Тест новее этого среза прошёл в прогоне своего PR: ¹ — [52247816158](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52247816158), ² — [52261575935](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52261575935), ³ — [52276022608](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52276022608) (#2184, в main f5797242).
- **GL** — тест рисует настоящим GL на Mesa, только в Linux Clang Debug.
- **Шаг** — шаг `build.yml`; **ночь** — `nightly.yml` или `windows-package.yml`. «Проверка пакета Windows» последний раз прошла 28 декабря в [52341424095](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52341424095) (main @4b99411e и #2213). Тесты Windows Release последний раз — в [52235144541](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52235144541): Release с тестами, Debug, проверка пакета и упакованная игра со звуком. Это ветка поверх main @ab91e569 (#2155) с исправлением #2162.
- **Снимок** — картинка живого редактора в задаче.

### Звук (#51)

| Обещание | Чем доказано | Чего нет |
|---|---|---|
| Эффекты, источники, музыка из `.wav` и `.ogg` | `AShortSound_IsHeardOnce_AndItsVoiceGoes`, `ASourceComesFromItsDesc_AndASnapshotOfTheWorldKeepsIt`, `ASine_KeepsItsLevelAndFrequency` | на слух |
| Музыка сменяется плавно и переживает смену уровня | `TheMusic_GoesOnInTheNextLevel`, `PlayAndStop_TwentyTimes_LeavesNoMusicBehind` | на слух |
| Перезагрузка модуля не обрывает музыку | `the_music_goes_on_from_its_place_after_a_reload_in_play` (начало имени) | — |
| Громкости игрока, без щелчков, сохраняются | `AVolumeChangedWhileASoundPlays_DoesNotClick`, `TheChoiceIsInThePlayersFile_AndTheCommandLineIsStronger`, `WhatTheModuleDeclaredItself_IsReadByItsRange` | на слух |
| Молчит без фокуса | `AGameWithoutFocus_IsMuted` (начало имени) | настоящее окно |
| Нет карты, потеря и смена устройства | `WithoutADevice_TheStatusTellsTheRest`, набор `aud_device_output_tests` (поддельное устройство) | настоящие наушники, сон компьютера |
| Импорт, прослушивание, кнопка «без звука», Problems | `edt_sound_import_tests`, `PlayOfTheGame_StopsTheSound_AndRefusesAnother`, `TheItemOfThePlayMenu_IsThePersonsAlone_AndIsCheckedWhileMuted`; шаг «Smoke run (listening to a sound)» | — |
| Собранная игра играет звук | ночь [52215618822](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52215618822), Windows, «Packed game headless run (static engine)», Release и Debug; то же на Linux шагом CI | на слух |

### Анимация (#1471)

| Обещание | Чем доказано | Чего нет |
|---|---|---|
| Клипы играет `timeline_player`; `play_animation` работает | `scn_timeline_player_tests`, `scn_play_animation_tests` | — |
| Миграция переносит клипы, стартовый клип, скорость, повтор | `AController_BecomesAPlayer_WithItsClipSpeedLoopAndAutoplay`, `InstancesThatStartWithDifferentClips_KeepThem_InWhateverOrderTheFilesCome`, `ARollback_PutsTheClipBack_AndDeletesItsFile`; шаг «Migration from the command line» | проект владельца |
| Что не перенесено, названо в отчёте | `AControllerOfAnUnknownClip_Stays_AndIsNamedInTheReport`, `AClipThatCannotMove_StaysInside_AndIsListedWithWhatToDo_WhileTheOthersMove` | — |
| Клипы с одним именем не сливаются (#1986) | `ClipsOfOneName_AreClipsOfTheirOwn_EachWithItsTracksAndItsLength`, `AModelWithRepeatedNamesImportedAgain_WritesTheSameFiles` | — |
| Анимированный корень не портит расстановку (#2107) | `AnInstanceOfAModelWithAnAnimatedRoot_KeepsItsPlacementWhileItPlays`; снимок в #2107 | — |
| Переходы между клипами (#1475) | `Anim_HalfwayThroughABlend` (начало имени), `scn_timeline_player_tests` | — |
| Окно таймлайна: ключи, кривые, события, копирование, Undo | `DraggingAKey_MovesItOnTheSnapStep_AsOneRecord`, `ADraggedBezierHandle_IsInTheSavedFile`, `CopiedKeys_ArePastedAtTheCursor_AndCutIsOneRecord`, `AnEventAddedAndDraggedInTheWindow_IsInTheSavedFile` | — |
| Предпросмотр ничего не пишет | `PreviewingAnEditedClip_WritesNoFileOfTheProject_AndClosingTheWindowFreesItsMirrors`, `APreviewPlayedToItsEnd_SavesTheSameBytes_WithNoPreviewField` | — |
| Импортированный клип только читается, есть своя копия (#1995) | `AnImportedClip_RefusesAddTrackAndAnimate_WithTheReason`, `AReimport_LeavesTheCopyOfAnImportedClipAsItIs` | — |
| Команды `timeline.*` для агента (#1993) | `EveryEditingCommand_ChangesTheClip_AndAGivenGenerationIsAlwaysChecked`; шаг «MCP timeline» | — |
| Не медленнее 0.3.0 | замеры в #1474 (1,02 и 0,98), в PR #2027 кадр скелета −48 % | — |
| Старый снимок мира (`capture_world`) внутри сохранения игры | `AnOlderSnapshotIsMigrated_ANewerOneRefused`; модели стоят до `play_timeline`: `AModelOfAWorldCapturedByEngine030_StandsStillUntilPlayTimeline`³ | — |

### Свет, тени, материалы, частицы (#569)

| Обещание | Чем доказано | Чего нет |
|---|---|---|
| Тень от направленного света (#2038) | GL `ACardLyingOnATable_ShadesIt`, набор `scn_shadow_fit_tests`; шаг «Capture run (shadows)» | видеокарта: дрожь края, скорость |
| Новый проект сразу с тенью и частицами (#2041) | шаг «The template's scene has shadows», картинка «Upload the new project's first screen» | видеокарта |
| Точечный свет и прожектор, не больше 12 на камеру (#2043) | GL `APointLight_FadesWithTheDistance_AndASpotLightsItsConeAlone`; `PastTheLimit_ThoseThatReachNearestAreTaken_InTheirOwnOrder`, `AViewWithTooManyLights_SaysSoWhileItSleeps`; снимок в #2043 | скорость |
| Значки и ручки света в сцене | `ADragOfARadiusOrARange_IsWhereTheMousePoints_AndKeepsItsLimits`, `AClickOnTheIconOfALight_NamesItsNode` | — |
| Свет поворачивается с узлом (#1878) | `TheTurnOfTheNodeAndOfItsParents_TurnsTheLight_AndScaleDoesNot` | — |
| Неравномерный масштаб (#1880) | GL `ASlopingFace_ScaledUnevenly` (начало имени) | — |
| Near 0,1 (#1888) | GL `ADefaultCamera_HidesAPlateRightBehindAnother` | — |
| «Linear light» в Project Settings (#2042, #2110) | GL `TheLinearPipeline_AddsLightAndBlendsInLinearColour`; `AChoiceIsWrittenAndApplied_AndRevertPutsTheFirstOneBack`; снимок в #2110 | видеокарта, скорость |
| Bloom (#2045) | GL `AFire_GlowsAllAround_AndLessTheFartherFromIt`, `APictureNoBrighterThanWhite_IsTheSameWithBloom`; `TheBloom_IsPreviewedWithoutWriting_ThenWritten_AndReverted`, `TheBloomOfTheProject_ReachesThePackedGame` | видеокарта, скорость |
| Готовые unlit и transparent (#2039, #2071) | GL `TheTransparentMaterial_IsDrawnHalfOverWhatIsBehindIt` | — |
| Металл и шероховатость (#2044) | GL `AMetalRoughSurface_IsLitAsAPhongOne_AndItsHighlightIsAsWideAsItIsRough`¹, `TheMapsOfAMetalRoughMaterial_MultiplyItsNumbers`¹ | видеокарта, скорость |
| Шесть мест под карты, `define` у `samplers` | `TheDefineOfASampler_IsReadAndWrittenBack_AWrongOneIsAWarningAndNotUsed`¹ | живой снимок окна материала |
| Любой параметр шейдера на таймлайне (#1676) | `AParameterTheShaderDeclares_IsWrittenForItsObjectAlone`, `ATrackOfAMaterialParameter_MakesNoGpuBufferInAWarmFrame`³, `AReservedNameOrANumberThatIsNoFloat_IsNoMember` | — |
| Частицы в редакторе, Play и игре (#2040, #2123) | `EveryEffect_IsAnEmitterWithLiveParticlesInPlay`, `TheSelectedNodeAndItsChildrenPlay_TheOthersRest`, `AWorldHoldsNoMoreThanItsBudget`, GL `AGlowingParticle_IsNotCutAtWhite`; собранная игра рисует частицы: PR #2164, [52238771714](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52238771714); снимок в #2040 | видеокарта, скорость |
| Испорченная геометрия читается один раз (#1778) | `AGeometryThatDoesNotLoad_IsReadAndSaidOnce_AndDrawnOnceItIsMended` | — |
| Проход `draw` принимает один вход | `ADrawPassWithTwoInputs_IsNotAccepted_AndTheLastGoodPipelineStays`³ | — |

### Языки (#52)

| Обещание | Чем доказано | Чего нет |
|---|---|---|
| Ключи, формы числа, подстановки, запасной язык | `APluralStringTakesItsFormByCount_OfTheLanguageThatHasIt`, `TheStringFollowsItsArgumentsAndTheLanguage` | — |
| Окно Strings, автосохранение, восстановление | `ASaveWritesTheChangedTable_AndNotOverAChangeOnDisk`, `WhatWasNotSavedComesBackFromTheAutosave_TheOpenCellToo`; снимки в #1969, #2034 | — |
| Предпросмотр языка и псевдоязык | `TheChoiceIsKeptWithTheSettingsOfTheEditor`, `ThePseudoLocaleAccentsAndLengthensWhatIsSeen_NotThePlaceholders`; картинки «Upload the pictures of the languages» | — |
| CSV для переводчика и обратно | `ACsvComesBackAsItWasWritten_WithTheSeparatorsAndLineBreaksOfExcel`, `APartialFileWritesOnlyItsCells_IntoTheTableThatMatchesTheBaseOne` | настоящий Excel |
| Собранная игра на русском | шаг «Packed game headless run»: в журнале «the language shown is 'ru'» | — |

### Игрок, сцена, редактор, поставка

| Обещание | Чем доказано | Чего нет |
|---|---|---|
| Переназначение клавиш (#1902) | `ALoadedGameModule_RebindsAnAction_AndTheWorldPlaysTheNewKey`, `ASharedKey_IsRefusedOrListed_AndResetAllGivesTheProjectBack` | — |
| Настройки игрока между запусками (#1910) | `WhatOneRunChose_TheNextRunStartsWith` | — |
| Короткое нажатие не теряется (#1896) | `AClickWithinOneFrame_IsAPressAndThenAReleaseWithAClick`, `AKeyTappedWithinOneFrame_IsPressedAndThenReleased` | — |
| Правки вложенных моделей действуют (#2021) | `ARecordOfOneField_IsApplied` (начало имени), `PrefabsThatAddEachOtherWithoutEnd_AreCutByTheInstancesOnOnePath` | — |
| Поворот и малый масштаб переживают сохранение (#2129) | `ANodeTurnedAboutTwoAxes_SavedAndOpened_IsWhereItWasLeft` | — |
| Повторный импорт называет теряемые правки (#2139) | `EditsOfNodesAndComponentsThatMove_AreCountedPerFile_AndOthersAreNot` | — |
| Уровень двойным щелчком; вопрос о правках (#2052, #2067) | `ADoubleClickOnALevel_WithUnsavedChanges_AsksFirst`, `OpenLevel_WhenTheLevelIsDirty_AsksAfterThePick_CancelKeepsItAndItsChanges` | — |
| Списки вместо скрытых полей (#2062) | `EveryEnumerationFieldOfTheEngine_IsKnownToTheRegistry` | — |
| Компоненты словами, поиск (#2171) | `ATypeName_IsShownAsWords`², `TheSearch_FindsAComponentByItsWordsAndByItsTypeName`² | — (подсказка живьём, §5.2) |
| Upgrade Project: сборка, план, миграция, копия | `AFailedStepChangesNothing_AndTheWholeFlowMigratesWithABackup`; шаг «Headless MCP project migration»; на Windows — проверка пакета 28 декабря, раздел 8 (проект из шаблона) | проект владельца, окна мышью |
| Редактор 0.3.0 не откроет обновлённый проект | шаг «Non-interactive run refuses a newer project (exit 3)» — тем же редактором, не настоящим 0.3.0 | настоящий 0.3.0 |
| `crash.log` с потоком, стеком и файлом символов (#1867) | шаг «Shipping host log and crash reports»; Windows — [52198255185](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52198255185) | — |
| DebugGame-игра в редакторе Release на Linux (#1920) | ночь 52215618822, «Package a game with the installed editor and run it» | — |
| Редактор без окна на Windows убирает временную папку (#1898) | проверка пакета Windows 27 декабря ([52046719122](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52046719122)): строки «cannot remove the scratch folder» в журнале нет | — |
| Новый проект на MSVC собирает русский текст верно, ключ `/utf-8` (#1900) | та же проверка пакета 27 декабря | — |

## 3. Отмечено или обещано, а доказательства нет

**Отмеченные критерии:**

| Задача | Критерий | Чего не хватает |
|---|---|---|
| #2114 | «Редактор не удаляет копию другого открытого редактора» | Тест держит два декодера в одном процессе. Два настоящих редактора не запускались |

Доказано после черновика, #2184 (прогон ³): дорожка материала не создаёт буферов видеокарты (#1676), отказ `draw` с двумя входами, модели из снимка 0.3.0. Критерии #1970: `libsnk_engine.so` не экспортирует имён miniaudio, ogg и vorbis — теперь это шаг CI «Check the engine library exports no audio library symbol» (Linux GCC Shared); `snk_engine.dll` и сообщение configure без подмодуля проверены вручную 28 декабря.

Доказано на общей сборке 28 декабря (§5.1): картинки трёх эффектов (#2123), автосохранение 0.4.0 в редакторе 0.3.0, записи `.replay` из 0.3.0.

**Обещания в заметках:** последнее, подсказка с именем типа компонента (#2171), доказано живьём на второй общей сборке: в «+ Add Component» у строки «Particle emitter» подсказка `particle_emitter_desc`, поиск находит её по обоим именам.

## 4. Открытое и неотмеченное

- **Отмечены 28 декабря по тестам:** #2133 (`SdkPath_ACacheOfAnotherFolderConfiguresFresh`), #2137 (`APrefabOfAReadOnlyLayer_GivesItsClips_AndIsNotWritten`). У #50 критерий не отмечен: он перенесён в #1472 и отмечен там.
- **Закрыты с открытым остатком:** #2139 (`animated_root_of` не узнаёт узел у корня без имени), #1994 (фильтр «только выбранный узел» отложен решением).
- **Критериев нет вообще:** #1867, #2034, #2038, #2040–#2045, #2047, #2107. Приняты по тексту задачи.
- **#569:** ни один из четырёх критериев не отмечен, доказательства есть в §2. Частицы в упакованной игре Shipping видны на второй общей сборке (Linux), §5.2.
- **#1476:** три критерия не отмечены, но доказаны строками «Окно таймлайна» и «Предпросмотр» в §2. Отметка ждёт разрешения владельца.
- **Ждут владельца:** #1974, #1977 (на слух), за ними #51.
- **Открыты в вехе:** #2049 (подмодуль samples), #2080 (исходная поза), #1981 (релиз libvorbis: проверить перед выпуском). Закрыты слияниями после среза: #2168 (#2169), #2173 (#2174), #2179 (#2180).

## 5. Что проверяет команда на общей сборке

Без человека: Xvfb (`tools/run_headless.sh`) и команды агента. Для каждого пункта нужны снимок или строка журнала.

**Список владельца** ([WINDOWS-0.4.0.md](WINDOWS-0.4.0.md)) пройден на второй общей сборке, кроме звука на слух и Excel; итог в §5.2.

**Что считаем по снимкам владельца** (границы из #569, предварительные; номера — шаги WINDOWS-0.4.0.md):

| Тема | Считаем | Граница, мс |
|---|---|---|
| Весь кадр | 13, оба снимка | 16,6 |
| 12 ламп | 16 − 13 | 2 |
| Дым, фейерверк | 17 − 13, 18 − 13 | 1 |
| Reflection неба | 13 − 19 | 0,3 |
| Ambient неба | 19 − 20 | 0,2 |
| Bloom | строки `bloom_*` в 13; 20 − 21 | 1,5 |
| Тени | 21 − 22 | 2 |
| Линейный свет | 22 − 23 | 1,5 |

Материал «металл и шероховатость» (граница 2 мс) список больше не меряет отдельно: раньше для этого меняли материал пола. Пол шаблона — `default_lit`, обычный материал, поэтому отражение здесь платит только шар, а не весь экран.

**Что ищем в его журнале:** строки `opengl/debug` уровня warn и error. Прежде всего на NVIDIA: «texture object (0) bound to texture image unit 0 does not have a defined base level» (часть слов у драйвера может отличаться, искать `base level`). На Mesa это не проверить. Отладочный вывод OpenGL включён и в сборке Release.

| № | Что сделать | Чем | Ожидаем |
|---|---|---|---|
| 1 | Новый проект: первый экран, Play | `play.start`, `viewport.capture` | тень, искры, куб крутится, Problems пуст |
| 2 | Материалу с картами сменить Phong на metal/rough и обратно, Undo (#2169) | Xvfb, мышь | картинка остаётся; Undo одним шагом |
| 3 | Уровень: «Set as Start Level», закрыть, открыть; New Level (#2174) | Xvfb, мышь | открылся этот уровень; в новом есть «Game Camera» |
| 4 | Добавить две лампы и искры через «+ New Entity» | Xvfb, снимок меню | имена словами, «Point light 2» |
| 5 | Меню «+ Add Component»: поиск `particle` и `particle_emitter_desc`, навести мышь (#2171) | Xvfb, снимок | «Particle emitter» по обоим словам, подсказка с именем типа |
| 6 | Небо: Ambient 0 и 0,3, обычный и линейный свет (#2178) | `desc.write`, `viewport.capture` | при 0 картинка прежняя, при 0,3 тени светлее и с цветом неба |
| 7 | Всё вместе в Linear light: тень, 4 лампы, металл, прозрачное, Bloom | `viewport.capture` в Edit и Play | нет чёрных пятен, Edit и Play одинаковы |
| 8 | Sparks, Smoke, Firework в обоих режимах (#2123) | `viewport.capture` | шесть картинок в задачу |
| 9 | Упаковать проект из п. 7 и запустить с окном | `project.package`, Xvfb | вид как в Play |
| 10 | Модель с двумя клипами: импорт, Preview, своя копия, ключ, повторный импорт | `timeline.*`, `editor.save` | копия цела, модель на месте |
| 11 | Проект 0.3.0 обновить кнопкой **Upgrade Project...**, затем откатить | Xvfb, мышь; `project.migrate_rollback` | отчёт без потерь; после отката файлы байт в байт |
| 12 | Проект после п. 11 открыть редактором из выпуска 0.3.0; то же с его автосохранением | пакет Linux 0.3.0 | отказ словами, как в заметках |
| 13 | Открыть запись `.replay` из 0.3.0 | `play.replay` | понятный отказ, без падения |
| 14 | Песочница: уровень `ui_language` на `ru`, `en`, `qps` | `viewport.preview_language` | тексты не обрезаны |
| 15 | Экспорт CSV, правка одной ячейки, импорт | Xvfb, мышь | изменилась одна строка |
| 16 | Два редактора разных сборок импортируют по очереди (#2114) | **Windows**, шаг в ночи | копия первого не удалена |
| 17 | Небо: Reflection 0 и 1, обычный и линейный свет, металлический шар (#2185) | `viewport.capture` | при 0 картинка прежняя, при 1 шар отражает небо без швов |
| 18 | Ползунок Reflection: с 1 через 0 обратно к 1, затем Undo и Redo (#2185) | Xvfb, мышь; `metrics.get`, `worst_ms` | отражение пропадает и возвращается, заметной паузы нет |

### 5.1. Результаты на общей сборке

Сборка 143f9501 (0.4.0, Linux, GCC 13, Release), 28 декабря 2026, программный Mesa. Пункты 1–5, 10, 11 проходит команда Editor, 16 отложен до Windows. Снимки: ветка [`wip/acceptance-0.4.0-pictures`](https://github.com/Prorok1015/OpenGL_Engine/tree/wip/acceptance-0.4.0-pictures/pictures/acceptance-0.4.0).

| № | Итог | Что получилось |
|---|---|---|
| Шаги 10–25 и 27 владельца (прежний список, 4cc98149) | пройдены | Инструкция переписана: шесть мест не сходились (см. ниже). Шаг 26, облёт сцены, не проходился: дрожь края тени видно только в движении |
| 6 | да | При 0 картинка до и после включения совпала байт в байт, в обоих режимах. При 0,3 тени светлее и синее |
| 7 | да | Edit и Play одинаковы, Problems пуст |
| 8 | да | Шесть картинок. В Linear light искры и фейерверк огненные; гаснущие точки фейерверка на синем небе персиково-розовые |
| 9 | да | Упакованная игра на том же кадре выглядит как Play |
| 12 | да | 0.3.0 проект 0.4.0 не открывает и говорит почему, без окна код 3. Автосохранение 0.4.0: «failed their checks and cannot be restored», «Discard all» удаляет |
| 13 | да | Повтор начинается с предупреждениями о версии и уровне и встаёт на паузу на первой сверке: «the state differs from the recorded one». Падения нет |
| 14 | да | ru, en и псевдоязык помещаются |
| 15 | да | Изменилась одна строка. У вопроса нет кнопки отмены: #2199 |
| 17 | да | Шар отражает небо без швов; при 0 картинка прежняя |
| 18 | да | Отмена и возврат работают. Пока ползунок тянут, Viewport не меняется, так у всех полей Inspector: #2200 |

**Время отражения, Release.** Первое включение (0 → 1) и смена силы (0,5 → 1), шесть раз: средний кадр 38–45 мс, худший после включения 49–55 мс, это от −1 до +8 мс к худшему кадру до него. Весь рост в стадии `render`. Отражение на экране примерно через 0,1 с. Кадр рисует процессор, поэтому время видеокарты отсюда не видно.

**Что не сходилось в списке владельца:** Project Settings закрывал список узлов; таблица GPU была спрятана под разделом CPU, а с Bloom не помещалась; новый шар появлялся в камере и закрывал весь вид; искры без выбора узла не играли, и сияния не было видно; у дыма не было позиции; камера готовой игры смотрит с другой точки.

**Чем проверено.** Пакет 0.3.0 — Linux с 6514cb11: в нём нет только последнего PR выпуска (#2144, сохранение поворотов). Он запущен с glibc 2.43 из пакета Ubuntu, загрузчик моделей при таком запуске не работал; на пункты 12 и 13 это не влияет.

**Перед выпуском:** зелёная ночь на коммите выпуска; #1981; `docs/releases/CHECKLIST.md`.

### 5.2. Вторая общая сборка

Сборка c8af7cf1 (0.4.0, Linux, GCC 13, Release, [прогон 52325450288](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52325450288)), 28 декабря 2026, программный Mesa.

| Что | Итог | Что получилось |
|---|---|---|
| Шаги 1–2 и запуск из шага 9 | да, после исправления | На сборке c8af7cf1 песочница не упаковывалась. Исправлено в #2213; [проверка пакета Windows](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52341424095) упаковала её установленным редактором, и уровень со звуком отыграл (#2212). Звук на слух остаётся владельцу |
| Шаги владельца 10, 11, 13–23 | да | Всё видно, как описано. Поправлены место дыма и слова о том, что видно; место ламп вписывать больше не нужно: новый узел встаёт перед камерой |
| Шаг 12 | частично | Камеру поставить можно. Дрожь края тени при облёте не проверялась: её видно только в движении |
| Шаги 24–26 | да | Проверено на песочнице из 0.3.0: перезапуск, сборка, план на 11 файлов, отчёт «ok», Play. В списке не хватало вопроса о доверии |
| Шаги 27–28, без Excel | да | Правка внесена скриптом: «1 strings of 'ru' change.», **Cancel** ничего не пишет, у вопроса о перезаписи тоже (#2199) |
| Собранная игра нового проекта, 40 запусков | да | Ни строки «no stage of the program», ни ошибок и предупреждений; на снимке через 7 секунд каждого запуска на месте куб, оба шара, пол и тени (#2189) |
| То же с тремя моделями glTF, 40 запусков | да | То же самое: 40 из 40 |
| Импорт glTF с настройками по умолчанию | да | С тремя картами, прозрачная, без материала: материалы «металл и шероховатость», Problems пуст (#2188) |
| Протяжка числа в Inspector | да | Position и Ambient видны сразу, Esc возвращает прежнее, Undo одним шагом (#2200) |
| Искры, дым, фейерверк | да | В Linear light искры и фейерверк золотистые, розового нет: [картинка](https://github.com/Prorok1015/OpenGL_Engine/blob/wip/acceptance-0.4.0-pictures/pictures/acceptance-0.4.0/12_effects_final.png) (#2123) |

### 5.3. Третья общая сборка

Сборка bf1d48cf (main, Linux, GCC 13, Release, [прогон 52366054763](https://github.com/Prorok1015/OpenGL_Engine/actions/runs/52366054763)), 28 декабря 2026. Пройдены части A, D и E списка владельца по тексту из main.

| Что | Итог | Что получилось |
|---|---|---|
| Шаги 1–2 | да | Песочница собрана и упакована кнопкой **Package** в окне редактора; `check_packed_sound.sh` на ней: 1 музыка, 1 эффект (#2212) |
| Шаги 10–23 | да | Всё как описано, кроме дрожания тени при облёте: его не проверяли. Уточнены край тени и место над кубом |
| Шаги 24–26 | да | Новый проект, созданный редактором 0.3.0: сборка, план, отчёт «ok», в Play куб крутится, то есть код проекта работает |

## 6. Что стало с SOUND.md

Отдельный список проверки звука удалён, его шаги вошли в части A–C [WINDOWS-0.4.0.md](WINDOWS-0.4.0.md). Намеренно не вошёл один: `volume` и `pitch` в окне звука. Его проверяют `WhatIsEdited_IsHeardAtOnce`, `TheWindowOfADocument_PlaysItsUnsavedValues` и шаг «Smoke run (listening to a sound)». На Linux звук принят по автоматическим тестам, на слух его никто не проверял.
