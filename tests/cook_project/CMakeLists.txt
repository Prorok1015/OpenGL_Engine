# The cook on the static engine (US-71-B, #1820): the editor, whose command line cooks, is built with the shared engine
# only, and CI runs a game from its pack on the static one.
add_executable(test_cook_project cook_project.cpp)
target_link_libraries(test_cook_project PRIVATE snk::engine PRIVATE snk::engine_api PRIVATE snk::game_cook PRIVATE snk::sanitizers)
