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
	# The sandbox with its module as a page (#2281).
	include(SnkWebPage)
	set(_sandbox "${CMAKE_SOURCE_DIR}/projects/sandbox")
	file(GLOB _sandbox_sources CONFIGURE_DEPENDS "${_sandbox}/code/src/*.cpp")
	add_library(sandbox_objects OBJECT ${_sandbox_sources})
	snk_add_game_host(sandbox MODULE sandbox_objects NAME sandbox_ui_scene)
	snk_web_page(sandbox ID snake-engine.sandbox TITLE "Sandbox" PROJECT "${_sandbox}" LEVEL levels/ui_scene.desc)
endif()
