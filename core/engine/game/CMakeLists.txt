cmake_minimum_required(VERSION 3.16)
project(game_system)
# The target `game` is the shipping host (apps/game, #591). The archive and the SDK name stay `game` (snk::game).
add_library(game_system STATIC)
add_library(snk::game ALIAS game_system)
set_target_properties(game_system PROPERTIES OUTPUT_NAME game EXPORT_NAME game)

file(GLOB_RECURSE SE_GAME_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(${PROJECT_NAME} PRIVATE ${SE_GAME_SOURCES})
if(MSVC)
	# gs_module_layout.cpp instantiates the module layout key over every listed type: with the shared PCH it holds
	# more sections than a default MSVC object file allows (C1128, #1655).
	target_compile_options(${PROJECT_NAME} PRIVATE /bigobj)
endif()

snk_component_headers(${PROJECT_NAME})

target_link_libraries(${PROJECT_NAME} PUBLIC snk::application PUBLIC snk::command PUBLIC snk::config_system PRIVATE snk::common PRIVATE snk::render PRIVATE snk::window PRIVATE snk::desc_system PUBLIC snk::ecs PUBLIC snk::scene PUBLIC snk::gui PUBLIC snk::input_system PUBLIC snk::resource_system PRIVATE snk::project PUBLIC snk::audio)