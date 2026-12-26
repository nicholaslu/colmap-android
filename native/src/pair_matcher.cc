#include "pair_matcher.h"

#include "sift_match.h"

#include "colmap/estimators/two_view_geometry.h"
#include "colmap/feature/sift.h"
#include "colmap/feature/utils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <map>
#include <mutex>
#include <numeric>
#include <thread>

namespace sfm {
namespace {

using Clock = std::chrono::steady_clock;
double Seconds(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

struct ImageData {
  colmap::image_t id = 0;
  colmap::Camera camera;
  std::vector<uint32_t> index;          // of the features used, in the database's order
  std::vector<Eigen::Vector2d> points;  // of all features
  SiftMatchData descriptors;
};

ImageData Load(const colmap::Database& db, const colmap::Image& image, int max_features) {
  ImageData out;
  out.id = image.ImageId();
  out.camera = db.ReadCamera(image.CameraId());
  const colmap::FeatureKeypoints keypoints = db.ReadKeypoints(out.id);
  out.points = colmap::FeatureKeypointsToPointsVector(keypoints);
  const colmap::FeatureDescriptors descriptors = db.ReadDescriptors(out.id);
  out.index.resize(keypoints.size());
  std::iota(out.index.begin(), out.index.end(), 0);
  if (out.index.size() > static_cast<size_t>(max_features)) {
    std::vector<float> scale;
    for (const auto& k : keypoints) scale.push_back(k.ComputeScale());
    std::nth_element(out.index.begin(), out.index.begin() + max_features, out.index.end(),
                     [&](uint32_t a, uint32_t b) { return scale[a] != scale[b] ? scale[a] > scale[b] : a < b; });
    out.index.resize(max_features);
    std::sort(out.index.begin(), out.index.end());
  }
  colmap::FeatureDescriptorsData rows(out.index.size(), descriptors.data.cols());
  for (size_t i = 0; i < out.index.size(); ++i) rows.row(i) = descriptors.data.row(out.index[i]);
  out.descriptors = SiftMatchData(rows.data(), out.index.size(), BestSiftMatchLevel());
  return out;
}

struct PairResult {
  colmap::FeatureMatches matches;
  colmap::TwoViewGeometry geometry;
  bool done = false;
};

}  // namespace

PairMatcherStats MatchPairs(colmap::Database* db, const std::vector<std::pair<std::string, std::string>>& names,
                            const PairMatcherOptions& options, const std::function<bool()>& stop,
                            const std::function<void(size_t)>& progress) {
  PairMatcherStats stats;
  stats.instructions = SiftMatchLevelName(BestSiftMatchLevel());
  std::map<std::string, size_t> at;
  std::vector<ImageData> images;
  for (const colmap::Image& image : db->ReadAllImages()) {
    if (stop()) return stats;
    at[image.Name()] = images.size();
    images.push_back(Load(*db, image, options.max_features));
    stats.features_mean += images.back().index.size();
  }
  stats.features_mean /= std::max<size_t>(images.size(), 1);

  std::vector<std::pair<size_t, size_t>> pairs;  // without images that could not be read
  for (const auto& [a, b] : names)
    if (at.count(a) && at.count(b)) pairs.push_back({at[a], at[b]});
  stats.pairs = pairs.size();

  const colmap::SiftMatchingOptions sift;
  colmap::TwoViewGeometryOptions geometry;
  geometry.ransac_options.random_seed = options.seed;
  // COLMAP's 10000 rounds go mostly to pairs that show different places. In tests 5000 lost no accuracy,
  // 3000 left an image 12 cm off once in five runs of a flight with little overlap.
  geometry.ransac_options.max_num_trials = 5000;
  const size_t min_inliers = geometry.min_num_inliers;

  std::vector<PairResult> results(pairs.size());
  std::mutex mu;
  std::condition_variable ready;
  std::atomic<size_t> next{0};
  std::exception_ptr error;
  const auto work = [&] {
    std::vector<std::pair<uint32_t, uint32_t>> found;
    double match_s = 0, verify_s = 0;
    try {
      for (size_t p; (p = next++) < pairs.size() && !stop();) {
        const ImageData& a = images[pairs[p].first];
        const ImageData& b = images[pairs[p].second];
        PairResult r;
        auto t = Clock::now();
        MatchSift(a.descriptors, b.descriptors, sift.max_ratio, sift.max_distance, &found);
        match_s += Seconds(t);
        t = Clock::now();
        r.geometry.config = colmap::TwoViewGeometry::DEGENERATE;
        if (found.size() >= min_inliers) {
          for (const auto& [i, j] : found) r.matches.push_back({a.index[i], b.index[j]});
          r.geometry = colmap::EstimateTwoViewGeometry(a.camera, a.points, b.camera, b.points, r.matches, geometry);
          if (r.geometry.config == colmap::TwoViewGeometry::DEGENERATE || r.geometry.inlier_matches.size() < min_inliers) {
            r.geometry = colmap::TwoViewGeometry();
            r.geometry.config = colmap::TwoViewGeometry::DEGENERATE;
          }
        }
        verify_s += Seconds(t);
        r.done = true;
        std::lock_guard<std::mutex> lock(mu);
        results[p] = std::move(r);
        ready.notify_one();
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(mu);
      if (!error) error = std::current_exception();
      next = pairs.size();
      ready.notify_one();
    }
    std::lock_guard<std::mutex> lock(mu);
    stats.match_s += match_s;
    stats.verify_s += verify_s;
  };
  std::vector<std::thread> pool;
  for (int i = 0; i < options.threads; ++i) pool.emplace_back(work);

  // This thread writes, in the order of the pairs, so the order of the database does not depend on the threads.
  try {
    const colmap::DatabaseTransaction transaction(db);
    for (size_t p = 0; p < pairs.size(); ++p) {
      PairResult r;
      {
        std::unique_lock<std::mutex> lock(mu);
        while (!results[p].done && !error && !stop()) ready.wait_for(lock, std::chrono::milliseconds(200));
        if (!results[p].done) break;
        r = std::move(results[p]);
      }
      const colmap::image_t id1 = images[pairs[p].first].id, id2 = images[pairs[p].second].id;
      db->WriteMatches(id1, id2, r.matches);
      db->WriteTwoViewGeometry(id1, id2, r.geometry);
      stats.verified += !r.geometry.inlier_matches.empty();
      progress(p + 1);
    }
  } catch (...) {
    std::lock_guard<std::mutex> lock(mu);
    if (!error) error = std::current_exception();
    next = pairs.size();
  }
  for (std::thread& t : pool) t.join();
  if (error) std::rethrow_exception(error);
  return stats;
}

}  // namespace sfm
