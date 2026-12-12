cmake_minimum_required(VERSION 3.22.1)
project(stitchscan_jni CXX)

# OpenCV comes from the org.opencv:opencv AAR via prefab
find_package(OpenCV REQUIRED CONFIG)

set(STITCHSCAN_BUILD_CLI OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../../core ${CMAKE_BINARY_DIR}/core)

add_library(stitchscan SHARED jni.cpp)
target_link_libraries(stitchscan PRIVATE stitchscan_core log)
