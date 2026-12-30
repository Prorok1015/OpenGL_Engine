# snk::game_host (#592): everything the shipping host's main() did, as a static library. A game executable links it
# with its compiled-in game module (snk_add_game_host, cmake/SnkGameHost.cmake); `game` links it with none.
add_library(game_host STATIC game_run.cpp game_run.h game_host_module.cpp game_host_module.h
	include/snk/game_host/game_host.h shipping_session.cpp shipping_session.h crash_handler.h)
if(EMSCRIPTEN)
	target_sources(game_host PRIVATE game_host_web.cpp player_files_web.cpp player_files_web.h crash_handler_web.cpp)
	target_link_options(game_host INTERFACE "SHELL:--js-library \"${CMAKE_CURRENT_SOURCE_DIR}/../web/player_files.js\"")
else()
	target_sources(game_host PRIVATE game_host.cpp crash_handler.cpp crash_report.cpp crash_report.h)
endif()
add_library(snk::game_host ALIAS game_host)
snk_component_headers(game_host)
# Installed with the static SDK as snk::game_host: the sanitizer flags stay build-tree only, as for the components.
target_link_libraries(game_host PUBLIC snk::engine PUBLIC snk::engine_api PRIVATE $<BUILD_LOCAL_INTERFACE:snk::sanitizers>)
# Levels name .glb/.gltf/.obj/.fbx models: the model import library (#1108), with assimp only.
if(TARGET snk::model_import_assimp)
	target_link_libraries(game_host PRIVATE snk::model_import_assimp)
endif()
# *.font.desc and the glyphs of text (#1721): the font rasterizer library, with FreeType only.
if(TARGET snk::font_rasterizer_freetype)
	target_link_libraries(game_host PRIVATE snk::font_rasterizer_freetype)
endif()
