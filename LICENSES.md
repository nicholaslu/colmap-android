# Licences of everything linked into libcolmap_android.so

The full licence texts are in `THIRD_PARTY_NOTICES.txt` (written by `./build_android.sh notices`).
The AAR carries them as the asset `colmap-android/THIRD_PARTY_NOTICES.txt`, so an app that uses
the AAR ships them; show them in its licences screen as well.

Source of truth for versions and checksums: `deps.lock`. Archives that actually
contributed object code were read from the linker map (`build/build/native/libcolmap_android.map`).

| Component | Version | Licence | Linked how | Notes |
|---|---|---|---|---|
| COLMAP | 4.2.1 (bd1fcf65) | BSD-3-Clause | static | patched, see `patches/colmap-4.2.1-android.patch` |
| VLFeat (SIFT, vendored in COLMAP) | COLMAP copy | BSD-2-Clause | static | |
| PoseLib | fa7280fe | BSD-3-Clause | static | same commit COLMAP pins |
| faiss | 1.14.1 | MIT | static | same version COLMAP pins; generic (no runtime SIMD dispatch) |
| Ceres Solver | 2.2.0 | BSD-3-Clause | static | no SuiteSparse, no CXSparse, no LAPACK; Eigen sparse solvers only |
| Eigen | 3.4.0 | MPL-2.0 | header-only | compiled with `EIGEN_MPL2_ONLY` (LGPL parts unusable) |
| glog | 0.7.1 | BSD-3-Clause | static | no gflags, no libunwind |
| Boost (graph, program_options, heap, property_tree …) | 1.88.0 | BSL-1.0 | static | |
| OpenBLAS (incl. reference LAPACK, C_LAPACK) | 0.3.29 | BSD-3-Clause (LAPACK: modified BSD) | static | needed by faiss |
| SQLite | 3.47.2 | Public domain | static | |
| libjpeg-turbo | 3.1.0 | IJG + BSD-3-Clause + Zlib | static | replaces OpenImageIO; IJG licence asks for an acknowledgement in docs |
| LLVM libc++ / libc++abi / libunwind | NDK r27d | Apache-2.0 WITH LLVM-exception | static (`c++_static`) | |
| LLVM OpenMP (libomp) | NDK r27d | Apache-2.0 WITH LLVM-exception (also MIT) | static (`-static-openmp`) | |
| compiler-rt builtins | NDK r27d | Apache-2.0 WITH LLVM-exception | static | |
| Android system libs: libc, libm, libdl, liblog | platform | (system) | dynamic | only NEEDED entries |
| Vulkan loader (`libvulkan.so`) | platform | (system) | `dlopen` at run time, only with `gpu=1` | not linked, not a NEEDED entry |
| SIFT scale-space shaders (`native/shaders/`) | this project | own code (port of VLFeat's BSD-2-Clause scale-space and gradient code) | compiled to SPIR-V, embedded as data | compiled by the NDK's `glslc` at build time; glslc itself is not shipped |

## GPL / AGPL / LGPL check

* **No GPL, AGPL or LGPL code is linked.**
* **SuiteSparse (CHOLMOD, GPL/LGPL parts): not linked.** Ceres built with `SUITESPARSE=OFF`, `CXSPARSE=OFF`;
  COLMAP's supernodal CHOLMOD solver replaced by `Eigen::SimplicialLLT` (patch, `COLMAP_NO_CHOLMOD`).
  `nm` of the unstripped library: 0 `cholmod_` symbols.
* **CGAL (GPL/LGPL): not linked** (`CGAL_ENABLED=OFF`); 0 CGAL symbols.
* **METIS (Apache-2.0, but pulled via SuiteSparse on most systems): not linked**; hierarchical mapper partitioning disabled.
* **LSD (AGPL, vendored in COLMAP): not built** (`LSD_ENABLED=OFF`); 0 `lsd_` symbols.
* **Eigen**: MPL-2.0 is a weak, file-level copyleft. Unmodified Eigen headers; if you ship, say Eigen is used and where its source is. `EIGEN_MPL2_ONLY` makes any accidental use of Eigen's LGPL-licensed parts a compile error.
* GPU SIFT adds no linked dependency: the shaders are this project's code, Vulkan is opened at run time.
* Not linked and not built: OpenImageIO, OpenGL/Qt GUI, CUDA, ONNX Runtime, SiftGPU, PoissonRecon, Symforce/Caspar.
* OpenMVG (MPL-2.0, with CLP/OSI under EPL-2.0) was only used on the desktop for the Stage 1 comparison and is not in the library.

All licences above are permissive; redistribution needs the copyright/licence notices
(BSD/MIT/Apache/BSL/IJG) to be shipped with the app (e.g. an "Open source licences" screen).
