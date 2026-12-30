cmake_minimum_required(VERSION 3.16)
project(image)
add_library(${PROJECT_NAME} STATIC)
add_library(snk::image ALIAS ${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE "img_image.cpp" "img_downscale.cpp" "img_ktx2.cpp")
snk_component_headers(${PROJECT_NAME})

add_subdirectory(${THIRD_PARTY_PATH}/stb_image stb_image)

target_link_libraries(${PROJECT_NAME} PUBLIC snk::common PRIVATE stb_image PRIVATE snk::engine_logger)
