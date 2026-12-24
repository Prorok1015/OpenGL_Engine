# A game module as its own shared library, loaded by unit_tests through app::modules::native_library_source
# (#220 PR-7, docs/roadmap/design/MODULE_LAYER.md). Shared engine only: the module links snk_engine like a
# game.dll would; with a static engine it would carry its own copy of every engine singleton.
#
# The other builds of the same module are what a reload swaps in (#435): v2 moves by 2, failing fails to register,
# bad_api reports the next major API version, old_api 3.19 (a game built before 4.0, #758), bad_restore has a system that cannot start while a test sets a trap (#601),
# bad_layout reports a layout key other than the engine's (#614), no_layout reports none (0, #922).
# The trap of bad_restore: an absolute path both the library and the test name, whatever the working directory.
set(_keeper_trap "${CMAKE_CURRENT_BINARY_DIR}/test_game_dll_keeper.trap")
foreach(_variant IN ITEMS "" v2 failing bad_api old_api bad_restore bad_layout no_layout)
	set(_target test_game_dll)
	if(_variant)
		set(_target test_game_dll_${_variant})
	endif()
	add_library(${_target} SHARED test_game_dll.cpp)
	if(_variant)
		string(TOUPPER "${_variant}" _define)
		target_compile_definitions(${_target} PRIVATE TEST_DLL_${_define})
	endif()
	target_compile_definitions(${_target} PRIVATE "SNK_TEST_KEEPER_TRAP_PATH=\"${_keeper_trap}\"")
	target_link_libraries(${_target} PRIVATE snk::engine snk::engine_api snk::sanitizers)
	if(MSVC)
		# snk_engine.dll exports only SNK_API: Boost.JSON (desc serialize/deserialize) needs its own static
		# copy in the module, as in editor_system (SPIKE-218 §3.6). On Linux the engine's copy is used.
		target_link_libraries(${_target} PRIVATE Boost::json)
		# SNK_DECLARE_MODULE instantiates the whole module layout key (C1128 without it, #1655).
		target_compile_options(${_target} PRIVATE /bigobj)
	endif()
	add_dependencies(unit_tests ${_target})
endforeach()

# #558: a module that copies a prefab_node, linked as the project template links `game` (Boost.JSON of its own on MSVC).
# app_module_dll_tests reads and frees the copy after the module is unloaded.
add_library(test_copy_prefab_dll SHARED test_copy_prefab_dll.cpp)
target_link_libraries(test_copy_prefab_dll PRIVATE snk::engine snk::engine_api snk::sanitizers)
if(MSVC)
	target_link_libraries(test_copy_prefab_dll PRIVATE Boost::json)
endif()
add_dependencies(unit_tests test_copy_prefab_dll)

# #1304: a build of the module that needs a library beside it, found only from the folder of the module's held copy:
# $ORIGIN alone as its RPATH (a path into the build tree would find the sibling there instead), the DLL's own folder on
# Windows.
add_library(test_sibling_dll SHARED test_sibling_dll.cpp)
target_link_libraries(test_sibling_dll PRIVATE snk::sanitizers)
add_library(test_game_dll_sibling SHARED test_game_dll.cpp)
target_compile_definitions(test_game_dll_sibling PRIVATE TEST_DLL_SIBLING
	"SNK_TEST_KEEPER_TRAP_PATH=\"${_keeper_trap}\"")
target_link_libraries(test_game_dll_sibling PRIVATE snk::engine snk::engine_api snk::sanitizers test_sibling_dll)
if(MSVC)
	target_link_libraries(test_game_dll_sibling PRIVATE Boost::json)
	target_compile_options(test_game_dll_sibling PRIVATE /bigobj)
