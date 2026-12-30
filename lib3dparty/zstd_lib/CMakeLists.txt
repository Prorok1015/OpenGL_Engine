cmake_minimum_required(VERSION 3.16)

project(zstd_lib C)

# zstd (lib3dparty/zstd, a submodule at tag v1.5.7): compresses the entries of a game's pack (#2103). The target is defined here, in a
# tracked sibling folder (as vorbis_lib is): the project's own CMakeLists also builds the programs, the old formats and threads.
set(_zstd_dir "${CMAKE_CURRENT_SOURCE_DIR}/../zstd/lib")
if(NOT EXISTS "${_zstd_dir}/zstd.h")
	message(FATAL_ERROR "lib3dparty/zstd is empty: run `git submodule update --init --recursive`")
endif()

file(GLOB _zstd_sources CONFIGURE_DEPENDS "${_zstd_dir}/common/*.c" "${_zstd_dir}/compress/*.c" "${_zstd_dir}/decompress/*.c")
add_library(zstd STATIC ${_zstd_sources})
# ZSTD_DISABLE_ASM: huf_decompress_amd64.S is not built. The empty macros take away the default visibility zstd gives its functions:
# the shared engine must not export them, a game module may bring its own zstd.
target_compile_definitions(zstd PRIVATE ZSTD_DISABLE_ASM=1 ZSTD_LEGACY_SUPPORT=0 ZSTDLIB_VISIBLE= ZSTDERRORLIB_VISIBLE=)
set_target_properties(zstd PROPERTIES C_VISIBILITY_PRESET hidden)

# Third-party code is not instrumented (cmake/Sanitizers.cmake), but this one reads files that may be damaged.
target_link_libraries(zstd PRIVATE $<BUILD_LOCAL_INTERFACE:snk::sanitizers>)
if(MSVC)
	target_compile_options(zstd PRIVATE /W0)
else()
	target_compile_options(zstd PRIVATE -w)
endif()
