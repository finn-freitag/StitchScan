#!/bin/bash
# Usage: runtest.sh <dir>...  – analyze + render + evaluate synthetic test sets (memory limited)
CLI=$(dirname "$0")/../core/build/stitchscan-cli
for d in "$@"; do
  (cd "$d" || exit
   run-limited -m 3G -- env SS_DEBUG=${SS_DEBUG:-} "$CLI" analyze --manifest manifest.json --alignment align.json --preview preview.jpg 2>&1 | grep -E "^RESULT|^relief" | cut -c1-330
   run-limited -m 3G -- "$CLI" render --alignment align.json --out result.jpg >/dev/null 2>&1
   run-limited -m 3G -- python3 "$(dirname "$0")/evaluate.py" result.jpg . 2>/dev/null | tr -d '\n ' | grep -oE '"(geom_p95_mm|geom_max_mm|aspect_error_pct|light_cv_pct|ncc_median|ncc_p5|coverage_pct)":[-0-9.e]+' | tr '\n' ' '; echo)
done
