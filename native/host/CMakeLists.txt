# Desktop (macOS/Linux) build of the same driver against a desktop COLMAP
# 4.2.1 install, used as the desktop reference in Stage 3.
cmake_minimum_required(VERSION 3.22)
project(sfm_host C CXX)
set(CMAKE_CXX_STANDARD 17)
find_package(colmap REQUIRED)
add_library(sfm SHARED ../src/sfm_core.cc)
target_include_directories(sfm PRIVATE ../include)
target_compile_definitions(sfm PRIVATE SFM_VERSION="0.1.0-host")
target_link_libraries(sfm PRIVATE colmap::colmap)
add_executable(sfm_cli ../src/sfm_cli.c)
target_include_directories(sfm_cli PRIVATE ../include)
target_link_libraries(sfm_cli PRIVATE sfm)
