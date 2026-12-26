// SfM pipeline on top of COLMAP 4.2.1 (poses only) and the C interface of
// libcolmap_android.so. Nothing in here may let an exception escape an extern "C"
// function.

#include "pair_matcher.h"
#include "sfm_api.h"
#include "vk_sift.h"

#include "colmap/controllers/feature_extraction.h"
#include "colmap/controllers/feature_matching.h"
#include "colmap/controllers/global_pipeline.h"
#include "colmap/controllers/image_reader.h"
#include "colmap/controllers/incremental_pipeline.h"
#include "colmap/controllers/pairing.h"
#include "colmap/estimators/bundle_adjustment_ceres.h"
#include "colmap/estimators/two_view_geometry.h"
#include "colmap/feature/extractor.h"
#include "colmap/feature/matcher.h"
#include "colmap/feature/sift.h"
#include "colmap/geometry/essential_matrix.h"
#include "colmap/scene/database.h"
#include "colmap/scene/database_cache.h"
#include "colmap/scene/reconstruction.h"
#include "colmap/scene/reconstruction_manager.h"
#include "colmap/sfm/incremental_mapper.h"
#include "colmap/util/threading.h"

#include <ceres/iteration_callback.h>
#include <glog/logging.h>
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#ifndef SFM_VERSION
#define SFM_VERSION "unknown"  // set by the build from the VERSION file
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

// ---------------------------------------------------------------- utilities

struct Cancelled : std::runtime_error {
  Cancelled() : std::runtime_error("cancelled") {}
};

// Input that cannot be used (SFM_ERR_INPUT), as opposed to a bad option.
struct InputError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// COLMAP's SIFT scale-space hook backed by the Vulkan implementation.
class VkScaleSpaceHook : public colmap::SiftScaleSpaceHook {
 public:
  explicit VkScaleSpaceHook(std::unique_ptr<sfm::VkSiftScaleSpace> s) : s_(std::move(s)) {}
  int ProcessFirstOctave(struct _VlSiftFilt* f, const float* image) override {
    return s_->ProcessFirstOctave(f, image);
  }
  int ProcessNextOctave(struct _VlSiftFilt* f) override { return s_->ProcessNextOctave(f); }
  void Detach(struct _VlSiftFilt* f) override { s_->Detach(f); }

 private:
  std::unique_ptr<sfm::VkSiftScaleSpace> s_;
};

struct GpuInfo {
  std::string device, unavailable;
  sfm::VkSiftScaleSpace::Stats stats;
};

// Stops a Ceres solve after the current iteration once the job is cancelled.
struct StopCallback : ceres::IterationCallback {
  explicit StopCallback(std::function<bool()> s) : stop(std::move(s)) {}
  ceres::CallbackReturnType operator()(const ceres::IterationSummary&) override {
    return stop() ? ceres::SOLVER_TERMINATE_SUCCESSFULLY : ceres::SOLVER_CONTINUE;
  }
  std::function<bool()> stop;
};

#if defined(__linux__)
// A field of /proc/self/status in MB ("VmHWM:", "VmRSS:"), or -1.
double ProcStatusMb(const char* key) {
  std::ifstream f("/proc/self/status");
  std::string line;
  const size_t n = std::strlen(key);
  while (std::getline(f, line)) {
    if (line.compare(0, n, key) == 0) return std::stod(line.substr(n)) / 1024.0;
  }
  return -1;
}
#endif

// Peak resident memory of one job. An app may run several jobs in one process
// (Android keeps the service process cached), so the process's lifetime peak
// is not the job's. Linux: the kernel's peak (VmHWM) is reset at the start of
// the job by writing "5" to /proc/self/clear_refs (Linux 4.0+). If that is
// refused, a thread samples VmRSS every 100 ms instead, which can miss short
// spikes. Jobs running at the same time in one process share the counter.
class JobPeakRss {
 public:
  JobPeakRss() {
#if defined(__linux__)
    FILE* f = std::fopen("/proc/self/clear_refs", "w");
    bool written = false;
    if (f) {
      written = std::fputs("5", f) >= 0;
      written = (std::fclose(f) == 0) && written;
    }
    const double hwm = ProcStatusMb("VmHWM:"), rss = ProcStatusMb("VmRSS:");
    reset_ok_ = written && hwm >= 0 && rss >= 0 && hwm <= rss + 16.0;
    if (!reset_ok_) {
      sampled_mb_ = rss;
      sampler_ = std::thread([this] {
        std::unique_lock<std::mutex> lock(mu_);
        while (!cv_.wait_for(lock, std::chrono::milliseconds(100), [this] { return stop_; })) {
          lock.unlock();
          const double r = ProcStatusMb("VmRSS:");
          lock.lock();
          sampled_mb_ = std::max(sampled_mb_, r);
        }
      });
    }
#endif
  }
  ~JobPeakRss() {
    {
      std::lock_guard<std::mutex> lock(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    if (sampler_.joinable()) sampler_.join();
  }
  double Mb() {
#if defined(__linux__)
    if (reset_ok_) return ProcStatusMb("VmHWM:");
    const double r = ProcStatusMb("VmRSS:");
    std::lock_guard<std::mutex> lock(mu_);
    sampled_mb_ = std::max(sampled_mb_, r);
    return sampled_mb_;
#else
    rusage u{};
    getrusage(RUSAGE_SELF, &u);
    return u.ru_maxrss / 1048576.0;  // bytes on macOS; process lifetime
#endif
  }
  const char* Method() const {
#if defined(__linux__)
    return reset_ok_ ? "vmhwm_reset_per_job" : "vmrss_sampled_100ms";
#else
    return "process_lifetime";
#endif
  }

 private:
  bool reset_ok_ = false;
  double sampled_mb_ = -1;
  bool stop_ = false;
  std::mutex mu_;
  std::condition_variable cv_;
  std::thread sampler_;
};

std::string JsonEscape(const std::string& s) {
  std::string o;
  for (char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': break;
      case '\t': o += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char b[8];
          snprintf(b, sizeof(b), "\\u%04x", c);
          o += b;
        } else {
          o += c;
        }
    }
  }
  return o;
}

std::map<std::string, std::string> ParseOptions(const char* text) {
  std::map<std::string, std::string> kv;
  std::istringstream in(text ? text : "");
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    auto trim = [](std::string s) {
      const auto a = s.find_first_not_of(" \t\r");
      const auto b = s.find_last_not_of(" \t\r");
      return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
  }
  return kv;
}

struct Options {
  fs::path image_dir, output_dir, work_dir, priors;
  double fx = 0, fy = 0, cx = 0, cy = 0, k1 = 0, k2 = 0, p1 = 0, p2 = 0, k3 = 0;
  std::string mapper = "incremental";
  int overlap = 10, loop_stride = 10, loop_max = 3;
  double loop_radius = 0;
  int threads = 0, extract_threads = 4, max_features = 8192, first_octave = -1;
  int match_features = 6000;  // given_poses: match only this many features per image, the largest
  int seed = 1;
  bool write_model = false;
  bool gpu = false;  // Vulkan for SIFT's scale space, CPU fallback
  bool focal_check = false;  // also estimate the focal length, for the report only
  bool profile = false;  // log every Ceres bundle adjustment summary
  colmap::CeresSolverTuning ba;  // bundle adjustment solver settings
  double ba_global_ratio = 1.1;  // incremental: global BA when the model grew by this factor
  int ba_local_refinements = 2;  // incremental: local BA passes per new image
};

