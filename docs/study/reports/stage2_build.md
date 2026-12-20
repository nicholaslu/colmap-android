# Stage 2 – COLMAP 4.2.1 built with the Android NDK

## Toolchain (pinned, checked by `build_android.sh`)
* NDK r27d 27.3.13750724, Android SDK CMake 3.31.6 + Ninja, ABI arm64-v8a, `ANDROID_PLATFORM=26`
* `ANDROID_STL=c++_static`, `-fvisibility=hidden -fvisibility-inlines-hidden`, `-O2`, `ANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON`
* One command: `./build_android.sh` (stages: `deps`, `colmap`, `native`, `check`; default all). Every download is checked against the sha256 in `deps.lock`; COLMAP is checked out by commit.

## Patches to COLMAP (`patches/colmap-4.2.1-android.patch`, 10 files)
| File | Change |
|---|---|
| CMakeLists.txt | new option `COLMAP_ANDROID_MINIMAL`; drop `colmap_exe`/PoissonRecon from the install export list |
| cmake/FindDependencies.cmake | minimal mode: libjpeg-turbo instead of OpenImageIO, empty CHOLMOD/METIS targets, no OpenGL/GLEW lookup |
| src/colmap/CMakeLists.txt | no executable, no tools |
| src/colmap/util/CMakeLists.txt | `oiio_utils` not built |
| src/colmap/sensor/CMakeLists.txt + **bitmap_turbojpeg.cc (new)** | `Bitmap` implemented on libjpeg-turbo 3 (JPEG read/write, accurate DCT/upsampling, same grey conversion as COLMAP, bilinear/box rescale) |
| src/colmap/math/graph_cut.cc | METIS call replaced by a clear error (only used by the hierarchical mapper) |
| src/colmap/optim/sparse_cholesky.h | `COLMAP_NO_CHOLMOD`: supernodal CHOLMOD → `Eigen::SimplicialLLT` |
| src/colmap/feature/loma.cc | OIIO includes only when ONNX is enabled |
| src/thirdparty/CMakeLists.txt | faiss `generic` optimisation level on Android; skip PoissonRecon |

## Disabled features
OpenImageIO (input must be JPEG), CHOLMOD/SuiteSparse, METIS (hierarchical mapper), CGAL, LSD (AGPL), OpenGL/GUI, CUDA/HIP, SiftGPU, ONNX (ALIKED/LightGlue), MVS + PoissonRecon, downloads, executables/tools, tests, IPO, faiss runtime SIMD dispatch.
Ceres: no SuiteSparse/CXSparse/LAPACK/gflags (Eigen sparse + dense solvers, Schur specialisations on). glog: no gflags/libunwind.

## Library and interface
* `out/arm64-v8a/libsfm.so` – 12,723,968 bytes (stripped) at Stage 2; the Stage 5 reproducible build was 12,609,280 bytes and the final one, with the Vulkan SIFT, is 12,658,432 bytes (see `RESULTS.md`, Build reproducibility). Test binary: `out/arm64-v8a/sfm_cli`.
* C API `native/include/sfm_api.h` + JNI `sfm.engine.SfmNative`. All C++ exceptions and glog FATALs are caught inside and turned into error codes; work runs on an internal thread (64 MB stack), progress callback on the caller's thread, cancel at any time.

## Checks (`out/arm64-v8a/checks.txt`, produced and enforced by the build script)
* `nm -D --defined-only`: exactly 15 symbols – `sfm_*` (7), `Java_sfm_engine_SfmNative_*` (7), `JNI_OnLoad`. No `std::` symbols. Build fails on anything else.
* NEEDED: `liblog.so libm.so libdl.so libc.so` only. Build fails if `libc++_shared.so` or OpenCV appears.
* LOAD segments: 3, all `Align 0x4000` (16 KB). Build fails below 0x4000 (negative test on a 4 KB library rejected it).
* Forbidden-code scan on the unstripped library: 0 `cholmod_`, SuiteSparse, CXSparse, CGAL, METIS, `lsd_`, OIIO symbols.

## Desktop check of the same driver code
The native driver (`sfm_core.cc`) built against desktop COLMAP on ETH3D office: 26/26 registered, rotation median 0.106°, position median 2.4 mm, reprojection 0.445 px — matches stock COLMAP (0.131° / 2.7 mm). Measured on the Mac, not the phone.
