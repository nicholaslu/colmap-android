#!/usr/bin/env bash
# Test the built library on a phone over adb, with the command-line program.
# Installs nothing: it only writes to /data/local/tmp/sfm.
#
# usage: tests/phone_test.sh [<dataset dir>] [key=value ...]
#   Without a dataset: the library loads, reports its version and refuses bad input.
#   With one (images/, intrinsics.json): also reconstructs it and checks the result; with a
#   gt_images.txt in it, the accuracy too.
# env: ADB, SERIAL (adb -s), PY (a python3 with numpy, for the accuracy)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ADB=${ADB:-$HOME/Library/Android/sdk/platform-tools/adb}
A=("$ADB"); [ -n "${SERIAL:-}" ] && A+=(-s "$SERIAL")
PY=${PY:-python3}
DEV=/data/local/tmp/sfm
FAILED=0
ok() { echo "ok    $1"; }
bad() { echo "FAIL  $1"; FAILED=1; }

"${A[@]}" shell mkdir -p $DEV/bin $DEV/empty
"${A[@]}" push -q "$ROOT/out/arm64-v8a/libcolmap_android.so" "$ROOT/out/arm64-v8a/sfm_cli" $DEV/bin/
"${A[@]}" shell chmod 755 $DEV/bin/sfm_cli
cli() { "${A[@]}" shell "cd $DEV/bin && LD_LIBRARY_PATH=$DEV/bin ./sfm_cli $*" 2>&1; }
expect() { # expect <exit code> <text> <name> <arguments>
  local out rc
  set +e; out=$(cli "$4"); rc=$?; set -e
  if [ $rc = "$1" ] && grep -qF "$2" <<< "$out"; then ok "$3"
  else bad "$3 (exit code $rc, expected $1 and \"$2\"): $(tail -2 <<< "$out")"; fi
}
LENS="fx=1000 fy=1000 cx=960 cy=540 k1=0 k2=0 p1=0 p2=0 k3=0"
expect 2 "$(cat "$ROOT/VERSION") (COLMAP 4.2.1)" "loads and reports its version" ""
expect 1 "missing option" "refuses missing options" "image_dir=$DEV/empty"
expect 1 "mapper must be" "refuses an unknown mapper" \
  "image_dir=$DEV/empty output_dir=$DEV/out_test $LENS mapper=other"
expect 2 "at least 2" "refuses an empty folder" "image_dir=$DEV/empty output_dir=$DEV/out_test $LENS"
"${A[@]}" shell rm -rf $DEV/out_test $DEV/empty

if [ $# -gt 0 ]; then
  DS=$1; shift
  RES=$(mktemp -d)
  if "$ROOT/tools/phone_run.sh" "$DS" "$RES" "$@" > /dev/null; then ok "reconstructs $(basename "$DS")"
  else bad "reconstructs $(basename "$DS")"; tail -5 "$RES/cli_stderr.txt"; fi
  "$PY" - "$ROOT/tools" "$DS" "$RES" <<'EOF' || FAILED=1
import json, os, sys
tools, ds, res = sys.argv[1:]
r = json.load(open(f"{res}/report.json"))
fail = []
def check(name, good):
    print(("ok    " if good else "FAIL  ") + name)
    if not good: fail.append(name)
check(f"{r['images_registered']}/{r['images_total']} images, at least 95 %", r["registered_pct"] >= 95)
check("one model", r["num_models"] == 1)
check(f"peak memory {r['peak_rss_mb']:.0f} MB, under 3 GB", r["peak_rss_mb"] < 3000)
if os.path.exists(f"{ds}/gt_images.txt"):
    sys.path.insert(0, tools)
    import eval_poses
    e = eval_poses.evaluate(f"{ds}/gt_images.txt", [f"{res}/images.txt"])
    check(f"median error {e['rot_deg_median']:.3f} deg, at most 0.2", e["rot_deg_median"] <= 0.2)
    check(f"median error {e['pos_mm_median']:.2f} mm, at most 10", e["pos_mm_median"] <= 10)
print(f"      {r['total_seconds']:.0f} s, engine {r['engine']}, version {r['version']}")
sys.exit(bool(fail))
EOF
  rm -rf "$RES"
fi
[ $FAILED = 0 ] && echo "all phone tests passed"
exit $FAILED