Options ToOptions(const std::map<std::string, std::string>& kv) {
  Options o;
  auto need = [&](const char* k) -> const std::string& {
    auto it = kv.find(k);
    if (it == kv.end() || it->second.empty())
      throw std::invalid_argument(std::string("missing option: ") + k);
    return it->second;
  };
  auto num = [&](const char* k) {
    const std::string& v = need(k);
    size_t pos = 0;
    const double d = std::stod(v, &pos);
    if (pos != v.size() || !std::isfinite(d))
      throw std::invalid_argument(std::string("bad number for ") + k);
    return d;
  };
  auto opt_int = [&](const char* k, int def) {
    auto it = kv.find(k);
    return it == kv.end() ? def : std::stoi(it->second);
  };
  o.image_dir = need("image_dir");
  o.output_dir = need("output_dir");
  o.work_dir = kv.count("work_dir") ? fs::path(kv.at("work_dir"))
                                    : o.output_dir / "work";
  if (kv.count("priors")) o.priors = kv.at("priors");
  o.fx = num("fx"); o.fy = num("fy"); o.cx = num("cx"); o.cy = num("cy");
  o.k1 = num("k1"); o.k2 = num("k2"); o.p1 = num("p1"); o.p2 = num("p2");
  o.k3 = num("k3");
  if (o.fx <= 0 || o.fy <= 0) throw std::invalid_argument("fx, fy must be > 0");
  // COLMAP puts the centre of the first pixel at (0.5, 0.5), OpenCV at (0, 0).
  const std::string origin =
      kv.count("pixel_origin") ? kv.at("pixel_origin") : "opencv";
  if (origin == "opencv") {
    o.cx += 0.5;
    o.cy += 0.5;
  } else if (origin != "colmap") {
    throw std::invalid_argument("pixel_origin must be opencv or colmap");
  }
  if (kv.count("mapper")) o.mapper = kv.at("mapper");
  if (o.mapper != "incremental" && o.mapper != "global" && o.mapper != "given_poses")
    throw std::invalid_argument("mapper must be incremental, global or given_poses");
  if (o.mapper == "given_poses" && o.priors.empty())
    throw std::invalid_argument("mapper=given_poses needs priors");
  o.overlap = opt_int("overlap", o.overlap);
  if (o.mapper == "given_poses" && !kv.count("overlap")) o.overlap = std::numeric_limits<int>::max() / 2;  // all pairs
  o.loop_stride = opt_int("loop_stride", o.loop_stride);
  o.loop_max = opt_int("loop_max", o.loop_max);
  if (kv.count("loop_radius")) o.loop_radius = std::stod(kv.at("loop_radius"));
  o.threads = opt_int("threads", o.threads);
  o.extract_threads = opt_int("extract_threads", o.extract_threads);
  o.max_features = opt_int("max_features", o.max_features);
  o.first_octave = opt_int("first_octave", o.first_octave);
  o.match_features = opt_int("match_features", o.match_features);
  o.seed = opt_int("seed", o.seed);
  o.write_model = opt_int("write_model", 0) != 0;
  o.gpu = opt_int("gpu", 0) != 0;
  o.focal_check = opt_int("focal_check", 0) != 0;
  o.profile = opt_int("profile", 0) != 0;
  o.ba.points_first_ordering = opt_int("ba_points_first", 1) != 0;
  o.ba.min_num_residuals_for_cpu_multi_threading = opt_int("ba_mt_min_residuals", 5000);
  o.ba.max_num_images_direct_dense_cpu_solver = opt_int("ba_dense_max_images", 400);
  o.ba.min_num_images_iterative_solver = opt_int("ba_iterative_min_images", -1);
  o.ba.fast_problem_build = opt_int("ba_fast_build", 1) != 0;
  if (kv.count("ba_global_ratio")) o.ba_global_ratio = std::stod(kv.at("ba_global_ratio"));
  o.ba_local_refinements = opt_int("ba_local_refinements", o.ba_local_refinements);
  if (o.overlap < 1 || o.loop_stride < 1 || o.loop_max < 0 ||
      o.extract_threads < 1 || o.max_features < 100 || o.match_features < 100 ||
      !(o.ba_global_ratio > 1.0 && o.ba_global_ratio <= 4.0) ||
      o.ba_local_refinements < 1 || o.ba_local_refinements > 10)
    throw std::invalid_argument("option out of range");
  return o;
}

// Images sorted by the nanosecond stamp in the name (numeric order), falling
// back to name order for non-numeric names.
std::vector<std::string> ListImages(const fs::path& dir) {
  std::vector<std::string> names;
  for (const auto& e : fs::directory_iterator(dir)) {
    if (!e.is_regular_file()) continue;
    std::string ext = e.path().extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (ext == ".jpg" || ext == ".jpeg") names.push_back(e.path().filename().string());
  }
  auto stamp = [](const std::string& n, unsigned long long* v) {
    const std::string s = fs::path(n).stem().string();
    if (s.empty() || s.size() > 20 ||
        !std::all_of(s.begin(), s.end(), ::isdigit))
      return false;
    *v = std::stoull(s);
    return true;
  };
  std::sort(names.begin(), names.end(), [&](const auto& a, const auto& b) {
    unsigned long long va, vb;
    if (stamp(a, &va) && stamp(b, &vb) && va != vb) return va < vb;
    return a < b;
  });
  return names;
}

struct PriorPose {
  Eigen::Vector3d center;
  Eigen::Vector3d view_dir;  // camera +z in world
  colmap::Rigid3d cam_from_world;
};

std::map<std::string, PriorPose> ReadPriors(const fs::path& path) {
  std::map<std::string, PriorPose> out;
  std::ifstream f(path);
  if (!f) throw InputError("cannot read priors file");
  std::string line;
  bool expect_points = false;
  while (std::getline(f, line)) {
    if (!line.empty() && line[0] == '#') continue;
    if (expect_points) { expect_points = false; continue; }
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    std::istringstream s(line);
    long id; double qw, qx, qy, qz, tx, ty, tz; long cam; std::string name;
    if (!(s >> id >> qw >> qx >> qy >> qz >> tx >> ty >> tz >> cam >> name))
      throw InputError("bad line in priors file");
    const double norm = std::sqrt(qw * qw + qx * qx + qy * qy + qz * qz);
    if (!std::isfinite(norm) || norm < 1e-6 || !std::isfinite(tx + ty + tz))
      throw InputError("bad pose in priors file: " + name);
    const Eigen::Matrix3d R =
        Eigen::Quaterniond(qw, qx, qy, qz).normalized().toRotationMatrix();
    PriorPose p;
    p.center = -R.transpose() * Eigen::Vector3d(tx, ty, tz);
    p.view_dir = R.transpose().col(2);
    p.cam_from_world = colmap::Rigid3d(Eigen::Quaterniond(R), Eigen::Vector3d(tx, ty, tz));
    out[name] = p;
    expect_points = true;
  }
  return out;
}

struct PairStats {
  int sequential = 0, loop = 0;
  bool loop_from_priors = false;
};

// Next-N sequential pairs + a few loop-closing pairs (from approximate poses
// when given, else a fixed set of longer offsets).
std::vector<std::pair<int, int>> MakePairs(
    const std::vector<std::string>& names, const Options& o,
    const std::map<std::string, PriorPose>& priors, PairStats* st) {
  const int n = static_cast<int>(names.size());
  std::set<std::pair<int, int>> pairs;
  for (int i = 0; i < n; ++i)
    for (int j = i + 1; j <= std::min(n - 1, i + o.overlap); ++j)
      pairs.insert({i, j});
  st->sequential = static_cast<int>(pairs.size());

  std::vector<const PriorPose*> pp(n, nullptr);
  int have = 0;
  for (int i = 0; i < n; ++i) {
    auto it = priors.find(names[i]);
    if (it != priors.end()) { pp[i] = &it->second; ++have; }
  }
  if (have >= n / 2 && n > 1) {
    st->loop_from_priors = true;
    double radius = o.loop_radius;
    if (radius <= 0) {
      std::vector<double> steps;
      for (int i = 0; i + 1 < n; ++i)
        if (pp[i] && pp[i + 1])
          steps.push_back((pp[i]->center - pp[i + 1]->center).norm());
      std::nth_element(steps.begin(), steps.begin() + steps.size() / 2, steps.end());
      const double med = steps.empty() ? 0 : steps[steps.size() / 2];
      radius = 1.5 * med * o.overlap;
    }
    const double cos_max = std::cos(30.0 * M_PI / 180.0);
    for (int i = 0; i < n; i += o.loop_stride) {
      if (!pp[i]) continue;
      std::vector<std::pair<double, int>> cand;
      for (int j = 0; j < n; ++j) {
        if (!pp[j] || std::abs(i - j) <= 2 * o.overlap) continue;
        const double d = (pp[i]->center - pp[j]->center).norm();
        if (d <= radius && pp[i]->view_dir.dot(pp[j]->view_dir) >= cos_max)
          cand.push_back({d, j});
      }
      std::sort(cand.begin(), cand.end());
      int added = 0;
      for (const auto& c : cand) {
        if (added >= o.loop_max) break;
        if (pairs.insert({std::min(i, c.second), std::max(i, c.second)}).second)
          ++added;
      }
    }
  } else if (o.loop_max > 0) {
    // No priors: every loop_stride-th image is matched 16, 32, 64, ... frames
    // back (powers of two beyond the sequential window), up to loop_max.
    for (int i = 0; i < n; i += o.loop_stride) {
      int added = 0;
      for (int off = 16; off <= i && added < o.loop_max; off *= 2) {
        if (off <= o.overlap) continue;
        if (pairs.insert({i - off, i}).second) ++added;
      }
    }
  }
  st->loop = static_cast<int>(pairs.size()) - st->sequential;
  return {pairs.begin(), pairs.end()};
}

