"""StitchScan processing server.

Runs the same C++ pipeline as the app (stitchscan-cli) on a more powerful
machine. The app uploads the photos, starts the job, polls the status and
downloads the result.

API (all JSON unless noted; optional bearer token via STITCHSCAN_TOKEN):
  GET    /api/info                          server name, version, limits
  POST   /api/jobs                          body: manifest -> {id, missing}
  PUT    /api/jobs/{id}/images/{name}       raw image bytes (idempotent, retryable)
  POST   /api/jobs/{id}/start               queue analysis + render
  GET    /api/jobs/{id}                     status, progress, results
  POST   /api/jobs/{id}/render              body: render options -> re-render only
  GET    /api/jobs/{id}/result              image file (jpg/png)
  GET    /api/jobs/{id}/preview             small preview jpg
  GET    /api/jobs/{id}/tiles               tile pyramid pack (.sstp) for the app's deep zoom viewer
  DELETE /api/jobs/{id}

Manifest:
  {"images": [{"name": "001.jpg", "focal35": 26, "row": 0, "col": 0, "seq": 0,
               "focusDistance": 0.42}, ...],
   "options": {...analyze options...},
   "render": {"mode": "true"|"scan", "scale": 1, "maxMegapixels": 0, "format": "jpg"|"png",
              "quality": 93, "widthMM": 0, "rotate": 0, "crop": true}}
"""
import json
import os
import queue
import re
import shutil
import subprocess
import threading
import time
import uuid
from pathlib import Path

from fastapi import Depends, FastAPI, HTTPException, Request
from fastapi.responses import FileResponse, JSONResponse

DATA = Path(os.environ.get("STITCHSCAN_DATA", "/data"))
CLI = os.environ.get("STITCHSCAN_CLI", "stitchscan-cli")
TOKEN = os.environ.get("STITCHSCAN_TOKEN", "")
TTL_H = float(os.environ.get("STITCHSCAN_JOB_TTL_HOURS", "48"))
MAX_IMAGES = int(os.environ.get("STITCHSCAN_MAX_IMAGES", "300"))
MAX_IMAGE_MB = int(os.environ.get("STITCHSCAN_MAX_IMAGE_MB", "60"))
CACHE_MB = int(os.environ.get("STITCHSCAN_CACHE_MB", "1024"))
THREADS = int(os.environ.get("STITCHSCAN_THREADS", "0"))
NAME_RE = re.compile(r"^[A-Za-z0-9_.-]{1,80}$")
ID_RE = re.compile(r"^[a-f0-9]{32}$")

app = FastAPI(title="StitchScan server")
jobs_lock = threading.Lock()
work: "queue.Queue[tuple[str, str]]" = queue.Queue()


def version() -> str:
    try:
        return subprocess.run([CLI, "version"], capture_output=True, text=True, timeout=10).stdout.strip()
    except Exception:
        return "unknown"


VERSION = version()


def auth(request: Request):
    if not TOKEN:
        return
    h = request.headers.get("authorization", "")
    if h != f"Bearer {TOKEN}":
        raise HTTPException(401, "invalid or missing token")


def job_dir(jid: str) -> Path:
    if not ID_RE.match(jid):
        raise HTTPException(404, "no such job")
    d = DATA / "jobs" / jid
    if not d.is_dir():
        raise HTTPException(404, "no such job")
    return d


def load(d: Path) -> dict:
    return json.loads((d / "job.json").read_text())


def save(d: Path, job: dict):
    tmp = d / "job.json.tmp"
    tmp.write_text(json.dumps(job))
    tmp.replace(d / "job.json")


def update(d: Path, **kw):
    with jobs_lock:
        job = load(d)
        job.update(kw)
        job["updated"] = time.time()
        save(d, job)
        return job


def missing(d: Path, job: dict) -> list:
    return [im["name"] for im in job["manifest"]["images"] if not (d / "images" / im["name"]).is_file()]


def public(job: dict, d: Path) -> dict:
    out = {k: job.get(k) for k in ("id", "state", "progress", "stage", "error", "analyze", "render",
                                   "created", "updated")}
    out["missing"] = missing(d, job) if job["state"] == "uploading" else []
    out["queuePosition"] = job.get("queuePosition")
    return out


@app.get("/healthz")
def healthz():
    return {"ok": True}


@app.get("/api/info")
def info(_=Depends(auth)):
    return {"name": "StitchScan server", "version": VERSION, "api": 1, "maxImages": MAX_IMAGES,
            "maxImageMB": MAX_IMAGE_MB, "features": ["tiles"]}


