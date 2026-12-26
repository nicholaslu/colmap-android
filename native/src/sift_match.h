// Exact matching of SIFT descriptors: every descriptor of one image against every one of the other.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace sfm {

// Instructions used, chosen once at run time. All give the same matches.
enum class SiftMatchLevel { kNeon, kDotProd, kI8mm };
SiftMatchLevel BestSiftMatchLevel();
const char* SiftMatchLevelName(SiftMatchLevel level);

// The descriptors of one image (rows of 128 bytes), rearranged for one level.
class SiftMatchData {
 public:
  SiftMatchData() = default;
  SiftMatchData(const uint8_t* rows, size_t n, SiftMatchLevel level);
  size_t size() const { return n_; }

 private:
  friend void MatchSift(const SiftMatchData&, const SiftMatchData&, float, float,
                        std::vector<std::pair<uint32_t, uint32_t>>*);
  size_t n_ = 0;
  SiftMatchLevel level_ = SiftMatchLevel::kNeon;
  std::vector<uint8_t> panels_;  // groups of 8 rows, zeros after the last row
  std::vector<int32_t> norms_;   // squared length of every row
};

// Pairs that are each other's nearest neighbour, at most max_distance apart (descriptors have length
// 512, max_distance is for length 1) and nearer than max_ratio times the second nearest, both ways;
// sorted by the first index. The rules are those of COLMAP's matcher. Both images need the same level.
void MatchSift(const SiftMatchData& a, const SiftMatchData& b, float max_ratio, float max_distance,
               std::vector<std::pair<uint32_t, uint32_t>>* matches);

}  // namespace sfm
