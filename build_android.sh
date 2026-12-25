#!/usr/bin/env bash
# One-script, reproducible build of COLMAP for Android (camera poses only).
#
#   ./build_android.sh            # everything below, in this order
#   ./build_android.sh deps       # only the dependencies
#   ./build_android.sh colmap     # only COLMAP (patched)
#   ./build_android.sh native     # only libcolmap_android.so / sfm_cli, then the checks
#   ./build_android.sh check      # only the checks
#   ./build_android.sh app        # only the AAR and the test app
#   ./build_android.sh notices    # rewrite THIRD_PARTY_NOTICES.txt from the sources
#   ./build_android.sh gpu        # the GPU benchmark (experiments/gpu-benchmark)
#   GRADLE_ARGS=--offline ./build_android.sh app   # without looking for updates online
#
# Inputs are pinned in deps.lock (URL + SHA-256) and patches/; the version is in VERSION.
# Outputs:
#   out/arm64-v8a/libcolmap_android.so   the single shared library (C + JNI interface)
#   out/arm64-v8a/sfm_cli                command-line program (same library, for adb shell)
#   out/arm64-v8a/checks.txt             exports, needed libraries, ELF LOAD alignment
#   out/colmap-android.aar               the library for an app: .so, Kotlin class, notices
#   out/colmap-android-test.apk          the test app
#
# Requirements: Android SDK with NDK 27.3.13750724 (r27d), CMake 3.31.6, build-tools 35.0.0
# and platform 35; JDK 17; curl, unzip, tar, git. Built and tested on macOS only.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
VERSION="$(cat "$ROOT/VERSION")"
LIB=libcolmap_android.so
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
NDK="${ANDROID_NDK_HOME:-$SDK/ndk/27.3.13750724}"
CMAKE_DIR="${CMAKE_DIR:-$SDK/cmake/3.31.6/bin}"
CMAKE="$CMAKE_DIR/cmake"
NINJA="$CMAKE_DIR/ninja"
WORK="${WORK:-$ROOT/build}"
DL="$WORK/downloads"
SRC="$WORK/src"
BLD="$WORK/build"
PREFIX="$WORK/prefix"
OUT="$ROOT/out/arm64-v8a"
JOBS="${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc)}"
API=26
ABI=arm64-v8a
AAR="$ROOT/out/colmap-android.aar"
APK="$ROOT/out/colmap-android-test.apk"

[ -f "$NDK/source.properties" ] || { echo "NDK not found at $NDK"; exit 1; }
grep -q "Pkg.Revision = 27.3.13750724" "$NDK/source.properties" || { echo "need NDK r27d (27.3.13750724)"; exit 1; }
TC="$NDK/toolchains/llvm/prebuilt/$(ls "$NDK/toolchains/llvm/prebuilt" | head -1)/bin"
"$CMAKE" --version | head -1 | grep -q "3.31.6" || { echo "need CMake 3.31.6 at $CMAKE_DIR"; exit 1; }