// ------------------------------------------------- progress via a log sink

struct Progress {
  std::atomic<int> stage{SFM_STAGE_SETUP};
  std::atomic<double> fraction{0};
  std::mutex mu;
  std::string message;
  std::ofstream log;
  std::string last_error_log;

  void Set(int s, double f, const std::string& m) {
    stage = s;
    fraction = f;
    std::lock_guard<std::mutex> lock(mu);
    message = m;
  }
};

class SfmLogSink : public google::LogSink {
 public:
  explicit SfmLogSink(Progress* p) : p_(p), t0_(std::chrono::steady_clock::now()) {}
  void send(google::LogSeverity severity, const char* /*full_filename*/,
            const char* base_filename, int line,
            const google::LogMessageTime& /*time*/, const char* message,
            size_t message_len) override {
    const std::string msg(message, message_len);
    {
      std::lock_guard<std::mutex> lock(p_->mu);
      if (p_->log.is_open()) {
        char t[32];  // seconds since the job started
        snprintf(t, sizeof(t), "%9.3f ",
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count());
        p_->log << t << "IWEF"[std::clamp(static_cast<int>(severity), 0, 3)] << ' '
                << base_filename << ':' << line << "] " << msg << '\n';
      }
      if (severity >= google::GLOG_ERROR) p_->last_error_log = msg;
    }
    int a, b, c, d;
    if (sscanf(msg.c_str(), "Processed file [%d/%d]", &a, &b) == 2 && b > 0) {
      p_->Set(SFM_STAGE_FEATURES, double(a) / b, msg);
    } else if (sscanf(msg.c_str(), "Processing block [%d/%d, %d/%d]", &a, &b,
                      &c, &d) == 4 && b > 0 && d > 0) {
      p_->Set(SFM_STAGE_MATCHING, (double(a - 1) * d + c) / (double(b) * d),
              msg);
    } else if (p_->stage == SFM_STAGE_MAPPING &&
               msg.rfind("=== ", 0) == 0) {
      std::lock_guard<std::mutex> lock(p_->mu);
      p_->message = msg;
    }
  }

 private:
  Progress* p_;
  const std::chrono::steady_clock::time_point t0_;
};

__attribute__((noreturn)) void GlogFailure() {
  // Turn glog FATAL / CHECK failures into exceptions instead of abort(),
  // where the call site allows it (glog's fatal destructor is noexcept(false)).
  throw std::runtime_error("internal check failed (see sfm.log)");
}

// Runs fn on a thread with a large stack; the caller polls, reports progress
// and forwards cancellation. Exceptions are captured and re-thrown here.
void RunPolled(const std::function<void()>& fn, Progress* prog,
               const std::atomic<bool>& cancel, const std::function<void()>& on_cancel,
               sfm_progress_fn cb, void* user) {
  struct Ctx {
    std::function<void()> fn;
    std::exception_ptr err;
    std::atomic<bool> done{false};
  } ctx;
  ctx.fn = fn;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 64u << 20);
  pthread_t th;
  auto body = [](void* p) -> void* {
    auto* c = static_cast<Ctx*>(p);
    try {
      c->fn();
    } catch (...) {
      c->err = std::current_exception();
    }
    c->done = true;
    return nullptr;
  };
  if (pthread_create(&th, &attr, body, &ctx) != 0) {
    pthread_attr_destroy(&attr);
    throw std::runtime_error("cannot start worker thread");
  }
  pthread_attr_destroy(&attr);
  bool cancel_sent = false;
  while (!ctx.done) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (cancel && !cancel_sent) {
      cancel_sent = true;
      if (on_cancel) on_cancel();
    }
    if (cb) {
      std::string m;
      {
        std::lock_guard<std::mutex> lock(prog->mu);
        m = prog->message;
      }
      cb(user, prog->stage, prog->fraction, m.c_str());
    }
  }
  pthread_join(th, nullptr);
  if (ctx.err) std::rethrow_exception(ctx.err);
  if (cancel) throw Cancelled();
}

struct StageTime {
  std::string name;
  double seconds;
  double peak_rss_mb;
};

}  // namespace

// ------------------------------------------------------------------ the job

struct sfm_job {
  std::atomic<bool> cancel{false};
  std::atomic<bool> running{false};
  std::string last_error;
  std::string report;
  // Stop hook for the currently running COLMAP controller.
  std::mutex stop_mu;
  std::function<void()> stop_current;
};

