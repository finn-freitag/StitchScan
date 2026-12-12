package com.finnfreitag.stitchscan.capture

import android.annotation.SuppressLint
import android.content.Context
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.media.MediaActionSound
import android.util.Size
import androidx.camera.camera2.interop.Camera2Interop
import androidx.camera.camera2.interop.ExperimentalCamera2Interop
import androidx.camera.core.Camera
import androidx.camera.core.CameraSelector
import androidx.camera.core.ImageAnalysis
import androidx.camera.core.ImageCapture
import androidx.camera.core.ImageCaptureException
import androidx.camera.core.ImageProxy
import androidx.camera.core.Preview
import androidx.camera.core.resolutionselector.AspectRatioStrategy
import androidx.camera.core.resolutionselector.ResolutionSelector
import androidx.camera.core.resolutionselector.ResolutionStrategy
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.core.content.ContextCompat
import androidx.lifecycle.LifecycleOwner
import com.finnfreitag.stitchscan.NativeLib
import com.finnfreitag.stitchscan.data.CaptureMode
import com.finnfreitag.stitchscan.data.Photo
import com.finnfreitag.stitchscan.data.Scan
import com.finnfreitag.stitchscan.data.ScanStore
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicReference
import kotlin.math.hypot
import kotlin.math.max

/** What the capture UI shows. Positions are in frame units of the screen (portrait). */
data class GuideState(
    val photos: Int = 0,
    val tracking: Boolean = false,       // tracker locked onto the last photo
    val targetX: Double = 0.0,           // where the next photo's center is, relative to the view center
    val targetY: Double = 0.0,
    val hasTarget: Boolean = false,
    val onTarget: Boolean = false,
    val steady: Boolean = false,
    val sharp: Boolean = true,
    val overlap: Double = 0.0,           // with the last photo
    val heightCm: Double = 0.0,          // live camera height from calibrated focus, 0 = unknown
    val message: String = "",
    val capturing: Boolean = false,
    val finished: Boolean = false,       // grid complete
    val lastError: String? = null,
)

/**
 * Drives CameraX for a scan: preview, full resolution capture with metadata,
 * and live guidance from the native tracker (motion relative to the last photo).
 */
