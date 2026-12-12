package com.finnfreitag.stitchscan.data

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.UUID

data class Photo(
    val file: String,
    val row: Int = -1,
    val col: Int = -1,
    val seq: Int = -1,
    val focal35: Double = 0.0,
    val focusDistance: Double = 0.0,   // meters (calibrated), 0 = unknown
) {
    fun toJson() = JSONObject().put("file", file).put("row", row).put("col", col).put("seq", seq)
        .put("focal35", focal35).put("focusDistance", focusDistance)

    companion object {
        fun fromJson(o: JSONObject) = Photo(
            o.getString("file"), o.optInt("row", -1), o.optInt("col", -1), o.optInt("seq", -1),
            o.optDouble("focal35", 0.0), o.optDouble("focusDistance", 0.0)
        )
    }
}

enum class ScanState { CAPTURING, PROCESSING, DONE, FAILED }

data class Scan(
    val id: String,
    val name: String,
    val created: Long,
    val widthCm: Double,
    val heightCm: Double,
    val rows: Int,
    val cols: Int,
    val mode: CaptureMode,
    val photos: List<Photo> = emptyList(),
    val state: ScanState = ScanState.CAPTURING,
    val colorMode: ColorMode = ColorMode.TRUE_COLOR,
    val format: OutputFormat = OutputFormat.JPEG,
    val knownWidthMM: Double = 0.0,      // user override of the physical width
    val rotate: Int = 0,
    val crop: Boolean = true,
    val result: JSONObject? = null,      // analyze + render results
    val resultFile: String? = null,
    val error: String? = null,
    val processedOn: String? = null,     // "device" or "server"
    val serverJob: String? = null,       // job id on the server (for re-rendering)
) {
    fun toJson(): JSONObject = JSONObject().apply {
        put("id", id); put("name", name); put("created", created); put("widthCm", widthCm)
        put("heightCm", heightCm); put("rows", rows); put("cols", cols); put("mode", mode.name)
        put("photos", JSONArray().also { a -> photos.forEach { a.put(it.toJson()) } })
        put("state", state.name); put("colorMode", colorMode.name); put("format", format.name)
        put("knownWidthMM", knownWidthMM); put("rotate", rotate); put("crop", crop)
        result?.let { put("result", it) }; resultFile?.let { put("resultFile", it) }
        error?.let { put("error", it) }; processedOn?.let { put("processedOn", it) }
        serverJob?.let { put("serverJob", it) }
    }

    /** Physical size of the result in mm, if known (override or estimate). */
    fun physicalSizeMM(): Pair<Double, Double>? {
        val a = result?.optJSONObject("analyze") ?: return null
        val r = result.optJSONObject("render")
        val w = r?.optInt("width") ?: 0
        val h = r?.optInt("height") ?: 0
        val dpi = r?.optDouble("dpi", 0.0) ?: 0.0
        if (w > 0 && dpi > 0) return Pair(w / dpi * 25.4, h / dpi * 25.4)
        val wm = a.optDouble("widthMM", 0.0)
        val hm = a.optDouble("heightMM", 0.0)
        return if (wm > 0 && hm > 0) Pair(wm, hm) else null
    }

    companion object {
        fun fromJson(o: JSONObject): Scan {
            val ph = o.optJSONArray("photos") ?: JSONArray()
            return Scan(
                id = o.getString("id"), name = o.optString("name"), created = o.optLong("created"),
                widthCm = o.optDouble("widthCm", 0.0), heightCm = o.optDouble("heightCm", 0.0),
                rows = o.optInt("rows", 1), cols = o.optInt("cols", 1),
                mode = CaptureMode.values().firstOrNull { it.name == o.optString("mode") } ?: CaptureMode.GRID,
                photos = (0 until ph.length()).map { Photo.fromJson(ph.getJSONObject(it)) },
                state = ScanState.values().firstOrNull { it.name == o.optString("state") } ?: ScanState.CAPTURING,
                colorMode = ColorMode.values().firstOrNull { it.name == o.optString("colorMode") } ?: ColorMode.TRUE_COLOR,
                format = OutputFormat.values().firstOrNull { it.name == o.optString("format") } ?: OutputFormat.JPEG,
                knownWidthMM = o.optDouble("knownWidthMM", 0.0), rotate = o.optInt("rotate", 0),
                crop = o.optBoolean("crop", true), result = o.optJSONObject("result"),
                resultFile = o.optString("resultFile").ifBlank { null }, error = o.optString("error").ifBlank { null },
                processedOn = o.optString("processedOn").ifBlank { null },
                serverJob = o.optString("serverJob").ifBlank { null },
            )
        }
    }
}

/** Scans live in filesDir/scans/<id>/ (scan.json, photos/, results). */
class ScanStore(context: Context) {
    val root = File(context.filesDir, "scans").apply { mkdirs() }
    private val _scans = MutableStateFlow(loadAll())
    val scans: StateFlow<List<Scan>> = _scans

    fun dir(id: String) = File(root, id)
    fun photoDir(id: String) = File(dir(id), "photos").apply { mkdirs() }
    fun photoFile(scan: Scan, p: Photo) = File(photoDir(scan.id), p.file)

    private fun loadAll(): List<Scan> = (root.listFiles() ?: emptyArray())
        .mapNotNull { d -> runCatching { Scan.fromJson(JSONObject(File(d, "scan.json").readText())) }.getOrNull() }
        .sortedByDescending { it.created }

    fun get(id: String): Scan? = _scans.value.firstOrNull { it.id == id }

    @Synchronized
    fun save(scan: Scan) {
        val d = dir(scan.id).apply { mkdirs() }
        val tmp = File(d, "scan.json.tmp")
        tmp.writeText(scan.toJson().toString())
        tmp.renameTo(File(d, "scan.json"))
        _scans.value = (_scans.value.filter { it.id != scan.id } + scan).sortedByDescending { it.created }
    }

    @Synchronized
    fun update(id: String, f: (Scan) -> Scan): Scan? {
        val s = get(id) ?: return null
        val n = f(s)
        save(n)
        return n
    }

    fun create(widthCm: Double, heightCm: Double, rows: Int, cols: Int, mode: CaptureMode, s: AppSettings): Scan {
        val now = System.currentTimeMillis()
        val name = "Scan " + SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.getDefault()).format(Date(now))
        val scan = Scan(UUID.randomUUID().toString().replace("-", ""), name, now, widthCm, heightCm, rows, cols, mode,
            colorMode = s.colorMode, format = s.outputFormat)
        save(scan)
        return scan
    }

    @Synchronized
    fun delete(id: String) {
        dir(id).deleteRecursively()
        _scans.value = _scans.value.filter { it.id != id }
    }
}
