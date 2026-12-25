#!/usr/bin/env bash
# Desktop build (macOS) of sfm_cli for tests, from the sources build_android.sh unpacked and
# patched (run "./build_android.sh deps colmap" first). Downloads nothing.
#   tools/build_host.sh   ->  build/host/native/sfm_cli
# Needs an OpenMP runtime (default: Homebrew's libomp). BLAS is Apple's Accelerate.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${WORK:-$ROOT/build}"; SRC="$WORK/src"; B="$WORK/host"; P="$B/prefix"
OMP="${OMP:-/opt/homebrew/opt/libomp}"
D="${CMAKE_DIR:-$HOME/Library/Android/sdk/cmake/3.31.6/bin}"
want="$(shasum -a 256 "$ROOT"/patches/colmap-4.2.1-android.patch | cut -c1-64)"
[ "$(cat "$SRC/colmap/.sfm_patch_sha256" 2>/dev/null)" = "$want" ] || { echo "run ./build_android.sh deps colmap first"; exit 1; }
F="-Xpreprocessor -fopenmp -I$OMP/include"
ARGS=(-G Ninja -DCMAKE_MAKE_PROGRAM="$D/ninja" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_POLICY_VERSION_MINIMUM=3.5
  -DCMAKE_INSTALL_PREFIX="$P" -DCMAKE_PREFIX_PATH="$P" -DCMAKE_CXX_FLAGS=-DEIGEN_MPL2_ONLY
  -DCMAKE_IGNORE_PREFIX_PATH="/opt/homebrew;/usr/local" -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF
  -DOpenMP_C_FLAGS="$F" -DOpenMP_CXX_FLAGS="$F" -DOpenMP_C_LIB_NAMES=omp -DOpenMP_CXX_LIB_NAMES=omp
  -DOpenMP_omp_LIBRARY="$OMP/lib/libomp.a" -DFETCHCONTENT_FULLY_DISCONNECTED=ON)
b() { # b <name> <source> [cmake args]: configure, build and install once
  local n=$1 s=$2; shift 2
  [ -f "$B/$n/.done" ] && return 0
  echo "build $n"; mkdir -p "$B/$n"
  { "$D/cmake" -S "$s" -B "$B/$n" "${ARGS[@]}" "$@" && "$D/cmake" --build "$B/$n" -j "${JOBS:-8}" \
    && "$D/cmake" --install "$B/$n"; } > "$B/$n/build.log" 2>&1 || { grep -E "error|Error" -A6 "$B/$n/build.log" | head -40; exit 1; }
  touch "$B/$n/.done"
}
b libjpeg-turbo "$SRC/libjpeg-turbo-3.1.0" -DENABLE_SHARED=OFF -DWITH_JAVA=OFF -DWITH_TOOLS=OFF -DWITH_TESTS=OFF
b sqlite "$SRC/sqlite-amalgamation-3470200"
b eigen "$SRC/eigen-3.4.0" -DBUILD_TESTING=OFF -DEIGEN_BUILD_DOC=OFF -DEIGEN_BUILD_PKGCONFIG=OFF
b glog "$SRC/glog-0.7.1" -DWITH_GFLAGS=OFF -DWITH_GTEST=OFF -DWITH_UNWIND=none -DBUILD_TESTING=OFF -DWITH_PKGCONFIG=OFF
b ceres "$SRC/ceres-solver-2.2.0" -DMINIGLOG=OFF -DGFLAGS=OFF -DSUITESPARSE=OFF -DLAPACK=OFF -DEIGENSPARSE=ON \
  -DACCELERATESPARSE=OFF -DUSE_CUDA=OFF -DBUILD_TESTING=OFF -DBUILD_EXAMPLES=OFF -DBUILD_BENCHMARKS=OFF \
  -DPROVIDE_UNINSTALL_TARGET=OFF -DSCHUR_SPECIALIZATIONS=ON
b boost "$SRC/boost-1.88.0" -DBOOST_INCLUDE_LIBRARIES="graph;program_options;algorithm;heap;property_map;property_tree;unordered" \
  -DBOOST_ENABLE_PYTHON=OFF -DBOOST_ENABLE_MPI=OFF -DBUILD_TESTING=OFF
b colmap "$SRC/colmap" -DSFM_PATCH_SHA256="$want" -DCOLMAP_ANDROID_MINIMAL=ON -DGUI_ENABLED=OFF -DOPENGL_ENABLED=OFF \
  -DCUDA_ENABLED=OFF -DONNX_ENABLED=OFF -DCGAL_ENABLED=OFF -DLSD_ENABLED=OFF -DMVS_ENABLED=OFF -DDOWNLOAD_ENABLED=OFF \
  -DTESTS_ENABLED=OFF -DCCACHE_ENABLED=OFF -DIPO_ENABLED=OFF -DUNINSTALL_ENABLED=OFF -DCOLMAP_HASH_MAP_BACKEND=STD \
  -DFETCH_FAISS=ON -DFETCH_POSELIB=ON -DFETCHCONTENT_SOURCE_DIR_FAISS="$SRC/faiss-1.14.1" \
  -DFETCHCONTENT_SOURCE_DIR_POSELIB="$(ls -d "$SRC"/PoseLib-*)" -DBLA_VENDOR=Apple -DFAISS_ENABLE_C_API=OFF -DFAISS_ENABLE_EXTRAS=OFF
rm -f "$B/native/.done"
b native "$ROOT/native/host" -DCOLMAP_ANDROID_MINIMAL=ON
ls -l "$B/native/sfm_cli"
