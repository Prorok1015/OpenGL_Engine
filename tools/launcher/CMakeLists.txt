cmake_minimum_required(VERSION 3.16)
project(launcher)

# #226: installs engine versions side by side and starts the chosen one. Links nothing of the engine: it has to work
# with every version, older ones too.
add_library(launcher_core STATIC)
add_library(snk::launcher_core ALIAS launcher_core)

file(GLOB SE_LAUNCHER_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(launcher_core PRIVATE ${SE_LAUNCHER_SOURCES})

snk_component_headers(launcher_core)

target_link_libraries(launcher_core PRIVATE Boost::json PRIVATE $<BUILD_LOCAL_INTERFACE:snk::compiler_warnings>)