namespace {

void WriteImagesTxt(const colmap::Reconstruction& rec, const fs::path& path) {
  std::ofstream f(path);
  if (!f) throw std::runtime_error("cannot write " + path.string());
  f.precision(17);
  f << "# Image list with two lines of data per image:\n"
       "#   IMAGE_ID, QW, QX, QY, QZ, TX, TY, TZ, CAMERA_ID, NAME\n"
       "#   POINTS2D[] as (X, Y, POINT3D_ID)  (triangulated points only)\n"
       "# world-to-camera, OpenCV camera axes\n";
  std::vector<std::pair<std::string, colmap::image_t>> order;
  for (const auto& [id, image] : rec.Images())
    if (image.HasPose()) order.push_back({image.Name(), id});
  std::sort(order.begin(), order.end());
  for (const auto& [name, id] : order) {
    const colmap::Image& image = rec.Image(id);
    const colmap::Rigid3d T = image.CamFromWorld();
    const auto q = T.rotation();
    const auto t = T.translation();
    f << id << ' ' << q.w() << ' ' << q.x() << ' ' << q.y() << ' ' << q.z()
      << ' ' << t.x() << ' ' << t.y() << ' ' << t.z() << ' '
      << image.CameraId() << ' ' << name << '\n';
    bool first = true;
    for (const auto& p2d : image.Points2D()) {
      if (!p2d.HasPoint3D()) continue;
      if (!first) f << ' ';
      first = false;
      f << p2d.xy.x() << ' ' << p2d.xy.y() << ' ' << p2d.point3D_id;
    }
    f << '\n';
  }
}

// ------------------------------------------- mapper=given_poses

// Throws before any work is done if the start poses cannot be used.
void CheckStart(const std::vector<std::string>& names, const std::map<std::string, PriorPose>& priors) {
  Eigen::AlignedBox3d box;
  int n = 0;
  for (const std::string& name : names) {
    const auto it = priors.find(name);
    if (it == priors.end()) continue;
    box.extend(it->second.center);
    ++n;
  }
  if (n < 2) throw InputError("priors has poses for fewer than 2 of the images");
  if (!(box.diagonal().norm() > 0)) throw InputError("all poses in priors are at the same place");
}

// How well poses explain the verified matches, which were found without them. A small reprojection
// error proves nothing: with wrong poses few points survive, but those fit.
struct PoseAgreement {
  // Over the strongest image pairs, as many as there are images: matches between images that show
  // the same place are rarely wrong, those of weak pairs often are.
  double strong_pairs_pct = 0;
  std::map<std::string, double> images;  // for each image, over its five strongest pairs
  // Images with less than half, removing the worst first: a good image next to a bad one stays.
  std::vector<std::string> suspects;
};

// A match agrees if its epipolar (Sampson) error is at most max_px.
PoseAgreement CheckPoses(const colmap::Reconstruction& rec, const colmap::DatabaseCache& cache,
                         double max_px) {
  struct Pair {
    size_t matches, agree;
    std::string a, b;
  };
  std::vector<Pair> pairs;
  const auto graph = cache.CorrespondenceGraph();
  for (const colmap::image_pair_t pair : graph->ImagePairs()) {
    const auto [id1, id2] = colmap::PairIdToImagePair(pair);
    if (!rec.ExistsImage(id1) || !rec.ExistsImage(id2)) continue;
    const colmap::Image& im1 = rec.Image(id1);
    const colmap::Image& im2 = rec.Image(id2);
    if (!im1.HasPose() || !im2.HasPose()) continue;
    colmap::FeatureMatches matches;
    graph->ExtractMatchesBetweenImages(id1, id2, matches);
    const Eigen::Matrix3d E =
        colmap::EssentialMatrixFromPose(im2.CamFromWorld() * colmap::Inverse(im1.CamFromWorld()));
    const colmap::Camera& c1 = *im1.CameraPtr();
    const colmap::Camera& c2 = *im2.CameraPtr();
    const double t = c1.CamFromImgThreshold(max_px);
    Pair c{0, 0, im1.Name(), im2.Name()};
    for (const auto& m : matches) {
      const auto x1 = c1.CamFromImg(im1.Point2D(m.point2D_idx1).xy);
      const auto x2 = c2.CamFromImg(im2.Point2D(m.point2D_idx2).xy);
      if (!x1 || !x2) continue;
      ++c.matches;
      if (colmap::ComputeSquaredSampsonError(x1->homogeneous(), x2->homogeneous(), E) <= t * t) ++c.agree;
    }
    if (c.matches) pairs.push_back(std::move(c));
  }
  std::sort(pairs.begin(), pairs.end(), [](const Pair& x, const Pair& y) {
    return std::tie(y.matches, x.a, x.b) < std::tie(x.matches, y.a, y.b);
  });
  struct Sum {
    size_t pairs = 0, matches = 0, agree = 0;
    void Add(const Pair& p) { ++pairs; matches += p.matches; agree += p.agree; }
    double Pct() const { return matches ? 100.0 * agree / matches : 0; }
  } strong;
  std::map<std::string, Sum> per_image;
  for (const colmap::image_t id : rec.RegImageIds()) per_image[rec.Image(id).Name()];
  for (const Pair& p : pairs) {
    if (strong.pairs < per_image.size()) strong.Add(p);
    for (const std::string* n : {&p.a, &p.b})
      if (per_image[*n].pairs < 5) per_image[*n].Add(p);
  }
  PoseAgreement out;
  out.strong_pairs_pct = strong.Pct();
  for (const auto& [name, sum] : per_image) out.images[name] = sum.Pct();
  std::set<std::string> gone;
  while (true) {
    std::map<std::string, Sum> left;
    for (const Pair& p : pairs) {
      if (gone.count(p.a) || gone.count(p.b)) continue;
      for (const std::string* n : {&p.a, &p.b})
        if (left[*n].pairs < 5) left[*n].Add(p);
    }
    const auto worst = std::min_element(left.begin(), left.end(), [](const auto& x, const auto& y) {
      return x.second.Pct() < y.second.Pct();
    });
    if (worst == left.end() || worst->second.Pct() >= 50) break;
    gone.insert(worst->first);
  }
  out.suspects.assign(gone.begin(), gone.end());
  return out;
}

// Images not connected to the largest part by at least 15 shared points per step. A group of images
// can agree well within itself and still be in the wrong place as a whole.
std::set<std::string> Detached(const colmap::Reconstruction& rec) {
  std::map<std::pair<colmap::image_t, colmap::image_t>, int> shared;
  for (const auto& [_, point] : rec.Points3D()) {
    std::set<colmap::image_t> seen;
    for (const auto& el : point.track.Elements()) seen.insert(el.image_id);
    for (auto a = seen.begin(); a != seen.end(); ++a)
      for (auto b = std::next(a); b != seen.end(); ++b) ++shared[{*a, *b}];
  }
  std::map<colmap::image_t, colmap::image_t> parent;
  std::map<colmap::image_t, size_t> size;
  for (const colmap::image_t id : rec.RegImageIds()) parent[id] = id;
  const auto root = [&](colmap::image_t id) {
    while (parent[id] != id) id = parent[id] = parent[parent[id]];
    return id;
  };
  for (const auto& [pair, n] : shared)
    if (n >= 15) parent[root(pair.first)] = root(pair.second);
  colmap::image_t main = colmap::kInvalidImageId;
  for (const auto& [id, _] : std::map<colmap::image_t, colmap::image_t>(parent)) {
    const colmap::image_t r = root(id);
    if (++size[r] > size[main]) main = r;
  }
  std::set<std::string> out;
  for (const colmap::image_t id : rec.RegImageIds())
    if (root(id) != main) out.insert(rec.Image(id).Name());
  return out;
}

struct GivenPosesResult {
  int start_poses = 0;
  PoseAgreement before, after;
  std::set<std::string> replaced;  // start pose missing or not used: placed from the other images
  std::set<std::string> kept;      // could not be placed: still at the start pose, not refined
  std::set<std::string> detached;  // see Detached()
  std::set<std::string> from_start;     // distance to the only neighbour taken from the start, see Distances()
  std::set<std::string> no_distance;    // the same, but the start did not fit

  // Images whose pose disagrees with most matches of their strongest pairs, is not tied to the
  // main part, was never refined, or is at an unknown distance.
  std::set<std::string> Doubtful() const {
    std::set<std::string> names = kept;
    names.insert(detached.begin(), detached.end());
    names.insert(no_distance.begin(), no_distance.end());
    for (const auto& [name, pct] : after.images)
      if (pct < 50) names.insert(name);
    return names;
  }
  // For an attempt that left images out, against the first, which used every start pose. Images that few
  // others see are doubtful either way; without their start pose they only get worse. So at least half
  // of the images left out must be in order now.
  bool BetterThan(const GivenPosesResult& first) const {
    const std::set<std::string> doubtful = Doubtful();
    std::set<std::string> left_out = replaced;
    left_out.insert(kept.begin(), kept.end());
    const size_t repaired = std::count_if(left_out.begin(), left_out.end(),
                                          [&](const std::string& name) { return !doubtful.count(name); });
    const size_t before = first.Doubtful().size();
    return 2 * repaired >= left_out.size() &&
           (doubtful.size() != before ? doubtful.size() < before
                                      : after.strong_pairs_pct > first.after.strong_pairs_pct);
  }
  // A sign for the app, not a proof; thresholds from tests with right and wrong start poses.
  bool LooksWrong() const {
    const size_t n = after.images.size();
    return after.strong_pairs_pct < 80 || Doubtful().size() * 4 > n || replaced.size() * 5 > n * 2;
  }
};

// Takes the poses as the start instead of searching for them: rounds of triangulating every image
// anew and adjusting points and poses, with limits from coarse (the start may be a degree off) to
// COLMAP's own 4 px. If some images then do not fit the others, a second attempt leaves out the
// images that do not fit from the start and places them from the refined ones, as the incremental
// mapper does; the attempt that explains the matches better is kept. Intrinsics stay fixed. The result keeps about the
// start's frame and scale.
class PoseRefiner {
 public:
  PoseRefiner(const Options& o, int threads, std::function<bool()> stop, Progress* prog,
              std::shared_ptr<colmap::Reconstruction> rec, GivenPosesResult* out)
      : o_(o), threads_(threads), stop_(std::move(stop)), prog_(prog), rec_(std::move(rec)), out_(out) {}

  void Run(const fs::path& db_path, const std::map<std::string, PriorPose>& priors) {
    colmap::DatabaseCache::Options cache_options;
    cache_options.min_num_matches = colmap::IncrementalPipelineOptions().min_num_matches;
    cache_options.load_all_images = true;
    cache_ = colmap::DatabaseCache::Create(*colmap::Database::Open(db_path), cache_options);
    rec_->Load(*cache_);
    Eigen::AlignedBox3d box;
    for (const auto& [id, image] : cache_->Images()) {
      ids_[image.Name()] = id;
      const auto it = priors.find(image.Name());
      if (it == priors.end()) continue;
      poses_[image.Name()] = it->second.cam_from_world;
      box.extend(it->second.center);
    }
    out_->start_poses = static_cast<int>(poses_.size());
    const double scale = 5.0 / box.diagonal().norm();  // a common size for the solver
    for (auto& [name, pose] : poses_) pose.translation() *= scale;
    Attempt(/*leave_out=*/false);
    if (!stop_() && (!out_->after.suspects.empty() || !out_->detached.empty())) {
      const colmap::Reconstruction first = *rec_;
      const GivenPosesResult first_out = *out_;
      for (const colmap::frame_t id : std::vector<colmap::frame_t>(rec_->RegFrameIds())) rec_->DeRegisterFrame(id);
      Attempt(/*leave_out=*/true);
      LOG(INFO) << "[sfm] given poses: agreement of strong pairs " << first_out.after.strong_pairs_pct
                << " %, with some images left out " << out_->after.strong_pairs_pct << " %";
      if (!stop_() && !out_->BetterThan(first_out)) {
        *rec_ = first;
        *out_ = first_out;
      }
    }
    if (stop_()) return;
    rec_->TearDown();
    rec_->Transform(colmap::Sim3d(1.0 / scale, Eigen::Quaterniond::Identity(), Eigen::Vector3d::Zero()));
  }

