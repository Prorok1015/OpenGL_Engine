cmake_minimum_required(VERSION 3.16)
project(core)
add_library(${PROJECT_NAME} STATIC)
add_library(snk::core ALIAS ${PROJECT_NAME})

file(GLOB SE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(${PROJECT_NAME} PRIVATE ${SE_SOURCES})
# PRIVATE: the umbrella provides object code but no longer re-exports its components' headers.
# Cross-layer consumers compile against snk::core_api instead (EPIC-49 US-49-1/US-49-3).
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/include_base)

target_link_libraries(${PROJECT_NAME} PUBLIC snk::common PRIVATE snk::config_system PUBLIC snk::application PRIVATE snk::window PRIVATE snk::resource_system PRIVATE snk::desc_system PRIVATE snk::command PRIVATE snk::ecs PRIVATE snk::project PRIVATE snk::platform)

# Public contract of the CORE layer (EPIC-49 US-49-3). INTERFACE-only: it carries the curated
# set of components whose headers upper layers legitimately compile against — NOT drv_opengl
# (concrete GL impl). Consumers link snk::core (object code) AND snk::core_api (headers).
add_library(core_api INTERFACE)
add_library(snk::core_api ALIAS core_api)
# snk_usage_only: headers/defines only when the components live in the shared snk_engine.
snk_usage_only(_core_api_libs
	snk::common
	snk::application
	snk::ecs
	snk::desc_system
	snk::command
	snk::resource_system
	snk::core_input
	snk::drv_interface
	snk::window
	snk::config_system
	snk::project
	snk::platform
)
target_link_libraries(core_api INTERFACE ${_core_api_libs})
# core_module.h (snk/core/) belongs to the layer contract.
snk_component_headers(core_api)


# Memory allocators (mem_*.cpp) now live in the `common` STATIC lib (EPIC-49 US-49-2).

# snk_api.h (SNK_API) for leaf components that do not link `common`: logger, config.
add_library(snk_api INTERFACE)
add_library(snk::api ALIAS snk_api)
target_include_directories(snk_api INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/common/include)

add_subdirectory("common")
add_subdirectory("command")
add_subdirectory("config")
add_subdirectory("project")
add_subdirectory("platform")
add_subdirectory("application")
add_subdirectory("input")
add_subdirectory("windows/window_service")
add_subdirectory("desc")
# The pure encoders of an import (#1077): resource, render and scene link it, the model decoder links it alone.
add_subdirectory("model_codec")
# Image decoding (stb_image) belongs to the core: resource links it (#1160).
add_subdirectory("image")
add_subdirectory("resource")
add_subdirectory("ecs")
add_subdirectory("video/drivers/impls/opengl")
add_subdirectory("video/drivers/impls/null")
add_subdirectory("video/drivers/impls/validation")
add_subdirectory("video/drivers/interface")
