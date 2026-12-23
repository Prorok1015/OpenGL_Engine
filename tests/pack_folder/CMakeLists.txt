# Packs a project folder and the engine's resources as they are, for the CI run of a game from a pack (US-71-A, #1819).
# The cook (US-71-B, #1820) replaces it.
add_executable(test_pack_folder pack_folder.cpp)
target_link_libraries(test_pack_folder PRIVATE snk::engine PRIVATE snk::engine_api PRIVATE snk::sanitizers)
