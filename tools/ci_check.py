#!/usr/bin/env python3
"""CI regression check: stitch synthetic sets and compare against limits.

Usage: ci_check.py DIR:MAX_GEOM_P95_MM:MAX_LIGHT_CV_PCT[:doc] ...

With ":doc" the sheet must also be detected, come out straight (|rotation|
<= 0.5 deg) and complete (>= 98 % of the document in the result, i.e. no
corners cut off).
"""
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLI = os.path.join(ROOT, "core", "build", "stitchscan-cli")


def result(out: str) -> dict:
    for line in out.splitlines():
        if line.startswith("RESULT "):
            return json.loads(line[7:])
    return {"ok": False, "error": "no result"}


failed = False
for spec in sys.argv[1:]:
    d, gmax, lmax, *flags = spec.split(":")
    a = result(subprocess.run([CLI, "analyze", "--manifest", "manifest.json", "--alignment", "align.json"],
                              cwd=d, capture_output=True, text=True).stdout)
    r = result(subprocess.run([CLI, "render", "--alignment", "align.json", "--out", "result.jpg"],
                              cwd=d, capture_output=True, text=True).stdout)
    ev = json.loads(subprocess.run([sys.executable, os.path.join(ROOT, "tools", "evaluate.py"), "result.jpg", "."],
                                   cwd=d, capture_output=True, text=True).stdout)
    ok = a.get("ok") and r.get("ok") and ev["geom_p95_mm"] <= float(gmax) and ev["light_cv_pct"] <= float(lmax)
    doc = ""
    if "doc" in flags:
        ok = ok and a.get("documentFound") and abs(ev["rotation_deg"]) <= 0.5 and ev["coverage_pct"] >= 98
        doc = (f", document {'found' if a.get('documentFound') else 'NOT found'}, rotation "
               f"{ev['rotation_deg']:.2f} deg, coverage {ev['coverage_pct']:.1f} %")
    print(f"{'PASS' if ok else 'FAIL'} {d}: images {a.get('imagesUsed')}/{a.get('imagesTotal')} "
          f"rms {a.get('rmsPx')} px, geom p95 {ev['geom_p95_mm']:.3f} mm (max {gmax}), "
          f"light cv {ev['light_cv_pct']:.2f} % (max {lmax}), ncc {ev['ncc_median']:.3f}{doc}")
    failed |= not ok
sys.exit(1 if failed else 0)
