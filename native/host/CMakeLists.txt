# Desktop (macOS) build of the same library and command-line program, for tests.
# Built by ../../tools/build_host.sh against the same pinned and patched sources
# as the Android library.
cmake_minimum_required(VERSION 3.22)
project(sfm_host C CXX)
set(CMAKE_CXX_STANDARD 17)
find_package(COLMAP REQUIRED)
file(STRINGS ../../VERSION SFM_VERSION LIMIT_COUNT 1)
add_library(sfm STATIC ../src/sfm_core.cc vk_sift_host.cc)
target_include_directories(sfm PUBLIC ../include)
target_compile_definitions(sfm PRIVATE SFM_VERSION="${SFM_VERSION}-host")
target_link_libraries(sfm PUBLIC colmap::colmap)
add_executable(sfm_cli ../src/sfm_cli.c)
target_link_libraries(sfm_cli PRIVATE sfm)
set_target_properties(sfm_cli PROPERTIES LINKER_LANGUAGE CXX)
