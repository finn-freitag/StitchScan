# StitchScan

Scan documents that are too large for any scanner — maps, plans, posters,
drawings — with your Android phone. You photograph the sheet in parts,
StitchScan stitches the photos into one flat, straight, evenly lit image
at real-world size.

- **Guided capture**: the app plans a grid of photos for the size of the sheet and the
  resolution you want, shows where to point the camera next and takes the photos
  automatically. Free and sweep modes are available too.
- **True orthographic result**: camera poses, lens distortion and the 3D shape of the
  paper (waves, creases, curl) are estimated, so the result has no perspective or
  parallax distortion and no double lines in the overlaps.
- **Even light**: shadows, light gradients, vignetting and glare are removed. Choose
  between true colors and a "scan look" with white paper.
- **Straight and complete**: the sheet is detected, rotated straight and cropped with a
  small margin, even if it lies crooked, partly on another sheet or has bent edges.
- **Output**: JPEG or PNG, PDF at the real paper size, and a deep zoom viewer in the app
  that stays fast with images of 100+ megapixels.
- **Runs on the phone**, or optionally on your own server for large scans.

## Install

Download the APK from the [latest release](../../releases/latest) and install it
(Android 10 or newer). Updates install over the previous version.

## Taking good photos

1. Lay the sheet as flat as possible on a contrasting surface (a darker table or floor).
2. *New scan* → enter the approximate size of the sheet (a little larger is fine).
3. Hold the phone parallel to the paper at the height the app shows and follow the
   guide. Include all edges and corners of the sheet.
4. Even, diffuse light is best; the app removes shadows and glare, but cannot recover
   what is completely washed out in every photo.

If a result is not good, *Stitch again from the photos* re-runs the full processing
with the same photos (for example after an app or server update).

## Processing on your own server (optional)

The server runs the same C++ pipeline as the app, only faster and without the memory
limits of a phone. The app uploads the photos, the server stitches them, the app
downloads the result.

A ready-made image (linux/amd64) is published for every release. Create a
`docker-compose.yml`:

```yaml
services:
  stitchscan:
    image: ghcr.io/finn-freitag/stitchscan-server:latest
    restart: unless-stopped
    ports:
      - "8080:8080"
    environment:
      STITCHSCAN_TOKEN: change-me # choose a long random token
    volumes:
      - stitchscan-data:/data

volumes:
  stitchscan-data:
```

Start it, and later update it, in the same folder:

```sh
docker compose up -d                          # start
docker compose pull && docker compose up -d   # update
```

Put it behind an HTTPS reverse proxy, then enter the URL and token in the app under
*Settings → Server*. With *Processing: Automatic* the app uses the server when it is
reachable and the phone otherwise.

These variables can be set under `environment`:

| Variable | Default | Meaning |
|---|---|---|
| `STITCHSCAN_TOKEN` | *(empty)* | Bearer token required by the API (empty = no auth) |
| `STITCHSCAN_DATA` | `/data` | Job storage |
| `STITCHSCAN_JOB_TTL_HOURS` | `48` | Jobs are deleted after this time |
| `STITCHSCAN_MAX_IMAGES` | `300` | Photos per job |
| `STITCHSCAN_MAX_IMAGE_MB` | `60` | Size per photo |
| `STITCHSCAN_CACHE_MB` | `1024` | Source image cache while rendering |
| `STITCHSCAN_THREADS` | `0` | Worker threads (0 = all cores) |

Memory: about 2 GB for ~40 photos, 3–4 GB for 100+ photos at full resolution.
The HTTP API is documented at the top of [`server/app.py`](server/app.py).

## How it works

1. **Registration** – SIFT features in every photo, pairwise matching with geometric
   verification.
2. **Bundle adjustment** – camera poses, focal length and lens distortion on a plane
   model, then a height field for the relief of the paper.
3. **Deghosting** – every overlapping pair is compared densely (block-wise phase
   correlation); a per-photo deformation mesh removes the remaining misalignment of
   bent or slightly moving paper.
4. **Photometry** – per-photo gains and vignetting, glare maps, and the world
   illumination field, which is divided out.
5. **Layout** – document detection (robust straight-edge fit), rotation and crop.
6. **Rendering** – tiled, memory-bounded blending. Where photos still disagree locally,
   only the best one is used instead of averaging, so content never appears twice.
   Optionally writes a tile pyramid for the viewer.

## Building

**Core and command line tool** (C++17, OpenCV 4):

```sh
cmake -S core -B core/build -DCMAKE_BUILD_TYPE=Release
cmake --build core/build -j
core/build/stitchscan-cli analyze --manifest manifest.json --alignment align.json --preview preview.jpg
core/build/stitchscan-cli render  --alignment align.json --out result.png --tiles result.sstp
```

The manifest lists the photos: `{"images": [{"path": "001.jpg", "focal35": 26}, ...]}`.

**Android app**: `android/` (Kotlin, Jetpack Compose, CameraX; the core is built with
the NDK and OpenCV from Maven). `gradle assembleRelease` in `android/`; CI builds signed
APKs on every push and publishes releases for `v*` tags.

**Server image**: only needed for your own changes, otherwise use the
[published image](#processing-on-your-own-server-optional).

```sh
docker build -f server/Dockerfile -t stitchscan-server .
```

## Tests

`tools/synth.py` renders synthetic scans (perspective, lens distortion, paper waves,
uneven light, glare, a rotated sheet on another sheet), `tools/evaluate.py` compares a
result with the ground truth, `tools/ci_check.py` runs both with limits:

```sh
python3 tools/synth.py --out /tmp/rot --seed 5 --doc-rot 9 --neighbor --k1 0 --k2 0
python3 tools/ci_check.py /tmp/rot:0.8:4.0:doc
```

## Repository layout

| Path | Contents |
|---|---|
| `core/` | Stitching pipeline (library + `stitchscan-cli`) |
| `android/` | Android app |
| `server/` | FastAPI processing server, Dockerfile |
| `tools/` | Synthetic test data, evaluation, CI checks |
