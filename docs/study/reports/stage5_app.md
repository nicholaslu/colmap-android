# Stage 5: JNI library and test app on the phone

All numbers below were measured on 2026-12-20 on the POCO F7 (Android 17, HyperOS OS4.0.2.0). The phone was on the charger.

## What was tested

`out/sfm-test.apk` has application id `sfm.engine.test`. It is a separate app, so the drone app `dji.go.v5` was never touched. It contains `libsfm.so` and nothing else native. The engine runs in a foreground service (`dataSync` type) in its own process, `sfm.engine.test:sfm`. The job holds a partial wakelock, and a notification shows progress and a Cancel button.

Installation needed HyperOS's **Install via USB** switch in Developer options. Without it, `adb install` fails with `INSTALL_FAILED_USER_RESTRICTED`.

## Results

| # | Test | How | Result |
|---|---|---|---|
| 1 | Cancel during feature extraction | Start in the app, then the app's Cancel button at about 23 s | **pass.** The job ended with `rc=4 "cancelled"`, and the service stopped 2.3–3.1 s after the tap (adb polling every 0.7 s). The engine process dropped from 2.5 GB to 115 MB. The notification changed to "ended". |
| 2 | Full run in the background, screen off | Start, Home, screen off (`KEYCODE_SLEEP`) | **pass.** 300/300 images in 1 model, 0.025° / 0.98 mm median against GT (max 0.069° / 2.94 mm). Total 673 s (11.2 min): features 221 s, matching 93 s, mapping 357 s. Peak RSS 2,466 MB. Thermal status 0, battery up to 32.3 °C. 3,316 progress rows, with no gap longer than 1.9 s while the screen was off. |
| 2a | App vs command line | Poses from test 2 against the Stage 4 CLI run with the same options | 0.002° / 0.005° (median / max), 0.27 / 0.71 mm. These are run-to-run differences from multithreading. |
| 3 | Engine process dies mid-run | `am crash <pid of sfm.engine.test:sfm>` during feature extraction | **pass.** The UI process kept the same PID (26423) and showed "engine process died (native crash or killed by the system)". The foreground service and its notification were cleared. `am crash` raises a VM crash in that process, not a native signal; to the UI, both look the same: the binder to the `:sfm` process dies. |
| 4 | New job after the crash | Start again from the same screen | **pass.** rc 0, 300/300 in 1 model, 0.024° / 0.72 mm, 742 s (12.4 min), peak 2,463 MB, battery up to 37.0 °C, thermal status 0. It was slower than test 2 (mapping 405 s vs 357 s). During this run the phone was warmer, and for about a minute a lock-screen video page was open by mistake (see below). |
| 5 | Cancel during mapping, incremental | `sfm_cli` with SIGTERM, which calls the same `sfm_cancel()` the app's Cancel button calls, at mapping 70 % | **pass.** The process exited 0.4 s after the signal with `status 4 "cancelled"`. |
| 6 | Cancel during mapping, global | same, 60 s into mapping | **failed at first:** it took **150.8 s**. COLMAP's global mapper checks the stop flag only between phases, and on the phone its global-positioning solve takes 169 s. **Fixed** in `sfm_core.cc` with a Ceres iteration callback for global positioning and `check_if_stopped` for its bundle adjustments. With the fix: **7.5 s**. |
| 6a | Global run after the fix, not cancelled | `phone_run.sh`, `mapper=global` | see the end of this file |

Tests 5 and 6 used the command-line runner. The phone had locked itself, and a tap meant for the app's Cancel button landed on the HyperOS lock screen instead. It opened a lock-screen wallpaper video page, which I closed with Back. I didn't interact with the lock screen beyond that.

## Fixes made during Stage 5

