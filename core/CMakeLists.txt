cmake_minimum_required(VERSION 3.18)
project(stitchscan_core CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(STITCHSCAN_BUILD_CLI "Build the command line tool" ON)

# Android: OpenCV comes from the AAR via prefab as one library (OpenCV::opencv_java4)
if(TARGET OpenCV::opencv_java4)
  set(STITCHSCAN_OPENCV_TARGET OpenCV::opencv_java4)
else()
  find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs features2d calib3d flann)
endif()

add_library(stitchscan_core STATIC
  src/analyze.cpp src/bundle.cpp src/dense.cpp src/height.cpp src/io.cpp src/layout.cpp src/mesh.cpp
  src/photometric.cpp src/registration.cpp src/render.cpp src/tiles.cpp src/tracker.cpp)
target_include_directories(stitchscan_core PUBLIC include)
if(STITCHSCAN_OPENCV_TARGET)
  target_link_libraries(stitchscan_core PUBLIC ${STITCHSCAN_OPENCV_TARGET})
else()
  target_include_directories(stitchscan_core PUBLIC ${OpenCV_INCLUDE_DIRS})
  target_link_libraries(stitchscan_core PUBLIC ${OpenCV_LIBS})
endif()

if(STITCHSCAN_BUILD_CLI)
  add_executable(stitchscan-cli cli/main.cpp)
  target_link_libraries(stitchscan-cli PRIVATE stitchscan_core)
  install(TARGETS stitchscan-cli RUNTIME DESTINATION bin)
endif()