endif()
set_target_properties(test_game_dll_sibling PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
add_dependencies(unit_tests test_game_dll_sibling test_sibling_dll)

# edt_play_reload_dll_tests: Play kept across a reload of these builds (#600, HOT_RELOAD_PLAY.md 11).
set(_dll_tests "${CMAKE_CURRENT_SOURCE_DIR}/app_module_dll_tests.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/edt_play_reload_dll_tests.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/edt_game_config_dll_tests.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/edt_game_data_dll_tests.cpp")
target_sources(unit_tests PRIVATE ${_dll_tests})
set_source_files_properties(${_dll_tests} TARGET_DIRECTORY unit_tests
	PROPERTIES COMPILE_DEFINITIONS "SNK_TEST_GAME_DLL_PATH=\"$<TARGET_FILE:test_game_dll>\";SNK_TEST_GAME_DLL_V2_PATH=\"$<TARGET_FILE:test_game_dll_v2>\";SNK_TEST_GAME_DLL_FAILING_PATH=\"$<TARGET_FILE:test_game_dll_failing>\";SNK_TEST_GAME_DLL_BAD_API_PATH=\"$<TARGET_FILE:test_game_dll_bad_api>\";SNK_TEST_GAME_DLL_OLD_API_PATH=\"$<TARGET_FILE:test_game_dll_old_api>\";SNK_TEST_GAME_DLL_BAD_RESTORE_PATH=\"$<TARGET_FILE:test_game_dll_bad_restore>\";SNK_TEST_GAME_DLL_BAD_LAYOUT_PATH=\"$<TARGET_FILE:test_game_dll_bad_layout>\";SNK_TEST_GAME_DLL_NO_LAYOUT_PATH=\"$<TARGET_FILE:test_game_dll_no_layout>\";SNK_TEST_KEEPER_TRAP_PATH=\"${_keeper_trap}\";SNK_TEST_COPY_PREFAB_DLL_PATH=\"$<TARGET_FILE:test_copy_prefab_dll>\"" SKIP_PRECOMPILE_HEADERS ON)
set_property(SOURCE ${_dll_tests} TARGET_DIRECTORY unit_tests APPEND PROPERTY COMPILE_DEFINITIONS
	"SNK_TEST_GAME_DLL_SIBLING_PATH=\"$<TARGET_FILE:test_game_dll_sibling>\""
	"SNK_TEST_SIBLING_DLL_PATH=\"$<TARGET_FILE:test_sibling_dll>\"")
target_link_libraries(unit_tests PRIVATE ${CMAKE_DL_LIBS})

# US-542-C: a module that reads the action map inline and calls gs::input_actions through its exports (rebind of 3.16
# included), loaded by gs_input_actions_dll_tests.
add_library(test_input_actions_dll SHARED test_input_actions_dll.cpp)
target_link_libraries(test_input_actions_dll PRIVATE snk::engine snk::engine_api snk::sanitizers)
if(MSVC)
	target_link_libraries(test_input_actions_dll PRIVATE Boost::json)
endif()
add_dependencies(unit_tests test_input_actions_dll)
set(_input_dll_tests "${CMAKE_CURRENT_SOURCE_DIR}/gs_input_actions_dll_tests.cpp")
target_sources(unit_tests PRIVATE ${_input_dll_tests})
set_source_files_properties(${_input_dll_tests} TARGET_DIRECTORY unit_tests
	PROPERTIES COMPILE_DEFINITIONS "SNK_TEST_INPUT_ACTIONS_DLL_PATH=\"$<TARGET_FILE:test_input_actions_dll>\"" SKIP_PRECOMPILE_HEADERS ON)

# US-66-C: a module that builds the plain results of gs::saves and calls its exports, loaded by gs_saves_dll_tests.
add_library(test_saves_dll SHARED test_saves_dll.cpp)
target_link_libraries(test_saves_dll PRIVATE snk::engine snk::engine_api snk::sanitizers)
if(MSVC)
	target_link_libraries(test_saves_dll PRIVATE Boost::json)
endif()
add_dependencies(unit_tests test_saves_dll)
set(_saves_dll_tests "${CMAKE_CURRENT_SOURCE_DIR}/gs_saves_dll_tests.cpp")
target_sources(unit_tests PRIVATE ${_saves_dll_tests})
set_source_files_properties(${_saves_dll_tests} TARGET_DIRECTORY unit_tests
	PROPERTIES COMPILE_DEFINITIONS "SNK_TEST_SAVES_DLL_PATH=\"$<TARGET_FILE:test_saves_dll>\"" SKIP_PRECOMPILE_HEADERS ON)

# #1627: a module with a code pass, a build of it that throws after it registered the pass's type and one whose pass takes another
# param, loaded by gs_pass_dll_tests.
foreach(_target IN ITEMS test_pass_dll test_pass_dll_failing test_pass_dll_other_schema)
	add_library(${_target} SHARED test_pass_dll.cpp)
	target_link_libraries(${_target} PRIVATE snk::engine snk::engine_api snk::sanitizers)
	if(MSVC)
		target_link_libraries(${_target} PRIVATE Boost::json)
		target_compile_options(${_target} PRIVATE /bigobj)
	endif()
	add_dependencies(unit_tests ${_target})
endforeach()
target_compile_definitions(test_pass_dll_failing PRIVATE TEST_PASS_DLL_FAILING)
target_compile_definitions(test_pass_dll_other_schema PRIVATE TEST_PASS_DLL_OTHER_SCHEMA)
set(_pass_dll_tests "${CMAKE_CURRENT_SOURCE_DIR}/gs_pass_dll_tests.cpp")
target_sources(unit_tests PRIVATE ${_pass_dll_tests})
set_source_files_properties(${_pass_dll_tests} TARGET_DIRECTORY unit_tests
	PROPERTIES COMPILE_DEFINITIONS "SNK_TEST_PASS_DLL_PATH=\"$<TARGET_FILE:test_pass_dll>\";SNK_TEST_PASS_DLL_FAILING_PATH=\"$<TARGET_FILE:test_pass_dll_failing>\";SNK_TEST_PASS_DLL_OTHER_SCHEMA_PATH=\"$<TARGET_FILE:test_pass_dll_other_schema>\"" SKIP_PRECOMPILE_HEADERS ON)

# #1825: a module that registers pictures, unloaded by gs_image_dll_tests while one decodes.
add_library(test_image_dll SHARED test_image_dll.cpp)
target_link_libraries(test_image_dll PRIVATE snk::engine snk::engine_api snk::sanitizers)
if(MSVC)
	target_link_libraries(test_image_dll PRIVATE Boost::json)
	target_compile_options(test_image_dll PRIVATE /bigobj)
endif()
add_dependencies(unit_tests test_image_dll)
set(_image_dll_tests "${CMAKE_CURRENT_SOURCE_DIR}/gs_image_dll_tests.cpp")
target_sources(unit_tests PRIVATE ${_image_dll_tests})
set_source_files_properties(${_image_dll_tests} TARGET_DIRECTORY unit_tests
	PROPERTIES COMPILE_DEFINITIONS "SNK_TEST_IMAGE_DLL_PATH=\"$<TARGET_FILE:test_image_dll>\"" SKIP_PRECOMPILE_HEADERS ON)
