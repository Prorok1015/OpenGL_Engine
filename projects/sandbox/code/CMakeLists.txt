# The game module of the sandbox's UI scene (#1638): a library the editor loads (DISTRIBUTION.md, model 2), built
# with Build > Build Game like the module of any project, or by hand as the project template describes; so is the game
# executable of the preset `shipping`, which Build > Package Game needs. The engine build compiles the module too (a shared
# engine only); unit_tests compile generator.cpp and ui_scene.cpp themselves.
cmake_minimum_required(VERSION 3.24)
project(sandbox_ui_scene LANGUAGES C CXX)

# The module's name in ../project.snkproj.
set(SNK_GAME_MODULE sandbox_ui_scene)
set(SNK_GAME_SOURCES src/card_pictures.cpp src/field_debug.cpp src/generator.cpp src/save_check.cpp src/sound_desk.cpp src/ui_language.cpp
	src/ui_scene.cpp src/ui_scene_module.cpp)

# As in the project template: the sources hold Russian text in UTF-8.
function(snk_utf8_sources target)
	if(MSVC)
		target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>)
	endif()
endfunction()

if(TARGET snk::engine)
	add_library(sandbox_ui_scene SHARED ${SNK_GAME_SOURCES})
	snk_utf8_sources(sandbox_ui_scene)
	target_link_libraries(sandbox_ui_scene PRIVATE snk::engine snk::engine_api snk::sanitizers)
	if(MSVC)
		target_link_libraries(sandbox_ui_scene PRIVATE Boost::json)
		target_compile_options(sandbox_ui_scene PRIVATE /bigobj)
	endif()
	add_dependencies(unit_tests sandbox_ui_scene)
	return()
endif()

option(SNK_SHIPPING "Build a game executable with the module and the static engine compiled in" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
# DebugGame and Release as in the project template.
set(CMAKE_CONFIGURATION_TYPES DebugGame Release)
if(MSVC)
	set(CMAKE_CXX_FLAGS_DEBUGGAME "/Od /Ob0 /Zi")
	set(CMAKE_SHARED_LINKER_FLAGS_DEBUGGAME "/DEBUG /INCREMENTAL:NO")
else()
	set(CMAKE_CXX_FLAGS_DEBUGGAME "-O0 -g")
	set(CMAKE_SHARED_LINKER_FLAGS_DEBUGGAME "")
endif()

if(NOT snake_sdk_DIR AND DEFINED ENV{SNAKE_SDK_DIR})
	set(snake_sdk_DIR "$ENV{SNAKE_SDK_DIR}" CACHE PATH "Folder holding snake_sdkConfig.cmake")
endif()
find_package(snake_sdk 0.4 CONFIG REQUIRED)

# As in the project template.
if(SNK_SHIPPING)
	if(NOT snake_sdk_HAS_STATIC)
		message(FATAL_ERROR "The SDK in ${snake_sdk_DIR} has no static engine (snake_sdk_staticTargets.cmake): "
			"a shipping build compiles the engine into the game executable.")
	endif()
	add_library(sandbox_objects OBJECT ${SNK_GAME_SOURCES})
	snk_utf8_sources(sandbox_objects)
	snk_add_game_host(sandbox MODULE sandbox_objects NAME ${SNK_GAME_MODULE} SHIPPING)
	set_target_properties(sandbox PROPERTIES OUTPUT_NAME "${SNK_GAME_MODULE}")
	return()
endif()

if(NOT snake_sdk_ENGINE_SHARED)
	message(FATAL_ERROR "The SDK in ${snake_sdk_DIR} has a static engine: a game module needs the shared engine.")
endif()

add_library(sandbox_ui_scene SHARED ${SNK_GAME_SOURCES})
snk_utf8_sources(sandbox_ui_scene)
target_link_libraries(sandbox_ui_scene PRIVATE snk::engine snk::engine_api)
if(MSVC AND TARGET snk::thirdparty_boost_json)
	target_link_libraries(sandbox_ui_scene PRIVATE snk::thirdparty_boost_json)
endif()

set(_bin "${CMAKE_CURRENT_SOURCE_DIR}/../build/bin")
set_target_properties(sandbox_ui_scene PROPERTIES
	OUTPUT_NAME "${SNK_GAME_MODULE}"
	DEBUG_POSTFIX ""
	RUNTIME_OUTPUT_DIRECTORY "$<1:${_bin}>"
	LIBRARY_OUTPUT_DIRECTORY "$<1:${_bin}>"
	PDB_OUTPUT_DIRECTORY "$<1:${_bin}>")
if(MSVC)
	target_link_options(sandbox_ui_scene PRIVATE "$<$<CONFIG:DebugGame>:/PDBALTPATH:%_PDB%>")
else()
	set_target_properties(sandbox_ui_scene PROPERTIES BUILD_RPATH "$ORIGIN")
endif()
