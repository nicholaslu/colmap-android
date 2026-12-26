// Matching and geometric verification for mapper=given_poses: known intrinsics, many pairs of a few
// images. The other mappers use COLMAP's own matching.
#pragma once

#include "colmap/scene/database.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace sfm {

struct PairMatcherOptions {
  int max_features = 6000;  // per image, the largest ones
  int threads = 1;
  int seed = 1;
};

struct PairMatcherStats {
  size_t pairs = 0, verified = 0;
  double features_mean = 0;          // used per image
  double match_s = 0, verify_s = 0;  // sums over the threads
  std::string instructions;
};

// Matches the pairs (image names) and writes the matches and verified matches to the database. For
// the same features and image numbers the result does not depend on the number of threads (COLMAP numbers
// the images as their features are ready, which does). Returns early if stop() is true.
PairMatcherStats MatchPairs(colmap::Database* db, const std::vector<std::pair<std::string, std::string>>& pairs,
                            const PairMatcherOptions& options, const std::function<bool()>& stop,
                            const std::function<void(size_t done)>& progress);

}  // namespace sfm
