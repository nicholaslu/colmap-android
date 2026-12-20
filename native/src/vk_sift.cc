// GPU (Vulkan compute) Gaussian scale space for VLFeat SIFT. See vk_sift.h.
//
// The shaders (native/shaders/ss_*.comp) repeat VLFeat's arithmetic step by
// step: the same Gaussian coefficients (computed here exactly as
// _vl_sift_smooth does), the same summation order with fused multiply-add
// (the CPU build of VLFeat uses FMA), the same border handling.

#define VK_NO_PROTOTYPES
#include "vk_sift.h"

#include <dlfcn.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#include "VLFeat/sift.h"

namespace sfm {
namespace {

const uint32_t kSpvUpsample[] =
#include "ss_upsample.inc"
    ;
const uint32_t kSpvBlurV[] =
#include "ss_blur_v.inc"
    ;
const uint32_t kSpvBlurH[] =
#include "ss_blur_h.inc"
    ;
const uint32_t kSpvDown[] =
#include "ss_down.inc"
    ;
const uint32_t kSpvGrad[] =
#include "ss_grad.inc"
    ;

#define SFM_VK_INSTANCE_FNS(X)                                             \
  X(vkDestroyInstance) X(vkEnumeratePhysicalDevices)                       \
  X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceMemoryProperties)  \
  X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkCreateDevice)            \
  X(vkGetDeviceProcAddr)
#define SFM_VK_DEVICE_FNS(X)                                               \
  X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateBuffer)                 \
  X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory)  \
  X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory)                     \
  X(vkFlushMappedMemoryRanges) X(vkInvalidateMappedMemoryRanges)           \
  X(vkCreateShaderModule) X(vkDestroyShaderModule)                         \
  X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout)                 \
  X(vkCreateComputePipelines) X(vkCreateDescriptorPool)                    \
  X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets)                   \
  X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkDestroyCommandPool) \
  X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer)                      \
  X(vkEndCommandBuffer) X(vkResetCommandBuffer) X(vkCmdBindPipeline)       \
  X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch)        \
  X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkQueueSubmit)              \
  X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences)

struct PushConstants {  // matches common.glsl
  uint32_t w, h, src, dst, k;
  int32_t r;
  uint32_t w2, pad;
};

// One process-wide device, created on first use and kept for the process
// lifetime. Each VkSiftScaleSpace has its own buffers and command buffer; only
// queue submission is shared (and locked).
struct Device {
  PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
  PFN_vkCreateInstance vkCreateInstance = nullptr;
#define X(n) PFN_##n n = nullptr;
  SFM_VK_INSTANCE_FNS(X)
  SFM_VK_DEVICE_FNS(X)
#undef X

  bool ok = false;
  std::string error, name;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice pd = VK_NULL_HANDLE;
  VkPhysicalDeviceMemoryProperties mem{};
  VkDeviceSize atom = 64;
  VkDevice dev = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t family = 0;
  VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipeline up = VK_NULL_HANDLE, blur_v = VK_NULL_HANDLE,
             blur_h = VK_NULL_HANDLE, down = VK_NULL_HANDLE,
             grad = VK_NULL_HANDLE;
  std::mutex queue_mutex;
  std::atomic<bool> broken{false};  // a device-level error: stop using the GPU

  bool Fail(const std::string& e) {
    error = e;
    return false;
  }

  bool Init() {
    void* lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return Fail("libvulkan.so not found");
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        dlsym(lib, "vkGetInstanceProcAddr"));
    if (!vkGetInstanceProcAddr) return Fail("vkGetInstanceProcAddr missing");
    vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!vkCreateInstance) return Fail("vkCreateInstance missing");

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "sfm";
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS)
      return Fail("vkCreateInstance failed");