# Flags shared by every component: hidden symbols, section GC, 16 KB pages.
# -g0 overrides the NDK's default -g: the shipped .so is stripped anyway, and with debug
# info clang writes absolute paths into OpenMP location strings, ignoring -ffile-prefix-map.
COMMON_FLAGS="-O3 -DNDEBUG -g0 -fPIC -ffunction-sections -fdata-sections -fvisibility=hidden"
# Reproducible across checkout folders: no absolute paths in the binary (__FILE__ is
# used in COLMAP/glog log and check macros). Quoted because paths may contain spaces.
# Each folder is mapped under every spelling the tools may use (macOS: /tmp -> /private/tmp).
PREFIX_MAPS=""
add_prefix_map() { # add_prefix_map <dir> <replacement>
  local d seen=""
  for d in "$1" "$(cd "$1" 2>/dev/null && pwd -P)" "${1#/private}"; do
    [ -n "$d" ] || continue
    case " $seen " in *" $d "*) continue ;; esac
    seen="$seen $d"
    PREFIX_MAPS="$PREFIX_MAPS \"-ffile-prefix-map=$d=$2\""
  done
}
add_prefix_map "$ROOT" /sfm
add_prefix_map "$NDK" /ndk
case "$WORK" in "$ROOT"/*) ;; *) mkdir -p "$WORK"; add_prefix_map "$WORK" /sfm-work ;; esac
COMMON_FLAGS="$COMMON_FLAGS $PREFIX_MAPS"
CXX_EXTRA="-fvisibility-inlines-hidden -DEIGEN_MPL2_ONLY"
TOOLCHAIN_ARGS=(
  -G Ninja -DCMAKE_MAKE_PROGRAM="$NINJA"
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake"
  -DANDROID_ABI=$ABI -DANDROID_PLATFORM=android-$API -DANDROID_STL=c++_static
  -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON
  -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_C_FLAGS_RELEASE="$COMMON_FLAGS"
  -DCMAKE_CXX_FLAGS_RELEASE="$COMMON_FLAGS $CXX_EXTRA"
  -DCMAKE_ASM_FLAGS_RELEASE="-g0 $PREFIX_MAPS"  # OpenBLAS assembly kernels
  -DCMAKE_INSTALL_PREFIX="$PREFIX"
  -DCMAKE_PREFIX_PATH="$PREFIX"
  -DCMAKE_FIND_ROOT_PATH="$PREFIX"
  -DBUILD_SHARED_LIBS=OFF
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5
)

log() { printf '\n=== %s\n' "$*"; }

fetch() { # fetch <name>  (from deps.lock) -> $DL/<file>, verified
  local line url sha file
  line=$(grep "^$1|" "$ROOT/deps.lock")
  url=$(echo "$line" | cut -d'|' -f3)
  sha=$(echo "$line" | cut -d'|' -f4)
  file="$DL/$1-$(basename "$url")"
  mkdir -p "$DL"
  [ -f "$file" ] || curl -fsSL -o "$file.part" "$url" && { [ -f "$file" ] || mv "$file.part" "$file"; }
  echo "$sha  $file" | shasum -a 256 -c - >/dev/null || { echo "SHA-256 mismatch: $file"; exit 1; }
  echo "$file"
}

unpack() { # unpack <name> <dir-name-inside-archive>  -> $SRC/<dir>
  local f; f=$(fetch "$1")
  if [ ! -d "$SRC/$2" ]; then
    mkdir -p "$SRC"
    case "$f" in
      *.zip) unzip -q "$f" -d "$SRC" ;;
      *) tar -xf "$f" -C "$SRC" ;;
    esac
  fi
}

cmake_build() { # cmake_build <name> <src-dir> [extra cmake args...]
  local name=$1 src=$2; shift 2
  # rebuilt when the flags or arguments change (the stamp records them)
  local stamp="${TOOLCHAIN_ARGS[*]}|$*"
  [ -f "$BLD/$name/.installed" ] && [ "$(cat "$BLD/$name/.installed")" = "$stamp" ] && return 0
  log "build $name"
  mkdir -p "$BLD/$name"
  "$CMAKE" -S "$src" -B "$BLD/$name" "${TOOLCHAIN_ARGS[@]}" "$@" > "$BLD/$name/configure.log" 2>&1 \
    || { tail -40 "$BLD/$name/configure.log"; exit 1; }
  "$CMAKE" --build "$BLD/$name" -j "$JOBS" > "$BLD/$name/build.log" 2>&1 \
    || { grep -E "error|Error" "$BLD/$name/build.log" | head -30; exit 1; }
  "$CMAKE" --install "$BLD/$name" > "$BLD/$name/install.log" 2>&1
  printf '%s' "$stamp" > "$BLD/$name/.installed"
}

build_deps() {
  # libjpeg-turbo (JPEG decoding for COLMAP's Bitmap)
  unpack libjpeg-turbo libjpeg-turbo-3.1.0
  cmake_build libjpeg-turbo "$SRC/libjpeg-turbo-3.1.0" \
    -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_TURBOJPEG=ON -DWITH_JAVA=OFF \
    -DWITH_TOOLS=OFF -DWITH_TESTS=OFF -DWITH_SIMD=ON

  # SQLite (amalgamation + a tiny CMake project)
  unpack sqlite sqlite-amalgamation-3470200
  cat > "$SRC/sqlite-amalgamation-3470200/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(sqlite3 C)
add_library(sqlite3 STATIC sqlite3.c)
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION SQLITE_DEFAULT_MEMSTATUS=0)
install(TARGETS sqlite3 ARCHIVE DESTINATION lib)
install(FILES sqlite3.h sqlite3ext.h DESTINATION include)
EOF
  cmake_build sqlite "$SRC/sqlite-amalgamation-3470200"

  # Eigen (headers)
  unpack eigen eigen-3.4.0
  cmake_build eigen "$SRC/eigen-3.4.0" -DBUILD_TESTING=OFF -DEIGEN_BUILD_DOC=OFF \
    -DEIGEN_BUILD_PKGCONFIG=OFF

  # glog (no gflags, no libunwind)
  unpack glog glog-0.7.1
  cmake_build glog "$SRC/glog-0.7.1" -DWITH_GFLAGS=OFF -DWITH_GTEST=OFF \
    -DWITH_UNWIND=none -DBUILD_TESTING=OFF -DWITH_PKGCONFIG=OFF

  # Ceres: no SuiteSparse / CXSparse / LAPACK; Eigen sparse Cholesky (MPL2)
  unpack ceres ceres-solver-2.2.0
  cmake_build ceres "$SRC/ceres-solver-2.2.0" -DMINIGLOG=OFF -DGFLAGS=OFF \
    -DSUITESPARSE=OFF -DLAPACK=OFF -DEIGENSPARSE=ON -DACCELERATESPARSE=OFF \
    -DUSE_CUDA=OFF -DBUILD_TESTING=OFF -DBUILD_EXAMPLES=OFF -DBUILD_BENCHMARKS=OFF \
    -DPROVIDE_UNINSTALL_TARGET=OFF -DSCHUR_SPECIALIZATIONS=ON

  # Boost: only what COLMAP links (graph, program_options) + header libraries
  unpack boost boost-1.88.0
  cmake_build boost "$SRC/boost-1.88.0" \
    -DBOOST_INCLUDE_LIBRARIES="graph;program_options;algorithm;heap;property_map;property_tree;unordered" \
    -DBOOST_ENABLE_PYTHON=OFF -DBOOST_ENABLE_MPI=OFF -DBUILD_TESTING=OFF

  # OpenBLAS (BLAS/LAPACK for faiss): single-threaded, C LAPACK, no Fortran
  unpack openblas OpenBLAS-0.3.29
  cmake_build openblas "$SRC/OpenBLAS-0.3.29" -DTARGET=ARMV8 -DBINARY=64 \
    -DNOFORTRAN=ON -DC_LAPACK=ON -DUSE_THREAD=OFF -DUSE_OPENMP=OFF \
    -DUSE_LOCKING=ON -DBUILD_TESTING=OFF -DBUILD_WITHOUT_CBLAS=OFF \
    -DDYNAMIC_ARCH=OFF -DBUILD_STATIC_LIBS=ON -DBUILD_SHARED_LIBS=OFF
}

build_colmap() {
  local C="$SRC/colmap"
  local patch="$ROOT/patches/colmap-4.2.1-android.patch" psha
  psha=$(shasum -a 256 "$patch" | cut -c1-64)
  if [ ! -d "$C/.git" ]; then
    log "clone colmap 4.2.1"
    git clone -q https://github.com/colmap/colmap.git "$C"
  fi
  if [ "$(cat "$C/.sfm_patch_sha256" 2>/dev/null)" != "$psha" ]; then
    log "apply $(basename "$patch")"
    git -C "$C" checkout -q -f bd1fcf654d2dd8fefa1466999c190a246f83f4b9
    git -C "$C" clean -q -fdx
    git -C "$C" apply "$patch"
    echo "$psha" > "$C/.sfm_patch_sha256"
  fi
  unpack faiss faiss-1.14.1
  unpack poselib PoseLib-fa7280fee27f97aff31ae7f98bab7f583fac7d08
  cmake_build colmap "$C" -DSFM_PATCH_SHA256="$psha" \
    -DCOLMAP_ANDROID_MINIMAL=ON -DGUI_ENABLED=OFF -DOPENGL_ENABLED=OFF \
    -DCUDA_ENABLED=OFF -DONNX_ENABLED=OFF -DCGAL_ENABLED=OFF -DLSD_ENABLED=OFF \
    -DMVS_ENABLED=OFF -DDOWNLOAD_ENABLED=OFF -DTESTS_ENABLED=OFF \
    -DCCACHE_ENABLED=OFF -DIPO_ENABLED=OFF -DUNINSTALL_ENABLED=OFF \
    -DCOLMAP_HASH_MAP_BACKEND=STD \
    -DFETCH_FAISS=ON -DFETCH_POSELIB=ON \
    -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
    -DFETCHCONTENT_SOURCE_DIR_FAISS="$SRC/faiss-1.14.1" \
    -DFETCHCONTENT_SOURCE_DIR_POSELIB="$SRC/PoseLib-fa7280fee27f97aff31ae7f98bab7f583fac7d08" \
    -DBLA_VENDOR=OpenBLAS -DBLA_STATIC=ON \
    -DBLAS_LIBRARIES="$PREFIX/lib/libopenblas.a" -DLAPACK_LIBRARIES="$PREFIX/lib/libopenblas.a" \
    -DFAISS_ENABLE_C_API=OFF -DFAISS_ENABLE_EXTRAS=OFF
}

build_shaders() { # The library's SIFT scale-space shaders -> SPIR-V as C arrays (glslc from the NDK)
  local glslc="$NDK/shader-tools/$(ls "$NDK/shader-tools" | head -1)/glslc" s
  SIFT_SPV="$BLD/sift_spv"
  mkdir -p "$SIFT_SPV"
  for s in ss_upsample ss_blur_v ss_blur_h ss_down ss_grad; do
    "$glslc" --target-env=vulkan1.0 -O -mfmt=c -I "$ROOT/native/shaders" ${SFM_SHADER_DEFS:-} \
      "$ROOT/native/shaders/$s.comp" -o "$SIFT_SPV/$s.inc"
  done
}

build_native() {
  build_shaders
  rm -f "$BLD/native/.installed"
  cmake_build native "$ROOT/native" -DSFM_VERSION="$VERSION" -DSFM_OUT_DIR="$OUT" -DSFM_PREFIX="$PREFIX" \
    -DSFM_SPV_DIR="$SIFT_SPV" -DCOLMAP_SRC="$SRC/colmap"
}

check_align() { # every PT_LOAD of $1 must be aligned to >= 16 KB
  local a n=0
  for a in $("$TC/llvm-readelf" -lW "$1" | awk '$1=="LOAD"{print $NF}'); do
    n=$((n+1))
    [ $((a)) -ge 16384 ] || return 1
  done
  [ $n -gt 0 ]
}

check_outputs() {
  log "checks"
  {
    echo "# nm -D --defined-only $LIB"
    "$TC/llvm-nm" -D --defined-only "$OUT/$LIB"
    echo
    echo "# needed libraries"
    "$TC/llvm-readelf" -d "$OUT/$LIB" | grep NEEDED
    echo
    echo "# LOAD segments (Align must be 0x4000 or larger)"
    "$TC/llvm-readelf" -lW "$OUT/$LIB" | grep -E "^\s+LOAD"
  } > "$OUT/checks.txt"
  cat "$OUT/checks.txt"
  local bad
  bad=$("$TC/llvm-nm" -D --defined-only "$OUT/$LIB" | awk '{print $3}' | grep -v -E '^(sfm_|Java_|JNI_OnLoad$)' || true)
  [ -z "$bad" ] || { echo "FAIL: unexpected exported symbols:"; echo "$bad" | head; exit 1; }
  "$TC/llvm-readelf" -d "$OUT/$LIB" | grep SONAME | grep -q "\[$LIB\]" || { echo "FAIL: SONAME is not $LIB"; exit 1; }
  "$TC/llvm-nm" -D --undefined-only "$OUT/$LIB" | grep -q " _Z" \
    && { echo "FAIL: takes C++ symbols from another library"; exit 1; }
  check_align "$OUT/$LIB" || { echo "FAIL: LOAD segment alignment below 16 KB"; exit 1; }
  check_align "$OUT/sfm_cli" || { echo "FAIL: sfm_cli LOAD alignment below 16 KB"; exit 1; }
  "$TC/llvm-readelf" -d "$OUT/$LIB" | grep NEEDED | grep -q -E "c\+\+_shared|opencv" \
    && { echo "FAIL: depends on libc++_shared or OpenCV"; exit 1; }
  echo "checks passed: only sfm_*/Java_*/JNI_OnLoad exported, 16 KB LOAD alignment, no libc++_shared"
}


