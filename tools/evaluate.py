#!/usr/bin/env python3
"""Compares a StitchScan result with the synthetic ground truth.

Geometry: dense SIFT matches result <-> ground truth; a similarity transform
(rotation + uniform scale + shift) is fitted. Any remaining displacement is
distortion (perspective, lens, waves, seams). Reported in millimeters.
Lighting: ratio result/truth on plain paper, in 1 cm cells, after removing the
global scale. Reported as coefficient of variation and range.
Detail: normalized cross-correlation of aligned 1 cm patches (ghosting/blur).
"""
import json
import sys

import cv2
import numpy as np


def lin(img):
    v = img.astype(np.float32) / 255.0
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


def main(result_path, truth_dir):
    truth = json.load(open(f"{truth_dir}/truth.json"))
    gt = cv2.imread(f"{truth_dir}/gt.png")
    res = cv2.imread(result_path)
    ppm = truth["ppm"]  # gt pixels per meter
    mm = ppm / 1000.0   # gt px per mm

    # dense matches on tiles (both downscaled to <= 3000 px for speed)
    s_gt = min(1.0, 3000 / max(gt.shape[:2]))
    s_rs = min(1.0, 3000 / max(res.shape[:2]))
    g = cv2.resize(cv2.cvtColor(gt, cv2.COLOR_BGR2GRAY), None, fx=s_gt, fy=s_gt, interpolation=cv2.INTER_AREA)
    r = cv2.resize(cv2.cvtColor(res, cv2.COLOR_BGR2GRAY), None, fx=s_rs, fy=s_rs, interpolation=cv2.INTER_AREA)
    sift = cv2.SIFT_create(40000)
    kg, dg = sift.detectAndCompute(g, None)
    kr, dr = sift.detectAndCompute(r, None)
    m = cv2.FlannBasedMatcher({"algorithm": 1, "trees": 4}, {"checks": 64}).knnMatch(dr, dg, 2)
    good = [a for a, b in m if a.distance < 0.75 * b.distance]
    pr = np.float64([kr[x.queryIdx].pt for x in good]) / s_rs
    pg = np.float64([kg[x.trainIdx].pt for x in good]) / s_gt
    H, mask = cv2.findHomography(pr, pg, cv2.USAC_MAGSAC, 8.0)
    inl = mask.ravel() > 0
    # second pass: guided by H, reject only gross mismatches (> 30 px)
    proj = cv2.perspectiveTransform(pr.reshape(-1, 1, 2), H).reshape(-1, 2)
    keep = np.linalg.norm(proj - pg, axis=1) < 30
    pr, pg = pr[keep], pg[keep]
    S, _ = cv2.estimateAffinePartial2D(pr, pg, method=cv2.LMEDS)
    # refine similarity by least squares on all kept points
    A = np.zeros((2 * len(pr), 4))
    A[0::2, 0], A[0::2, 1], A[0::2, 2] = pr[:, 0], -pr[:, 1], 1
    A[1::2, 0], A[1::2, 1], A[1::2, 3] = pr[:, 1], pr[:, 0], 1
    bvec = pg.reshape(-1)
    for _ in range(3):
        sol, *_ = np.linalg.lstsq(A, bvec, rcond=None)
        pred = A @ sol
        err = np.linalg.norm((pred - bvec).reshape(-1, 2), axis=1)
        w = err < max(3 * np.median(err), 2.0)
        sol, *_ = np.linalg.lstsq(A[np.repeat(w, 2)], bvec[np.repeat(w, 2)], rcond=None)
    pred = (A @ sol).reshape(-1, 2)
    err = np.linalg.norm(pred - pg, axis=1) / mm
    a, b, tx, ty = sol
    scale = np.hypot(a, b)
    # coarse displacement map (mm) for diagnostics: 8 x 6 cells over the truth
    dvec = (pred - pg) / mm
    gx = np.clip((pg[:, 0] / gt.shape[1] * 8).astype(int), 0, 7)
    gy = np.clip((pg[:, 1] / gt.shape[0] * 6).astype(int), 0, 5)
    dmap = []
    for yy in range(6):
        row = []
        for xx in range(8):
            sel = (gx == xx) & (gy == yy)
            row.append("%4.1f,%4.1f" % tuple(np.median(dvec[sel], axis=0)) if sel.sum() > 5 else "    -    ")
        dmap.append(" ".join(row))
    print("\n".join(dmap), file=sys.stderr)
    out = {
        "matches": int(len(pr)),
        "geom_rms_mm": float(np.sqrt(np.mean(err ** 2))),
        "geom_p95_mm": float(np.percentile(err, 95)),
        "geom_max_mm": float(np.percentile(err, 99.5)),
        "rotation_deg": float(np.degrees(np.arctan2(b, a))),
        "res_px_per_mm": float(1 / scale * mm),
    }
    # aspect check: scale x vs y from full affine
    Aff, _ = cv2.estimateAffine2D(pr, pg, method=cv2.LMEDS)
    sx, sy = np.linalg.norm(Aff[:, 0]), np.linalg.norm(Aff[:, 1])
    out["aspect_error_pct"] = float(abs(sx / sy - 1) * 100)

    # warp result into the ground-truth frame with the similarity
    M = np.array([[a, -b, tx], [b, a, ty]])
    warped = cv2.warpAffine(res, M, (gt.shape[1], gt.shape[0]), flags=cv2.INTER_AREA if scale < 1 else cv2.INTER_LINEAR,
                            borderValue=(0, 0, 0))
    valid = cv2.warpAffine(np.full(res.shape[:2], 255, np.uint8), M, (gt.shape[1], gt.shape[0])) > 0
    # lighting on paper
    gl = lin(gt).mean(2)
    wl = lin(warped).mean(2)
    grad = cv2.morphologyEx(cv2.cvtColor(gt, cv2.COLOR_BGR2GRAY), cv2.MORPH_GRADIENT, np.ones((15, 15), np.uint8))
    paper = (grad < 6) & valid & (gl > 0.5) & (np.abs(gt.astype(int) - (215, 228, 236)).sum(2) < 12)
    cell = int(10 * mm)
    ratios = []
    for y in range(0, gt.shape[0] - cell, cell):
        for x in range(0, gt.shape[1] - cell, cell):
            p = paper[y:y + cell, x:x + cell]
            if p.mean() > 0.6:
                ratios.append(wl[y:y + cell, x:x + cell][p].mean() / gl[y:y + cell, x:x + cell][p].mean())
    ratios = np.array(ratios)
    ratios /= np.median(ratios)
    out["light_cells"] = int(len(ratios))
    out["light_cv_pct"] = float(ratios.std() * 100)
    out["light_p1_p99_pct"] = [float((np.percentile(ratios, 1) - 1) * 100), float((np.percentile(ratios, 99) - 1) * 100)]
    # detail: NCC of textured patches
    gg = cv2.cvtColor(gt, cv2.COLOR_BGR2GRAY).astype(np.float32)
    ww = cv2.cvtColor(warped, cv2.COLOR_BGR2GRAY).astype(np.float32)
    if scale < 0.98:  # result has lower resolution: compare at its resolution
        k = 1 / scale
        gg = cv2.GaussianBlur(gg, (0, 0), 0.5 * k)
    nccs = []
    for y in range(0, gt.shape[0] - cell, cell):
        for x in range(0, gt.shape[1] - cell, cell):
            if not valid[y:y + cell, x:x + cell].all():
                continue
            pa, pb = gg[y:y + cell, x:x + cell], ww[y:y + cell, x:x + cell]
            if pa.std() < 12:
                continue
            pa, pb = pa - pa.mean(), pb - pb.mean()
            nccs.append(float((pa * pb).sum() / (np.sqrt((pa * pa).sum() * (pb * pb).sum()) + 1e-9)))
    nccs = np.array(nccs)
    out["ncc_median"] = float(np.median(nccs))
    out["ncc_p5"] = float(np.percentile(nccs, 5))
    out["coverage_pct"] = float(valid.mean() * 100)
    print(json.dumps(out, indent=1))
    # visual diagnostics
    dbg = np.clip(wl / np.maximum(gl, 0.05) / np.median(ratios if len(ratios) else [1]) * 128, 0, 255).astype(np.uint8)
    dbg[~paper] = 0
    cv2.imwrite(result_path + ".light.jpg", cv2.resize(cv2.applyColorMap(dbg, cv2.COLORMAP_JET), None, fx=0.2, fy=0.2))


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