@app.post("/api/jobs")
async def create(request: Request, _=Depends(auth)):
    try:
        manifest = await request.json()
        images = manifest["images"]
        assert isinstance(images, list) and 2 <= len(images) <= MAX_IMAGES
        names = set()
        for im in images:
            assert NAME_RE.match(im["name"]) and im["name"] not in names
            names.add(im["name"])
    except Exception:
        raise HTTPException(400, f"invalid manifest (2..{MAX_IMAGES} images with unique simple names)")
    jid = uuid.uuid4().hex
    d = DATA / "jobs" / jid
    (d / "images").mkdir(parents=True)
    now = time.time()
    job = {"id": jid, "state": "uploading", "progress": 0, "stage": "", "error": "", "analyze": None,
           "render": None, "created": now, "updated": now, "manifest": manifest}
    save(d, job)
    return {"id": jid, "missing": [im["name"] for im in images]}


@app.put("/api/jobs/{jid}/images/{name}")
async def upload(jid: str, name: str, request: Request, _=Depends(auth)):
    d = job_dir(jid)
    job = load(d)
    if job["state"] != "uploading":
        raise HTTPException(409, "job already started")
    if name not in {im["name"] for im in job["manifest"]["images"]}:
        raise HTTPException(404, "image not in manifest")
    tmp = d / "images" / (name + ".part")
    size = 0
    with open(tmp, "wb") as fh:
        async for chunk in request.stream():
            size += len(chunk)
            if size > MAX_IMAGE_MB << 20:
                fh.close()
                tmp.unlink(missing_ok=True)
                raise HTTPException(413, "image too large")
            fh.write(chunk)
    if size == 0:
        tmp.unlink(missing_ok=True)
        raise HTTPException(400, "empty body")
    tmp.replace(d / "images" / name)
    return {"ok": True, "missing": missing(d, job)}


