#include "sift_match.h"

#include <arm_neon.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#else
#include <sys/auxv.h>
#endif

namespace sfm {
namespace {

constexpr size_t kDim = 128, kRows = 8, kPanel = kDim * kRows;
constexpr size_t kBlock = 256;  // columns handled at a time: 32 KB of descriptors, for the first-level cache

// All dot products of 8 rows with `panels` groups of 8 rows; out: 8 rows of kBlock values.
using Kernel = void (*)(const uint8_t* a, const uint8_t* b, size_t panels, uint32_t* out);

// Armv8.0. Panel: the rows one after the other.
void KernelNeon(const uint8_t* a, const uint8_t* b, size_t panels, uint32_t* out) {
  for (size_t p = 0; p < panels; ++p, b += kPanel)
    for (size_t i = 0; i < kRows; ++i)
      for (size_t j = 0; j < kRows; ++j) {
        const uint8_t* x = a + i * kDim;
        const uint8_t* y = b + j * kDim;
        uint32x4_t s0 = vdupq_n_u32(0), s1 = s0;
        for (size_t k = 0; k < kDim; k += 16) {
          const uint8x16_t u = vld1q_u8(x + k), v = vld1q_u8(y + k);
          s0 = vpadalq_u16(s0, vmull_u8(vget_low_u8(u), vget_low_u8(v)));
          s1 = vpadalq_u16(s1, vmull_high_u8(u, v));
        }
        out[i * kBlock + p * kRows + j] = vaddvq_u32(vaddq_u32(s0, s1));
      }
}

// Panel: 4 bytes of each of the 8 rows, then the next 4 bytes of each.
__attribute__((target("dotprod"))) void KernelDotProd(const uint8_t* a, const uint8_t* b, size_t panels,
                                                      uint32_t* out) {
  for (size_t p = 0; p < panels; ++p, b += kPanel) {
    uint32x4_t s[8][2];
    for (auto& row : s) row[0] = row[1] = vdupq_n_u32(0);
    for (size_t k = 0; k < kPanel; k += 32) {
      const uint8x16_t a0 = vld1q_u8(a + k), a1 = vld1q_u8(a + k + 16);
      const uint8x16_t b0 = vld1q_u8(b + k), b1 = vld1q_u8(b + k + 16);
#define SFM_ROW(i, v, lane)                         \
  s[i][0] = vdotq_laneq_u32(s[i][0], b0, v, lane); \
  s[i][1] = vdotq_laneq_u32(s[i][1], b1, v, lane);
      SFM_ROW(0, a0, 0) SFM_ROW(1, a0, 1) SFM_ROW(2, a0, 2) SFM_ROW(3, a0, 3)
      SFM_ROW(4, a1, 0) SFM_ROW(5, a1, 1) SFM_ROW(6, a1, 2) SFM_ROW(7, a1, 3)
#undef SFM_ROW
    }
    for (size_t i = 0; i < kRows; ++i) {
      vst1q_u32(out + i * kBlock + p * kRows, s[i][0]);
      vst1q_u32(out + i * kBlock + p * kRows + 4, s[i][1]);
    }
  }
}

// Panel: 8 bytes of each of the 8 rows, then the next 8 bytes of each.
__attribute__((target("i8mm"))) void KernelI8mm(const uint8_t* a, const uint8_t* b, size_t panels,
                                                uint32_t* out) {
  for (size_t p = 0; p < panels; ++p, b += kPanel) {
    uint32x4_t s[4][4];  // 2 x 2 products of the row pairs
    for (auto& row : s) row[0] = row[1] = row[2] = row[3] = vdupq_n_u32(0);
    for (size_t k = 0; k < kPanel; k += 64) {
      const uint8x16_t b0 = vld1q_u8(b + k), b1 = vld1q_u8(b + k + 16);
      const uint8x16_t b2 = vld1q_u8(b + k + 32), b3 = vld1q_u8(b + k + 48);
#define SFM_ROWS(i)                                 \
  {                                                 \
    const uint8x16_t v = vld1q_u8(a + k + 16 * i); \
    s[i][0] = vmmlaq_u32(s[i][0], v, b0);           \
    s[i][1] = vmmlaq_u32(s[i][1], v, b1);           \
    s[i][2] = vmmlaq_u32(s[i][2], v, b2);           \
    s[i][3] = vmmlaq_u32(s[i][3], v, b3);           \
  }
      SFM_ROWS(0) SFM_ROWS(1) SFM_ROWS(2) SFM_ROWS(3)
#undef SFM_ROWS
    }
    for (size_t i = 0; i < 4; ++i)
      for (size_t j = 0; j < 4; j += 2) {
        const uint64x2_t x = vreinterpretq_u64_u32(s[i][j]), y = vreinterpretq_u64_u32(s[i][j + 1]);
        uint32_t* o = out + 2 * i * kBlock + p * kRows + 2 * j;
        vst1q_u32(o, vreinterpretq_u32_u64(vzip1q_u64(x, y)));
        vst1q_u32(o + kBlock, vreinterpretq_u32_u64(vzip2q_u64(x, y)));
      }
  }
}

// The two nearest descriptors of the other image found so far.
struct Nearest {
  explicit Nearest(size_t n, int32_t limit) : first(n, limit), second(n, limit), index(n, 0) {}
  void Add(size_t i, int32_t d, uint32_t other) {
    if (d < first[i]) {
      second[i] = first[i];
      first[i] = d;
      index[i] = other;
    } else if (d < second[i]) {
      second[i] = d;
    }
  }
  std::vector<int32_t> first, second;
  std::vector<uint32_t> index;
};

}  // namespace

SiftMatchLevel BestSiftMatchLevel() {
  static const SiftMatchLevel level = [] {
#if defined(__APPLE__)
    const auto has = [](const char* name) {
      int v = 0;
      size_t n = sizeof(v);
      return sysctlbyname(name, &v, &n, nullptr, 0) == 0 && v == 1;
    };
    const bool dot = has("hw.optional.arm.FEAT_DotProd"), i8mm = has("hw.optional.arm.FEAT_I8MM");
#else
    const bool dot = getauxval(AT_HWCAP) & (1ul << 20);    // HWCAP_ASIMDDP
    const bool i8mm = getauxval(AT_HWCAP2) & (1ul << 13);  // HWCAP2_I8MM
#endif
    return i8mm ? SiftMatchLevel::kI8mm : dot ? SiftMatchLevel::kDotProd : SiftMatchLevel::kNeon;
  }();
  return level;
}

const char* SiftMatchLevelName(SiftMatchLevel level) {
  return level == SiftMatchLevel::kI8mm ? "i8mm" : level == SiftMatchLevel::kDotProd ? "dotprod" : "neon";
}

SiftMatchData::SiftMatchData(const uint8_t* rows, size_t n, SiftMatchLevel level)
    : n_(n), level_(level), panels_((n + kRows - 1) / kRows * kPanel), norms_((n + kRows - 1) / kRows * kRows) {
  const size_t step = level == SiftMatchLevel::kI8mm ? 8 : level == SiftMatchLevel::kDotProd ? 4 : kDim;
  for (size_t i = 0; i < n; ++i) {
    const uint8_t* row = rows + i * kDim;
    uint8_t* panel = panels_.data() + i / kRows * kPanel;
    for (size_t k = 0; k < kDim; k += step) std::memcpy(panel + k * kRows + i % kRows * step, row + k, step);
    for (size_t k = 0; k < kDim; ++k) norms_[i] += int32_t(row[k]) * row[k];
  }
}

void MatchSift(const SiftMatchData& a, const SiftMatchData& b, float max_ratio, float max_distance,
               std::vector<std::pair<uint32_t, uint32_t>>* matches) {
  matches->clear();
  if (a.level_ != b.level_) throw std::invalid_argument("MatchSift: different levels");
  if (!a.n_ || !b.n_) return;
  const Kernel kernel = a.level_ == SiftMatchLevel::kI8mm      ? KernelI8mm
                        : a.level_ == SiftMatchLevel::kDotProd ? KernelDotProd
                                                               : KernelNeon;
  constexpr float kSquaredLength = 512 * 512;
  const float max_l2 = kSquaredLength * max_distance * max_distance;
  // A second neighbour farther than this cannot fail the ratio test, so it need not be known exactly.
  const int32_t limit = static_cast<int32_t>(
      std::min(max_l2 / std::max(max_ratio * max_ratio, 0.01f) * 1.001f + 16, 1e9f));
  Nearest of_a(a.norms_.size(), limit), of_b(b.norms_.size(), limit);
  alignas(64) uint32_t dots[kRows * kBlock];
  for (size_t j0 = 0; j0 < b.norms_.size(); j0 += kBlock) {
    const size_t cols = std::min(kBlock, b.norms_.size() - j0);
    const size_t used = std::min(cols, b.n_ - j0);
    for (size_t i0 = 0; i0 < a.n_; i0 += kRows) {
      kernel(a.panels_.data() + i0 * kDim, b.panels_.data() + j0 * kDim, cols / kRows, dots);
      for (size_t i = i0; i < std::min(i0 + kRows, a.n_); ++i) {
        const uint32_t* row = dots + (i - i0) * kBlock;
        const int32x4_t norm = vdupq_n_s32(a.norms_[i]);
        for (size_t j = 0; j < cols; j += 8) {
          // Squared distances of 8 pairs; almost always none of them is among anyone's two nearest.
          const int32_t* nb = b.norms_.data() + j0 + j;
          const int32_t* sb = of_b.second.data() + j0 + j;
          const int32x4_t sa = vdupq_n_s32(of_a.second[i]);
          const int32x4_t d0 = vsubq_s32(vaddq_s32(norm, vld1q_s32(nb)),
                                         vreinterpretq_s32_u32(vshlq_n_u32(vld1q_u32(row + j), 1)));
          const int32x4_t d1 = vsubq_s32(vaddq_s32(norm, vld1q_s32(nb + 4)),
                                         vreinterpretq_s32_u32(vshlq_n_u32(vld1q_u32(row + j + 4), 1)));
          const uint32x4_t near = vorrq_u32(vcltq_s32(d0, vmaxq_s32(sa, vld1q_s32(sb))),
                                            vcltq_s32(d1, vmaxq_s32(sa, vld1q_s32(sb + 4))));
          if (!vmaxvq_u32(near)) continue;
          int32_t d[8];
          vst1q_s32(d, d0);
          vst1q_s32(d + 4, d1);
          for (size_t k = 0; k < 8 && j + k < used; ++k) {
            of_a.Add(i, d[k], static_cast<uint32_t>(j0 + j + k));
            of_b.Add(j0 + j + k, d[k], static_cast<uint32_t>(i));
          }
        }
      }
    }
  }
  const auto good = [&](const Nearest& n, size_t i) {
    return n.first[i] < limit && float(n.first[i]) <= max_l2 &&
           std::sqrt(float(n.first[i])) < max_ratio * std::sqrt(float(n.second[i]));
  };
  for (size_t i = 0; i < a.n_; ++i) {
    if (!good(of_a, i)) continue;
    const uint32_t j = of_a.index[i];
    if (of_b.index[j] == i && good(of_b, j)) matches->push_back({static_cast<uint32_t>(i), j});
  }
}

}  // namespace sfm
