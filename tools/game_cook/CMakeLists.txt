cmake_minimum_required(VERSION 3.16)
project(game_cook)

# EPIC-71: walks a project's resources, checks them and writes the pack a shipped game runs from. Outside snk_engine and
# the SDK like tools/project_migration: the editor and the tests use it, a game never does.
add_library(game_cook STATIC)
add_library(snk::game_cook ALIAS game_cook)

file(GLOB SE_GAME_COOK_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(game_cook PRIVATE ${SE_GAME_COOK_SOURCES})

snk_component_headers(game_cook)

target_link_libraries(game_cook PUBLIC snk::engine PUBLIC snk::engine_api PRIVATE snk::asset_references PRIVATE snk::project_migration PRIVATE $<BUILD_LOCAL_INTERFACE:snk::compiler_warnings>)