@app.post("/api/jobs/{jid}/start")
def start(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    with jobs_lock:
        job = load(d)
        if job["state"] != "uploading":
            raise HTTPException(409, "job already started")
        m = missing(d, job)
        if m:
            raise HTTPException(409, {"error": "images missing", "missing": m})
        job.update(state="queued", stage="Waiting", progress=0, updated=time.time())
        save(d, job)
    work.put((jid, "full"))
    return public(job, d)


@app.post("/api/jobs/{jid}/render")
async def rerender(jid: str, request: Request, _=Depends(auth)):
    d = job_dir(jid)
    try:
        opts = await request.json()
        assert isinstance(opts, dict)
    except Exception:
        raise HTTPException(400, "invalid render options")
    with jobs_lock:
        job = load(d)
        if job["state"] not in ("done", "error") or not (d / "align.json").is_file():
            raise HTTPException(409, "job has no finished analysis")
        job["manifest"]["render"] = opts
        job.update(state="queued", stage="Waiting", progress=0, error="", updated=time.time())
        save(d, job)
    work.put((jid, "render"))
    return public(job, d)


@app.get("/api/jobs/{jid}")
def status(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    job = load(d)
    if job["state"] == "queued":
        job["queuePosition"] = sum(1 for j, _k in list(work.queue) if j != jid) + 1
    return public(job, d)


@app.get("/api/jobs/{jid}/result")
def result(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    job = load(d)
    r = job.get("render") or {}
    f = d / r.get("file", "-")
    if job["state"] != "done" or not f.is_file():
        raise HTTPException(404, "no result yet")
    return FileResponse(f, filename=f"stitchscan.{f.suffix[1:]}")


@app.get("/api/jobs/{jid}/tiles")
def tiles(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    job = load(d)
    f = d / "result.sstp"
    if job["state"] != "done" or not f.is_file():
        raise HTTPException(404, "no tiles")
    return FileResponse(f, media_type="application/octet-stream", filename="result.sstp")


@app.get("/api/jobs/{jid}/preview")
def preview(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    for name in ("result_preview.jpg", "analyze_preview.jpg"):
        if (d / name).is_file():
            return FileResponse(d / name, media_type="image/jpeg")
    raise HTTPException(404, "no preview yet")


@app.delete("/api/jobs/{jid}")
def delete(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    shutil.rmtree(d, ignore_errors=True)
    return {"ok": True}


@app.exception_handler(HTTPException)
async def http_error(_request, exc: HTTPException):
    body = exc.detail if isinstance(exc.detail, dict) else {"error": exc.detail}
    return JSONResponse(body, status_code=exc.status_code)


# ---------------------------------------------------------------- worker

def run_cli(d: Path, args: list, lo: float, hi: float) -> dict:
    """Runs the CLI, maps its progress to [lo, hi] and returns the RESULT json."""
    p = subprocess.Popen([CLI] + args, cwd=d, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    result = None
    last = 0.0
    for line in p.stdout:
        if line.startswith("PROGRESS "):
            parts = line.rstrip("\n").split(" ", 2)
            try:
                f = float(parts[1])
            except ValueError:
                continue
            now = time.time()
            if now - last > 0.5:
                update(d, progress=lo + (hi - lo) * f, stage=parts[2] if len(parts) > 2 else "")
                last = now
        elif line.startswith("RESULT "):
            try:
                result = json.loads(line[7:])
            except ValueError:
                pass
    err = p.stderr.read()
    p.wait()
    if result is None:
        tail = err.strip().splitlines()[-3:]
        if p.returncode < 0 or p.returncode == 137:
            msg = "Processing was stopped (out of memory?). Try a smaller output size."
        else:
            msg = "Processing failed: " + (" ".join(tail) or f"exit code {p.returncode}")
        result = {"ok": False, "error": msg}
    return result


def render_args(opts: dict) -> tuple:
    fmt = "png" if opts.get("format") == "png" else "jpg"
    out = f"result.{fmt}"
    args = ["render", "--alignment", "align.json", "--out", out, "--preview", "result_preview.jpg",
            "--tiles", "result.sstp",
            "--mode", "scan" if opts.get("mode") == "scan" else "true", "--cache-mb", str(CACHE_MB)]
    for key, flag, typ in (("scale", "--scale", float), ("maxMegapixels", "--max-mp", float),
                           ("quality", "--quality", int), ("rotate", "--rotate", int),
                           ("widthMM", "--width-mm", float)):
        if opts.get(key) is not None:
            args += [flag, str(typ(opts[key]))]
    if opts.get("crop") is False:
        args.append("--no-crop")
    if THREADS:
        args += ["--threads", str(THREADS)]
    return args, out


def process(jid: str, kind: str):
    d = DATA / "jobs" / jid
    if not d.is_dir():
        return
    job = update(d, state="running", stage="Starting", progress=0)
    m = job["manifest"]
    try:
        if kind == "full":
            imgs = []
            for im in m["images"]:
                e = {"path": str((d / "images" / im["name"]).resolve())}
                for k in ("focal35", "focalPx", "row", "col", "seq", "focusDistance"):
                    if im.get(k) is not None:
                        e[k] = im[k]
                imgs.append(e)
            opts = dict(m.get("options") or {})
            if THREADS and "threads" not in opts:
                opts["threads"] = THREADS
            (d / "cli_manifest.json").write_text(json.dumps({"images": imgs, "options": opts}))
            for f in ("result.jpg", "result.png", "result_preview.jpg", "result.sstp"):
                (d / f).unlink(missing_ok=True)
            a = run_cli(d, ["analyze", "--manifest", "cli_manifest.json", "--alignment", "align.json",
                            "--preview", "analyze_preview.jpg"], 0.0, 0.6)
            update(d, analyze=a)
            if not a.get("ok"):
                update(d, state="error", error=a.get("error") or "analysis failed", stage="")
                return
            lo = 0.6
        else:
            lo = 0.0
        args, out = render_args(m.get("render") or {})
        for f in ("result.jpg", "result.png"):
            if f != out:
                (d / f).unlink(missing_ok=True)
        (d / "result.sstp").unlink(missing_ok=True)
        r = run_cli(d, args, lo, 1.0)
        r["file"] = out
        if r.get("ok"):
            update(d, render=r, state="done", progress=1.0, stage="Done", error="")
        else:
            update(d, render=r, state="error", error=r.get("error") or "render failed", stage="")
    except Exception as ex:  # keep the worker alive
        update(d, state="error", error=f"internal error: {ex}", stage="")


def worker():
    while True:
        jid, kind = work.get()
        try:
            process(jid, kind)
        finally:
            work.task_done()


def janitor():
    while True:
        cutoff = time.time() - TTL_H * 3600
        for d in (DATA / "jobs").glob("*"):
            try:
                if load(d)["updated"] < cutoff:
                    shutil.rmtree(d, ignore_errors=True)
            except Exception:
                if d.stat().st_mtime < cutoff:
                    shutil.rmtree(d, ignore_errors=True)
        time.sleep(1800)


@app.on_event("startup")
def startup():
    (DATA / "jobs").mkdir(parents=True, exist_ok=True)
    # jobs interrupted by a restart: requeue
    for d in sorted((DATA / "jobs").glob("*")):
        try:
            job = load(d)
        except Exception:
            continue
        if job["state"] in ("queued", "running"):
            kind = "render" if (job.get("analyze") or {}).get("ok") and (d / "align.json").is_file() else "full"
            work.put((job["id"], kind))
    threading.Thread(target=worker, daemon=True).start()
    threading.Thread(target=janitor, daemon=True).start()
