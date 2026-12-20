// GPU (Vulkan compute) Gaussian scale space for VLFeat SIFT.
//
// Replaces vl_sift_process_first_octave / vl_sift_process_next_octave: the
// GPU builds the octave levels and their gradients in VLFeat's own buffer
// layout, in memory the CPU can read, and marks the gradient as current. The
// rest of VLFeat (vl_sift_detect, orientations, descriptors) runs unchanged on
// the CPU. libvulkan.so is opened with dlopen, so it is not a link dependency.
#pragma once

#include <memory>
#include <string>

typedef struct _VlSiftFilt VlSiftFilt;

namespace sfm {

class VkSiftScaleSpace {
 public:
  // nullptr (and *why set) when no usable Vulkan device is present.
  static std::unique_ptr<VkSiftScaleSpace> Create(std::string* why);
  // Description of the device, e.g. "Adreno (TM) 825, Vulkan 1.3.284", or "".
  static std::string DeviceName();

  virtual ~VkSiftScaleSpace() = default;
  // Same contract as the VLFeat functions. On a GPU error they fall back to
  // VLFeat on the CPU for the rest of the image (and count it).
  virtual int ProcessFirstOctave(VlSiftFilt* f, const float* image) = 0;
  virtual int ProcessNextOctave(VlSiftFilt* f) = 0;
  // Gives VLFeat its own buffers back. Call before vl_sift_delete(f).
  virtual void Detach(VlSiftFilt* f) = 0;

  struct Stats {
    long octaves_gpu = 0, octaves_cpu = 0, errors = 0;
    double gpu_wait_s = 0;  // submit to fence, including queue waits
    double mem_peak_mb = 0;  // Vulkan memory allocated, all instances (totals only)
  };
  virtual Stats GetStats() const = 0;
};

// Totals over every VkSiftScaleSpace since the last reset (thread-safe).
VkSiftScaleSpace::Stats VkSiftTotals(bool reset);

}  // namespace sfm