| File | Problem | Fix |
|---|---|---|
| `native/src/sfm_core.cc` | Cancel took up to 150 s with `mapper=global` | `StopCallback` on the global-positioning Ceres solver; `bundle_adjustment.check_if_stopped` |
| `app-test/.../MainActivity.kt`, `AndroidManifest.xml` | Android 15+ draws apps targeting SDK 35 edge to edge: the dataset list was hidden under the title bar | NoActionBar theme, title in the layout, system-bar insets applied as padding (API 35+), dark status-bar icons |
| `MainActivity.kt` | "no datasets" stayed on screen after a refresh found one | status text set on every refresh |
| `SfmService.kt` | results are owner-only in `Android/data`, so `adb pull` could not read them | test app makes its output folder and files world-readable (`shareOverAdb`) |
| `README.md` | datasets pushed with adb are owner-only (shell user), so the app could not see them | documented: open the app once, push, `chmod -R 777` |

The library hash changed with the cancel fix: `libsfm.so` sha256 is now `73f9809a…681acb`; it was `323b5326…bf361fb9` in Stages 3–4. Its size (12,723,968 bytes), exported symbols, dependencies and 16 KB LOAD alignment are unchanged; `build_android.sh` checks them on every build. The new build changes only cancellation. Uncancelled runs should give the same results; run 6a checks this.

## For integration into your app

- Call `sfm_run()` from a worker thread in a **separate process** (`android:process`). A fault inside COLMAP, or the low-memory killer at 2.5 GB, then takes down only that process. Notice it with a bound service, through `onServiceDisconnected` or `linkToDeath`.
- Use a foreground service of type `dataSync`. Android 15+ limits `dataSync` to 6 hours per 24 hours, which leaves plenty of room for 11–12-minute jobs. The service implements `onTimeout()` and cancels there.
- Hold a partial wakelock for the job. With the screen off, progress continued without gaps.
- Measured cancel times: 2.3–3.1 s in feature extraction (app, until the service stopped), 0.4 s in incremental mapping and 7.5 s in global mapping (CLI). Cancel during matching was not measured; the library forwards the flag to the matcher within 200 ms, and the matcher stops between blocks (`block_size` 50).
- The library only loads `libsfm.so`. It ships no `libc++_shared.so` and exports only the `sfm_*` / `Java_sfm_engine_SfmNative_*` / `JNI_OnLoad` symbols. The JNI class name is `sfm.engine.SfmNative`; if your app needs a different package, use the C interface through your own JNI layer.

## 6a. Global run with the fixed library (not cancelled)

`phone_run.sh work/room300 … mapper=global`, library `73f9809a…`, run at 14:44 after about 2.5 hours of almost continuous phone runs.

| | before the fix (Stage 4) | after the fix |
|---|---|---|
| registered / models | 300/300, 1 | 300/300, 1 |
| vs GT median / max | 0.015° / 0.062°, 0.56 / 1.64 mm | 0.015° / 0.062°, 0.52 / 1.73 mm |
| poses vs the Stage 4 run | – | 0.0015° / 0.0027°, 0.07 / 0.21 mm (run-to-run noise) |
| features / matching / mapping | 209 / 112 / 336 s | 259 / 123 / 331 s |
| total, peak RSS | 658 s, 2,548 MB | 715 s, 2,534 MB |

The results are unchanged. Feature extraction was 24 % slower than the earlier run of the same configuration. The phone was warm from back-to-back runs (thermal status still 0), so on this phone expect about ±10 % run-to-run variation in total time.

## 7. Final library in the app (2026-12-21)

`out/sfm-test.apk` with the final `libsfm.so` (`3f126446…`, Vulkan SIFT and the bundle-adjustment patch), run on room300 (incremental, no priors). All three runs used the same options as the final CLI runs (`work/runs/phone/room300_inc_final_gpu{0,1}`). The phone was on the charger and started each run with skin below 34 °C. Results are in `work/runs/app/room300_final_*`.

