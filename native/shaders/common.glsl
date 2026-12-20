// Shared bindings for the SIFT scale-space shaders (vk_sift.cc). Offsets are in floats.
// They reproduce VLFeat 0.9.21 sift.c (as vendored in COLMAP 4.2.1) operation by operation.
layout(local_size_x = 64, local_size_y = 4) in;
layout(std430, binding = 0) buffer Oct { float oct[]; };    // Gaussian levels, VLFeat layout
layout(std430, binding = 1) buffer Tmp { float tmp[]; };    // one plane, vertical-pass output
layout(std430, binding = 2) buffer Grad { float grad[]; };  // (magnitude, angle) pairs
layout(std430, binding = 3) readonly buffer Img { float img[]; };
layout(std430, binding = 4) readonly buffer Kern { float kern[]; };
layout(push_constant) uniform P { uint w; uint h; uint src; uint dst; uint k; int r; uint w2; uint pad; } pc;
#ifdef SFM_NO_FMA
#define SFM_MAC(a, b, c) ((c) + (a) * (b))
#else
#define SFM_MAC(a, b, c) fma(a, b, c)
#endif
