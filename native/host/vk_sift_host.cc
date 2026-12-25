// Desktop build: no Vulkan, so gpu=1 reports "unavailable" and SIFT runs on the CPU.
#include "../src/vk_sift.h"

namespace sfm {
std::unique_ptr<VkSiftScaleSpace> VkSiftScaleSpace::Create(std::string* why) {
  if (why) *why = "not in the desktop build";
  return nullptr;
}
std::string VkSiftScaleSpace::DeviceName() { return {}; }
VkSiftScaleSpace::Stats VkSiftTotals(bool) { return {}; }
}  // namespace sfm
