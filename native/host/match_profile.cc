// Where the time of matching goes: match_profile <database.db of a job> [threads] [features per image]
// Reads the features and pairs of a finished job (options work_dir) and repeats the steps in memory,
// COLMAP's and ours. Seconds are summed over the threads. Changes nothing in the database.
#include "../src/sift_match.h"

#include "colmap/estimators/solvers/essential_matrix.h"
#include "colmap/estimators/solvers/fundamental_matrix.h"
#include "colmap/estimators/two_view_geometry.h"
#include "colmap/feature/index.h"
#include "colmap/feature/matcher.h"
#include "colmap/feature/sift.h"
#include "colmap/feature/utils.h"
#include "colmap/optim/loransac.h"
#include "colmap/optim/support_measurement.h"
#include "colmap/scene/database.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <set>
#include <thread>

using namespace colmap;
static double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
struct Step { std::atomic<double> s{0}; };
static void Add(std::atomic<double>& a, double v) { double o = a; while (!a.compare_exchange_weak(o, o + v)) {} }

int main(int argc, char** argv) {
  const auto db = Database::Open(argv[1]);
  const int threads = argc > 2 ? atoi(argv[2]) : 8;
  const size_t most = argc > 3 ? atoi(argv[3]) : 1000000;
  struct Im { image_t id; Camera cam; std::vector<Eigen::Vector2d> xy; std::shared_ptr<FeatureDescriptors> d; std::shared_ptr<FeatureKeypoints> k;
              std::shared_ptr<FeatureDescriptorIndex> index; sfm::SiftMatchData m[3]; };
  std::vector<Im> im;
  double t = Now();
  for (const Image& i : db->ReadAllImages()) {
    Im x; x.id = i.ImageId(); x.cam = db->ReadCamera(i.CameraId());
    x.k = std::make_shared<FeatureKeypoints>(db->ReadKeypoints(x.id));
    x.d = std::make_shared<FeatureDescriptors>(db->ReadDescriptors(x.id));
    if (x.k->size() > most) ExtractTopScaleFeatures(x.k.get(), x.d.get(), most);
    x.xy = FeatureKeypointsToPointsVector(*x.k); im.push_back(std::move(x));
  }
  const double t_read = Now() - t;
  const auto each = [&](size_t n, const std::function<void(size_t)>& f) {
    std::atomic<size_t> next{0}; std::vector<std::thread> pool; const double t0 = Now();
    for (int i = 0; i < threads; ++i) pool.emplace_back([&] { for (size_t k; (k = next++) < n;) f(k); });
    for (auto& p : pool) p.join();
    return Now() - t0;
  };
  const double w_index = each(im.size(), [&](size_t i) { im[i].index = FeatureDescriptorIndex::Create(FeatureDescriptorIndex::Type::FAISS, 1); im[i].index->Build(im[i].d->ToFloat()); });
  const double w_pack = each(im.size(), [&](size_t i) { for (int l = 0; l < 3; ++l) im[i].m[l] = sfm::SiftMatchData(im[i].d->data.data(), im[i].d->data.rows(), sfm::SiftMatchLevel(l)); });
  std::map<image_t, size_t> at; for (size_t i = 0; i < im.size(); ++i) at[im[i].id] = i;
  std::vector<std::pair<size_t, size_t>> pairs;
  for (size_t i = 0; i < im.size(); ++i) for (size_t j = i + 1; j < im.size(); ++j) pairs.push_back({i, j});
  std::vector<FeatureMatches> old(pairs.size()), now(pairs.size());
  // COLMAP's index matcher, through its public interface
  FeatureMatchingOptions mo(FeatureMatcherType::SIFT_BRUTEFORCE); mo.use_gpu = false; mo.num_threads = 1;
  ThreadSafeLRUCache<image_t, FeatureDescriptorIndex> cache(im.size() + 1, [&](const image_t id) { return im[at[id]].index; });
  mo.sift->cpu_descriptor_index_cache = &cache;
  const double w_old = each(pairs.size(), [&](size_t p) {
    thread_local std::unique_ptr<FeatureMatcher> m = FeatureMatcher::Create(mo);
    const Im& a = im[pairs[p].first]; const Im& b = im[pairs[p].second];
    m->Match({a.id, &a.cam, a.k, a.d, nullptr}, {b.id, &b.cam, b.k, b.d, nullptr}, &old[p]); });
  double w_new[3]; size_t n_level[3] = {0, 0, 0};
  for (int l = 0; l < 3; ++l) {
    w_new[l] = each(pairs.size(), [&](size_t p) {
      std::vector<std::pair<uint32_t, uint32_t>> m; sfm::MatchSift(im[pairs[p].first].m[l], im[pairs[p].second].m[l], 0.8f, 0.7f, &m);
      FeatureMatches f; for (auto [i, j] : m) f.push_back({i, j});
      if (l && !(f == now[p])) std::printf("levels differ, pair %zu\n", p);
      now[p] = std::move(f); });
    for (const auto& m : now) n_level[l] += m.size();
  }
  // Verification of both, COLMAP's, then its parts
  TwoViewGeometryOptions go; go.ransac_options.random_seed = 1;
  struct R { std::atomic<double> all{0}, e{0}, f{0}, few{0}; double wall; std::atomic<int> good{0}, good_e{0}, tried{0}; std::atomic<long> inl{0}, inl_e{0}; } r[2];
  std::vector<int> cfg[2] = {std::vector<int>(pairs.size()), std::vector<int>(pairs.size())};
  for (int w = 0; w < 2; ++w) r[w].wall = each(pairs.size(), [&](size_t p) {
    const auto& m = w ? now[p] : old[p]; if (m.size() < 15) return; ++r[w].tried;
    const Im& a = im[pairs[p].first]; const Im& b = im[pairs[p].second];
    double t0 = Now(); const auto g = EstimateTwoViewGeometry(a.cam, a.xy, b.cam, b.xy, m, go); double dt = Now() - t0; Add(r[w].all, dt);
    if (g.config != TwoViewGeometry::DEGENERATE && g.inlier_matches.size() >= 15) { ++r[w].good; r[w].inl += g.inlier_matches.size(); cfg[w][p] = g.inlier_matches.size(); } else Add(r[w].few, dt);
  });
  double w_e = each(pairs.size(), [&](size_t p) {
    const auto& m = now[p]; if (m.size() < 15) return;
    const Im& a = im[pairs[p].first]; const Im& b = im[pairs[p].second];
    std::vector<CamRayWithJac> x, y; std::vector<Eigen::Vector2d> u, v;
    for (auto& k : m) { u.push_back(a.xy[k.point2D_idx1]); v.push_back(b.xy[k.point2D_idx2]);
      x.push_back(a.cam.CamRayFromImgWithJac(u.back()).value_or(CamRayWithJac::Zero())); y.push_back(b.cam.CamRayFromImgWithJac(v.back()).value_or(CamRayWithJac::Zero())); }
    double t0 = Now();
    LORANSAC<EssentialMatrixTangentSampsonEstimator, EssentialMatrixTangentSampsonEstimator, MEstimatorSupportMeasurer> er(go.ransac_options);
    const auto e = er.Estimate(x, y); double t1 = Now(); Add(r[1].e, t1 - t0);
    LORANSAC<FundamentalMatrixSevenPointEstimator, FundamentalMatrixSampsonEstimator, MEstimatorSupportMeasurer> fr(go.ransac_options);
    fr.Estimate(u, v); Add(r[1].f, Now() - t1);
    if (e.success && e.support.num_inliers >= 15) { ++r[1].good_e; r[1].inl_e += e.support.num_inliers; }
  });
  size_t n_old = 0, n_now = 0, both = 0, feats = 0, fmax = 0;
  for (size_t p = 0; p < pairs.size(); ++p) {
    n_old += old[p].size(); n_now += now[p].size();
    std::set<std::pair<int, int>> s; for (auto& m : old[p]) s.insert({m.point2D_idx1, m.point2D_idx2}); for (auto& m : now[p]) both += s.count({m.point2D_idx1, m.point2D_idx2});
  }
  for (auto& i : im) { feats += i.xy.size(); fmax = std::max(fmax, i.xy.size()); }
  std::printf("features %zu mean %zu max | %zu pairs | read %.2f s, index %.2f s, pack x3 %.3f s (wall)\n", feats / im.size(), fmax, pairs.size(), t_read, w_index, w_pack);
  std::printf("  matching, wall s: COLMAP %.2f | exact neon %.2f, dotprod %.2f, i8mm %.2f | matches %zu, exact %zu, common %zu\n", w_old, w_new[0], w_new[1], w_new[2], n_old, n_now, both);
  std::printf("  verification of COLMAP's matches: wall %.2f s, thread s %.1f (rejected pairs %.1f), tried %d, good %d, inliers %ld\n", r[0].wall, r[0].all.load(), r[0].few.load(), r[0].tried.load(), r[0].good.load(), r[0].inl.load());
  std::printf("  verification of exact matches:    wall %.2f s, thread s %.1f (rejected pairs %.1f), tried %d, good %d, inliers %ld\n", r[1].wall, r[1].all.load(), r[1].few.load(), r[1].tried.load(), r[1].good.load(), r[1].inl.load());
  std::printf("    of it E %.1f, F %.1f, H and rest %.1f; E alone: good %d, inliers %ld\n", r[1].e.load(), r[1].f.load(), r[1].all - r[1].e - r[1].f, r[1].good_e.load(), r[1].inl_e.load());
  (void)w_e;
}
