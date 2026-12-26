cmake_minimum_required(VERSION 3.16)
project(audio)
add_library(${PROJECT_NAME} STATIC)
add_library(snk::audio ALIAS ${PROJECT_NAME})

file(GLOB SE_AUDIO_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(${PROJECT_NAME} PRIVATE ${SE_AUDIO_SOURCES})
snk_component_headers(${PROJECT_NAME})

# The only owner of miniaudio, libogg and libvorbis. Their headers are not part of the target's interface, so the SDK does not install
# them.
add_subdirectory(${THIRD_PARTY_PATH}/miniaudio_lib miniaudio_lib)
add_subdirectory(${THIRD_PARTY_PATH}/vorbis_lib vorbis_lib)
target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE "${THIRD_PARTY_PATH}/miniaudio" "${THIRD_PARTY_PATH}/vorbis_lib/config"
	"${THIRD_PARTY_PATH}/ogg/include" "${THIRD_PARTY_PATH}/vorbis/include")
target_link_libraries(${PROJECT_NAME} PUBLIC snk::common PUBLIC snk::ecs PUBLIC snk::desc_system PUBLIC snk::model_codec PUBLIC snk::resource_system
	PRIVATE snk::engine_logger PRIVATE snk::platform PRIVATE miniaudio PRIVATE vorbis_decoder)
