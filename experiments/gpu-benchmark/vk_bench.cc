// GPU (Vulkan compute) vs CPU micro-benchmarks for the two SIFT stages that
// map well to a GPU: descriptor matching and the Gaussian scale space.
// Exploration only: not part of libcolmap_android.so.
//
// usage: vk_bench info
//        vk_bench match <desc.bin> [threads] [reps]
//        vk_bench pyramid <image.pgm> <first_octave> [reps]
#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <faiss/IndexFlat.h>
#include <faiss/IndexIVFFlat.h>
#include <faiss/IndexScalarQuantizer.h>
#include <omp.h>

extern "C" {
#include "VLFeat/sift.h"  // VLFeat as vendored in COLMAP
}
#include "vk_sift.h"  // GPU scale space used by libcolmap_android

static const uint32_t kMatchSpv[] =
#include "match.inc"
    ;
static const uint32_t kMatchFp16Spv[] =
#include "match_fp16.inc"
    ;
static const uint32_t kBlurSpv[] =
#include "blur.inc"
    ;
static const uint32_t kDogSpv[] =
#include "dog.inc"
    ;

#define VKC(x)                                                         \
  do {                                                                 \
    VkResult r_ = (x);                                                 \
    if (r_ != VK_SUCCESS) {                                            \
      fprintf(stderr, "%s failed: %d (line %d)\n", #x, r_, __LINE__); \
      exit(1);                                                         \
    }                                                                  \
  } while (0)

static double Now() {
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
static double Median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

// ------------------------------------------------------------------ Vulkan
struct Ctx {
  VkInstance inst{};
  VkPhysicalDevice pd{};
  VkDevice dev{};
  VkQueue q{};
  uint32_t qf = 0;
  VkCommandPool pool{};
  VkPhysicalDeviceMemoryProperties mp{};
  VkPhysicalDeviceProperties props{};
  VkQueryPool qp{};
  bool fp16 = false, storage16 = false;
  VkDescriptorPool dpool{};
};

struct Buf {
  VkBuffer b{};
  VkDeviceMemory m{};
  void* p = nullptr;
  size_t n = 0;
};

struct Pipe {
  VkDescriptorSetLayout dsl{};
  VkPipelineLayout pl{};
  VkPipeline p{};
  int nbuf = 0;
};

static void Init(Ctx& c, bool verbose) {
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "vk_bench";
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  VKC(vkCreateInstance(&ici, nullptr, &c.inst));
  uint32_t n = 0;
  VKC(vkEnumeratePhysicalDevices(c.inst, &n, nullptr));
  if (n == 0) { fprintf(stderr, "no Vulkan device\n"); exit(1); }
  std::vector<VkPhysicalDevice> pds(n);
  VKC(vkEnumeratePhysicalDevices(c.inst, &n, pds.data()));
  c.pd = pds[0];
  vkGetPhysicalDeviceProperties(c.pd, &c.props);
  vkGetPhysicalDeviceMemoryProperties(c.pd, &c.mp);

  VkPhysicalDeviceShaderFloat16Int8Features f16{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
  VkPhysicalDevice16BitStorageFeatures s16{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES};
  s16.pNext = &f16;
  VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  f2.pNext = &s16;
  // Vulkan 1.1 entry points are not exported by libvulkan.so at API 26: load them.
  auto getFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
      vkGetInstanceProcAddr(c.inst, "vkGetPhysicalDeviceFeatures2"));
  auto getProps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      vkGetInstanceProcAddr(c.inst, "vkGetPhysicalDeviceProperties2"));
  if (!getFeatures2 || !getProps2) { fprintf(stderr, "Vulkan 1.1 not available\n"); exit(1); }
  getFeatures2(c.pd, &f2);
  c.fp16 = f16.shaderFloat16;
  c.storage16 = s16.storageBuffer16BitAccess;

  VkPhysicalDeviceSubgroupProperties sg{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
  VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  p2.pNext = &sg;
  getProps2(c.pd, &p2);
  if (verbose) {
    const auto& L = c.props.limits;
    printf("{\"device\": \"%s\", \"api\": \"%u.%u.%u\", \"driver\": %u, \"vendor\": %u,\n"
           " \"subgroup_size\": %u, \"max_shared_bytes\": %u, \"max_wg_invocations\": %u,\n"
           " \"shaderFloat16\": %d, \"shaderInt8\": %d, \"storageBuffer16BitAccess\": %d,\n"
           " \"timestamp_period_ns\": %.3f, \"memory_heaps\": [",
           c.props.deviceName, VK_API_VERSION_MAJOR(c.props.apiVersion),
           VK_API_VERSION_MINOR(c.props.apiVersion), VK_API_VERSION_PATCH(c.props.apiVersion),
           c.props.driverVersion, c.props.vendorID, sg.subgroupSize,
           L.maxComputeSharedMemorySize, L.maxComputeWorkGroupInvocations,
           (int)f16.shaderFloat16, (int)f16.shaderInt8, (int)s16.storageBuffer16BitAccess,
           L.timestampPeriod);
    for (uint32_t i = 0; i < c.mp.memoryHeapCount; ++i)
      printf("%s%.0f MB", i ? ", " : "", c.mp.memoryHeaps[i].size / 1048576.0);
    printf("],\n \"max_storage_buffer_range\": %u, \"min_storage_offset_align\": %llu,"
           " \"max_alloc\": \"see heaps\",\n \"memory_types\": [",
           L.maxStorageBufferRange, (unsigned long long)L.minStorageBufferOffsetAlignment);
    for (uint32_t i = 0; i < c.mp.memoryTypeCount; ++i) {
      const auto fl = c.mp.memoryTypes[i].propertyFlags;
      printf("%s\"heap%u:%s%s%s%s\"", i ? ", " : "", c.mp.memoryTypes[i].heapIndex,
             fl & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "D" : "",
             fl & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? "V" : "",
             fl & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ? "C" : "",
             fl & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "K" : "");
    }
    printf("]}\n");
  }

  vkGetPhysicalDeviceQueueFamilyProperties(c.pd, &n, nullptr);
  std::vector<VkQueueFamilyProperties> qfp(n);
  vkGetPhysicalDeviceQueueFamilyProperties(c.pd, &n, qfp.data());
  c.qf = UINT32_MAX;
  for (uint32_t i = 0; i < n; ++i)
    if (qfp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { c.qf = i; break; }
  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = c.qf;
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  VkPhysicalDeviceShaderFloat16Int8Features ef16{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
  ef16.shaderFloat16 = c.fp16;
  VkPhysicalDevice16BitStorageFeatures es16{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES};
  es16.storageBuffer16BitAccess = c.storage16;
  es16.pNext = &ef16;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.pNext = &es16;
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  VKC(vkCreateDevice(c.pd, &dci, nullptr, &c.dev));
  vkGetDeviceQueue(c.dev, c.qf, 0, &c.q);
  VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.queueFamilyIndex = c.qf;
  pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  VKC(vkCreateCommandPool(c.dev, &pci, nullptr, &c.pool));
  VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
  qpi.queryCount = 2;
  VKC(vkCreateQueryPool(c.dev, &qpi, nullptr, &c.qp));
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpi.maxSets = 1024;
  dpi.poolSizeCount = 1;
  dpi.pPoolSizes = &ps;
  VKC(vkCreateDescriptorPool(c.dev, &dpi, nullptr, &c.dpool));
}

static Buf MakeBuf(Ctx& c, size_t n) {
  Buf b;
  b.n = n;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = n;
  bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  VKC(vkCreateBuffer(c.dev, &bi, nullptr, &b.b));
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(c.dev, b.b, &req);
  // Mobile GPUs share memory with the CPU: prefer DEVICE_LOCAL + HOST_VISIBLE.
  const VkMemoryPropertyFlags want[2] = {
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT};
  uint32_t type = UINT32_MAX;
  for (auto w : want) {
    for (uint32_t i = 0; i < c.mp.memoryTypeCount && type == UINT32_MAX; ++i)
      if ((req.memoryTypeBits & (1u << i)) &&
          (c.mp.memoryTypes[i].propertyFlags & w) == w)
        type = i;
    if (type != UINT32_MAX) break;
  }
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = type;
  VKC(vkAllocateMemory(c.dev, &ai, nullptr, &b.m));
  VKC(vkBindBufferMemory(c.dev, b.b, b.m, 0));
  VKC(vkMapMemory(c.dev, b.m, 0, VK_WHOLE_SIZE, 0, &b.p));
  return b;
}

static void FreeBuf(Ctx& c, Buf& b) {
  vkUnmapMemory(c.dev, b.m);
  vkDestroyBuffer(c.dev, b.b, nullptr);
  vkFreeMemory(c.dev, b.m, nullptr);
}

static Pipe MakePipe(Ctx& c, const uint32_t* code, size_t bytes, int nbuf,
                     uint32_t push) {
  Pipe p;
  p.nbuf = nbuf;
  std::vector<VkDescriptorSetLayoutBinding> bs(nbuf);
  for (int i = 0; i < nbuf; ++i)
    bs[i] = {static_cast<uint32_t>(i), VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
             VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  li.bindingCount = nbuf;
  li.pBindings = bs.data();
  VKC(vkCreateDescriptorSetLayout(c.dev, &li, nullptr, &p.dsl));
  VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pli.setLayoutCount = 1;
  pli.pSetLayouts = &p.dsl;
  pli.pushConstantRangeCount = 1;
  pli.pPushConstantRanges = &pr;
  VKC(vkCreatePipelineLayout(c.dev, &pli, nullptr, &p.pl));
  VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  si.codeSize = bytes;
  si.pCode = code;
  VkShaderModule sm;
  VKC(vkCreateShaderModule(c.dev, &si, nullptr, &sm));
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
              VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr};
  ci.layout = p.pl;
  VKC(vkCreateComputePipelines(c.dev, VK_NULL_HANDLE, 1, &ci, nullptr, &p.p));
  vkDestroyShaderModule(c.dev, sm, nullptr);
  return p;
}

static VkDescriptorSet Set(Ctx& c, const Pipe& p, std::vector<const Buf*> bufs) {
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = c.dpool;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &p.dsl;
  VkDescriptorSet s;
  VKC(vkAllocateDescriptorSets(c.dev, &ai, &s));
  std::vector<VkDescriptorBufferInfo> bi(bufs.size());
  std::vector<VkWriteDescriptorSet> w(bufs.size());
  for (size_t i = 0; i < bufs.size(); ++i) {
    bi[i] = {bufs[i]->b, 0, VK_WHOLE_SIZE};
    w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w[i].dstSet = s;
    w[i].dstBinding = static_cast<uint32_t>(i);
    w[i].descriptorCount = 1;
    w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[i].pBufferInfo = &bi[i];
  }
  vkUpdateDescriptorSets(c.dev, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
  return s;
}

struct Cmd {
  VkCommandBuffer cb{};
};

static Cmd Begin(Ctx& c) {
  Cmd k;
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = c.pool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VKC(vkAllocateCommandBuffers(c.dev, &ai, &k.cb));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  VKC(vkBeginCommandBuffer(k.cb, &bi));
  vkCmdResetQueryPool(k.cb, c.qp, 0, 2);
  vkCmdWriteTimestamp(k.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, c.qp, 0);
  return k;
}

static void Dispatch(Cmd& k, const Pipe& p, VkDescriptorSet s, const void* push,
                     uint32_t push_bytes, uint32_t gx, uint32_t gy) {
  vkCmdBindPipeline(k.cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.p);
  vkCmdBindDescriptorSets(k.cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pl, 0, 1, &s, 0, nullptr);
  vkCmdPushConstants(k.cb, p.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes, push);
  vkCmdDispatch(k.cb, gx, gy, 1);
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  vkCmdPipelineBarrier(k.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

// Submits and waits. Returns {gpu seconds from timestamps, wall seconds}.
static std::pair<double, double> Run(Ctx& c, Cmd& k) {
  vkCmdWriteTimestamp(k.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c.qp, 1);
  VKC(vkEndCommandBuffer(k.cb));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &k.cb;
  const double t0 = Now();
  VKC(vkQueueSubmit(c.q, 1, &si, VK_NULL_HANDLE));
  VKC(vkQueueWaitIdle(c.q));
  const double wall = Now() - t0;
  uint64_t ts[2] = {0, 0};
  VKC(vkGetQueryPoolResults(c.dev, c.qp, 0, 2, sizeof(ts), ts, sizeof(uint64_t),
                            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
  vkFreeCommandBuffers(c.dev, c.pool, 1, &k.cb);
  return {(ts[1] - ts[0]) * c.props.limits.timestampPeriod * 1e-9, wall};
}

// ------------------------------------------------------------------ matching
struct Desc {
  int n = 0;
  std::vector<uint8_t> u8;  // n x 128
};

static std::vector<Desc> ReadDesc(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::vector<Desc> out;
  int32_t hdr[2];
  while (f.read(reinterpret_cast<char*>(hdr), 8)) {
    Desc d;
    d.n = hdr[0];
    if (hdr[1] != 128) { fprintf(stderr, "need 128-d descriptors\n"); exit(1); }
    d.u8.resize(static_cast<size_t>(d.n) * 128);
    f.read(reinterpret_cast<char*>(d.u8.data()), d.u8.size());
    out.push_back(std::move(d));
  }
  return out;
}

// Grow a descriptor set to n rows (for the 8192-feature case) with jittered copies.
static Desc Grow(const Desc& d, int n, unsigned seed) {
  Desc g;
  g.n = n;
  g.u8.resize(static_cast<size_t>(n) * 128);
  srand(seed);
  for (int i = 0; i < n; ++i)
    for (int k = 0; k < 128; ++k) {
      int v = d.u8[static_cast<size_t>(i % d.n) * 128 + k];
      if (i >= d.n) v = std::clamp(v + (rand() % 31) - 15, 0, 255);
      g.u8[static_cast<size_t>(i) * 128 + k] = static_cast<uint8_t>(v);
    }
  return g;
}

static std::vector<float> Unit(const Desc& d) {
  std::vector<float> f(d.u8.size());
  for (int i = 0; i < d.n; ++i) {
    double s = 0;
    for (int k = 0; k < 128; ++k) {
      const double v = d.u8[static_cast<size_t>(i) * 128 + k];
      s += v * v;
    }
    const float inv = s > 0 ? static_cast<float>(1.0 / std::sqrt(s)) : 0.f;
    for (int k = 0; k < 128; ++k)
      f[static_cast<size_t>(i) * 128 + k] = d.u8[static_cast<size_t>(i) * 128 + k] * inv;
  }
  return f;
}

static uint16_t ToHalf(float x) {  // round-to-nearest, values in [0, 1]
  uint32_t b;
  memcpy(&b, &x, 4);
  const uint32_t sign = (b >> 16) & 0x8000u;
  int e = static_cast<int>((b >> 23) & 0xff) - 127 + 15;
  uint32_t m = b & 0x7fffffu;
  if (e <= 0) return static_cast<uint16_t>(sign);
  uint32_t h = sign | (static_cast<uint32_t>(e) << 10) | (m >> 13);
  if (m & 0x1000u) ++h;
  return static_cast<uint16_t>(h);
}

// COLMAP ratio test on angular distance + mutual (cross) check.
static int CountMatches(const std::vector<int>& b12, const std::vector<float>& d1,
                        const std::vector<float>& s1, const std::vector<int>& b21) {
  int n = 0;
  for (size_t i = 0; i < b12.size(); ++i) {
    const int j = b12[i];
    if (j < 0) continue;
    const float a1 = std::acos(std::min(d1[i], 1.f));
    const float a2 = std::acos(std::min(s1[i], 1.f));
    if (a1 > 0.8f * a2) continue;  // max_ratio 0.8
    if (a1 > 0.7f) continue;       // max_distance 0.7
    if (b21[j] != static_cast<int>(i)) continue;
    ++n;
  }
  return n;
}

struct NN {
  std::vector<int> best;
  std::vector<float> d1, d2;  // dot products
};

static NN GpuNN(Ctx& c, const Pipe& p, bool fp16, const std::vector<float>& a, int n1,
                const std::vector<float>& b, int n2, int reps, double* gpu_s, double* wall_s) {
  const size_t es = fp16 ? 2 : 4;
  Buf A = MakeBuf(c, n1 * 128 * es), B = MakeBuf(c, n2 * 128 * es), O = MakeBuf(c, n1 * 16);
  if (fp16) {
    auto* pa = static_cast<uint16_t*>(A.p);
    auto* pb = static_cast<uint16_t*>(B.p);
    for (size_t i = 0; i < a.size(); ++i) pa[i] = ToHalf(a[i]);
    for (size_t i = 0; i < b.size(); ++i) pb[i] = ToHalf(b[i]);
  } else {
    memcpy(A.p, a.data(), a.size() * 4);
    memcpy(B.p, b.data(), b.size() * 4);
  }
  VkDescriptorSet s = Set(c, p, {&A, &B, &O});
  const uint32_t push[2] = {static_cast<uint32_t>(n1), static_cast<uint32_t>(n2)};
  std::vector<double> g, w;
  for (int r = 0; r < reps + 1; ++r) {
    Cmd k = Begin(c);
    Dispatch(k, p, s, push, 8, (n1 + 63) / 64, 1);
    auto t = Run(c, k);
    if (r > 0) { g.push_back(t.first); w.push_back(t.second); }  // first = warm-up
  }
  *gpu_s = Median(g);
  *wall_s = Median(w);
  NN out;
  const float* o = static_cast<const float*>(O.p);
  for (int i = 0; i < n1; ++i) {
    uint32_t idx;
    memcpy(&idx, &o[i * 4 + 2], 4);
    out.best.push_back(idx == 0xffffffffu ? -1 : static_cast<int>(idx));
    out.d1.push_back(o[i * 4]);
    out.d2.push_back(o[i * 4 + 1]);
  }
  FreeBuf(c, A); FreeBuf(c, B); FreeBuf(c, O);
  return out;
}

static NN CpuExact(const std::vector<float>& a, int n1, const std::vector<float>& b, int n2,
                   double* s) {
  faiss::IndexFlatIP index(128);
  index.add(n2, b.data());
  std::vector<float> D(static_cast<size_t>(n1) * 2);
  std::vector<faiss::idx_t> I(static_cast<size_t>(n1) * 2);
  const double t0 = Now();
  index.search(n1, a.data(), 2, D.data(), I.data());
  *s = Now() - t0;
  NN out;
  for (int i = 0; i < n1; ++i) {
    out.best.push_back(static_cast<int>(I[i * 2]));
    out.d1.push_back(D[i * 2]);
    out.d2.push_back(D[i * 2 + 1]);
  }
  return out;
}

// What COLMAP 4.2.1 does by default on the CPU (feature/index.cc): IVF with
// 8-bit direct scalar quantisation on raw 0..255 values, nprobe 8.
static NN CpuIvf(const Desc& da, const Desc& db, double* build_s, double* search_s) {
  std::vector<float> a(da.u8.begin(), da.u8.end()), b(db.u8.begin(), db.u8.end());
  const double t0 = Now();
  faiss::IndexFlatL2 quant(128);
  const int nlist = static_cast<int>(4 * std::sqrt(db.n));
  faiss::IndexIVFScalarQuantizer index(&quant, 128, nlist,
                                       faiss::ScalarQuantizer::QT_8bit_direct,
                                       faiss::METRIC_L2, false);
  index.cp.min_points_per_centroid = 1;
  index.train(db.n, b.data());
  index.add(db.n, b.data());
  const double t1 = Now();
  std::vector<float> D(static_cast<size_t>(da.n) * 2);
  std::vector<faiss::idx_t> I(static_cast<size_t>(da.n) * 2);
  faiss::SearchParametersIVF sp;
  sp.nprobe = 8;
  index.search(da.n, a.data(), 2, D.data(), I.data(), &sp);
  const double t2 = Now();
  *build_s = t1 - t0;
  *search_s = t2 - t1;
  // Convert L2 on unnormalised (norm ~512) descriptors to unit dot products.
  NN out;
  for (int i = 0; i < da.n; ++i) {
    out.best.push_back(I[i * 2] < 0 ? -1 : static_cast<int>(I[i * 2]));
    out.d1.push_back(1.f - D[i * 2] / (2.f * 512.f * 512.f));
    out.d2.push_back(I[i * 2 + 1] < 0 ? -1.f : 1.f - D[i * 2 + 1] / (2.f * 512.f * 512.f));
  }
  return out;
}

static int CmdMatch(const char* path, int threads, int reps) {
  Ctx c;
  Init(c, false);
  omp_set_num_threads(threads);
  auto ds = ReadDesc(path);
  if (ds.size() < 2) { fprintf(stderr, "need two descriptor sets\n"); return 1; }
  Pipe p32 = MakePipe(c, kMatchSpv, sizeof(kMatchSpv), 3, 8);
  Pipe p16{};
  const bool has16 = c.fp16 && c.storage16;
  if (has16) p16 = MakePipe(c, kMatchFp16Spv, sizeof(kMatchFp16Spv), 3, 8);
  printf("[\n");
  const int sizes[2] = {0, 8192};
  for (int si = 0; si < 2; ++si) {
    Desc d1 = sizes[si] ? Grow(ds[0], sizes[si], 1) : ds[0];
    Desc d2 = sizes[si] ? Grow(ds[1], sizes[si], 2) : ds[1];
    auto a = Unit(d1), b = Unit(d2);
    double tg = 0, tw = 0, tg2 = 0, tw2 = 0;
    NN g12 = GpuNN(c, p32, false, a, d1.n, b, d2.n, reps, &tg, &tw);
    NN g21 = GpuNN(c, p32, false, b, d2.n, a, d1.n, reps, &tg2, &tw2);
    double h_g = 0, h_w = 0, h_g2 = 0, h_w2 = 0;
    NN h12, h21;
    if (has16) {
      h12 = GpuNN(c, p16, true, a, d1.n, b, d2.n, reps, &h_g, &h_w);
      h21 = GpuNN(c, p16, true, b, d2.n, a, d1.n, reps, &h_g2, &h_w2);
    }
    std::vector<double> te;
    NN e12, e21;
    for (int r = 0; r < reps; ++r) {
      double t1, t2;
      e12 = CpuExact(a, d1.n, b, d2.n, &t1);
      e21 = CpuExact(b, d2.n, a, d1.n, &t2);
      te.push_back(t1 + t2);
    }
    std::vector<double> tib, tis;
    NN i12, i21;
    for (int r = 0; r < reps; ++r) {
      double b1, s1, b2, s2;
      i12 = CpuIvf(d1, d2, &b1, &s1);
      i21 = CpuIvf(d2, d1, &b2, &s2);
      tib.push_back(b1 + b2);
      tis.push_back(s1 + s2);
    }
    int agree = 0, agree16 = 0;
    for (int i = 0; i < d1.n; ++i) {
      agree += g12.best[i] == e12.best[i];
      if (has16) agree16 += h12.best[i] == e12.best[i];
    }
    printf("{\"n1\": %d, \"n2\": %d, \"threads\": %d,\n"
           " \"gpu_fp32_s\": %.5f, \"gpu_fp32_wall_s\": %.5f, \"gpu_fp16_s\": %.5f, \"gpu_fp16_wall_s\": %.5f,\n"
           " \"cpu_exact_blas_s\": %.5f, \"cpu_ivf_build_s\": %.5f, \"cpu_ivf_search_s\": %.5f,\n"
           " \"nn_agree_fp32_pct\": %.2f, \"nn_agree_fp16_pct\": %.2f,\n"
           " \"matches_exact\": %d, \"matches_gpu_fp32\": %d, \"matches_gpu_fp16\": %d, \"matches_cpu_ivf\": %d}%s\n",
           d1.n, d2.n, threads, tg + tg2, tw + tw2, h_g + h_g2, h_w + h_w2, Median(te),
           Median(tib), Median(tis), 100.0 * agree / d1.n, has16 ? 100.0 * agree16 / d1.n : -1.0,
           CountMatches(e12.best, e12.d1, e12.d2, e21.best),
           CountMatches(g12.best, g12.d1, g12.d2, g21.best),
           has16 ? CountMatches(h12.best, h12.d1, h12.d2, h21.best) : -1,
           CountMatches(i12.best, i12.d1, i12.d2, i21.best), si == 0 ? "," : "");
  }
  printf("]\n");
  return 0;
}

// ------------------------------------------------------------------ pyramid
static std::vector<float> ReadPgm(const char* path, int* w, int* h) {
  std::ifstream f(path, std::ios::binary);
  std::string magic;
  int maxv;
  f >> magic >> *w >> *h >> maxv;
  f.get();
  if (magic != "P5" || maxv != 255) { fprintf(stderr, "need 8-bit P5 pgm\n"); exit(1); }
  std::vector<uint8_t> u(static_cast<size_t>(*w) * *h);
  f.read(reinterpret_cast<char*>(u.data()), u.size());
  std::vector<float> img(u.size());
  for (size_t i = 0; i < u.size(); ++i) img[i] = u[i] / 255.f;
  return img;
}

static std::vector<float> Kernel(double sigma, int* radius) {
  const int r = std::max(1, static_cast<int>(std::ceil(4.0 * sigma)));
  std::vector<float> k(2 * r + 1);
  double s = 0;
  for (int i = -r; i <= r; ++i) s += k[i + r] = static_cast<float>(std::exp(-0.5 * i * i / (sigma * sigma)));
  for (auto& v : k) v = static_cast<float>(v / s);
  *radius = r;
  return k;
}

// Same octave/level layout as VLFeat (S = 3, levels -1..S+1, sigma0 = 1.6 * 2^(1/3)).
static int CmdPyramid(const char* path, int omin, int reps) {
  int w0, h0;
  auto img = ReadPgm(path, &w0, &h0);
  const int S = 3, smin = -1, smax = S + 1;
  const int O = static_cast<int>(std::floor(std::log2(std::min(w0, h0)))) - omin - 3;
  const double k = std::pow(2.0, 1.0 / S), sigma0 = 1.6 * k, sigman = 0.5;
  const double dsigma0 = sigma0 * std::sqrt(1.0 - 1.0 / (k * k));

  // ---- CPU: VLFeat scale space only (vl_sift_process_*_octave), one image, one thread.
  std::vector<double> tcpu, tcpu_full;
  int nkp = 0;
  for (int r = 0; r < reps; ++r) {
    VlSiftFilt* f = vl_sift_new(w0, h0, O, S, omin);
    double t0 = Now();
    int err = vl_sift_process_first_octave(f, img.data());
    while (err != VL_ERR_EOF) err = vl_sift_process_next_octave(f);
    tcpu.push_back(Now() - t0);
    // full CPU SIFT for scale: + detection, orientation, descriptors
    t0 = Now();
    err = vl_sift_process_first_octave(f, img.data());
    nkp = 0;
    std::vector<float> desc(128);
    while (err != VL_ERR_EOF) {
      vl_sift_detect(f);
      const VlSiftKeypoint* kp = vl_sift_get_keypoints(f);
      for (int i = 0; i < vl_sift_get_nkeypoints(f); ++i) {
        double ang[4];
        const int na = vl_sift_calc_keypoint_orientations(f, ang, kp + i);
        for (int a = 0; a < na; ++a) {
          vl_sift_calc_keypoint_descriptor(f, desc.data(), kp + i, ang[a]);
          ++nkp;
        }
      }
      err = vl_sift_process_next_octave(f);
    }
    tcpu_full.push_back(Now() - t0);
    vl_sift_delete(f);
  }

  // ---- GPU: same pyramid (Gaussian levels + DoG) with separable blurs.
  Ctx c;
  Init(c, false);
  Pipe blur = MakePipe(c, kBlurSpv, sizeof(kBlurSpv), 3, 20);
  Pipe dog = MakePipe(c, kDogSpv, sizeof(kDogSpv), 3, 20);
  // kernels: [0] initial blur, [1..] incremental level blurs
  std::vector<float> wts;
  std::vector<std::pair<uint32_t, int>> kern;  // offset, radius
  auto add_kernel = [&](double sigma) {
    int r;
    auto kk = Kernel(sigma, &r);
    kern.push_back({static_cast<uint32_t>(wts.size()), r});
    wts.insert(wts.end(), kk.begin(), kk.end());
  };
  const double sa = sigma0 * std::pow(k, smin), sb = sigman * std::pow(2.0, -omin);
  add_kernel(sa > sb ? std::sqrt(sa * sa - sb * sb) : 0.01);
  for (int s = smin + 1; s <= smax; ++s) add_kernel(dsigma0 * std::pow(k, s));
  Buf W = MakeBuf(c, wts.size() * 4);
  memcpy(W.p, wts.data(), wts.size() * 4);
  Buf src = MakeBuf(c, img.size() * 4);
  memcpy(src.p, img.data(), img.size() * 4);
  const int nl = smax - smin + 1;  // 6 Gaussian levels
  int w = omin < 0 ? w0 * 2 : w0, h = omin < 0 ? h0 * 2 : h0;
  std::vector<Buf> bufs;  // per octave: tmp, nl gaussians, nl-1 DoGs
  size_t bytes = 0;
  {
    int ww = w, hh = h;
    for (int o = 0; o < O; ++o) {
      for (int i = 0; i < 1 + nl + nl - 1; ++i) {
        bufs.push_back(MakeBuf(c, static_cast<size_t>(ww) * hh * 4));
        bytes += static_cast<size_t>(ww) * hh * 4;
      }
      ww /= 2; hh /= 2;
    }
  }
  std::vector<double> tg, tw;
  for (int r = 0; r < reps + 1; ++r) {
    Cmd cmd = Begin(c);
    int ww = w, hh = h;
    const Buf* base = &src;
    for (int o = 0; o < O; ++o) {
      Buf* tmp = &bufs[o * (2 * nl)];
      Buf* g = tmp + 1;
      Buf* d = g + nl;
      const uint32_t gx = (ww + 63) / 64, gy = (hh + 3) / 4;
      if (o == 0) {
        if (omin < 0) {  // 2x bilinear upsample into g[0], then blur in place via tmp
          uint32_t pu[5] = {(uint32_t)ww, (uint32_t)hh, 2u, (uint32_t)w0, (uint32_t)h0};
          Dispatch(cmd, dog, Set(c, dog, {&src, &src, &g[0]}), pu, 20, gx, gy);
          base = &g[0];
        }
        uint32_t ph[5] = {(uint32_t)ww, (uint32_t)hh, 0u, 0u, kern[0].first};
        memcpy(&ph[3], &kern[0].second, 4);
        Dispatch(cmd, blur, Set(c, blur, {base, tmp, &W}), ph, 20, gx, gy);
        uint32_t pv[5] = {(uint32_t)ww, (uint32_t)hh, 1u, 0u, kern[0].first};
        memcpy(&pv[3], &kern[0].second, 4);
        Dispatch(cmd, blur, Set(c, blur, {tmp, &g[0], &W}), pv, 20, gx, gy);
      } else {  // downsample level S of previous octave
        Buf* prev = &bufs[(o - 1) * (2 * nl)] + 1;
        uint32_t pd[5] = {(uint32_t)ww, (uint32_t)hh, 1u, (uint32_t)(ww * 2), 0u};
        Dispatch(cmd, dog, Set(c, dog, {&prev[S - smin], &prev[S - smin], &g[0]}), pd, 20, gx, gy);
      }
      for (int l = 1; l < nl; ++l) {
        const auto kk = kern[l];
        uint32_t ph[5] = {(uint32_t)ww, (uint32_t)hh, 0u, 0u, kk.first};
        memcpy(&ph[3], &kk.second, 4);
        Dispatch(cmd, blur, Set(c, blur, {&g[l - 1], tmp, &W}), ph, 20, gx, gy);
        uint32_t pv[5] = {(uint32_t)ww, (uint32_t)hh, 1u, 0u, kk.first};
        memcpy(&pv[3], &kk.second, 4);
        Dispatch(cmd, blur, Set(c, blur, {tmp, &g[l], &W}), pv, 20, gx, gy);
        uint32_t pdg[5] = {(uint32_t)ww, (uint32_t)hh, 0u, 0u, 0u};
        Dispatch(cmd, dog, Set(c, dog, {&g[l], &g[l - 1], &d[l - 1]}), pdg, 20, gx, gy);
      }
      ww /= 2; hh /= 2;
    }
    auto t = Run(c, cmd);
    VKC(vkResetDescriptorPool(c.dev, c.dpool, 0));
    if (r > 0) { tg.push_back(t.first); tw.push_back(t.second); }
  }
  printf("{\"image\": \"%dx%d\", \"first_octave\": %d, \"octaves\": %d, \"levels\": %d,\n"
         " \"cpu_vlfeat_scalespace_1thread_s\": %.4f, \"cpu_vlfeat_full_sift_1thread_s\": %.4f, \"cpu_keypoints\": %d,\n"
         " \"gpu_scalespace_s\": %.4f, \"gpu_scalespace_wall_s\": %.4f, \"gpu_buffers_mb\": %.0f}\n",
         w0, h0, omin, O, nl, Median(tcpu), Median(tcpu_full), nkp, Median(tg), Median(tw),
         bytes / 1048576.0);
  return 0;
}

// COLMAP's CPU SIFT (SiftCPUFeatureExtractor) step by step, with COLMAP's default
// options, to see where the time goes. T threads each process the image `reps` times.
static int CmdSiftProf(const char* path, int omin, int threads, int reps, bool gpu) {
  int w, h;
  auto img = ReadPgm(path, &w, &h);
  struct Acc { double space = 0, detect = 0, grad = 0, ori = 0, desc = 0, total = 0; long kp = 0, feat = 0; };
  std::vector<Acc> acc(threads);
  auto work = [&](int t) {
    Acc& a = acc[t];
    std::unique_ptr<sfm::VkSiftScaleSpace> g;
    if (gpu) {
      std::string why;
      g = sfm::VkSiftScaleSpace::Create(&why);
      if (!g) { fprintf(stderr, "no GPU: %s\n", why.c_str()); exit(1); }
    }
    for (int r = 0; r < reps; ++r) {
      const double t_all = Now();
      VlSiftFilt* f = vl_sift_new(w, h, 4, 3, omin);
      vl_sift_set_peak_thresh(f, 0.02 / 3);
      vl_sift_set_edge_thresh(f, 10.0);
      std::vector<float> desc(128);
      bool first = true;
      while (true) {
        double t0 = Now();
        const int err = g ? (first ? g->ProcessFirstOctave(f, img.data()) : g->ProcessNextOctave(f))
                          : (first ? vl_sift_process_first_octave(f, img.data()) : vl_sift_process_next_octave(f));
        a.space += Now() - t0;
        first = false;
        if (err) break;
        t0 = Now();
        vl_sift_detect(f);
        a.detect += Now() - t0;
        const VlSiftKeypoint* kp = vl_sift_get_keypoints(f);
        const int n = vl_sift_get_nkeypoints(f);
        a.kp += n;
        for (int i = 0; i < n; ++i) {
          double ang[4];
          t0 = Now();
          const int na = vl_sift_calc_keypoint_orientations(f, ang, kp + i);
          (i == 0 ? a.grad : a.ori) += Now() - t0;  // first call per octave builds the gradient
          t0 = Now();
          for (int o = 0; o < std::min(na, 2); ++o) {
            vl_sift_calc_keypoint_descriptor(f, desc.data(), kp + i, ang[o]);
            ++a.feat;
          }
          a.desc += Now() - t0;
        }
      }
      if (g) g->Detach(f);
      vl_sift_delete(f);
      a.total += Now() - t_all;
    }
  };
  const double t0 = Now();
  std::vector<std::thread> th;
  for (int t = 0; t < threads; ++t) th.emplace_back(work, t);
  for (auto& x : th) x.join();
  const double wall = Now() - t0;
  Acc s;
  for (auto& a : acc) { s.space += a.space; s.detect += a.detect; s.grad += a.grad; s.ori += a.ori; s.desc += a.desc; s.total += a.total; s.kp += a.kp; s.feat += a.feat; }
  const double n = double(threads) * reps;
  printf("{\"gpu\": %d, \"image\": \"%dx%d\", \"first_octave\": %d, \"threads\": %d, \"images\": %.0f,\n"
         " \"per_image_s\": {\"scale_space\": %.3f, \"detect\": %.3f, \"gradient\": %.3f, \"orientation\": %.3f, \"descriptor\": %.3f, \"total\": %.3f},\n"
         " \"keypoints\": %.0f, \"features\": %.0f, \"wall_s\": %.2f, \"images_per_s\": %.2f}\n",
         (int)gpu, w, h, omin, threads, n, s.space / n, s.detect / n, s.grad / n, s.ori / n, s.desc / n, s.total / n,
         s.kp / n, s.feat / n, wall, n / wall);
  return 0;
}

// GPU scale space (libcolmap_android's vk_sift.cc) against VLFeat on the CPU, octave by
// octave: Gaussian levels, gradients, keypoints, orientations, descriptors.
static int CmdSiftCmp(const char* path, int omin) {
  int w, h;
  auto img = ReadPgm(path, &w, &h);
  std::string why;
  auto g = sfm::VkSiftScaleSpace::Create(&why);
  if (!g) { fprintf(stderr, "no GPU: %s\n", why.c_str()); return 1; }
  printf("{\"device\": \"%s\", \"image\": \"%dx%d\", \"first_octave\": %d, \"octaves\": [\n",
         sfm::VkSiftScaleSpace::DeviceName().c_str(), w, h, omin);
  VlSiftFilt* a = vl_sift_new(w, h, 4, 3, omin);
  VlSiftFilt* b = vl_sift_new(w, h, 4, 3, omin);
  for (VlSiftFilt* f : {a, b}) { vl_sift_set_peak_thresh(f, 0.02 / 3); vl_sift_set_edge_thresh(f, 10.0); }
  long tot_kp_a = 0, tot_kp_b = 0, tot_same_kp = 0, tot_feat = 0, tot_desc_same = 0, tot_desc_l1 = 0;
  for (int oct = 0;; ++oct) {
    const int ra = oct == 0 ? vl_sift_process_first_octave(a, img.data()) : vl_sift_process_next_octave(a);
    const int rb = oct == 0 ? g->ProcessFirstOctave(b, img.data()) : g->ProcessNextOctave(b);
    if (ra != rb) { printf("return codes differ %d %d\n", ra, rb); return 1; }
    if (ra) break;
    const size_t nel = (size_t)a->octave_width * a->octave_height;
    const size_t nlev = a->s_max - a->s_min + 1;
    size_t lev_same = 0; double lev_max = 0;
    for (size_t i = 0; i < nel * nlev; ++i) {
      const float d = std::fabs(a->octave[i] - b->octave[i]);
      lev_same += d == 0; lev_max = std::max<double>(lev_max, d);
    }
    vl_sift_detect(a);
    vl_sift_detect(b);
    const int na = vl_sift_get_nkeypoints(a), nb = vl_sift_get_nkeypoints(b);
    const VlSiftKeypoint *ka = vl_sift_get_keypoints(a), *kb = vl_sift_get_keypoints(b);
    // keypoints are found in raster order per level: pair them by (o, ix, iy, is)
    int same = 0, feat = 0, desc_same = 0; long desc_l1 = 0; int ori_diff = 0;
    int j = 0;
    std::vector<float> da(128), db(128);
    for (int i = 0; i < na; ++i) {
      while (j < nb && (kb[j].is < ka[i].is || (kb[j].is == ka[i].is && (kb[j].iy < ka[i].iy ||
             (kb[j].iy == ka[i].iy && kb[j].ix < ka[i].ix))))) ++j;
      if (j >= nb || kb[j].is != ka[i].is || kb[j].iy != ka[i].iy || kb[j].ix != ka[i].ix) continue;
      const bool exact = ka[i].x == kb[j].x && ka[i].y == kb[j].y && ka[i].sigma == kb[j].sigma;
      same += exact;
      double aa[4], ab[4];
      const int oa = vl_sift_calc_keypoint_orientations(a, aa, ka + i);
      const int ob = vl_sift_calc_keypoint_orientations(b, ab, kb + j);
      if (oa != ob) { ++ori_diff; continue; }
      for (int o = 0; o < std::min(oa, 2); ++o) {
        if (aa[o] != ab[o]) ++ori_diff;
        vl_sift_calc_keypoint_descriptor(a, da.data(), ka + i, aa[o]);
        vl_sift_calc_keypoint_descriptor(b, db.data(), kb + j, ab[o]);
        int l1 = 0;  // after COLMAP's uint8 quantisation (512 * v, L2 normalised by VLFeat)
        for (int k = 0; k < 128; ++k)
          l1 += std::abs(std::min(255, (int)(512.f * da[k])) - std::min(255, (int)(512.f * db[k])));
        desc_same += l1 == 0; desc_l1 += l1; ++feat;
      }
    }
    // gradients: VLFeat (a) computed them in the orientation calls above
    const size_t ng = 2 * nel * (a->s_max - a->s_min - 2);
    size_t g_same = 0; double mag_max = 0, ang_max = 0;
    if (na > 0)
      for (size_t i = 0; i < ng; ++i) {
        const float d = std::fabs(a->grad[i] - b->grad[i]);
        g_same += d == 0;
        if (i & 1) ang_max = std::max<double>(ang_max, std::min<double>(d, 2 * M_PI - d));
        else mag_max = std::max<double>(mag_max, d);
      }
    printf("  {\"octave\": %d, \"size\": \"%dx%d\", \"levels_identical\": %.6f, \"levels_max_diff\": %.3g,"
           " \"grad_identical\": %.6f, \"mag_max_diff\": %.3g, \"angle_max_diff\": %.3g,\n"
           "   \"keypoints_cpu\": %d, \"keypoints_gpu\": %d, \"keypoints_identical\": %d,"
           " \"orientation_diffs\": %d, \"features\": %d, \"descriptors_identical\": %d, \"descriptor_mean_l1\": %.3f},\n",
           a->o_cur, a->octave_width, a->octave_height, (double)lev_same / (nel * nlev), lev_max,
           na > 0 ? (double)g_same / ng : -1.0, mag_max, ang_max, na, nb, same, ori_diff, feat, desc_same,
           feat ? (double)desc_l1 / feat : 0.0);
    tot_kp_a += na; tot_kp_b += nb; tot_same_kp += same; tot_feat += feat; tot_desc_same += desc_same; tot_desc_l1 += desc_l1;
  }
  const auto st = g->GetStats();
  printf("  {\"total_keypoints_cpu\": %ld, \"total_keypoints_gpu\": %ld, \"identical\": %ld, \"features\": %ld,"
         " \"descriptors_identical\": %ld, \"descriptor_mean_l1\": %.3f, \"gpu_octaves\": %ld, \"cpu_octaves\": %ld, \"errors\": %ld}]}\n",
         tot_kp_a, tot_kp_b, tot_same_kp, tot_feat, tot_desc_same, tot_feat ? (double)tot_desc_l1 / tot_feat : 0.0,
         st.octaves_gpu, st.octaves_cpu, st.errors);
  g->Detach(b);
  vl_sift_delete(a);
  vl_sift_delete(b);
  return 0;
}

// Which arithmetic does VLFeat's compiled blur use? Recompute level 0 from
// level -1 (both VLFeat's) on the CPU with several variants.
static int CmdBlurTest(const char* path) {
  int w, h;
  auto img = ReadPgm(path, &w, &h);
  VlSiftFilt* f = vl_sift_new(w, h, 1, 3, 0);
  vl_sift_process_first_octave(f, img.data());
  const float* p0 = vl_sift_get_octave(f, -1);
  const float* p1 = vl_sift_get_octave(f, 0);
  const double sigma = f->dsigma0 * pow(f->sigmak, 0);
  const vl_size W = VL_MAX(ceil(4.0 * sigma), 1);
  std::vector<float> g(2 * W + 1);
  float acc = 0;
  for (vl_uindex j = 0; j < 2 * W + 1; ++j) {
    float d = ((float)((signed)j - (signed)W)) / ((float)sigma);
    g[j] = (float)exp(-0.5 * (d * d));
    acc += g[j];
  }
  for (auto& v : g) v /= acc;
  const int r = (int)W;
  for (int variant = 0; variant < 3; ++variant) {
    std::vector<float> t(w * h), o(w * h);
    auto mac = [&](float a, float b, float c) -> float {
      if (variant == 0) return std::fma(a, b, c);
      if (variant == 1) { volatile float p = a * b; return c + p; }
      return (float)((double)c + (double)a * (double)b);
    };
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        float a = 0;
        for (int j = 0; j <= 2 * r; ++j) a = mac(p0[std::clamp(y - r + j, 0, h - 1) * w + x], g[2 * r - j], a);
        t[y * w + x] = a;
      }
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        float a = 0;
        for (int j = 0; j <= 2 * r; ++j) a = mac(t[y * w + std::clamp(x - r + j, 0, w - 1)], g[2 * r - j], a);
        o[y * w + x] = a;
      }
    size_t same = 0;
    for (int i = 0; i < w * h; ++i) same += o[i] == p1[i];
    printf("{\"variant\": \"%s\", \"identical\": %.6f}\n", variant == 0 ? "fma" : variant == 1 ? "mul+add" : "double", (double)same / (w * h));
  }
  vl_sift_delete(f);
  return 0;
}

int main(int argc, char** argv) {
  const std::string cmd = argc > 1 ? argv[1] : "info";
  if (cmd == "info") {
    Ctx c;
    Init(c, true);
    return 0;
  }
  if (cmd == "match" && argc > 2)
    return CmdMatch(argv[2], argc > 3 ? atoi(argv[3]) : 8, argc > 4 ? atoi(argv[4]) : 5);
  if (cmd == "pyramid" && argc > 3)
    return CmdPyramid(argv[2], atoi(argv[3]), argc > 4 ? atoi(argv[4]) : 3);
  if (cmd == "siftprof" && argc > 3)
    return CmdSiftProf(argv[2], atoi(argv[3]), argc > 4 ? atoi(argv[4]) : 1, argc > 5 ? atoi(argv[5]) : 3,
                       argc > 6 && atoi(argv[6]) != 0);
  if (cmd == "blurtest" && argc > 2) return CmdBlurTest(argv[2]);
  if (cmd == "siftcmp" && argc > 3)
    return CmdSiftCmp(argv[2], atoi(argv[3]));
  fprintf(stderr, "usage: vk_bench info | match <desc.bin> [threads] [reps] | pyramid <img.pgm> <first_octave> [reps]\n");
  return 2;
}
