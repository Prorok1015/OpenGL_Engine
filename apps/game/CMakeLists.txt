cmake_minimum_required(VERSION 3.16)
project(game)

# The shipping host (#591, docs/roadmap/design/DISTRIBUTION.md): the static engine and the project's game modules
# compiled in, nothing from Editor/. The shared configurations build the editor instead.
if(SNK_ENGINE_SHARED)
	message(STATUS "Shared engine (SNK_ENGINE_SHARED=ON): the game host is not built (#591)")
	return()
endif()

add_subdirectory(host)

add_executable(${PROJECT_NAME} main.cpp)
snk_utf8_code_page(${PROJECT_NAME})
target_link_libraries(${PROJECT_NAME} PRIVATE snk::game_host PRIVATE snk::sanitizers)

if(EMSCRIPTEN)
	# The sandbox with its module, for the UI scene in a browser (#2264).
	set(_sandbox ${CMAKE_SOURCE_DIR}/projects/sandbox/code/src)
	add_library(sandbox_objects OBJECT ${_sandbox}/card_pictures.cpp ${_sandbox}/field_debug.cpp ${_sandbox}/generator.cpp
		${_sandbox}/sound_desk.cpp ${_sandbox}/ui_language.cpp ${_sandbox}/ui_scene.cpp ${_sandbox}/ui_scene_module.cpp)
	snk_add_game_host(sandbox MODULE sandbox_objects NAME sandbox_ui_scene)
endif()
