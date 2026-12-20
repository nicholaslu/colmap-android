#!/usr/bin/env bash
# Desktop baseline with OpenMVG v2.1 (CLI). Known intrinsics are applied by
# undistorting keypoints into an ideal pinhole camera (f = fx), intrinsics
# held fixed. Runs GLOBAL and INCREMENTAL on the same matches.
# usage: desktop_openmvg.sh <scene_dir> <out_dir> [EXHAUSTIVE|CONTIGUOUS:<n>]
set -euo pipefail
SCENE=$1
OUT=$2
PAIRS=${3:-EXHAUSTIVE}
PY=${PY:-python3}
BIN=${OPENMVG_BIN:?set OPENMVG_BIN to the folder with openMVG_main_*}
TOOLS=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$OUT/matches"
read FX CX CY < <("$PY" -I -c 'import json,sys;d=json.load(open(sys.argv[1]));print(d["fx"],d["cx"],d["cy"])' "$SCENE/intrinsics.json")

t() {
  local label=$1; shift
  /usr/bin/time -l "$@" > "$OUT/$label.log" 2> "$OUT/$label.time" || { tail -30 "$OUT/$label.log" "$OUT/$label.time"; return 1; }
  awk -v l="$label" '/real/{r=$1} /maximum resident set size/{m=$1} END{printf "%s %.2f s %.0f MB\n", l, r, m/1048576}' "$OUT/$label.time" >> "$OUT/times.txt"
}
: > "$OUT/times.txt"
"$BIN/openMVG_main_SfMInit_ImageListing" -i "$SCENE/images" -o "$OUT/matches" \
  -k "$FX;0;$CX;0;$FX;$CY;0;0;1" -c 1 > "$OUT/listing.log"
t features "$BIN/openMVG_main_ComputeFeatures" -i "$OUT/matches/sfm_data.json" -o "$OUT/matches" -m SIFT -p ${OPENMVG_PRESET:-HIGH} -f 1
t undistort "$PY" -I "$TOOLS/undistort_feats.py" "$OUT/matches" "$SCENE/intrinsics.json"
if [ "$PAIRS" = EXHAUSTIVE ]; then
  "$BIN/openMVG_main_PairGenerator" -i "$OUT/matches/sfm_data.json" -o "$OUT/matches/pairs.bin" -m EXHAUSTIVE > /dev/null
else
  "$BIN/openMVG_main_PairGenerator" -i "$OUT/matches/sfm_data.json" -o "$OUT/matches/pairs.bin" -m CONTIGUOUS -c "${PAIRS#CONTIGUOUS:}" > /dev/null
fi
t match "$BIN/openMVG_main_ComputeMatches" -i "$OUT/matches/sfm_data.json" -p "$OUT/matches/pairs.bin" \
  -o "$OUT/matches/matches.putative.bin" -r 0.8 -f 1
t geom "$BIN/openMVG_main_GeometricFilter" -i "$OUT/matches/sfm_data.json" -m "$OUT/matches/matches.putative.bin" \
  -g e -o "$OUT/matches/matches.e.bin" -f 1
for M in GLOBAL INCREMENTAL; do
  m=$(echo $M | tr A-Z a-z)
  t map_$m "$BIN/openMVG_main_SfM" -s $M -i "$OUT/matches/sfm_data.json" -m "$OUT/matches" \
    -M "$OUT/matches/matches.e.bin" -o "$OUT/$m" -f NONE || continue
  "$BIN/openMVG_main_ConvertSfM_DataFormat" -i "$OUT/$m/sfm_data.bin" -o "$OUT/$m/sfm_data.json" -V -I -E -S > /dev/null
  "$PY" -I "$TOOLS/openmvg_to_colmap.py" "$OUT/$m/sfm_data.json" "$OUT/$m/0" > /dev/null
done
cat "$OUT/times.txt"