build_gpu() { # GPU exploration: Vulkan compute benchmark (separate binary)
  log "gpu benchmark"
  local glslc="$NDK/shader-tools/$(ls "$NDK/shader-tools" | head -1)/glslc" spv="$BLD/gpu_spv"
  mkdir -p "$spv"
  "$glslc" --target-env=vulkan1.1 -O -mfmt=c "$ROOT/experiments/gpu-benchmark/shaders/match.comp" -o "$spv/match.inc"
  "$glslc" --target-env=vulkan1.1 -O -DFP16 -mfmt=c "$ROOT/experiments/gpu-benchmark/shaders/match.comp" -o "$spv/match_fp16.inc"
  "$glslc" --target-env=vulkan1.1 -O -mfmt=c "$ROOT/experiments/gpu-benchmark/shaders/blur.comp" -o "$spv/blur.inc"
  "$glslc" --target-env=vulkan1.1 -O -mfmt=c "$ROOT/experiments/gpu-benchmark/shaders/dog.comp" -o "$spv/dog.inc"
  build_shaders
  "$CMAKE" -S "$ROOT/experiments/gpu-benchmark" -B "$BLD/gpu" "${TOOLCHAIN_ARGS[@]}" -DSFM_PREFIX="$PREFIX" -DSIFT_SPV_DIR="$SIFT_SPV" \
    -DCOLMAP_SRC="$SRC/colmap" -DFAISS_SRC="$SRC/faiss-1.14.1" -DSPV_DIR="$spv" > "$BLD/gpu.cfg.log"
  "$CMAKE" --build "$BLD/gpu" -j "$JOBS"
  "$TC/llvm-strip" \
    -o "$ROOT/out/arm64-v8a/vk_bench" "$BLD/gpu/vk_bench"
}

