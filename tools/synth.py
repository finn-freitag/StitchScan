#!/usr/bin/env python3
"""Synthetic test data for StitchScan.

Renders a large document lying on a table as seen by a hand-held phone camera
moved over a capture grid. Simulates perspective (tilt), lens distortion,
paper waves, world illumination falloff and shadows, camera-moving shadow,
vignetting, specular glare, exposure/white balance drift, blur, noise and
JPEG compression. Writes the photos, a manifest for stitchscan-cli and the
ground-truth document (albedo) for evaluation.
"""
import argparse
import json
import math
import os

import cv2
import numpy as np

PPM = 8000.0  # scene pixels per meter (8 px/mm)


def srgb_to_lin(v):
    v = v.astype(np.float32) / 255.0
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


def lin_to_srgb(v):
    v = np.clip(v, 0, 1)
    return np.where(v <= 0.0031308, v * 12.92, 1.055 * np.power(v, 1 / 2.4) - 0.055)


def make_document(w, h, rng):
    """Returns 8-bit BGR document image of size w x h (scene px)."""
    doc = np.full((h, w, 3), (215, 228, 236), np.uint8)  # warm paper (BGR)
    words = ("lorem ipsum dolor sit amet consectetur adipiscing elit sed do eiusmod tempor "
             "incididunt ut labore et dolore magna aliqua enim ad minim veniam quis nostrud "
             "exercitation ullamco laboris nisi aliquip ex ea commodo consequat").split()
    # text column (top-left)
    y = int(0.04 * h)
    x0 = int(0.04 * w)
    cv2.putText(doc, "STITCHSCAN TEST SHEET", (x0, y + 60), cv2.FONT_HERSHEY_DUPLEX, 2.4,
                (30, 30, 30), 5, cv2.LINE_AA)
    y += 140
    while y < 0.45 * h:
        line = " ".join(rng.choice(words, 9))
        cv2.putText(doc, line, (x0, y), cv2.FONT_HERSHEY_SIMPLEX, 0.9, (35, 35, 40), 2, cv2.LINE_AA)
        y += 38
    # map (right half): pastel regions, roads, river, labels
    mx0, my0, mx1, my1 = int(0.5 * w), int(0.05 * h), int(0.96 * w), int(0.62 * h)
    pts = rng.uniform([mx0, my0], [mx1, my1], (60, 2)).astype(np.float32)
    sub = cv2.Subdiv2D((mx0, my0, mx1 - mx0 + 1, my1 - my0 + 1))
    for p in pts:
        sub.insert((float(p[0]), float(p[1])))
    facets, _ = sub.getVoronoiFacetList([])
    mapimg = doc.copy()
    for f in facets:
        col = tuple(int(c) for c in rng.integers(120, 235, 3))
        cv2.fillConvexPoly(mapimg, f.astype(np.int32), col, cv2.LINE_AA)
        cv2.polylines(mapimg, [f.astype(np.int32)], True, (90, 90, 90), 2, cv2.LINE_AA)
    mask = np.zeros((h, w), np.uint8)
    cv2.rectangle(mask, (mx0, my0), (mx1, my1), 255, -1)
    doc[mask > 0] = mapimg[mask > 0]
    for _ in range(14):
        p = rng.uniform([mx0, my0], [mx1, my1], (5, 2)).astype(np.int32)
        cv2.polylines(doc, [p], False, (20, 20, 160), 4, cv2.LINE_AA)
    river = np.array([[mx0, my0 + 300], [mx0 + 900, my0 + 1100], [mx0 + 1700, my0 + 900],
                      [mx1, my1 - 500]], np.int32)
    cv2.polylines(doc, [river], False, (200, 120, 40), 22, cv2.LINE_AA)
    for _ in range(25):
        p = rng.uniform([mx0, my0], [mx1 - 300, my1], 2).astype(int)
        cv2.putText(doc, rng.choice(words).capitalize(), tuple(int(v) for v in p),
                    cv2.FONT_HERSHEY_SIMPLEX, 1.1, (10, 10, 10), 2, cv2.LINE_AA)
    cv2.rectangle(doc, (mx0, my0), (mx1, my1), (0, 0, 0), 4)
    # chart (bottom-left)
    cx0, cy0, cx1, cy1 = int(0.05 * w), int(0.55 * h), int(0.45 * w), int(0.95 * h)
    for gx in np.linspace(cx0, cx1, 21):
        cv2.line(doc, (int(gx), cy0), (int(gx), cy1), (170, 170, 170), 1, cv2.LINE_AA)
    for gy in np.linspace(cy0, cy1, 16):
        cv2.line(doc, (cx0, int(gy)), (cx1, int(gy)), (170, 170, 170), 1, cv2.LINE_AA)
    cv2.rectangle(doc, (cx0, cy0), (cx1, cy1), (0, 0, 0), 3)
    xs = np.linspace(cx0, cx1, 400)
    for k, col in enumerate([(200, 60, 30), (30, 140, 30), (40, 40, 200)]):
        ys = cy1 - (cy1 - cy0) * (0.5 + 0.35 * np.sin(xs / (180 + 70 * k) + k) * np.cos(xs / 900))
        cv2.polylines(doc, [np.stack([xs, ys], 1).astype(np.int32)], False, col, 5, cv2.LINE_AA)
    # dark photo-like block (bottom-right) to stress illumination estimation
    px0, py0, px1, py1 = int(0.55 * w), int(0.7 * h), int(0.8 * w), int(0.93 * h)
    noise = cv2.resize(rng.uniform(0, 1, (12, 18, 3)).astype(np.float32), (px1 - px0, py1 - py0),
                       interpolation=cv2.INTER_CUBIC)
    doc[py0:py1, px0:px1] = np.clip(40 + 120 * noise, 0, 255).astype(np.uint8)
    cv2.circle(doc, (int(0.88 * w), int(0.8 * h)), 120, (0, 0, 200), 8, cv2.LINE_AA)
    return doc


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--doc-w", type=float, default=0.8)
    ap.add_argument("--doc-h", type=float, default=0.6)
    ap.add_argument("--tilt", type=float, default=8.0, help="max tilt in degrees")
    ap.add_argument("--focal-err", type=float, default=0.02, help="true focal vs. EXIF focal (relative)")
    ap.add_argument("--waves", type=float, default=0.0, help="paper wave amplitude in mm")
    ap.add_argument("--k1", type=float, default=-0.06)
    ap.add_argument("--k2", type=float, default=0.03)
    ap.add_argument("--glare", action="store_true")
    ap.add_argument("--light", type=float, default=1.0, help="strength of lighting defects")
    ap.add_argument("--exposure", type=float, default=0.12, help="exposure drift per shot")
    ap.add_argument("--overlap", type=float, default=0.35)
    ap.add_argument("--sensor", default="3000x2250")
    ap.add_argument("--doc-rot", type=float, default=0.0, help="rotation of the sheet on the table (deg)")
    ap.add_argument("--neighbor", action="store_true",
                    help="a second light sheet lies partly under the document (low contrast edge)")
    args = ap.parse_args()
    rng = np.random.default_rng(args.seed)
    os.makedirs(args.out, exist_ok=True)

    margin = 0.1 + 0.5 * max(args.doc_w, args.doc_h) * math.sin(math.radians(abs(args.doc_rot)))
    sw, sh = args.doc_w + 2 * margin, args.doc_h + 2 * margin
    W, H = int(sw * PPM), int(sh * PPM)
    table = cv2.resize(rng.uniform(0, 1, (40, 30)).astype(np.float32), (W, H), interpolation=cv2.INTER_CUBIC)
    streak = cv2.resize(rng.uniform(0, 1, (400, 1)).astype(np.float32), (W, H), interpolation=cv2.INTER_LINEAR)
    t = 0.6 * table + 0.4 * streak
    scene = np.stack([40 + 30 * t, 70 + 40 * t, 110 + 50 * t], 2).astype(np.uint8)  # brown wood
    dw, dh = int(args.doc_w * PPM), int(args.doc_h * PPM)
    doc = make_document(dw, dh, rng)
    ox, oy = int(margin * PPM), int(margin * PPM)
    if args.neighbor:
        # light gray printed sheet sticking out left of / above the document
        nb = np.full((int(0.7 * dh), int(0.5 * dw), 3), (226, 229, 230), np.uint8)
        for k in range(0, nb.shape[0], 60):
            cv2.line(nb, (0, k), (nb.shape[1], k + 200), (150, 160, 150), 2, cv2.LINE_AA)
        nx, ny = ox - int(0.06 * PPM), oy - int(0.04 * PPM)
        scene[ny:ny + nb.shape[0], nx:nx + nb.shape[1]] = nb
    # paste the (rotated) sheet around its center
    ctr = (ox + dw / 2, oy + dh / 2)
    Mi = cv2.getRotationMatrix2D(ctr, -args.doc_rot, 1.0)
    # doc pixel (x, y) -> scene: rotate (x + ox, y + oy) around ctr
    T = Mi @ np.array([[1, 0, ox], [0, 1, oy], [0, 0, 1]], np.float64)
    if args.doc_rot == 0:
        scene[oy:oy + dh, ox:ox + dw] = doc
    else:
        warped = cv2.warpAffine(doc, T, (W, H), flags=cv2.INTER_LINEAR)
        m = cv2.warpAffine(np.full((dh, dw), 255, np.uint8), T, (W, H), flags=cv2.INTER_LINEAR)
        np.copyto(scene, warped, where=(m > 127)[..., None])
        del warped, m
    cv2.imwrite(os.path.join(args.out, "gt.png"), doc)
    albedo = srgb_to_lin(np.arange(256, dtype=np.uint8)).astype(np.float32)[scene]  # LUT: no big temporaries
    del scene

    # world coordinates: meters, origin at the document's top-left corner
    def wave(X, Y):
        if args.waves <= 0:
            return 0.0
        a = args.waves / 1000.0
        return -a * (np.sin(X / 0.21 * 2 * math.pi + 0.3) * np.cos(Y / 0.33 * 2 * math.pi) * 0.7
                     + 0.6 * np.exp(-((X - 0.45) ** 2) / 0.002) )  # crease along x=0.45

    def world_light(X, Y):
        g = 1.0 - 0.35 * args.light * (X / args.doc_w) - 0.1 * args.light * (Y / args.doc_h)
        sh = 1.0 - 0.35 * args.light * np.exp(-(((X - 0.25) ** 2) + (Y - 0.45) ** 2) / (2 * 0.07 ** 2))
        return g * sh

    sw_px, sh_px = (int(v) for v in args.sensor.split("x"))
    f = 26.0 * (1 + args.focal_err) / 43.2666 * math.hypot(sw_px, sh_px)  # EXIF says 26 mm
    cxp, cyp = (sw_px - 1) / 2, (sh_px - 1) / 2
    foot_w = 0.32
    dist = foot_w * f / sw_px
    foot_h = foot_w * sh_px / sw_px
    ca, sa = abs(math.cos(math.radians(args.doc_rot))), abs(math.sin(math.radians(args.doc_rot)))
    bw, bh = args.doc_w * ca + args.doc_h * sa, args.doc_w * sa + args.doc_h * ca
    cov_w, cov_h = bw + 0.06, bh + 0.06
    step_x, step_y = foot_w * (1 - args.overlap), foot_h * (1 - args.overlap)
    cols = int(math.ceil((cov_w - foot_w) / step_x)) + 1
    rows = int(math.ceil((cov_h - foot_h) / step_y)) + 1
    sx = (cov_w - foot_w) / max(cols - 1, 1)
    sy = (cov_h - foot_h) / max(rows - 1, 1)

    # sensor pixel grid -> undistorted normalized coordinates
    uu, vv = np.meshgrid(np.arange(sw_px, dtype=np.float32), np.arange(sh_px, dtype=np.float32))
    xd, yd = (uu - cxp) / f, (vv - cyp) / f
    xn, yn = xd.copy(), yd.copy()
    for _ in range(10):
        r2 = xn * xn + yn * yn
        s = 1 + args.k1 * r2 + args.k2 * r2 * r2
        xn, yn = xd / s, yd / s
    r2img = ((uu - cxp) ** 2 + (vv - cyp) ** 2) / (0.25 * (sw_px ** 2 + sh_px ** 2))
    vignette = 1 - 0.3 * args.light * r2img - 0.05 * args.light * r2img ** 2
    phone_shadow = 1 - 0.25 * args.light * np.exp(-((uu - cxp) ** 2 + (vv - sh_px * 0.95) ** 2) / (2 * (0.3 * sh_px) ** 2))
    lamp = np.array([0.55, 0.2, -1.4])
    manifest = {"images": []}
    frng = np.random.default_rng(args.seed + 99)  # focus distance noise (separate stream)
    seq = 0
    for r in range(rows):
        cs = range(cols) if r % 2 == 0 else range(cols - 1, -1, -1)
        for c in cs:
            cx = (args.doc_w - bw) / 2 - 0.03 + foot_w / 2 + c * sx + rng.uniform(-0.015, 0.015)
            cy = (args.doc_h - bh) / 2 - 0.03 + foot_h / 2 + r * sy + rng.uniform(-0.015, 0.015)
            d = dist * rng.uniform(0.93, 1.07)
            tilt = np.radians(rng.uniform(-args.tilt, args.tilt, 2))
            roll = np.radians(rng.uniform(-4, 4))
            rvec = np.array([tilt[0], tilt[1], roll])
            R, _ = cv2.Rodrigues(rvec)
            C = np.array([cx, cy, -d])
            # camera looks at +z; its optical axis tilted by R^T
            dirs = np.stack([xn, yn, np.ones_like(xn)], -1) @ R  # (R^T n)^T = n^T R
            s_ = (0 - C[2]) / dirs[..., 2]
            X = C[0] + s_ * dirs[..., 0]
            Y = C[1] + s_ * dirs[..., 1]
            for _ in range(3):  # intersect with wavy surface z = wave(X,Y)
                z = wave(X, Y)
                s_ = (z - C[2]) / dirs[..., 2]
                X = C[0] + s_ * dirs[..., 0]
                Y = C[1] + s_ * dirs[..., 1]
            mapx = ((X + margin) * PPM).astype(np.float32)
            mapy = ((Y + margin) * PPM).astype(np.float32)
            img = cv2.remap(albedo, mapx, mapy, cv2.INTER_LINEAR, borderMode=cv2.BORDER_REFLECT)
            light = world_light(X, Y) * vignette * phone_shadow
            exp_ = 0.75 * (1 + rng.uniform(-args.exposure, args.exposure))
            wb = 1 + rng.uniform(-0.04, 0.04, 3) * (args.exposure > 0)
            img = img * (light * exp_)[..., None] * wb[None, None, :]
            if args.glare:
                Lm = np.array([lamp[0], lamp[1], -lamp[2]])  # mirrored lamp
                tt = -C[2] / (Lm[2] - C[2])
                P = C + tt * (Lm - C)
                gl = 0.9 * np.exp(-((X - P[0]) ** 2 + (Y - P[1]) ** 2) / (2 * 0.035 ** 2))
                img = img + gl[..., None]
            img = cv2.GaussianBlur(img, (0, 0), 0.6)
            img = img + rng.normal(0, 0.004, img.shape).astype(np.float32)
            out = (lin_to_srgb(img) * 255 + 0.5).astype(np.uint8)
            name = f"img_{seq:02d}.jpg"
            cv2.imwrite(os.path.join(args.out, name), out, [cv2.IMWRITE_JPEG_QUALITY, 92])
            dc = np.array([0.0, 0.0, 1.0]) @ R  # optical axis in world
            fd = (-C[2] / dc[2]) * np.linalg.norm(dc) * (1 + frng.normal(0, 0.03))
            manifest["images"].append({"path": os.path.abspath(os.path.join(args.out, name)),
                                       "focal35": 26.0, "row": r, "col": c, "seq": seq,
                                       "focusDistance": round(float(fd), 4)})
            print(f"shot {seq} r{r} c{c}", flush=True)
            seq += 1
    with open(os.path.join(args.out, "manifest.json"), "w") as fh:
        json.dump(manifest, fh, indent=1)
    with open(os.path.join(args.out, "truth.json"), "w") as fh:
        json.dump({"doc_w": args.doc_w, "doc_h": args.doc_h, "ppm": PPM, "f": f, "k1": args.k1,
                   "k2": args.k2, "rows": rows, "cols": cols}, fh)


if __name__ == "__main__":
    main()