| # | Test | How | Result |
|---|---|---|---|
| A | Cancel during mapping, `gpu=1` | Start in the app, Cancel button when mapping reached 30 % (90 images registered, 191 s) | **pass.** The job ended with `rc=4 "cancelled"` at 191.6 s, under 0.5 s after the tap. The log shows "Keeping reconstruction due to interrupt". The service stopped and the engine process dropped to 187 MB RSS. |
| C | Full run, `gpu=0`, app in front | Start in the app | **pass.** 300/300 in 1 model, rc 0. 564 s: features 198 s, matching 93 s, mapping 273 s. vs GT 0.026° / 0.84 mm median (max 0.065° / 2.63 mm). vs the final CLI run 0.005° / 0.22 mm median, which is run-to-run noise. Peak RSS 2,541 MB. Thermal status 0, battery up to 32.0 °C. The longest gap between progress rows was 1.5 s. |
| B | Full run, `gpu=1`, Home + screen off | Start, Home, `KEYCODE_SLEEP` | **pass.** 300/300 in 1 model, rc 0. 426 s: features 39.7 s (the Vulkan path; the CPU path takes about 200 s), matching 94 s, mapping 291 s. vs GT 0.025° / 0.63 mm median (max 0.060° / 1.93 mm). vs the final CLI run 0.0006° / 0.04 mm median. Thermal status 0, battery up to 34.3 °C. The longest gap between progress rows was 1.5 s with the screen off. |

Vulkan compute ran normally in the foreground service with the screen off, and the results matched the CLI.

Compared with the final CLI runs, the app's CPU-only run was faster (564 s vs 624 s) and its GPU run slightly slower (426 s vs 407 s). The CLI CPU-only run started right after the CLI GPU run, on a warmer phone. Both differences are within the ±10 % run-to-run variation noted above.

**Peak memory in a reused process.** Android keeps the `:sfm` process cached after a job, and the next job runs in the same process. The library reports the process's peak RSS (`VmHWM`), which is never reset, so a later job reports the highest peak of every earlier job in that process. In run C, the setup stage already showed 2,384 MB, left over from run A. During C's feature stage it rose to 2,541 MB, so 2,541 MB is C's own peak. B reported the same 2,541 MB from its setup stage on, so B's own peak isn't known; it's at most 2,541 MB. Both are under the 3 GB target. The app's peak is about 180 MB above the CLI's (2,362 MB CPU, 2,280 MB GPU), because the app process carries the Android runtime as well. The first app runs in this file used a fresh process, so their peaks are per job.

The test driver first waited for the engine process to exit after Cancel. Android keeps that process cached, so it never exits. The driver now waits for the job's `app_summary.json`.

## 8. Per-job peak memory (2026-12-21, library `6b0ad905…`)

Fix for the problem above. At the start of each job, the library resets the kernel's peak-RSS counter by writing `5` to `/proc/self/clear_refs` (Linux 4.0+), and checks that the peak dropped to the current RSS. If the reset is refused, a thread samples `VmRSS` every 100 ms for the rest of the job; that can miss short spikes. `report.json` says which was used in `peak_rss_method` (`vmhwm_reset_per_job` or `vmrss_sampled_100ms`). Jobs running at the same time in one process share the counter.

Measured with the command-line runner on the phone (shell process):

| Run | Peak | Method |
|---|---|---|
| room30 (first 30 room300 images), `gpu=1` | 2,201 MB | `vmhwm_reset_per_job` |
| room30, `gpu=1 first_octave=0` | 641 MB | `vmhwm_reset_per_job` |
| room300, `gpu=1` (regression) | 2,279.5 MB (before: 2,279.7 MB) | `vmhwm_reset_per_job` |

Feature extraction sets the peak: 30 images peak almost as high as 300.

**Not tested in the app.** The app is a release build, so `run-as` couldn't test the reset in the app's own SELinux domain, and the two-jobs-in-one-app-process check (room30, then room30_oct0, both in the app's dataset folder) was skipped. So it isn't known whether the app gets the exact reset or the sampled fallback. The sampled fallback hasn't run on the phone.
