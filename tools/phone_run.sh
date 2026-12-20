#!/usr/bin/env bash
# Run sfm_cli on the phone over adb (Stage 3/4) and pull the results.
# Touches only /data/local/tmp/sfm on the device; installs and removes nothing else.
#
# usage: phone_run.sh <dataset dir: images/ + intrinsics.json> <local result dir> [key=value ...]
#   extra key=value pairs are passed to the engine (mapper=global, overlap=10, ...)
# env: ADB (default: SDK platform-tools), SERIAL (adb -s), PUSH=0 to reuse pushed images
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DS=$1; RES=$2; shift 2
ADB=${ADB:-$HOME/Library/Android/sdk/platform-tools/adb}
A=("$ADB"); [ -n "${SERIAL:-}" ] && A+=(-s "$SERIAL")
PY=${PY:-python3}
NAME=$(basename "$DS")
DEV=/data/local/tmp/sfm
RUN_ID=$(date +%Y%m%d_%H%M%S)
mkdir -p "$RES"

"${A[@]}" shell mkdir -p $DEV/bin $DEV/data/$NAME
"${A[@]}" push -q "$ROOT/out/arm64-v8a/libcolmap_android.so" "$ROOT/out/arm64-v8a/sfm_cli" $DEV/bin/
"${A[@]}" shell chmod 755 $DEV/bin/sfm_cli
if [ "${PUSH:-1}" = 1 ]; then
  "${A[@]}" shell rm -rf $DEV/data/$NAME/images
  "${A[@]}" push -q "$DS/images" $DEV/data/$NAME/
fi
[ -f "$DS/priors.txt" ] && "${A[@]}" push -q "$DS/priors.txt" $DEV/data/$NAME/

OUTD=$DEV/data/$NAME/out_$RUN_ID
OPTS=$("$PY" -I - "$DS/intrinsics.json" "$DEV/data/$NAME" "$OUTD" "$@" <<'EOF'
import json, sys
d = json.load(open(sys.argv[1]))
lines = [f"image_dir={sys.argv[2]}/images", f"output_dir={sys.argv[3]}",
         "pixel_origin=opencv"]
lines += [f"{k}={d[k]!r}" for k in ("fx", "fy", "cx", "cy", "k1", "k2", "p1", "p2", "k3")]
lines += sys.argv[4:]
print("\n".join(lines))
EOF
)
[ -f "$DS/priors.txt" ] && OPTS="$OPTS
priors=$DEV/data/$NAME/priors.txt"
printf '%s\n' "$OPTS" > "$RES/options.txt"
"${A[@]}" push -q "$RES/options.txt" $DEV/data/$NAME/options_$RUN_ID.txt

# device state before, thermal log during the run
{
  "${A[@]}" shell getprop ro.product.model
  "${A[@]}" shell getprop ro.build.fingerprint
  "${A[@]}" shell cat /proc/meminfo | head -3
  "${A[@]}" shell dumpsys battery | grep -E "level|temperature|AC powered|USB powered"
} > "$RES/device.txt" 2>&1
( while sleep 10; do
    printf '%s ' "$(date +%s)"
    "${A[@]}" shell "dumpsys thermalservice | grep -E 'Thermal Status|mType=0.*SKIN|mType=3.*' | head -4 | tr '\n' ' '" 2>/dev/null
    echo
  done ) > "$RES/thermal.log" &
TPID=$!
# memory every 5 s: system MemAvailable, CLI RSS, and the driver's view (dumpsys meminfo:
# GPU buffers are not always in RSS)
( while sleep 5; do
    "${A[@]}" shell 'p=$(pidof sfm_cli); a=$(grep MemAvailable /proc/meminfo | tr -s " " | cut -d" " -f2)
      r=""; g=""
      if [ -n "$p" ]; then r=$(grep VmRSS /proc/$p/status | tr -s " " | cut -d" " -f2)
        g=$(dumpsys meminfo $p 2>/dev/null | grep -E "GL mtrack|Graphics|EGL mtrack|TOTAL PSS|TOTAL RSS" | tr -s " " | tr "\n" ";"); fi
      echo "$(date +%s) avail_kb=$a rss_kb=$r $g"' 2>/dev/null
  done ) > "$RES/mem.log" &
MPID=$!
trap 'kill $TPID $MPID 2>/dev/null || true' EXIT

T0=$(date +%s)
set +e
"${A[@]}" shell "cd $DEV/bin && LD_LIBRARY_PATH=$DEV/bin ./sfm_cli @$DEV/data/$NAME/options_$RUN_ID.txt" \
  > "$RES/cli_stdout.txt" 2> "$RES/cli_stderr.txt"
RC=$?
set -e
T1=$(date +%s)
kill $TPID $MPID 2>/dev/null || true
wait $TPID $MPID 2>/dev/null || true  # quietly
echo "rc=$RC wall_host_s=$((T1 - T0))" | tee "$RES/rc.txt"
"${A[@]}" pull -q $OUTD/images.txt "$RES/" || true
"${A[@]}" pull -q $OUTD/report.json "$RES/" || true
"${A[@]}" pull -q $OUTD/sfm.log "$RES/" || true
"${A[@]}" shell rm -rf $OUTD
exit $RC
