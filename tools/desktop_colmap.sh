#!/usr/bin/env bash
# Desktop baseline with COLMAP (Homebrew 4.2.1, CPU only).
# Runs the incremental mapper and the global mapper on the same features and
# matches, intrinsics fixed to the known values.
# usage: desktop_colmap.sh <scene_dir with images/ and intrinsics.json> <out_dir>
set -euo pipefail
SCENE=$1
OUT=$2
PY=${PY:-python3}
COLMAP=${COLMAP:-colmap}
mkdir -p "$OUT"
DB="$OUT/database.db"
rm -f "$DB"
# intrinsics.json uses the OpenCV pixel origin; COLMAP's is +0.5 (as libcolmap_android does).
PARAMS=$("$PY" -I -c 'import json,sys;d=json.load(open(sys.argv[1]));d["cx"]+=0.5;d["cy"]+=0.5;print(",".join(repr(float(d[k])) for k in ("fx","fy","cx","cy","k1","k2","p1","p2","k3"))+",0,0,0")' "$SCENE/intrinsics.json")

t() { # t <label> cmd...  -> wall time and peak RSS into $OUT/times.txt
  local label=$1; shift
  /usr/bin/time -l "$@" > "$OUT/$label.log" 2> "$OUT/$label.time" || { tail -20 "$OUT/$label.log" "$OUT/$label.time"; return 1; }
  awk -v l="$label" '/real/{r=$1} /maximum resident set size/{m=$1} END{printf "%s %.2f s %.0f MB\n", l, r, m/1048576}' "$OUT/$label.time" >> "$OUT/times.txt"
}
: > "$OUT/times.txt"
t extract "$COLMAP" feature_extractor --database_path "$DB" --image_path "$SCENE/images" \
  --ImageReader.camera_model FULL_OPENCV --ImageReader.single_camera 1 \
  --ImageReader.camera_params "$PARAMS" --FeatureExtraction.use_gpu 0
t match "$COLMAP" exhaustive_matcher --database_path "$DB" --FeatureMatching.use_gpu 0

for M in incremental global; do
  mkdir -p "$OUT/$M"
  if [ $M = incremental ]; then
    t map_$M "$COLMAP" mapper --database_path "$DB" --image_path "$SCENE/images" --output_path "$OUT/$M" \
      --Mapper.ba_refine_focal_length 0 --Mapper.ba_refine_principal_point 0 --Mapper.ba_refine_extra_params 0
  else
    t map_$M "$COLMAP" global_mapper --database_path "$DB" --image_path "$SCENE/images" --output_path "$OUT/$M" \
      --GlobalMapper.ba_refine_focal_length 0 --GlobalMapper.ba_refine_principal_point 0 --GlobalMapper.ba_refine_extra_params 0
  fi
  for d in "$OUT/$M"/*/; do
    "$COLMAP" model_converter --input_path "$d" --output_path "$d" --output_type TXT > /dev/null
    "$COLMAP" model_analyzer --path "$d" > "$d/analyzer.txt" 2>&1
  done
done
cat "$OUT/times.txt"
