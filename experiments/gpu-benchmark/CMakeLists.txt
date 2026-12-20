# GPU exploration benchmark (not part of libcolmap_android.so). Built by build_android.sh gpu.
cmake_minimum_required(VERSION 3.22)
project(vk_bench CXX C)
set(CMAKE_CXX_STANDARD 17)
set(SFM_PREFIX "" CACHE PATH "prefix with the static Android deps")
set(COLMAP_SRC "" CACHE PATH "COLMAP source (for VLFeat headers)")
set(FAISS_SRC "" CACHE PATH "faiss source (headers)")
set(SPV_DIR "" CACHE PATH "compiled shaders (*.inc)")
set(SIFT_SPV_DIR "" CACHE PATH "compiled libcolmap_android SIFT shaders (*.inc)")
add_executable(vk_bench vk_bench.cc ${CMAKE_CURRENT_SOURCE_DIR}/../../native/src/vk_sift.cc)
target_include_directories(vk_bench PRIVATE ${SPV_DIR} ${SIFT_SPV_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../../native/src ${COLMAP_SRC}/src/thirdparty ${FAISS_SRC})
target_compile_options(vk_bench PRIVATE -O2 -fopenmp)
target_link_libraries(vk_bench PRIVATE
  ${SFM_PREFIX}/lib/libfaiss.a ${SFM_PREFIX}/lib/libopenblas.a ${SFM_PREFIX}/lib/libcolmap_vlfeat.a
  vulkan log m dl)
target_link_options(vk_bench PRIVATE -fopenmp -static-openmp -Wl,-z,max-page-size=16384)
