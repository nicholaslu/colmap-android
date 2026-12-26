/*
 * sfm_api.h - C interface of libcolmap_android.so (structure-from-motion, poses only).
 *
 * All functions are thread-safe with respect to sfm_cancel(), never throw,
 * and never let a C++ exception cross this interface.
 *
 * Typical use:
 *   sfm_job* job = sfm_create();
 *   int rc = sfm_run(job, options_text, on_progress, user);   // blocking
 *   // from another thread at any time: sfm_cancel(job);
 *   const char* report = sfm_report_json(job);   // valid until next call
 *   sfm_destroy(job);
 *
 * options_text: "key=value" lines. Required keys:
 *   image_dir   folder with <stamp in ns>.jpg images, all from one camera
 *   output_dir  where images.txt, report.json and sfm.log are written
 *   fx fy cx cy k1 k2 p1 p2 k3   intrinsics (OpenCV distortion model)
 * Optional keys (default):
 *   pixel_origin (opencv)       opencv: cx, cy as cv::calibrateCamera gives
 *                               them (centre of first pixel = 0); 0.5 is added
 *                               internally. colmap: centre of first pixel = 0.5
 *   work_dir (output_dir/work)  scratch space for the feature database
 *   priors ()                   COLMAP images.txt with approximate poses; used
 *                               to choose loop-closing image pairs, and as the
 *                               start with mapper=given_poses
 *   mapper (incremental)        incremental | global | given_poses
 *                               given_poses: start from the poses in priors (a
 *                               degree or a few percent of the scene off is
 *                               fine) instead of searching for them; most images
 *                               need a pose
 *   overlap (10)                match each image with its next N images;
 *                               given_poses: all images with each other
 *   loop_stride (10)            every Nth image gets loop-closing pairs
 *   loop_max (3)                at most this many loop pairs per such image
 *   loop_radius (0)             prior-based loop pairs: max centre distance in
 *                               prior units (0 = 1.5 x median prior step x overlap)
 *   threads (0)                 0 = all cores
 *   extract_threads (4)         SIFT threads (memory ~ threads x image size)
 *   max_features (8192)         SIFT features per image
 *   match_features (6000)       given_poses: match only this many features per
 *                               image, the largest ones (max_features is not
 *                               exact: COLMAP keeps whole scale levels, and we
 *                               have seen images with 50000)
 *   first_octave (-1)           -1 = upsample first octave (COLMAP default)
 *   seed (1)                    random seed
 *   write_model (0)             1 = also write full COLMAP text model
 *   gpu (0)                     1 = build SIFT's Gaussian scale space with
 *                               Vulkan compute (libvulkan.so is opened at run
 *                               time; without a usable GPU, or on a GPU error,
 *                               the CPU path is used). report.json "gpu" says
 *                               what ran.
 *   profile (0)                 1 = write every Ceres solver report to sfm.log
 * Bundle adjustment solver (defaults tuned on the phone, same results as
 * COLMAP's; COLMAP 4.2.1 values in brackets; -1 = COLMAP's heuristic). See
 * reports/gpu_sift_and_mapping.md:
 *   ba_points_first (1)         1 = pass Ceres the Schur ordering (points
 *                               first) instead of searching for it per solve [0]
 *   ba_mt_min_residuals (5000)  multi-thread solves with at least this many
 *                               residuals [50000]
 *   ba_dense_max_images (400)   dense Schur up to this many images [50]
 *   ba_iterative_min_images (-1) iterative Schur from this many images on
 *                               [1000; much slower on the phone]
 *   ba_fast_build (1)           1 = build each Ceres problem without Ceres'
 *                               per-residual ownership map and safety checks [0]
 * Incremental mapper schedule (COLMAP's defaults; the faster values below cut
 * mapping by ~30 % on room300 but lost accuracy on two ETH3D scenes):
 *   ba_global_ratio (1.1)       global BA each time the model grew by this
 *                               factor (images or points); faster: 1.25
 *   ba_local_refinements (2)    local BA passes per new image; faster: 1
 */
#ifndef SFM_API_H_
#define SFM_API_H_

#ifdef __cplusplus
extern "C" {
#endif

#define SFM_API __attribute__((visibility("default")))

typedef struct sfm_job sfm_job;

/* Return codes of sfm_run. */
enum {
  SFM_OK = 0,
  SFM_ERR_ARGS = 1,       /* bad or missing options */
  SFM_ERR_INPUT = 2,      /* no images / unreadable input */
  SFM_ERR_FAILED = 3,     /* reconstruction failed (see sfm_last_error) */
  SFM_ERR_CANCELLED = 4,  /* sfm_cancel() was called */
  SFM_ERR_INTERNAL = 5    /* unexpected exception / bad state */
};

/* Stages reported to the progress callback. */
enum {
  SFM_STAGE_SETUP = 0,
  SFM_STAGE_FEATURES = 1,
  SFM_STAGE_MATCHING = 2,
  SFM_STAGE_MAPPING = 3,
  SFM_STAGE_OUTPUT = 4
};

/* Called from the thread that called sfm_run(), at most ~5 times/second.
 * fraction is the progress of the current stage in [0, 1]. */
typedef void (*sfm_progress_fn)(void* user, int stage, double fraction,
                                const char* message);

SFM_API const char* sfm_version(void);
SFM_API sfm_job* sfm_create(void);
SFM_API int sfm_run(sfm_job* job, const char* options_text,
                    sfm_progress_fn progress, void* user);
SFM_API void sfm_cancel(sfm_job* job);
SFM_API const char* sfm_last_error(sfm_job* job);
/* report.json "given_poses" (only with that mapper):
 *   looks_wrong        true if the poses explain too few of the matches, which
 *                      were found without them, or most start poses were unusable:
 *                      do not use the result. false is no proof: also look at
 *   doubtful_images    images that disagree with their neighbours, are not tied to
 *                      the main part of the scene, or have too few matches to tell
 *   strong_pairs_pct   % of matches the poses explain (4 px), over the strongest
 *                      image pairs; strong_pairs_pct_start: before refinement
 *   placed_anew        images whose start pose was missing or did not fit, placed
 *                      from the other images
 *   not_refined        images that could not be placed: still at the start pose
 *   distance_from_start  images that share points with only one other image. Matches
 *                      cannot tell how far the two are apart, so that distance is
 *                      the start's; doubtful_images has them if the start did not fit
 *   start_poses        number of images with a start pose
 * reprojection_error_px says nothing here: with wrong poses only the few points
 * that happen to fit remain. */
/* report.json "matching" (only with given_poses):
 *   pairs, verified    image pairs compared, and those with a common geometry
 *   features_per_image used on average
 *   instructions       neon | dotprod | i8mm: what this processor offers; the result is
 *                      the same, plain neon takes about three times as long
 *   match_thread_seconds, verify_thread_seconds   sums over the threads */
/* report.json "peak_rss_mb" is the peak resident memory of this job's run,
 * even when the process ran earlier jobs; "peak_rss_method" says how it was
 * measured: "vmhwm_reset_per_job" (kernel peak, reset at the start of the job)
 * or "vmrss_sampled_100ms" (if the reset is refused; can miss short spikes).
 * Jobs running at the same time in one process share the measurement. */
SFM_API const char* sfm_report_json(sfm_job* job);
SFM_API void sfm_destroy(sfm_job* job);

#ifdef __cplusplus
}
#endif
#endif /* SFM_API_H_ */
