cmake_minimum_required(VERSION 3.16)

project(vorbis_lib C)

# The Vorbis decoder of snk::audio (EPIC-75, #1971): libogg v1.3.6 and libvorbis (submodules), one static library. The target is
# defined here, in a tracked sibling folder (as color_text_edit is), to leave out what a player does not need.
#
# libvorbis is pinned to a commit after 1.3.7, its last release: there vorbis_book_init_decode puts an array on the stack whose size
# the file sets, and a file of 4 KB crashes it. Go back to a tag when a release holds commit a629068 (#1981).
#
# vorbisfile.c stays out: CVE-2026-137078 (ov_time_tell) and CVE-2026-137079 (_ov_getlap) are in it, in every release up to 1.3.7 and
# in this commit. vorbisenc.c: the engine writes no sound.
set(_ogg_dir "${CMAKE_CURRENT_SOURCE_DIR}/../ogg")
set(_vorbis_dir "${CMAKE_CURRENT_SOURCE_DIR}/../vorbis")
if(NOT EXISTS "${_ogg_dir}/src/framing.c" OR NOT EXISTS "${_vorbis_dir}/lib/info.c")
	message(FATAL_ERROR "lib3dparty/ogg or lib3dparty/vorbis is empty: run `git submodule update --init --recursive`")
endif()

set(_vorbis_sources analysis bitrate block codebook envelope floor0 floor1 info lookup lpc lsp mapping0 mdct psy registry res0
	sharedbook smallft synthesis window)
list(TRANSFORM _vorbis_sources PREPEND "${_vorbis_dir}/lib/")
list(TRANSFORM _vorbis_sources APPEND ".c")
add_library(vorbis_decoder STATIC "${_ogg_dir}/src/bitwise.c" "${_ogg_dir}/src/framing.c" ${_vorbis_sources})
target_include_directories(vorbis_decoder PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/config" "${_ogg_dir}/include" "${_vorbis_dir}/include"
	"${_vorbis_dir}/lib")
# Hidden: GTK may load the system's libvorbis into the editor, and the two must not mix.
set_target_properties(vorbis_decoder PROPERTIES C_VISIBILITY_PRESET hidden)

# Third-party code is not instrumented (cmake/Sanitizers.cmake), but this one reads files that may come from anyone.
target_link_libraries(vorbis_decoder PRIVATE $<BUILD_LOCAL_INTERFACE:snk::sanitizers>)
if(MSVC)
	target_compile_options(vorbis_decoder PRIVATE /W0)
else()
	target_compile_options(vorbis_decoder PRIVATE -w)
endif()
if(UNIX AND NOT APPLE)
	target_link_libraries(vorbis_decoder PRIVATE m)
endif()