write_notices() { # full licence texts of everything linked into the library (see LICENSES.md)
  local f="$ROOT/THIRD_PARTY_NOTICES.txt"
  notice() { # notice <title> <file>...
    local title=$1 x; shift
    printf '\n%s\n%s\n%s\n\n' "$(printf '=%.0s' {1..80})" "$title" "$(printf '=%.0s' {1..80})"
    for x in "$@"; do tr -d '\r' < "$x"; echo; done
  }
  {
    echo "colmap-android: licences of the third-party code in $LIB"
    echo
    echo "COLMAP is patched (patches/colmap-4.2.1-android.patch); the rest is unmodified."
    echo "Eigen is used under the MPL 2.0; its source: https://gitlab.com/libeigen/eigen (3.4.0)."
    echo "This software is based in part on the work of the Independent JPEG Group."
    echo "SQLite is in the public domain."
    notice "COLMAP 4.2.1" "$SRC/colmap/COPYING.txt"
    notice "VLFeat (in COLMAP)" "$SRC/colmap/src/thirdparty/VLFeat/LICENSE"
    notice "PoseLib" "$SRC"/PoseLib-*/LICENSE
    notice "faiss 1.14.1" "$SRC/faiss-1.14.1/LICENSE"
    notice "Ceres Solver 2.2.0" "$SRC/ceres-solver-2.2.0/LICENSE"
    notice "Eigen 3.4.0" "$SRC/eigen-3.4.0/COPYING.README" "$SRC/eigen-3.4.0/COPYING.MPL2" \
      "$SRC/eigen-3.4.0/COPYING.BSD" "$SRC/eigen-3.4.0/COPYING.MINPACK"
    notice "glog 0.7.1" "$SRC/glog-0.7.1/COPYING"
    notice "Boost 1.88.0" "$SRC/boost-1.88.0/LICENSE_1_0.txt"
    notice "OpenBLAS 0.3.29, with LAPACK and LAPACKE" "$SRC/OpenBLAS-0.3.29/LICENSE" \
      "$SRC/OpenBLAS-0.3.29/lapack-netlib/LICENSE" "$SRC/OpenBLAS-0.3.29/lapack-netlib/LAPACKE/LICENSE"
    notice "libjpeg-turbo 3.1.0" "$SRC/libjpeg-turbo-3.1.0/LICENSE.md" "$SRC/libjpeg-turbo-3.1.0/README.ijg"
    notice "LLVM: libc++, libc++abi, libunwind, OpenMP, compiler-rt (NDK r27d)" "$TC/../NOTICE"
  } > "$f.part"
  mv "$f.part" "$f"
}

