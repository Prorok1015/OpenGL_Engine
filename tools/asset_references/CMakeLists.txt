cmake_minimum_required(VERSION 3.16)
project(asset_references)

add_library(asset_references STATIC)
add_library(snk::asset_references ALIAS asset_references)

file(GLOB SE_ASSET_REFERENCES_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(asset_references PRIVATE ${SE_ASSET_REFERENCES_SOURCES})

snk_component_headers(asset_references)

target_link_libraries(asset_references PUBLIC snk::engine PUBLIC snk::engine_api PRIVATE $<BUILD_LOCAL_INTERFACE:snk::compiler_warnings>)