#define X(n)                                                                \
  n = reinterpret_cast<PFN_##n>(vkGetInstanceProcAddr(instance, #n));       \
  if (!n) return Fail(#n " missing");
    SFM_VK_INSTANCE_FNS(X)
#undef X

    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance, &n, nullptr);
    std::vector<VkPhysicalDevice> pds(n);
    if (n == 0 || vkEnumeratePhysicalDevices(instance, &n, pds.data()) != VK_SUCCESS)
      return Fail("no Vulkan device");
    family = UINT32_MAX;
    for (VkPhysicalDevice p : pds) {
      uint32_t nq = 0;
      vkGetPhysicalDeviceQueueFamilyProperties(p, &nq, nullptr);
      std::vector<VkQueueFamilyProperties> q(nq);
      vkGetPhysicalDeviceQueueFamilyProperties(p, &nq, q.data());
      for (uint32_t i = 0; i < nq; ++i) {
        if (q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
          pd = p;
          family = i;
          break;
        }
      }
      if (family != UINT32_MAX) break;
    }
    if (family == UINT32_MAX) return Fail("no compute queue");
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    vkGetPhysicalDeviceMemoryProperties(pd, &mem);
    atom = std::max<VkDeviceSize>(props.limits.nonCoherentAtomSize, 1);
    name = std::string(props.deviceName) + ", Vulkan " +
           std::to_string(VK_API_VERSION_MAJOR(props.apiVersion)) + "." +
           std::to_string(VK_API_VERSION_MINOR(props.apiVersion)) + "." +
           std::to_string(VK_API_VERSION_PATCH(props.apiVersion));
    // The CPU reads every level back, so host-cached memory is required.
    bool cached = false;
    for (uint32_t i = 0; i < mem.memoryTypeCount; ++i)
      cached |= (mem.memoryTypes[i].propertyFlags &
                 (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (!cached) return Fail("no host-cached memory type");

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    if (vkCreateDevice(pd, &dci, nullptr, &dev) != VK_SUCCESS)
      return Fail("vkCreateDevice failed");
#define X(n)                                                        \
  n = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr(dev, #n));      \
  if (!n) return Fail(#n " missing");
    SFM_VK_DEVICE_FNS(X)
#undef X
    vkGetDeviceQueue(dev, family, 0, &queue);

    VkDescriptorSetLayoutBinding b[5];
    for (uint32_t i = 0; i < 5; ++i)
      b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dli.bindingCount = 5;
    dli.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev, &dli, nullptr, &dsl) != VK_SUCCESS)
      return Fail("descriptor set layout");
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &dsl;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(dev, &pli, nullptr, &layout) != VK_SUCCESS)
      return Fail("pipeline layout");
    if (!Pipeline(kSpvUpsample, sizeof(kSpvUpsample), &up) ||
        !Pipeline(kSpvBlurV, sizeof(kSpvBlurV), &blur_v) ||
        !Pipeline(kSpvBlurH, sizeof(kSpvBlurH), &blur_h) ||
        !Pipeline(kSpvDown, sizeof(kSpvDown), &down) ||
        !Pipeline(kSpvGrad, sizeof(kSpvGrad), &grad))
      return Fail("compute pipeline");
    ok = true;
    return true;
  }

  bool Pipeline(const uint32_t* code, size_t bytes, VkPipeline* out) {
    VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smi.codeSize = bytes;
    smi.pCode = code;
    VkShaderModule sm;
    if (vkCreateShaderModule(dev, &smi, nullptr, &sm) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpi.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                 VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr};
    cpi.layout = layout;
    const VkResult r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi, nullptr, out);
    vkDestroyShaderModule(dev, sm, nullptr);
    return r == VK_SUCCESS;
  }

  // Memory type for `bits`: host-visible + cached (preferring coherent), or
  // for device-only buffers any type, preferring device-local.
  uint32_t FindType(uint32_t bits, bool host, bool* coherent) const {
    int best = -1, best_score = -1;
    for (uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
      if (!(bits & (1u << i))) continue;
      const VkMemoryPropertyFlags f = mem.memoryTypes[i].propertyFlags;
      int score;
      if (host) {
        if (!(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) || !(f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
          continue;
        score = (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) ? 2 : 1;
      } else {
        score = (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? 2 : 1;
      }
      if (score > best_score) best = static_cast<int>(i), best_score = score;
    }
    if (best >= 0 && coherent)
      *coherent = mem.memoryTypes[best].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    return best < 0 ? UINT32_MAX : static_cast<uint32_t>(best);
  }
};

Device* GetDevice() {
  static Device* d = [] {
    auto* x = new Device;  // process lifetime
    x->Init();
    return x;
  }();
  return d;
}

std::mutex g_totals_mutex;
VkSiftScaleSpace::Stats g_totals;
VkDeviceSize g_mem_now = 0, g_mem_peak = 0;  // guarded by g_totals_mutex

void CountMemory(VkDeviceSize add, VkDeviceSize sub) {
  std::lock_guard<std::mutex> lock(g_totals_mutex);
  g_mem_now = g_mem_now + add - sub;
  g_mem_peak = std::max(g_mem_peak, g_mem_now);
}

// Gaussian coefficients exactly as VLFeat's _vl_sift_smooth computes them.
int GaussKernel(double sigma, std::vector<float>* out) {
  const vl_size width = VL_MAX(ceil(4.0 * sigma), 1);
  std::vector<vl_sift_pix> g(2 * width + 1);
  vl_sift_pix acc = 0;
  for (vl_uindex j = 0; j < 2 * width + 1; ++j) {
    vl_sift_pix d = ((vl_sift_pix)((signed)j - (signed)width)) / ((vl_sift_pix)sigma);
    g[j] = (vl_sift_pix)exp(-0.5 * (d * d));
    acc += g[j];
  }
  for (vl_uindex j = 0; j < 2 * width + 1; ++j) g[j] /= acc;
  out->insert(out->end(), g.begin(), g.end());
  return static_cast<int>(width);
}

class Impl final : public VkSiftScaleSpace {
 public:
  explicit Impl(Device* d) : d_(d) {}

  ~Impl() override {
    {
      std::lock_guard<std::mutex> lock(g_totals_mutex);
      g_totals.octaves_gpu += st_.octaves_gpu;
      g_totals.octaves_cpu += st_.octaves_cpu;
      g_totals.errors += st_.errors;
      g_totals.gpu_wait_s += st_.gpu_wait_s;
    }
    FreeBuffers();
    if (fence_) d_->vkDestroyFence(d_->dev, fence_, nullptr);
    if (cmd_pool_) d_->vkDestroyCommandPool(d_->dev, cmd_pool_, nullptr);
    if (desc_pool_) d_->vkDestroyDescriptorPool(d_->dev, desc_pool_, nullptr);
  }

  bool Setup() {
    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = d_->family;
    if (d_->vkCreateCommandPool(d_->dev, &cpi, nullptr, &cmd_pool_) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = cmd_pool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    if (d_->vkAllocateCommandBuffers(d_->dev, &cai, &cmd_) != VK_SUCCESS) return false;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (d_->vkCreateFence(d_->dev, &fci, nullptr, &fence_) != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 5};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 1;
    dpi.poolSizeCount = 1;
    dpi.pPoolSizes = &ps;
    if (d_->vkCreateDescriptorPool(d_->dev, &dpi, nullptr, &desc_pool_) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = desc_pool_;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &d_->dsl;
    return d_->vkAllocateDescriptorSets(d_->dev, &dai, &set_) == VK_SUCCESS;
  }

  int ProcessFirstOctave(VlSiftFilt* f, const float* image) override {
    Attach(f);
    cpu_ = !Supported(f) || d_->broken || !Prepare(f);
    if (!cpu_) {
      std::memcpy(img_.ptr, image, sizeof(float) * f->width * f->height);
      Flush(img_);
      f->o_cur = f->o_min;
      f->nkeys = 0;
      f->octave_width = VL_SHIFT_LEFT(f->width, -f->o_cur);
      f->octave_height = VL_SHIFT_LEFT(f->height, -f->o_cur);
      if (f->O == 0) return VL_ERR_EOF;
      if (RunOctave(f, true)) return VL_ERR_OK;
      cpu_ = true;  // GPU error: redo this image on the CPU
    }
    UseCpuBuffers(f);
    ++st_.octaves_cpu;
    return vl_sift_process_first_octave(f, image);
  }

  int ProcessNextOctave(VlSiftFilt* f) override {
    if (!cpu_) {
      if (f->o_cur == f->o_min + f->O - 1) return VL_ERR_EOF;
      if (RunOctave(f, false)) return VL_ERR_OK;
      // GPU error: rebuild VLFeat's state up to the current octave on the
      // CPU from the copy of the image, then continue there.
      cpu_ = true;
      const int target = f->o_cur;
      UseCpuBuffers(f);
      vl_sift_process_first_octave(f, static_cast<const float*>(img_.ptr));
      while (f->o_cur < target) vl_sift_process_next_octave(f);
    }
    ++st_.octaves_cpu;
    return vl_sift_process_next_octave(f);
  }

  void Detach(VlSiftFilt* f) override {
    if (f && f == attached_) UseCpuBuffers(f);
    attached_ = nullptr;
  }

  Stats GetStats() const override { return st_; }

 private:
  struct Buffer {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* ptr = nullptr;
    VkDeviceSize size = 0, alloc = 0;
    bool coherent = true;
  };

  static bool Supported(const VlSiftFilt* f) {
    return (f->o_min == 0 || f->o_min == -1) && f->S >= 1 && f->s_min == -1 &&
           f->s_max == f->S + 1 && f->width >= 8 && f->height >= 8;
  }

  void Attach(VlSiftFilt* f) {
    if (attached_ == f) return;
    attached_ = f;
    cpu_octave_ = f->octave;
    cpu_grad_ = f->grad;
  }

  void UseCpuBuffers(VlSiftFilt* f) {
    if (f != attached_) return;
    if (f->octave != cpu_octave_ || f->grad != cpu_grad_) {
      f->octave = cpu_octave_;
      f->grad = cpu_grad_;
      f->grad_o = f->o_min - 1;  // gradient not computed for these buffers
    }
  }

  bool MakeBuffer(Buffer* b, VkDeviceSize bytes, bool host) {
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (d_->vkCreateBuffer(d_->dev, &bci, nullptr, &b->buf) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    d_->vkGetBufferMemoryRequirements(d_->dev, b->buf, &req);
    bool coherent = true;
    const uint32_t type = d_->FindType(req.memoryTypeBits, host, &coherent);
    if (type == UINT32_MAX) return false;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    if (d_->vkAllocateMemory(d_->dev, &mai, nullptr, &b->mem) != VK_SUCCESS) return false;
    b->alloc = req.size;
    CountMemory(req.size, 0);
    if (d_->vkBindBufferMemory(d_->dev, b->buf, b->mem, 0) != VK_SUCCESS) return false;
    if (host && d_->vkMapMemory(d_->dev, b->mem, 0, VK_WHOLE_SIZE, 0, &b->ptr) != VK_SUCCESS)
      return false;
    b->size = bytes;
    b->coherent = !host || coherent;
    return true;
  }

  void FreeBuffer(Buffer* b) {
    if (b->buf) d_->vkDestroyBuffer(d_->dev, b->buf, nullptr);
    if (b->mem) d_->vkFreeMemory(d_->dev, b->mem, nullptr);  // also unmaps
    if (b->alloc) CountMemory(0, b->alloc);
    *b = Buffer();
  }

  void FreeBuffers() {
    FreeBuffer(&oct_);
    FreeBuffer(&tmp_);
    FreeBuffer(&grad_);
    FreeBuffer(&img_);
    FreeBuffer(&kern_);
  }

  void Flush(const Buffer& b) {
    if (b.coherent) return;
    VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.mem, 0, VK_WHOLE_SIZE};
    d_->vkFlushMappedMemoryRanges(d_->dev, 1, &r);
  }

  void Invalidate(const Buffer& b) {
    if (b.coherent) return;
    VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.mem, 0, VK_WHOLE_SIZE};
    d_->vkInvalidateMappedMemoryRanges(d_->dev, 1, &r);
  }

  // Buffers for f's geometry (grown when needed) and its Gaussian kernels.
  bool Prepare(VlSiftFilt* f) {
    const VkDeviceSize nel = static_cast<VkDeviceSize>(VL_SHIFT_LEFT(f->width, -f->o_min)) *
                             VL_SHIFT_LEFT(f->height, -f->o_min);
    const int levels = f->s_max - f->s_min + 1;
    const int grad_levels = f->s_max - f->s_min - 2;
    const VkDeviceSize need_oct = 4 * nel * levels, need_grad = 8 * nel * grad_levels,
                       need_img = 4ull * f->width * f->height;

    // Kernels: first-octave base smoothing, next-octave base smoothing, then
    // one per level s_min+1..s_max (same sigmas in every octave).
    if (f->S != kern_S_ || f->o_min != kern_omin_) {
      kern_dirty_ = true;
      kern_data_.clear();
      k_off_.clear();
      k_rad_.clear();
      const double sigma0 = f->sigma0, sigmak = f->sigmak, sigman = f->sigman,
                   dsigma0 = f->dsigma0;
      auto add = [&](double sigma) {
        k_off_.push_back(static_cast<uint32_t>(kern_data_.size()));
        k_rad_.push_back(GaussKernel(sigma, &kern_data_));
      };
      {  // vl_sift_process_first_octave
        const double sa = sigma0 * pow(sigmak, f->s_min);
        const double sb = sigman * pow(2.0, -f->o_min);
        first_smooth_ = sa > sb;
        add(first_smooth_ ? sqrt(sa * sa - sb * sb) : 1.0);
      }
      {  // vl_sift_process_next_octave
        const int s_best = VL_MIN(f->s_min + f->S, f->s_max);
        const double sa = sigma0 * powf(sigmak, f->s_min);
        const double sb = sigma0 * powf(sigmak, s_best - f->S);
        next_smooth_ = sa > sb;
        add(next_smooth_ ? sqrt(sa * sa - sb * sb) : 1.0);
      }
      for (int s = f->s_min + 1; s <= f->s_max; ++s) add(dsigma0 * pow(sigmak, s));
      kern_S_ = f->S;
      kern_omin_ = f->o_min;
    }
    const VkDeviceSize need_kern = 4 * kern_data_.size();
    if (need_kern > kKernBytes) return false;

    if (oct_.size < need_oct || grad_.size < need_grad || img_.size < need_img ||
        tmp_.size < 4 * nel || !kern_.buf) {
      kern_dirty_ = true;
      FreeBuffers();
      if (!MakeBuffer(&oct_, need_oct, true) || !MakeBuffer(&grad_, need_grad, true) ||
          !MakeBuffer(&img_, need_img, true) || !MakeBuffer(&tmp_, 4 * nel, false) ||
          !MakeBuffer(&kern_, kKernBytes, true)) {
        FreeBuffers();
        ++st_.errors;
        return false;
      }
      Buffer* bufs[5] = {&oct_, &tmp_, &grad_, &img_, &kern_};
      VkDescriptorBufferInfo info[5];
      VkWriteDescriptorSet w[5];
      for (uint32_t i = 0; i < 5; ++i) {
        info[i] = {bufs[i]->buf, 0, VK_WHOLE_SIZE};
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[i].dstSet = set_;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[i].pBufferInfo = &info[i];
      }
      d_->vkUpdateDescriptorSets(d_->dev, 5, w, 0, nullptr);
    }
    if (kern_dirty_) {
      std::memcpy(kern_.ptr, kern_data_.data(), need_kern);
      Flush(kern_);
      kern_dirty_ = false;
    }
    return true;
  }

  void Barrier(VkAccessFlags dst_access, VkPipelineStageFlags dst_stage) {
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = dst_access;
    d_->vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             dst_stage, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }

  void Dispatch(VkPipeline p, const PushConstants& pc, uint32_t w, uint32_t h) {
    d_->vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    d_->vkCmdPushConstants(cmd_, d_->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    d_->vkCmdDispatch(cmd_, (w + 63) / 64, (h + 3) / 4, 1);
  }

  void ComputeBarrier() {
    Barrier(VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
  }

  // oct[src] -> oct[dst] with kernel index ki (src == dst allowed).
  void Smooth(uint32_t w, uint32_t h, uint32_t src, uint32_t dst, size_t ki) {
    PushConstants pc{w, h, src, dst, k_off_[ki], k_rad_[ki], 0, 0};
    Dispatch(d_->blur_v, pc, w, h);
    ComputeBarrier();
    Dispatch(d_->blur_h, pc, w, h);
    ComputeBarrier();
  }

  // Records, submits and waits for one octave; updates f like VLFeat does.
  bool RunOctave(VlSiftFilt* f, bool first) {
    const int s_min = f->s_min, s_max = f->s_max;
    const int w_prev = f->octave_width, h_prev = f->octave_height;
    const int o = first ? f->o_min : f->o_cur + 1;
    const uint32_t w = VL_SHIFT_LEFT(f->width, -o), h = VL_SHIFT_LEFT(f->height, -o);
    const uint32_t nel = w * h;

    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (d_->vkResetCommandBuffer(cmd_, 0) != VK_SUCCESS ||
        d_->vkBeginCommandBuffer(cmd_, &bi) != VK_SUCCESS)
      return Error(false);
    d_->vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, d_->layout, 0, 1, &set_, 0,
                                nullptr);
    if (first) {
      if (f->o_min == -1) {
        PushConstants pc{static_cast<uint32_t>(f->width), static_cast<uint32_t>(f->height), 0, 0, 0, 0, 0, 0};
        Dispatch(d_->up, pc, 2 * f->width, 2 * f->height);
      } else {
        VkBufferCopy c{0, 0, 4ull * nel};
        d_->vkCmdCopyBuffer(cmd_, img_.buf, oct_.buf, 1, &c);
      }
      ComputeBarrier();
      if (first_smooth_) Smooth(w, h, 0, 0, 0);
    } else {
      const int s_best = VL_MIN(s_min + f->S, s_max);
      PushConstants pc{w, h, static_cast<uint32_t>(w_prev * h_prev * (s_best - s_min)), 0, 0, 0,
                       static_cast<uint32_t>(w_prev), 0};
      Dispatch(d_->down, pc, w, h);
      ComputeBarrier();
      if (next_smooth_) Smooth(w, h, 0, 0, 1);
    }
    for (int s = s_min + 1; s <= s_max; ++s)
      Smooth(w, h, nel * (s - 1 - s_min), nel * (s - s_min), 2 + (s - s_min - 1));
    for (int s = s_min + 1; s <= s_max - 2; ++s) {
      PushConstants pc{w, h, nel * (s - s_min), 2 * nel * (s - s_min - 1), 0, 0, 0, 0};
      Dispatch(d_->grad, pc, w, h);
    }
    Barrier(VK_ACCESS_HOST_READ_BIT, VK_PIPELINE_STAGE_HOST_BIT);
    if (d_->vkEndCommandBuffer(cmd_) != VK_SUCCESS) return Error(false);

    const auto t0 = std::chrono::steady_clock::now();
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    VkResult r;
    {
      std::lock_guard<std::mutex> lock(d_->queue_mutex);
      r = d_->vkQueueSubmit(d_->queue, 1, &si, fence_);
    }
    if (r != VK_SUCCESS) return Error(true);
    r = d_->vkWaitForFences(d_->dev, 1, &fence_, VK_TRUE, 30ull * 1000 * 1000 * 1000);
    if (r != VK_SUCCESS) return Error(true);  // device lost or hung
    d_->vkResetFences(d_->dev, 1, &fence_);
    st_.gpu_wait_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    Invalidate(oct_);
    Invalidate(grad_);
    ++st_.octaves_gpu;

    f->o_cur = o;
    f->nkeys = 0;
    f->octave_width = static_cast<int>(w);
    f->octave_height = static_cast<int>(h);
    f->octave = static_cast<vl_sift_pix*>(oct_.ptr);
    f->grad = static_cast<vl_sift_pix*>(grad_.ptr);
    f->grad_o = f->o_cur;
    return true;
  }

  bool Error(bool device_level) {
    ++st_.errors;
    if (device_level) d_->broken = true;
    return false;
  }

  Device* d_;
  Buffer oct_, tmp_, grad_, img_, kern_;
  VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
  VkDescriptorSet set_ = VK_NULL_HANDLE;
  VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
  VkCommandBuffer cmd_ = VK_NULL_HANDLE;
  VkFence fence_ = VK_NULL_HANDLE;
  std::vector<float> kern_data_;
  std::vector<uint32_t> k_off_;
  std::vector<int> k_rad_;
  int kern_S_ = 0;
  int kern_omin_ = 1;
  static constexpr VkDeviceSize kKernBytes = 64 * 1024;
  bool kern_dirty_ = true;
  bool first_smooth_ = false, next_smooth_ = false;
  VlSiftFilt* attached_ = nullptr;
  vl_sift_pix* cpu_octave_ = nullptr;
  vl_sift_pix* cpu_grad_ = nullptr;
  bool cpu_ = true;
  Stats st_;
};

}  // namespace

std::unique_ptr<VkSiftScaleSpace> VkSiftScaleSpace::Create(std::string* why) {
  Device* d = GetDevice();
  if (!d->ok || d->broken) {
    if (why) *why = d->ok ? "GPU disabled after an error" : d->error;
    return nullptr;
  }
  auto impl = std::make_unique<Impl>(d);
  if (!impl->Setup()) {
    if (why) *why = "command/descriptor setup failed";
    return nullptr;
  }
  return impl;
}

std::string VkSiftScaleSpace::DeviceName() {
  Device* d = GetDevice();
  return d->ok ? d->name : std::string();
}

VkSiftScaleSpace::Stats VkSiftTotals(bool reset) {
  std::lock_guard<std::mutex> lock(g_totals_mutex);
  VkSiftScaleSpace::Stats s = g_totals;
  s.mem_peak_mb = g_mem_peak / 1048576.0;
  if (reset) {
    g_totals = VkSiftScaleSpace::Stats();
    g_mem_peak = g_mem_now;
  }
  return s;
}

}  // namespace sfm