 private:
  void Attempt(bool leave_out) {
    for (const auto& [name, pose] : poses_) SetPose(name, pose);
    for (const colmap::point3D_t id : rec_->Point3DIds()) rec_->DeletePoint3D(id);
    out_->before = CheckPoses(*rec_, *cache_, 4.0);
    out_->replaced.clear();
    out_->kept.clear();
    if (leave_out) LeaveOut(CheckPoses(*rec_, *cache_, 24.0).suspects);
    int r = 0;
    for (const double px : {24.0, 12.0, 6.0, 4.0, 4.0}) Round(px, r++, 5);
    if (leave_out && !stop_()) {
      std::set<std::string> misfits = Detached(*rec_);
      for (const std::string& name : CheckPoses(*rec_, *cache_, 4.0).suspects) misfits.insert(name);
      if (LeaveOut({misfits.begin(), misfits.end()}))
        for (const double px : {6.0, 4.0, 4.0}) Round(px, r++, 8);
    }
    if (stop_()) return;
    rec_->Load(*cache_);  // brings back the images without a pose
    Distances();
    rec_->UpdatePoint3DErrors();
    out_->detached = Detached(*rec_);
    for (const auto& [name, pose] : poses_) {
      if (rec_->Image(ids_.at(name)).HasPose()) continue;
      SetPose(name, pose);
      out_->kept.insert(name);
      out_->replaced.erase(name);
    }
    out_->after = CheckPoses(*rec_, *cache_, 4.0);
  }

  // An image that shares its points with only one other image has no measured distance to it: moving the
  // image and these points along the line between the two changes no reprojection error. A few wrong
  // matches with other images would decide, so they are removed and the distance of the start is used.
  void Distances() {
    constexpr size_t kMinPoints = 15;  // as in Detached()
    out_->from_start.clear();
    out_->no_distance.clear();
    const auto center = [](const colmap::Rigid3d& pose) {
      return Eigen::Vector3d(-(pose.rotation().inverse() * pose.translation()));
    };
    // How much larger than the start the result is.
    std::vector<double> ratios;
    for (const auto& [n1, p1] : poses_)
      for (const auto& [n2, p2] : poses_) {
        const colmap::Image& a = rec_->Image(ids_.at(n1));
        const colmap::Image& b = rec_->Image(ids_.at(n2));
        if (n1 >= n2 || !a.HasPose() || !b.HasPose()) continue;
        const double d = (center(p1) - center(p2)).norm();
        if (d > 0) ratios.push_back((a.ProjectionCenter() - b.ProjectionCenter()).norm() / d);
      }
    if (ratios.empty()) return;
    std::nth_element(ratios.begin(), ratios.begin() + ratios.size() / 2, ratios.end());
    const double scale = ratios[ratios.size() / 2];

    for (const auto& entry : ids_) {
      const std::string& name = entry.first;
      const colmap::image_t id = entry.second;
      colmap::Image& image = rec_->Image(id);
      if (!image.HasPose()) continue;
      std::map<colmap::image_t, size_t> shared;
      const auto others = [&](colmap::point3D_t point) {
        std::set<colmap::image_t> seen;
        for (const auto& el : rec_->Point3D(point).track.Elements())
          if (el.image_id != id) seen.insert(el.image_id);
        return seen;
      };
      for (const auto& p : image.Points2D())
        if (p.HasPoint3D())
          for (const colmap::image_t other : others(p.point3D_id)) ++shared[other];
      if (shared.empty()) continue;
      const colmap::image_t neighbour = std::max_element(shared.begin(), shared.end(), [](const auto& x, const auto& y) {
        return x.second < y.second;
      })->first;
      std::vector<colmap::point2D_t> elsewhere;
      std::set<colmap::point3D_t> own;
      for (colmap::point2D_t i = 0; i < image.NumPoints2D(); ++i) {
        if (!image.Point2D(i).HasPoint3D()) continue;
        const colmap::point3D_t point = image.Point2D(i).point3D_id;
        if (others(point) == std::set<colmap::image_t>{neighbour}) own.insert(point);
        else elsewhere.push_back(i);
      }
      if (own.size() < kMinPoints || elsewhere.size() >= kMinPoints) continue;

      const colmap::Image& other = rec_->Image(neighbour);
      const Eigen::Vector3d origin = other.ProjectionCenter();
      const Eigen::Vector3d line = image.ProjectionCenter() - origin;
      const auto a = poses_.find(name), b = poses_.find(other.Name());
      // The start can only be used if it puts the image in about the same direction.
      double factor = 0;
      if (a != poses_.end() && b != poses_.end() && !out_->replaced.count(name) && !out_->replaced.count(other.Name())) {
        const Eigen::Vector3d before = b->second.rotation() * (center(a->second) - center(b->second));
        const Eigen::Vector3d now = other.CamFromWorld().rotation() * line;
        if (before.dot(now) > std::cos(20.0 * M_PI / 180.0) * before.norm() * now.norm())
          factor = scale * before.norm() / now.norm();
      }
      LOG(INFO) << "[sfm] given poses: " << name << " is tied only to " << other.Name() << " (" << own.size()
                << " points, " << elsewhere.size() << " with others), distance times " << factor;
      if (!(factor > 0)) {
        out_->no_distance.insert(name);
        continue;
      }
      for (const colmap::point2D_t i : elsewhere)
        if (image.Point2D(i).HasPoint3D()) rec_->DeleteObservation(id, i);
      for (const colmap::point3D_t point : own) {
        Eigen::Vector3d& xyz = rec_->Point3D(point).xyz;
        xyz = origin + factor * (xyz - origin);
      }
      const Eigen::Quaterniond rotation = image.CamFromWorld().rotation();
      image.FramePtr()->SetCamFromWorld(image.CameraId(),
                                        colmap::Rigid3d(rotation, -(rotation * (origin + factor * line))));
      out_->from_start.insert(name);
    }
  }

  void SetPose(const std::string& name, const colmap::Rigid3d& pose) {
    colmap::Image& image = rec_->Image(ids_.at(name));
    image.FramePtr()->SetCamFromWorld(image.CameraId(), pose);
    rec_->RegisterFrame(image.FrameId());
  }

  // False, and nothing done, if there are none or too few images would remain.
  bool LeaveOut(const std::vector<std::string>& names) {
    if (names.empty() || rec_->NumRegImages() < 2 * names.size() + 2) return false;
    for (const std::string& name : names) {
      LOG(INFO) << "[sfm] given poses: " << name << " does not fit the others";
      rec_->DeRegisterFrame(rec_->Image(ids_.at(name)).FrameId());
    }
    return true;
  }

  // Images without a pose, from the points they see; the best first.
  void Place(colmap::IncrementalMapper* mapper, const colmap::IncrementalMapper::Options& options,
             const colmap::IncrementalTriangulator::Options& tri) {
    std::vector<colmap::image_t> open;
    for (const auto& [name, id] : ids_)
      if (!rec_->Image(id).HasPose()) open.push_back(id);
    while (!open.empty() && !stop_()) {
      std::sort(open.begin(), open.end(), [&](colmap::image_t a, colmap::image_t b) {
        const auto na = mapper->ObservationManager().NumVisiblePoints3D(a);
        const auto nb = mapper->ObservationManager().NumVisiblePoints3D(b);
        return na != nb ? na > nb : a < b;
      });
      size_t i = 0;
      while (i < open.size() && !mapper->RegisterNextImage(options, open[i])) ++i;
      if (i == open.size()) break;
      mapper->TriangulateImage(tri, open[i]);
      out_->replaced.insert(rec_->Image(open[i]).Name());
      open.erase(open.begin() + i);
    }
  }

