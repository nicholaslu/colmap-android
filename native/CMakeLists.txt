cmake_minimum_required(VERSION 3.22)
project(colmap_android C CXX)

# Built by ../build_android.sh with the NDK toolchain; dependencies are the
# static archives it installed into CMAKE_PREFIX_PATH.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(SFM_PREFIX "" CACHE PATH "Install prefix of the static dependencies")
set(PREFIX "${SFM_PREFIX}")
if(NOT EXISTS "${PREFIX}/lib")
  message(FATAL_ERROR "set SFM_PREFIX")
endif()
set(SFM_OUT_DIR "" CACHE PATH "Copy stripped outputs here")
set(SFM_VERSION "" CACHE STRING "Library version, from the VERSION file")
if(NOT SFM_VERSION)
  message(FATAL_ERROR "set SFM_VERSION")
endif()
file(GLOB POSELIB_SRC_DIR "${PREFIX}/../src/PoseLib-*")

# Must match the definitions COLMAP and its dependencies were compiled with.
set(SFM_DEFS
  COLMAP_HASH_STD COLMAP_NO_CHOLMOD COLMAP_NO_METIS COLMAP_NO_OIIO
  GLOG_USE_GLOG_EXPORT GLOG_VERSION_MAJOR=0 GLOG_VERSION_MINOR=7
  EIGEN_MPL2_ONLY POSELIB_DEBUG=0 MAX_STURM_RECURSION_DEPTH_LIMIT=300
  BOOST_ALL_NO_LIB)

set(L "${PREFIX}/lib")
set(SFM_STATIC_LIBS
  ${L}/libcolmap_controllers.a ${L}/libcolmap_sfm.a ${L}/libcolmap_estimators.a
  ${L}/libcolmap_estimators_solvers.a ${L}/libcolmap_feature.a
  ${L}/libcolmap_feature_types.a ${L}/libcolmap_retrieval.a ${L}/libcolmap_scene.a
  ${L}/libcolmap_scene_types.a ${L}/libcolmap_sensor.a ${L}/libcolmap_image.a
  ${L}/libcolmap_geometry.a ${L}/libcolmap_optim.a ${L}/libcolmap_math.a
  ${L}/libcolmap_util.a ${L}/libcolmap_vlfeat.a
  ${L}/libfaiss.a ${L}/libPoseLib.a ${L}/libceres.a ${L}/libglog.a
  ${L}/libboost_program_options.a ${L}/libboost_graph.a ${L}/libboost_thread.a
  ${L}/libboost_chrono.a ${L}/libboost_atomic.a ${L}/libboost_container.a
  ${L}/libboost_date_time.a ${L}/libboost_random.a ${L}/libboost_serialization.a
  ${L}/libopenblas.a ${L}/libsqlite3.a ${L}/libturbojpeg.a)
foreach(lib ${SFM_STATIC_LIBS})
  if(NOT EXISTS "${lib}")
    message(FATAL_ERROR "missing ${lib}")
  endif()
endforeach()

set(SFM_SPV_DIR "" CACHE PATH "Compiled SIFT shaders (*.inc), from build_android.sh")
set(COLMAP_SRC "" CACHE PATH "COLMAP source tree (for VLFeat headers)")
if(NOT EXISTS "${SFM_SPV_DIR}/ss_blur_v.inc" OR NOT EXISTS "${COLMAP_SRC}/src/thirdparty/VLFeat/sift.h")
  message(FATAL_ERROR "set SFM_SPV_DIR and COLMAP_SRC")
endif()

# The target is "sfm" (as the sfm_* functions); the file it makes is libcolmap_android.so.
add_library(sfm SHARED src/sfm_core.cc src/pair_matcher.cc src/sift_match.cc src/sfm_jni.cc src/vk_sift.cc)
target_include_directories(sfm PRIVATE include "${PREFIX}/include" "${SFM_SPV_DIR}"
  "${COLMAP_SRC}/src/thirdparty"
  "${PREFIX}/include/eigen3" ${POSELIB_SRC_DIR})
target_compile_definitions(sfm PRIVATE ${SFM_DEFS} SFM_VERSION="${SFM_VERSION}")
target_compile_options(sfm PRIVATE -fopenmp -fexceptions -frtti -Wall)
target_link_options(sfm PRIVATE
  -fopenmp -static-openmp
  "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map"
  -Wl,--exclude-libs,ALL      # hide every symbol pulled from static archives
  -Wl,--gc-sections -Wl,--no-undefined -Wl,-z,noexecstack -Wl,--build-id=sha1
  -Wl,-z,max-page-size=16384 -Wl,-z,separate-loadable-segments
  "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/libcolmap_android.map")
target_link_libraries(sfm PRIVATE -Wl,--start-group ${SFM_STATIC_LIBS} -Wl,--end-group
  log m dl)
set_target_properties(sfm PROPERTIES OUTPUT_NAME colmap_android
  LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/exports.map")

add_executable(sfm_cli src/sfm_cli.c)
target_include_directories(sfm_cli PRIVATE include)
target_link_libraries(sfm_cli PRIVATE sfm)
target_link_options(sfm_cli PRIVATE -Wl,-z,max-page-size=16384)

if(SFM_OUT_DIR)
  set(STRIP "${ANDROID_TOOLCHAIN_ROOT}/bin/llvm-strip")
  add_custom_command(TARGET sfm POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SFM_OUT_DIR}"
    COMMAND ${STRIP} --strip-unneeded -o "${SFM_OUT_DIR}/libcolmap_android.so" $<TARGET_FILE:sfm>)
  add_custom_command(TARGET sfm_cli POST_BUILD
    COMMAND ${STRIP} --strip-unneeded -o "${SFM_OUT_DIR}/sfm_cli" $<TARGET_FILE:sfm_cli>)
endif()
install(TARGETS sfm sfm_cli LIBRARY DESTINATION lib RUNTIME DESTINATION bin)
