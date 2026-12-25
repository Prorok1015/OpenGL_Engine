cmake_minimum_required(VERSION 3.16)

project(miniaudio_lib C)

# miniaudio (lib3dparty/miniaudio, a submodule at tag 0.11.26): the sound device and the mixer of snk::audio (EPIC-75, #1970).
# Its own CMakeLists builds decoders and backends the engine does not take, so the target is defined here, in a tracked sibling
# folder (as color_text_edit is).
set(_ma_dir "${CMAKE_CURRENT_SOURCE_DIR}/../miniaudio")
if(NOT EXISTS "${_ma_dir}/miniaudio.c")
	message(FATAL_ERROR "lib3dparty/miniaudio is empty: run `git submodule update --init --recursive`")
endif()

add_library(miniaudio STATIC "${_ma_dir}/miniaudio.c")
# PUBLIC: they change the layout of miniaudio's structs, so whoever includes miniaudio.h needs the same set.
# No decoders and no file access: the engine reads sound files itself (EPIC-75 section 4).
target_compile_definitions(miniaudio PUBLIC
	MA_NO_DECODING MA_NO_ENCODING MA_NO_RESOURCE_MANAGER MA_NO_GENERATION
	MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_WASAPI MA_ENABLE_PULSEAUDIO MA_ENABLE_ALSA MA_ENABLE_COREAUDIO MA_ENABLE_NULL)
# Hidden: the shared engine must not export miniaudio, a game module may bring its own. (Linked statically with the engine, a second
# miniaudio is a duplicate symbol.)
set_target_properties(miniaudio PROPERTIES C_VISIBILITY_PRESET hidden)

# Third-party code is not instrumented (cmake/Sanitizers.cmake), but this one shares its state between the device's thread and the main
# one.
target_link_libraries(miniaudio PRIVATE $<BUILD_LOCAL_INTERFACE:snk::sanitizers>)
if(MSVC)
	target_compile_options(miniaudio PRIVATE /W0)
else()
	target_compile_options(miniaudio PRIVATE -w)
endif()
if(UNIX)
	find_package(Threads REQUIRED)
	target_link_libraries(miniaudio PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
	if(NOT APPLE)
		target_link_libraries(miniaudio PRIVATE m)
	endif()
endif()