  void Round(double px, int r, int rounds) {
    if (stop_()) return;
    colmap::IncrementalPipelineOptions po;
    po.num_threads = threads_;
    po.random_seed = o_.seed;
    po.ba_refine_focal_length = po.ba_refine_principal_point = po.ba_refine_extra_params = false;
    po.triangulation.ignore_two_view_tracks = false;
    po.triangulation.create_max_angle_error = po.triangulation.continue_max_angle_error =
        2.5 * px / o_.fx * 180.0 / M_PI;
    po.triangulation.merge_max_reproj_error = po.triangulation.complete_max_reproj_error = px;
    po.mapper.filter_max_reproj_error = px;
    colmap::BundleAdjustmentOptions ba = po.GlobalBundleAdjustment();
    ba.check_if_stopped = stop_;
    // The plain loss first, which pulls misplaced images back; then a robust one, against wrong matches.
    if (px < 10) ba.ceres->loss_function_type = colmap::CeresBundleAdjustmentOptions::LossFunctionType::CAUCHY;
    const auto tri = po.Triangulation();
    const std::string label = "round " + std::to_string(r + 1);

    for (const colmap::point3D_t id : rec_->Point3DIds()) rec_->DeletePoint3D(id);
    colmap::IncrementalMapper mapper(cache_);
    mapper.BeginReconstruction(rec_);
    std::vector<colmap::image_t> ids = rec_->RegImageIds();
    std::sort(ids.begin(), ids.end());
    for (size_t i = 0; i < ids.size() && !stop_(); ++i) {
      prog_->Set(SFM_STAGE_MAPPING, (r + 0.5 * i / ids.size()) / rounds, label + ": points");
      mapper.TriangulateImage(tri, ids[i]);
    }
    prog_->Set(SFM_STAGE_MAPPING, (r + 0.5) / rounds, label + ": adjustment");
    colmap::IncrementalMapper::Options fixed = po.Mapper();
    fixed.fix_existing_frames = true;  // first the points alone, then points and poses
    if (!stop_())
      mapper.IterativeGlobalRefinement(po.ba_global_max_refinements, po.ba_global_max_refinement_change,
                                       fixed, ba, tri, /*normalize_reconstruction=*/false);
    if (!stop_()) mapper.AdjustGlobalBundle(po.Mapper(), ba);
    if (r > 0) Place(&mapper, po.Mapper(), tri);
    mapper.EndReconstruction(/*discard=*/false);
    LOG(INFO) << "[sfm] given poses, " << label << " (" << px << " px): " << rec_->NumRegImages()
              << " images, " << rec_->NumPoints3D() << " points";
  }

