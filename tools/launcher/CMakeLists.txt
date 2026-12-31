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

if(WIN32)
	# One file a person downloads: the static C runtime, so everything in it is compiled here once more, Boost.JSON too.
	file(GLOB SE_LAUNCHER_WINDOW_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/win/*.cpp")
	add_executable(snk_launcher WIN32 ${SE_LAUNCHER_SOURCES} ${SE_LAUNCHER_WINDOW_SOURCES} win/launcher.manifest)
	set_target_properties(snk_launcher PROPERTIES
		OUTPUT_NAME SnakeLauncher
		MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
	target_include_directories(snk_launcher PRIVATE include win)
	target_include_directories(snk_launcher SYSTEM PRIVATE "$<TARGET_PROPERTY:Boost::json,INTERFACE_INCLUDE_DIRECTORIES>")
	target_compile_definitions(snk_launcher PRIVATE BOOST_ALL_NO_LIB UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
	target_link_libraries(snk_launcher PRIVATE winhttp bcrypt comctl32 ole32 shell32 user32 gdi32 snk::compiler_warnings)
endif()
