# Desktop (macOS) build of the same library and command-line program, for tests.
# Built by ../../tools/build_host.sh against the same pinned and patched sources
# as the Android library.
cmake_minimum_required(VERSION 3.22)
project(sfm_host C CXX)
set(CMAKE_CXX_STANDARD 17)
find_package(COLMAP REQUIRED)
file(STRINGS ../../VERSION SFM_VERSION LIMIT_COUNT 1)
add_library(sfm STATIC ../src/sfm_core.cc ../src/pair_matcher.cc ../src/sift_match.cc vk_sift_host.cc)
target_include_directories(sfm PUBLIC ../include)
target_compile_definitions(sfm PRIVATE SFM_VERSION="${SFM_VERSION}-host")
target_link_libraries(sfm PUBLIC colmap::colmap)
add_executable(sfm_cli ../src/sfm_cli.c)
target_link_libraries(sfm_cli PRIVATE sfm)
set_target_properties(sfm_cli PROPERTIES LINKER_LANGUAGE CXX)
# Where the time of matching goes, for one job's database
add_executable(match_profile EXCLUDE_FROM_ALL match_profile.cc)
target_link_libraries(match_profile PRIVATE sfm)
# Checks sift_match.cc against a plain implementation
add_executable(sift_match_test EXCLUDE_FROM_ALL sift_match_test.cc ../src/sift_match.cc)