  const Options& o_;
  const int threads_;
  const std::function<bool()> stop_;
  Progress* const prog_;
  const std::shared_ptr<colmap::Reconstruction> rec_;
  GivenPosesResult* const out_;
  std::shared_ptr<colmap::DatabaseCache> cache_;
  std::map<std::string, colmap::image_t> ids_;
  std::map<std::string, colmap::Rigid3d> poses_;  // the start, in the solver's scale
};

// ------------------------------------------- focal_check=1

// The focal length that fits the images best, as a share of the given one. From all images, and
// from the first and the second half alone: where these differ, the motion doesn't determine it.
struct FocalCheck {
  int images = 0;
  double ratio = 0, first_half = 0, second_half = 0;
  double reproj = -1;
};

// Adjusts a copy of rec, reduced to the images in use, with the focal length free. 0 if that fails.
double FitFocal(const colmap::Reconstruction& rec, const std::set<colmap::image_t>& use,
                const Options& o, int threads, const std::function<bool()>& stop, double* reproj) {
  colmap::Reconstruction copy(rec);
  for (const colmap::image_t id : rec.RegImageIds())
    if (!use.count(id)) copy.DeRegisterFrame(rec.Image(id).FrameId());
  colmap::IncrementalPipelineOptions po;
  po.num_threads = threads;
  po.random_seed = o.seed;
  colmap::BundleAdjustmentOptions ba = po.GlobalBundleAdjustment();
  ba.refine_focal_length = true;
  ba.refine_principal_point = false;
  ba.refine_extra_params = false;
  ba.print_summary = false;
  ba.check_if_stopped = stop;
  ba.ceres->loss_function_type = colmap::CeresBundleAdjustmentOptions::LossFunctionType::CAUCHY;
  ba.ceres->solver_options.function_tolerance = 1e-6;
  colmap::BundleAdjustmentConfig config;
  for (const colmap::image_t id : copy.RegImageIds()) config.AddImage(id);
  config.FixGauge(colmap::BundleAdjustmentGauge::TWO_CAMS_FROM_WORLD);
  const auto summary = colmap::CreateDefaultBundleAdjuster(ba, config, copy)->Solve();
  if (!summary || !summary->IsSolutionUsable()) return 0;
  const colmap::Camera& c = copy.Cameras().begin()->second;
  if (reproj) {
    copy.UpdatePoint3DErrors();
    *reproj = copy.ComputeMeanReprojectionError();
  }
  return 0.5 * (c.params[0] / o.fx + c.params[1] / o.fy);
}

FocalCheck CheckFocal(const colmap::Reconstruction& rec, const Options& o, int threads,
                      const std::function<bool()>& stop, Progress* prog) {
  std::vector<std::pair<std::string, colmap::image_t>> order;  // by name, which is by time
  for (const colmap::image_t id : rec.RegImageIds()) order.push_back({rec.Image(id).Name(), id});
  std::sort(order.begin(), order.end());
  std::set<colmap::image_t> all, first, second;
  for (size_t i = 0; i < order.size(); ++i) {
    all.insert(order[i].second);
    (i < order.size() / 2 ? first : second).insert(order[i].second);
  }
  FocalCheck out;
  out.images = static_cast<int>(order.size());
  if (out.images < 20) return out;
  auto step = [&](double f) { prog->Set(SFM_STAGE_OUTPUT, f, "checking the focal length"); };
  step(0);
  out.ratio = FitFocal(rec, all, o, threads, stop, &out.reproj);
  step(0.5);
  if (!stop()) out.first_half = FitFocal(rec, first, o, threads, stop, nullptr);
  step(0.75);
  if (!stop()) out.second_half = FitFocal(rec, second, o, threads, stop, nullptr);
  LOG(INFO) << "[sfm] focal length fits best at " << out.ratio << " times the given one, halves "
            << out.first_half << " and " << out.second_half;
  return out;
}

int RunJob(sfm_job* job, const char* options_text, sfm_progress_fn cb,
           void* user) {
  const auto t_job = Clock::now();
  JobPeakRss peak;
  Options o = ToOptions(ParseOptions(options_text));
  if (!fs::is_directory(o.image_dir)) throw InputError("image_dir is not a folder");
  fs::create_directories(o.output_dir);
  fs::create_directories(o.work_dir);

  Progress prog;
  prog.log.open(o.output_dir / "sfm.log");
  SfmLogSink sink(&prog);
  google::AddLogSink(&sink);
  struct SinkGuard {
    SfmLogSink* s;
    ~SinkGuard() { google::RemoveLogSink(s); }
  } sink_guard{&sink};
  struct VlogGuard {
    bool on;
    ~VlogGuard() {
      if (on) google::SetVLOGLevel("bundle_adjustment_ceres", 0);
    }
  } vlog_guard{o.profile};
  if (o.profile) google::SetVLOGLevel("bundle_adjustment_ceres", 3);  // full Ceres reports
  struct TuningGuard {  // process-wide in COLMAP: restore the defaults afterwards
    ~TuningGuard() { colmap::SetCeresSolverTuning(colmap::CeresSolverTuning()); }
  } tuning_guard;
  colmap::SetCeresSolverTuning(o.ba);

  std::vector<StageTime> stages;
  GpuInfo gpu_info;
  auto t_stage = Clock::now();
  auto end_stage = [&](const char* name) {
    stages.push_back({name,
                      std::chrono::duration<double>(Clock::now() - t_stage).count(),
                      peak.Mb()});
    LOG(INFO) << "[sfm] stage " << name << " " << stages.back().seconds
              << " s, peak RSS " << stages.back().peak_rss_mb << " MB";
    t_stage = Clock::now();
  };
  auto set_stop = [&](std::function<void()> f) {
    std::lock_guard<std::mutex> lock(job->stop_mu);
    job->stop_current = std::move(f);
  };
  auto on_cancel = [&]() {
    std::lock_guard<std::mutex> lock(job->stop_mu);
    if (job->stop_current) job->stop_current();
  };

  // ---- setup
  prog.Set(SFM_STAGE_SETUP, 0, "listing images");
  const std::vector<std::string> names = ListImages(o.image_dir);
  if (names.size() < 2) throw InputError("need at least 2 .jpg images in image_dir");
  std::map<std::string, PriorPose> priors;
  if (!o.priors.empty()) priors = ReadPriors(o.priors);
  if (o.mapper == "given_poses") CheckStart(names, priors);
  PairStats pair_stats;
  const auto pairs = MakePairs(names, o, priors, &pair_stats);
  const fs::path pairs_path = o.work_dir / "pairs.txt";
  {
    std::ofstream f(pairs_path);
    for (const auto& [a, b] : pairs) f << names[a] << ' ' << names[b] << '\n';
  }
  const fs::path db_path = o.work_dir / "database.db";
  for (const char* suffix : {"", "-wal", "-shm"}) fs::remove(db_path.string() + suffix);
  const int threads = o.threads > 0 ? o.threads
                                    : std::max(1u, std::thread::hardware_concurrency());
  LOG(INFO) << "[sfm] " << names.size() << " images, " << pairs.size()
            << " pairs (" << pair_stats.sequential << " sequential, "
            << pair_stats.loop << " loop" << (pair_stats.loop_from_priors ? ", from priors" : "")
            << "), threads " << threads << ", mapper " << o.mapper;
  end_stage("setup");
  if (job->cancel) throw Cancelled();

  // ---- features
  {
    colmap::ImageReaderOptions reader;
    reader.image_path = o.image_dir;
    reader.image_names = names;
    reader.camera_model = "FULL_OPENCV";
    reader.single_camera = true;
    char params[512];
    snprintf(params, sizeof(params),
             "%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,0,0,0",
             o.fx, o.fy, o.cx, o.cy, o.k1, o.k2, o.p1, o.p2, o.k3);
    reader.camera_params = params;
    colmap::FeatureExtractionOptions extraction(colmap::FeatureExtractorType::SIFT);
    extraction.use_gpu = false;
    extraction.num_threads = std::min(threads, o.extract_threads);
    extraction.sift->max_num_features = o.max_features;
    extraction.sift->first_octave = o.first_octave;
    prog.Set(SFM_STAGE_FEATURES, 0, "extracting features");
    struct HookGuard {  // also on cancel or error
      bool on = false;
      ~HookGuard() {
        if (on) colmap::SetSiftScaleSpaceHookFactory(nullptr);
      }
    } hook_guard;
    if (o.gpu) {
      std::string why;
      if (sfm::VkSiftScaleSpace::Create(&why)) {
        hook_guard.on = true;
        gpu_info.device = sfm::VkSiftScaleSpace::DeviceName();
        colmap::SetSiftScaleSpaceHookFactory(
            []() -> std::unique_ptr<colmap::SiftScaleSpaceHook> {
              auto s = sfm::VkSiftScaleSpace::Create(nullptr);
              if (!s) return nullptr;
              return std::make_unique<VkScaleSpaceHook>(std::move(s));
            });
      } else {
        gpu_info.unavailable = why;
      }
      sfm::VkSiftTotals(true);
    }
    auto ctrl = colmap::CreateFeatureExtractorController(db_path, reader, extraction);
    colmap::Thread* raw = ctrl.get();
    set_stop([raw] { raw->Stop(); });
    RunPolled([&] { raw->Start(); raw->Wait(); }, &prog, job->cancel, on_cancel, cb, user);
    set_stop(nullptr);
    if (o.gpu) {
      ctrl.reset();  // extractor threads (and their GPU buffers) are gone
      gpu_info.stats = sfm::VkSiftTotals(true);
    }
    end_stage("features");
  }

  // ---- matching + geometric verification
  sfm::PairMatcherStats match_stats;
  if (o.mapper == "given_poses") {
    std::vector<std::pair<std::string, std::string>> named;
    for (const auto& [a, b] : pairs) named.push_back({names[a], names[b]});
    sfm::PairMatcherOptions matching;
    matching.max_features = o.match_features;
    matching.threads = threads;
    matching.seed = o.seed;
    prog.Set(SFM_STAGE_MATCHING, 0, "matching");
    RunPolled([&] {
      const auto db = colmap::Database::Open(db_path);
      match_stats = sfm::MatchPairs(db.get(), named, matching, [job] { return job->cancel.load(); }, [&](size_t done) {
        prog.Set(SFM_STAGE_MATCHING, double(done) / named.size(),
                 "matched " + std::to_string(done) + " of " + std::to_string(named.size()) + " pairs");
      });
    }, &prog, job->cancel, nullptr, cb, user);
    end_stage("matching");
  } else {
    colmap::ImportedPairingOptions pairing;
    pairing.match_list_path = pairs_path;
    pairing.block_size = 50;  // finer progress / cancel granularity
    colmap::FeatureMatchingOptions matching(colmap::FeatureMatcherType::SIFT_BRUTEFORCE);
    matching.use_gpu = false;
    matching.num_threads = threads;
    colmap::TwoViewGeometryOptions geometry;
    geometry.ransac_options.random_seed = o.seed;
    prog.Set(SFM_STAGE_MATCHING, 0, "matching");
    auto ctrl = colmap::CreateImagePairsFeatureMatcher(pairing, matching, geometry, db_path);
    colmap::Thread* raw = ctrl.get();
    set_stop([raw] { raw->Stop(); });
    RunPolled([&] { raw->Start(); raw->Wait(); }, &prog, job->cancel, on_cancel, cb, user);
    set_stop(nullptr);
    end_stage("matching");
  }

  // ---- mapping (intrinsics held fixed)
  auto manager = std::make_shared<colmap::ReconstructionManager>();
  GivenPosesResult given;
  {
    prog.Set(SFM_STAGE_MAPPING, 0, "mapping");
    std::atomic<int> num_reg{0};
    const int n = static_cast<int>(names.size());
    auto stop_flag = [job] { return job->cancel.load(); };
    if (o.mapper == "incremental") {
      auto mo = std::make_shared<colmap::IncrementalPipelineOptions>();
      mo->ba_refine_focal_length = false;
      mo->ba_refine_principal_point = false;
      mo->ba_refine_extra_params = false;
      mo->extract_colors = false;
      mo->ba_global_frames_ratio = o.ba_global_ratio;
      mo->ba_global_points_ratio = o.ba_global_ratio;
      mo->ba_local_max_refinements = o.ba_local_refinements;
      mo->num_threads = threads;
      mo->random_seed = o.seed;
      mo->image_path = o.image_dir;
      RunPolled([&] {
        colmap::IncrementalPipeline mapper(mo, colmap::Database::Open(db_path), manager);
        mapper.SetCheckIfStoppedFunc(stop_flag);
        auto bump = [&] {
          ++num_reg;
          prog.Set(SFM_STAGE_MAPPING, std::min(1.0, double(num_reg) / n),
                   "registered " + std::to_string(num_reg.load()) + " images");
        };
        mapper.AddCallback(colmap::IncrementalPipeline::INITIAL_IMAGE_PAIR_REG_CALLBACK, [&] { num_reg += 1; bump(); });
        mapper.AddCallback(colmap::IncrementalPipeline::NEXT_IMAGE_REG_CALLBACK, bump);
        mapper.Run();
      }, &prog, job->cancel, nullptr, cb, user);
    } else if (o.mapper == "given_poses") {
      RunPolled([&] {
        PoseRefiner(o, threads, stop_flag, &prog, manager->Get(manager->Add()), &given).Run(db_path, priors);
      }, &prog, job->cancel, nullptr, cb, user);
    } else {
      colmap::GlobalPipelineOptions go;
      go.num_threads = threads;
      go.random_seed = o.seed;
      go.image_path = o.image_dir;
      go.mapper.bundle_adjustment.refine_focal_length = false;
      go.mapper.bundle_adjustment.refine_principal_point = false;
      go.mapper.bundle_adjustment.refine_extra_params = false;
      // COLMAP checks the stop flag only between global-mapper phases; global
      // positioning alone takes minutes on a phone. Let both solvers stop early.
      StopCallback positioning_stop(stop_flag);
      go.mapper.global_positioning.solver_options.callbacks.push_back(&positioning_stop);
      go.mapper.bundle_adjustment.check_if_stopped = stop_flag;
      RunPolled([&] {
        colmap::GlobalPipeline mapper(go, colmap::Database::Open(db_path), manager);
        mapper.SetCheckIfStoppedFunc(stop_flag);
        mapper.Run();
      }, &prog, job->cancel, nullptr, cb, user);
    }
    end_stage("mapping");
  }

  // ---- output
  prog.Set(SFM_STAGE_OUTPUT, 0, "writing output");
  std::vector<size_t> model_sizes;
  int best = -1;
  for (size_t i = 0; i < manager->Size(); ++i) {
    model_sizes.push_back(manager->Get(i)->NumRegImages());
    if (best < 0 || model_sizes.back() > model_sizes[best]) best = static_cast<int>(i);
  }
  std::ostringstream rep;
  rep.precision(6);
  double reproj = -1;
  size_t num_points = 0, num_obs = 0, num_reg = 0;
  if (best >= 0) {
    const colmap::Reconstruction& rec = *manager->Get(best);
    WriteImagesTxt(rec, o.output_dir / "images.txt");
    if (o.write_model) {
      fs::create_directories(o.output_dir / "model");
      rec.WriteText(o.output_dir / "model");
    }
    reproj = rec.ComputeMeanReprojectionError();
    if (!(reproj < 1e6)) reproj = -1;  // points behind a camera, only with wrong poses
    num_points = rec.NumPoints3D();
    num_obs = rec.ComputeNumObservations();
    num_reg = rec.NumRegImages();
  }
  end_stage("output");
  FocalCheck focal;
  if (o.focal_check && best >= 0) {
    RunPolled([&] {
      focal = CheckFocal(*manager->Get(best), o, threads, [job] { return job->cancel.load(); }, &prog);
    }, &prog, job->cancel, nullptr, cb, user);
    end_stage("focal_check");
  }
  const double total = std::chrono::duration<double>(Clock::now() - t_job).count();
  rep << "{\n  \"version\": \"" << SFM_VERSION << "\",\n"
      << "  \"engine\": \"COLMAP 4.2.1 (" << o.mapper << " mapper)\",\n"
      << "  \"images_total\": " << names.size() << ",\n"
      << "  \"images_registered\": " << num_reg << ",\n"
      << "  \"registered_pct\": " << (100.0 * num_reg / names.size()) << ",\n"
      << "  \"num_models\": " << model_sizes.size() << ",\n  \"model_sizes\": [";
  for (size_t i = 0; i < model_sizes.size(); ++i) rep << (i ? ", " : "") << model_sizes[i];
  rep << "],\n  \"reprojection_error_px\": " << reproj << ",\n"
      << "  \"num_points3D\": " << num_points << ",\n"
      << "  \"num_observations\": " << num_obs << ",\n"
      << "  \"pairs\": {\"sequential\": " << pair_stats.sequential
      << ", \"loop\": " << pair_stats.loop << ", \"loop_from_priors\": "
      << (pair_stats.loop_from_priors ? "true" : "false") << "},\n"
      << "  \"threads\": " << threads << ",\n";
  if (o.mapper == "given_poses") {
    auto list = [&](const char* key, const std::set<std::string>& names) {
      rep << ", \"" << key << "\": [";
      const char* sep = "";
      for (const std::string& n : names) {
        rep << sep << "\"" << JsonEscape(n) << "\"";
        sep = ", ";
      }
      rep << "]";
    };
    rep << "  \"given_poses\": {\"start_poses\": " << given.start_poses << ", \"looks_wrong\": "
        << (given.LooksWrong() ? "true" : "false")
        << ", \"strong_pairs_pct\": " << given.after.strong_pairs_pct
        << ", \"strong_pairs_pct_start\": " << given.before.strong_pairs_pct;
    list("doubtful_images", given.Doubtful());
    list("placed_anew", given.replaced);
    list("not_refined", given.kept);
    list("distance_from_start", given.from_start);
    rep << "},\n";
  }
  if (focal.ratio > 0) {
    rep << "  \"focal_check\": {\"ratio\": " << focal.ratio << ", \"first_half\": " << focal.first_half
        << ", \"second_half\": " << focal.second_half << ", \"images\": " << focal.images
        << ", \"reprojection_error_px\": " << focal.reproj << "},\n";
  }
  if (match_stats.pairs) {
    rep << "  \"matching\": {\"pairs\": " << match_stats.pairs << ", \"verified\": " << match_stats.verified
        << ", \"features_per_image\": " << match_stats.features_mean << ", \"instructions\": \""
        << match_stats.instructions << "\", \"match_thread_seconds\": " << match_stats.match_s
        << ", \"verify_thread_seconds\": " << match_stats.verify_s
        << "},\n";
  }
  if (o.gpu) {
    rep << "  \"gpu\": {\"device\": \"" << JsonEscape(gpu_info.device) << "\", \"unavailable\": \""
        << JsonEscape(gpu_info.unavailable) << "\", \"sift_octaves_gpu\": " << gpu_info.stats.octaves_gpu
        << ", \"sift_octaves_cpu\": " << gpu_info.stats.octaves_cpu << ", \"errors\": " << gpu_info.stats.errors
        << ", \"gpu_wait_seconds\": " << gpu_info.stats.gpu_wait_s
        << ", \"vulkan_memory_peak_mb\": " << gpu_info.stats.mem_peak_mb << "},\n";
  }
  rep << "  \"stages\": [\n";
  for (size_t i = 0; i < stages.size(); ++i)
    rep << "    {\"name\": \"" << stages[i].name << "\", \"seconds\": " << stages[i].seconds
        << ", \"peak_rss_mb\": " << stages[i].peak_rss_mb << "}" << (i + 1 < stages.size() ? ",\n" : "\n");
  rep << "  ],\n  \"total_seconds\": " << total << ",\n"
      << "  \"peak_rss_mb\": " << peak.Mb() << ",\n"
      << "  \"peak_rss_method\": \"" << peak.Method() << "\"\n}\n";
  job->report = rep.str();
  std::ofstream(o.output_dir / "report.json") << job->report;
  prog.Set(SFM_STAGE_OUTPUT, 1, "done");
  if (cb) cb(user, SFM_STAGE_OUTPUT, 1.0, "done");
  if (best < 0) {
    job->last_error = "no model could be reconstructed";
    return SFM_ERR_FAILED;
  }
  return SFM_OK;
}

std::once_flag g_glog_once;

}  // namespace

