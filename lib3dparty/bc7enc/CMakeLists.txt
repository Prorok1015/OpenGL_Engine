cmake_minimum_required(VERSION 3.16)

project(bc7enc_lib CXX)

# The BC7 and BC5 encoder of the cook (#2103) and a decoder for its tests: unchanged files of
# https://github.com/richgel999/bc7enc_rdo, commit b9438627eef73a1157e84201b6fa6eb2ffd6d9f0. A copy and not a submodule: that
# repository is 39 MB, with a compiler executable for its bc7e.ispc, which has another licence and is not used.
add_library(bc7enc STATIC bc7enc.cpp rgbcx.cpp)
add_library(bc7decomp STATIC bc7decomp.cpp)
foreach(_target bc7enc bc7decomp)
	target_include_directories(${_target} SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
	if(MSVC)
		target_compile_options(${_target} PRIVATE /W0)
	else()
		target_compile_options(${_target} PRIVATE -w)
	endif()
endforeach()
# The large tables are for BC1, which is not used.
target_compile_definitions(bc7enc PRIVATE RGBCX_USE_SMALLER_TABLES=1)