@SuppressLint("UnsafeOptInUsageError")
@ExperimentalCamera2Interop
class CaptureController(
    private val context: Context,
    private val store: ScanStore,
    scanId: String,
    private val specs: CameraSpecs,
    private val plan: GridPlan?,
    private val overlapTarget: Double,   // fraction, e.g. 0.4
    private val autoCapture: Boolean,
) {
    private var scan: Scan = store.get(scanId)!!
    private val _state = MutableStateFlow(GuideState(photos = scan.photos.size))
    val state: StateFlow<GuideState> = _state

    private val analysisExecutor = Executors.newSingleThreadExecutor()
    private var tracker = 0L
    private var camera: Camera? = null
    private var imageCapture: ImageCapture? = null
    private val focusDiopters = AtomicReference(0f)
    private val sound = MediaActionSound().apply { load(MediaActionSound.SHUTTER_CLICK) }

    @Volatile private var needKeyframe = scan.photos.isNotEmpty()  // resume: track against the next frame
    @Volatile private var restoreKeyframe = false
    private class Key(val buf: java.nio.ByteBuffer, val w: Int, val h: Int)
    private val keyStack = ArrayDeque<Key>()          // keyframe per photo (analysis resolution)
    @Volatile private var busy = false
    private var lastCaptureAt = 0L
    private val recent = ArrayDeque<DoubleArray>()   // recent (x, y) positions for steadiness
    private val sharpHist = ArrayDeque<Double>()
    private var steadySince = 0L

    fun bind(owner: LifecycleOwner, previewView: PreviewView) {
        val providerFuture = ProcessCameraProvider.getInstance(context)
        providerFuture.addListener({
            val provider = providerFuture.get()
            val previewBuilder = Preview.Builder()
                .setResolutionSelector(
                    ResolutionSelector.Builder()
                        .setAspectRatioStrategy(AspectRatioStrategy.RATIO_4_3_FALLBACK_AUTO_STRATEGY).build()
                )
            Camera2Interop.Extender(previewBuilder).setSessionCaptureCallback(object : CameraCaptureSession.CaptureCallback() {
                override fun onCaptureCompleted(session: CameraCaptureSession, request: CaptureRequest, result: TotalCaptureResult) {
                    result.get(CaptureResult.LENS_FOCUS_DISTANCE)?.let { focusDiopters.set(it) }
                }
            })
            val preview = previewBuilder.build().also { it.surfaceProvider = previewView.surfaceProvider }

            imageCapture = ImageCapture.Builder()
                .setCaptureMode(ImageCapture.CAPTURE_MODE_MAXIMIZE_QUALITY)
                .setJpegQuality(95)
                .setResolutionSelector(
                    ResolutionSelector.Builder()
                        .setAspectRatioStrategy(AspectRatioStrategy.RATIO_4_3_FALLBACK_AUTO_STRATEGY)
                        .setResolutionStrategy(ResolutionStrategy.HIGHEST_AVAILABLE_STRATEGY)
                        .build()
                )
                .setTargetRotation(previewView.display?.rotation ?: android.view.Surface.ROTATION_0)
                .build()

            val analysis = ImageAnalysis.Builder()
                .setResolutionSelector(
                    ResolutionSelector.Builder()
                        .setAspectRatioStrategy(AspectRatioStrategy.RATIO_4_3_FALLBACK_AUTO_STRATEGY)
                        .setResolutionStrategy(
                            ResolutionStrategy(Size(640, 480), ResolutionStrategy.FALLBACK_RULE_CLOSEST_HIGHER_THEN_LOWER)
                        ).build()
                )
                .setBackpressureStrategy(ImageAnalysis.STRATEGY_KEEP_ONLY_LATEST)
                .build()
            analysis.setAnalyzer(analysisExecutor) { analyze(it) }

            provider.unbindAll()
            camera = provider.bindToLifecycle(owner, CameraSelector.DEFAULT_BACK_CAMERA, preview, imageCapture, analysis)
        }, ContextCompat.getMainExecutor(context))
    }

    fun release() {
        analysisExecutor.execute {
            if (tracker != 0L) NativeLib.trackerDestroy(tracker)
            tracker = 0L
        }
        analysisExecutor.shutdown()
        sound.release()
    }

    fun setTorch(on: Boolean) {
        camera?.cameraControl?.enableTorch(on)
    }

    // ------------------------------------------------------------------ analysis

    private fun analyze(img: ImageProxy) {
        try {
            if (tracker == 0L) tracker = NativeLib.trackerCreate()
            val plane = img.planes[0]
            val buf = plane.buffer
            val w = img.width
            val h = img.height
            val stride = plane.rowStride
            val rot = img.imageInfo.rotationDegrees
            val sharp = NativeLib.sharpness(buf, w, h, stride)
            sharpHist.addLast(sharp)
            while (sharpHist.size > 45) sharpHist.removeFirst()
            val sharpOk = sharp >= 0.55 * (sharpHist.maxOrNull() ?: sharp)

            val dist = focusDiopters.get().let { d -> if (specs.focusCalibrated && d > 0.05f) 100.0 / d else 0.0 }

            if (restoreKeyframe) {
                restoreKeyframe = false
                if (keyStack.isNotEmpty()) keyStack.removeLast()
                keyStack.lastOrNull()?.let { NativeLib.trackerSetKeyframe(tracker, it.buf, it.w, it.h, it.w) }
                    ?: run { needKeyframe = scan.photos.isNotEmpty() }
                recent.clear()
            }
            if (needKeyframe) {
                NativeLib.trackerSetKeyframe(tracker, buf, w, h, stride)
                // keep a compact copy for undo
                val copy = java.nio.ByteBuffer.allocateDirect(w * h)
                for (y in 0 until h) {
                    val src = buf.duplicate()
                    src.position(y * stride)
                    src.limit(y * stride + w)
                    copy.put(src)
                }
                copy.rewind()
                keyStack.addLast(Key(copy, w, h))
                while (keyStack.size > 400) keyStack.removeFirst()
                needKeyframe = false
                recent.clear()
            }
            val photos = scan.photos.size
            if (photos == 0) {
                // first photo: no tracking yet, just steadiness from sharpness
                val msg = if (plan != null) "Start at the top-left corner of the paper (corner in the top-left of the view)" +
                    heightHint(dist) else "Take the first photo" + heightHint(dist)
                _state.value = _state.value.copy(photos = 0, tracking = false, hasTarget = false, sharp = sharpOk,
                    heightCm = dist, message = msg)
                return
            }
            val out = DoubleArray(5)
            val ok = NativeLib.trackerTrack(tracker, buf, w, h, stride, out)
            if (!ok) {
                recent.clear()
                steadySince = 0
                _state.value = _state.value.copy(photos = photos, tracking = false, hasTarget = false, onTarget = false,
                    steady = false, sharp = sharpOk, heightCm = dist,
                    message = "Lost track – move back towards the last photo")
                return
            }
            // sensor frame -> upright screen frame
            val (mx, my) = when (rot) {
                90 -> Pair(-out[1], out[0])
                180 -> Pair(-out[0], -out[1])
                270 -> Pair(out[1], -out[0])
                else -> Pair(out[0], out[1])
            }
            val overlap = out[3]
            recent.addLast(doubleArrayOf(mx, my))
            while (recent.size > 6) recent.removeFirst()
            var spread = 0.0
            for (a in recent) spread = max(spread, hypot(a[0] - mx, a[1] - my))
            val steadyNow = recent.size >= 4 && spread < 0.012
            val now = System.currentTimeMillis()
            if (steadyNow) { if (steadySince == 0L) steadySince = now } else steadySince = 0L
            val steady = steadyNow && now - steadySince > 250

            var hasTarget = false
            var tx = 0.0
            var ty = 0.0
            var onTarget = false
            var finished = false
            var msg: String
            when {
                plan != null && scan.mode == CaptureMode.GRID -> {
                    if (photos >= plan.count) {
                        finished = true
                        msg = "Grid complete – tap Finish (or add extra photos)"
                    } else {
                        val (pr, pc) = GridPlan.cellAt(photos - 1, plan.cols)
                        val (nr, nc) = GridPlan.cellAt(photos, plan.cols)
                        val wantX = (nc - pc) * plan.stepX
                        val wantY = (nr - pr) * plan.stepY
                        tx = wantX - mx
                        ty = wantY - my
                        hasTarget = true
                        val err = hypot(tx, ty)
                        onTarget = err < 0.05
                        msg = when {
                            onTarget && !steady -> "Hold still…"
                            onTarget -> "Hold still…"
                            else -> "Move to the circle (row ${nr + 1}, column ${nc + 1})"
                        } + heightHint(dist)
                    }
                }
                scan.mode == CaptureMode.SWEEP -> {
                    onTarget = overlap <= overlapTarget + 0.08
                    msg = if (onTarget) "Hold still…" else "Move slowly across the paper – photos are taken automatically"
                    if (overlap < overlapTarget - 0.12) msg = "Too fast – move back a little"
                }
                else -> {
                    onTarget = overlap in 0.25..0.75
                    msg = when {
                        overlap < 0.25 -> "Too little overlap with the last photo – move back"
                        overlap > 0.75 -> "Move further to cover new area"
                        else -> "Good overlap – take the photo"
                    } + heightHint(dist)
                }
            }
            _state.value = _state.value.copy(photos = photos, tracking = true, targetX = tx, targetY = ty,
                hasTarget = hasTarget, onTarget = onTarget, steady = steady, sharp = sharpOk, overlap = overlap,
                heightCm = dist, message = msg, finished = finished)

            val auto = (autoCapture && scan.mode == CaptureMode.GRID) || scan.mode == CaptureMode.SWEEP
            if (auto && onTarget && steady && sharpOk && !finished && !busy && now - lastCaptureAt > 900) {
                capture()
            }
        } catch (e: Exception) {
            _state.value = _state.value.copy(lastError = e.message)
        } finally {
            img.close()
        }
    }

    private fun heightHint(distCm: Double): String {
        if (plan == null || distCm <= 0) return ""
        val target = plan.heightCm
        return when {
            distCm > target * 1.2 -> "\nMove closer (${distCm.toInt()} cm, aim for ${target.toInt()} cm)"
            distCm < target * 0.8 -> "\nMove higher (${distCm.toInt()} cm, aim for ${target.toInt()} cm)"
            else -> ""
        }
    }

    // ------------------------------------------------------------------ capture

    fun capture() {
        val ic = imageCapture ?: return
        if (busy) return
        busy = true
        lastCaptureAt = System.currentTimeMillis()
        _state.value = _state.value.copy(capturing = true)
        val seq = scan.photos.size
        val (row, col) = if (plan != null && scan.mode == CaptureMode.GRID && seq < plan.count)
            GridPlan.cellAt(seq, plan.cols) else Pair(-1, -1)
        val name = "%03d.jpg".format(seq)
        val file = File(store.photoDir(scan.id), name)
        val focus = focusDiopters.get().let { d -> if (specs.focusCalibrated && d > 0.05f) 1.0 / d else 0.0 }
        sound.play(MediaActionSound.SHUTTER_CLICK)
        ic.takePicture(ImageCapture.OutputFileOptions.Builder(file).build(), ContextCompat.getMainExecutor(context),
            object : ImageCapture.OnImageSavedCallback {
                override fun onImageSaved(output: ImageCapture.OutputFileResults) {
                    val p = Photo(name, row, col, seq, specs.focal35, focus)
                    scan = store.update(scan.id) { it.copy(photos = it.photos + p) } ?: scan
                    needKeyframe = true
                    busy = false
                    _state.value = _state.value.copy(photos = scan.photos.size, capturing = false, lastError = null)
                }

                override fun onError(exception: ImageCaptureException) {
                    busy = false
                    _state.value = _state.value.copy(capturing = false, lastError = "Capture failed: ${exception.message}")
                }
            })
    }

    /** Removes the last photo; tracking continues against the frame at that time. */
    fun undo() {
        if (busy || scan.photos.isEmpty()) return
        val last = scan.photos.last()
        File(store.photoDir(scan.id), last.file).delete()
        scan = store.update(scan.id) { it.copy(photos = it.photos.dropLast(1)) } ?: scan
        // track against the previous photo again
        restoreKeyframe = true
        _state.value = _state.value.copy(photos = scan.photos.size, finished = false)
    }

    fun tapToFocus(previewView: PreviewView, x: Float, y: Float) {
        val cam = camera ?: return
        val point = previewView.meteringPointFactory.createPoint(x, y)
        cam.cameraControl.startFocusAndMetering(androidx.camera.core.FocusMeteringAction.Builder(point).build())
    }
}
