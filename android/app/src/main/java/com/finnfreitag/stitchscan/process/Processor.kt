package com.finnfreitag.stitchscan.process

import android.app.ActivityManager
import android.content.Context
import com.finnfreitag.stitchscan.NativeLib
import com.finnfreitag.stitchscan.data.AppSettings
import com.finnfreitag.stitchscan.data.ProcessingTarget
import com.finnfreitag.stitchscan.data.Scan
import com.finnfreitag.stitchscan.data.ScanState
import com.finnfreitag.stitchscan.data.ScanStore
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException

data class JobProgress(val scanId: String, val fraction: Double, val stage: String, val where: String)

/**
 * Runs analysis + rendering of a scan, on the device (JNI) or on the
 * configured server. Called from [ProcessingService] on a worker thread.
 */
class Processor(private val context: Context, private val store: ScanStore) {
    companion object {
        /** Deep zoom tile pack of the result (see ui/TilePack.kt). */
        const val TILES_FILE = "result.sstp"
    }

    private val _progress = MutableStateFlow<JobProgress?>(null)
    val progress: StateFlow<JobProgress?> = _progress

    @Volatile var cancelRequested = false

    private fun report(id: String, f: Double, stage: String, where: String): Boolean {
        _progress.value = JobProgress(id, f.coerceIn(0.0, 1.0), stage, where)
        return !cancelRequested
    }

    fun clear() {
        _progress.value = null
    }

    /** full = analyze + render, otherwise re-render only (after changing look/format/rotation). */
    fun run(scanId: String, full: Boolean, settings: AppSettings) {
        cancelRequested = false
        var scan = store.get(scanId) ?: return
        scan = store.update(scanId) { it.copy(state = ScanState.PROCESSING, error = null) } ?: return
        try {
            val useServer = when (settings.processing) {
                ProcessingTarget.DEVICE -> false
                ProcessingTarget.SERVER -> {
                    if (!settings.serverConfigured) throw IOException("No server configured (Settings → Server).")
                    true
                }
                ProcessingTarget.AUTO -> settings.serverConfigured && runCatching {
                    report(scanId, 0.0, "Contacting server", "server")
                    ServerClient(settings.serverUrl, settings.serverToken).info()
                }.isSuccess
            }
            if (useServer) runServer(scan, full, settings) else runDevice(scan, full || !File(store.dir(scanId), "align.json").exists() || scan.processedOn == "server", settings)
        } catch (e: Exception) {
            val msg = if (cancelRequested) "Cancelled." else (e.message ?: e.toString())
            store.update(scanId) { it.copy(state = if (it.resultFile != null && !full) ScanState.DONE else ScanState.FAILED, error = msg) }
        } finally {
            clear()
        }
    }

    // ------------------------------------------------------------------ device

    private fun totalRamMB(): Long {
        val am = context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
        val mi = ActivityManager.MemoryInfo()
        am.getMemoryInfo(mi)
        return mi.totalMem / (1 shl 20)
    }

    private fun analyzeOptions(s: AppSettings) = JSONObject().apply {
        put("estimateRelief", s.correctRelief)
        put("meshDeghost", s.correctRelief)
        put("glareRemoval", s.removeGlare)
        put("flattenIllumination", s.flattenLight)
        put("autoCrop", s.autoCrop)
        put("autoStraighten", s.autoStraighten)
    }

    private fun manifest(scan: Scan, s: AppSettings, absolute: Boolean): JSONObject {
        val imgs = JSONArray()
        for (p in scan.photos) {
            imgs.put(JSONObject().apply {
                if (absolute) put("path", store.photoFile(scan, p).absolutePath) else put("name", p.file)
                if (p.focal35 > 0) put("focal35", p.focal35)
                if (p.row >= 0) { put("row", p.row); put("col", p.col) }
                if (p.seq >= 0) put("seq", p.seq)
                if (p.focusDistance > 0) put("focusDistance", p.focusDistance)
            })
        }
        return JSONObject().put("images", imgs).put("options", analyzeOptions(s))
    }

    private fun renderOptions(scan: Scan, s: AppSettings) = JSONObject().apply {
        put("mode", scan.colorMode.key)
        put("format", scan.format.ext)
        put("quality", s.jpegQuality)
        put("rotate", scan.rotate)
        put("crop", scan.crop)
        put("sharpen", s.sharpenScanLook)
        if (scan.knownWidthMM > 0) put("widthMM", scan.knownWidthMM)
    }