build_app() { # AAR and test app: Gradle 8.9, AGP 8.7.3, Kotlin 2.1.0, JDK 17
  log "AAR and test app"
  local z jh want f dir="$ROOT/android" main="$ROOT/android/colmap/src/main"
  z=$(fetch gradle)
  [ -x "$WORK/gradle-8.9/bin/gradle" ] || unzip -q -o "$z" -d "$WORK"
  jh="${JAVA_HOME_17:-$(/usr/libexec/java_home -v 17 2>/dev/null || true)}"
  [ -n "$jh" ] || { echo "need a JDK 17 (set JAVA_HOME_17)"; exit 1; }
  mkdir -p "$main/jniLibs/$ABI" "$main/assets/colmap-android"
  cp "$OUT/$LIB" "$main/jniLibs/$ABI/$LIB"
  cp "$ROOT/THIRD_PARTY_NOTICES.txt" "$main/assets/colmap-android/"
  echo "sdk.dir=$SDK" > "$dir/local.properties"
  JAVA_HOME="$jh" "$WORK/gradle-8.9/bin/gradle" ${GRADLE_ARGS:-} --no-daemon -q -p "$dir" \
    :colmap:assembleRelease :test-app:assembleRelease
  cp "$dir/colmap/build/outputs/aar/colmap-release.aar" "$AAR"
  cp "$dir/test-app/build/outputs/apk/release/test-app-release.apk" "$APK"
  # The library must be byte-identical in both, the only native code, and in the APK
  # stored uncompressed and 16 KB aligned.
  want=$(shasum -a 256 "$OUT/$LIB" | cut -c1-64)
  [ "$(unzip -p "$AAR" "jni/$ABI/$LIB" | shasum -a 256 | cut -c1-64)" = "$want" ] \
    || { echo "FAIL: $LIB in the AAR differs"; exit 1; }
  [ "$(unzip -p "$APK" "lib/$ABI/$LIB" | shasum -a 256 | cut -c1-64)" = "$want" ] \
    || { echo "FAIL: $LIB in the APK differs"; exit 1; }
  for f in "$AAR" "$APK"; do
    [ "$(unzip -Z1 "$f" | grep -c '\.so$')" = 1 ] || { echo "FAIL: other native libraries in $f"; exit 1; }
    unzip -Z1 "$f" | grep -q '^assets/colmap-android/THIRD_PARTY_NOTICES.txt$' \
      || { echo "FAIL: no licence notices in $f"; exit 1; }
  done
  "$SDK/build-tools/35.0.0/zipalign" -c -P 16 -v 4 "$APK" | grep "lib/$ABI/$LIB" | grep -q "OK" \
    || { echo "FAIL: $LIB not 16 KB aligned/uncompressed in the APK"; exit 1; }
  echo "AAR and app checks passed: $AAR, $APK"
}

mkdir -p "$OUT"
case "${1:-all}" in
  all) build_deps; build_colmap; build_native; check_outputs; write_notices; build_app ;;
  deps) build_deps ;;
  colmap) build_colmap ;;
  native) build_native; check_outputs ;;
  check) check_outputs ;;
  app) build_app ;;
  notices) write_notices ;;
  gpu) build_gpu ;;
  *) echo "usage: $0 [all|deps|colmap|native|check|app|notices|gpu]"; exit 2 ;;
esac