// --------------------------------------------------------------- C interface

extern "C" {

SFM_API const char* sfm_version(void) { return SFM_VERSION " (COLMAP 4.2.1)"; }

SFM_API sfm_job* sfm_create(void) {
  try {
    std::call_once(g_glog_once, [] {
      if (!google::IsGoogleLoggingInitialized()) google::InitGoogleLogging("sfm");
      FLAGS_logtostderr = false;
      FLAGS_alsologtostderr = false;
      FLAGS_stderrthreshold = google::GLOG_FATAL;
      FLAGS_minloglevel = google::GLOG_INFO;
      // No glog log files; everything goes to our sink (sfm.log).
      for (int s = google::GLOG_INFO; s <= google::GLOG_FATAL; ++s)
        google::SetLogDestination(static_cast<google::LogSeverity>(s), "");
      google::InstallFailureFunction(&GlogFailure);
    });
    return new sfm_job();
  } catch (...) {
    return nullptr;
  }
}

SFM_API int sfm_run(sfm_job* job, const char* options_text,
                    sfm_progress_fn progress, void* user) {
  if (!job) return SFM_ERR_ARGS;
  bool expected = false;
  if (!job->running.compare_exchange_strong(expected, true)) {
    return SFM_ERR_INTERNAL;  // already running
  }
  int rc = SFM_ERR_INTERNAL;
  try {
    job->cancel = false;
    job->last_error.clear();
    job->report.clear();
    rc = RunJob(job, options_text, progress, user);
  } catch (const Cancelled&) {
    job->last_error = "cancelled";
    rc = SFM_ERR_CANCELLED;
  } catch (const InputError& e) {
    job->last_error = e.what();
    rc = SFM_ERR_INPUT;
  } catch (const std::invalid_argument& e) {
    job->last_error = e.what();
    rc = SFM_ERR_ARGS;
  } catch (const std::exception& e) {
    job->last_error = e.what();
    rc = SFM_ERR_FAILED;
  } catch (...) {
    job->last_error = "unknown error";
    rc = SFM_ERR_INTERNAL;
  }
  if (rc != SFM_OK && job->report.empty()) {
    try {
      job->report = "{\"status\": " + std::to_string(rc) + ", \"error\": \"" +
                    JsonEscape(job->last_error) + "\"}";
    } catch (...) {
    }
  }
  job->running = false;
  return rc;
}

SFM_API void sfm_cancel(sfm_job* job) {
  if (job) job->cancel = true;
}

SFM_API const char* sfm_last_error(sfm_job* job) {
  return job ? job->last_error.c_str() : "null job";
}

SFM_API const char* sfm_report_json(sfm_job* job) {
  return job ? job->report.c_str() : "";
}

SFM_API void sfm_destroy(sfm_job* job) {
  if (!job) return;
  if (job->running) {  // never free a running job
    job->cancel = true;
    return;
  }
  delete job;
}

}  // extern "C"
