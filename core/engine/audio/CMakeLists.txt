cmake_minimum_required(VERSION 3.16)
project(audio)
add_library(${PROJECT_NAME} STATIC)
add_library(snk::audio ALIAS ${PROJECT_NAME})

file(GLOB SE_AUDIO_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(${PROJECT_NAME} PRIVATE ${SE_AUDIO_SOURCES})
snk_component_headers(${PROJECT_NAME})

# The only owner of miniaudio. Its header is not part of the target's interface, so the SDK does not install it.
add_subdirectory(${THIRD_PARTY_PATH}/miniaudio_lib miniaudio_lib)
target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE "${THIRD_PARTY_PATH}/miniaudio")
target_link_libraries(${PROJECT_NAME} PUBLIC snk::common PRIVATE snk::engine_logger PRIVATE miniaudio)