    private fun runDevice(scan0: Scan, full: Boolean, s: AppSettings) {
        val id = scan0.id
        val dir = store.dir(id)
        val align = File(dir, "align.json")
        val where = "device"
        var analyzeRes: JSONObject? = scan0.result?.optJSONObject("analyze")
        if (full) {
            for (f in listOf("result.jpg", "result.png", "result_preview.jpg", TILES_FILE, "align.json")) File(dir, f).delete()
            val r = NativeLib.analyze(manifest(scan0, s, true).toString(), align.absolutePath,
                File(dir, "analyze_preview.jpg").absolutePath) { f, st -> report(id, f * 0.55, st, where) }
            analyzeRes = JSONObject(r)
            if (!analyzeRes.optBoolean("ok")) throw IOException(analyzeRes.optString("error").ifBlank { "Analysis failed." })
        }
        val scan = store.get(id) ?: return
        val ram = totalRamMB()
        val autoMp = (ram / 1024.0 * 28).coerceIn(40.0, 300.0)
        val opts = renderOptions(scan, s).apply {
            val out = File(dir, "result.${scan.format.ext}")
            put("out", out.absolutePath)
            put("preview", File(dir, "result_preview.jpg").absolutePath)
            put("tiles", File(dir, TILES_FILE).absolutePath)
            put("maxMegapixels", if (s.maxMegapixelsDevice > 0) s.maxMegapixelsDevice.toDouble() else autoMp)
            put("cacheMB", (ram / 8).coerceIn(128, 768))
        }
        File(dir, TILES_FILE).delete()
        val lo = if (full) 0.55 else 0.0
        val rr = JSONObject(NativeLib.render(align.absolutePath, opts.toString()) { f, st -> report(id, lo + (1 - lo) * f, st, where) })
        if (!rr.optBoolean("ok")) throw IOException(rr.optString("error").ifBlank { "Rendering failed." })
        val resultName = "result.${scan.format.ext}"
        for (f in listOf("result.jpg", "result.png")) if (f != resultName) File(dir, f).delete()
        store.update(id) {
            it.copy(state = ScanState.DONE, result = JSONObject().put("analyze", analyzeRes).put("render", rr),
                resultFile = resultName, error = null, processedOn = "device")
        }
    }

    // ------------------------------------------------------------------ server

    private fun runServer(scan0: Scan, full: Boolean, s: AppSettings) {
        val id = scan0.id
        val dir = store.dir(id)
        val where = "server"
        val client = ServerClient(s.serverUrl, s.serverToken)
        var job = scan0.serverJob
        var rerendered = false
        if (!full && job != null && scan0.processedOn == "server") {
            // re-render on the server if the job still exists there
            try {
                report(id, 0.0, "Rendering on server", where)
                client.rerender(job, renderOptions(scan0, s))
                rerendered = true
            } catch (e: ServerException) {
                if (e.code != 404 && e.code != 409) throw e
                job = null
            }
        }
        if (!rerendered) {
            val m = manifest(scan0, s, false).put("render", renderOptions(scan0, s))
            val created = client.createJob(m)
            job = created.getString("id")
            store.update(id) { it.copy(serverJob = job) }
            val total = scan0.photos.sumOf { store.photoFile(scan0, it).length() }.coerceAtLeast(1)
            var done = 0L
            for (p in scan0.photos) {
                val f = store.photoFile(scan0, p)
                client.upload(job, p.file, f) { sent ->
                    if (!report(id, 0.3 * (done + sent) / total, "Uploading photos", where)) throw IOException("Cancelled.")
                }
                done += f.length()
            }
            client.start(job)
        }
        val lo = if (rerendered) 0.0 else 0.3
        var st: JSONObject
        while (true) {
            st = client.status(job!!)
            val state = st.optString("state")
            val qp = st.optInt("queuePosition", 0)
            val stage = if (state == "queued" && qp > 1) "Waiting for server ($qp in queue)" else st.optString("stage")
            if (!report(id, lo + (0.95 - lo) * st.optDouble("progress", 0.0), stage, where)) {
                throw IOException("Cancelled.")
            }
            if (state == "done" || state == "error") break
            Thread.sleep(1500)
        }
        if (st.optString("state") == "error") throw IOException(st.optString("error").ifBlank { "Processing failed on the server." })
        val render = st.optJSONObject("render") ?: JSONObject()
        val resultName = "result.${File(render.optString("file", "result.jpg")).extension.ifBlank { "jpg" }}"
        report(id, 0.96, "Downloading result", where)
        File(dir, TILES_FILE).delete()
        client.download("/api/jobs/$job/result", File(dir, resultName))
        runCatching { client.download("/api/jobs/$job/preview", File(dir, "result_preview.jpg")) }
        // deep zoom tiles for the viewer (older servers have none: the viewer builds them then)
        report(id, 0.98, "Downloading viewer tiles", where)
        runCatching { client.download("/api/jobs/$job/tiles", File(dir, TILES_FILE)) }
        for (f in listOf("result.jpg", "result.png")) if (f != resultName) File(dir, f).delete()
        File(dir, "align.json").delete()  // belongs to an older on-device run
        store.update(id) {
            it.copy(state = ScanState.DONE, result = JSONObject().put("analyze", st.optJSONObject("analyze")).put("render", render),
                resultFile = resultName, error = null, processedOn = "server", serverJob = job)
        }
    }
}
