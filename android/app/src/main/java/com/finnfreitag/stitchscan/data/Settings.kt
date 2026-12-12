package com.finnfreitag.stitchscan.data

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import org.json.JSONObject

enum class CaptureMode { GRID, FREE, SWEEP }
enum class ProcessingTarget { AUTO, DEVICE, SERVER }
enum class ColorMode(val key: String) { TRUE_COLOR("true"), SCAN("scan") }
enum class OutputFormat(val ext: String) { JPEG("jpg"), PNG("png") }

/** All user settings with defaults that work without touching anything. */
data class AppSettings(
    // capture
    val captureMode: CaptureMode = CaptureMode.GRID,
    val targetDpi: Int = 300,            // resolution the grid is planned for
    val overlapPct: Int = 40,            // overlap between neighboring photos
    val autoCapture: Boolean = true,
    // processing
    val processing: ProcessingTarget = ProcessingTarget.AUTO,
    val serverUrl: String = "",
    val serverToken: String = "",
    val colorMode: ColorMode = ColorMode.TRUE_COLOR,
    val outputFormat: OutputFormat = OutputFormat.JPEG,
    val jpegQuality: Int = 93,
    val maxMegapixelsDevice: Int = 0,    // 0 = automatic from device memory
    val correctRelief: Boolean = true,   // waves / creases of the paper
    val removeGlare: Boolean = true,
    val flattenLight: Boolean = true,    // always remove shadows and gradients
    val autoCrop: Boolean = true,
    val autoStraighten: Boolean = true,
    val sharpenScanLook: Boolean = true,
) {
    val serverConfigured get() = serverUrl.isNotBlank()

    fun toJson(): String = JSONObject().apply {
        put("captureMode", captureMode.name); put("targetDpi", targetDpi); put("overlapPct", overlapPct)
        put("autoCapture", autoCapture); put("processing", processing.name); put("serverUrl", serverUrl)
        put("serverToken", serverToken); put("colorMode", colorMode.name); put("outputFormat", outputFormat.name)
        put("jpegQuality", jpegQuality); put("maxMegapixelsDevice", maxMegapixelsDevice)
        put("correctRelief", correctRelief); put("removeGlare", removeGlare); put("flattenLight", flattenLight)
        put("autoCrop", autoCrop); put("autoStraighten", autoStraighten); put("sharpenScanLook", sharpenScanLook)
    }.toString()

    companion object {
        fun fromJson(s: String?): AppSettings {
            val d = AppSettings()
            if (s.isNullOrBlank()) return d
            return try {
                val o = JSONObject(s)
                fun <E : Enum<E>> en(k: String, def: E, values: Array<E>) =
                    values.firstOrNull { it.name == o.optString(k) } ?: def
                AppSettings(
                    captureMode = en("captureMode", d.captureMode, CaptureMode.values()),
                    targetDpi = o.optInt("targetDpi", d.targetDpi).coerceIn(100, 1200),
                    overlapPct = o.optInt("overlapPct", d.overlapPct).coerceIn(25, 70),
                    autoCapture = o.optBoolean("autoCapture", d.autoCapture),
                    processing = en("processing", d.processing, ProcessingTarget.values()),
                    serverUrl = o.optString("serverUrl", d.serverUrl),
                    serverToken = o.optString("serverToken", d.serverToken),
                    colorMode = en("colorMode", d.colorMode, ColorMode.values()),
                    outputFormat = en("outputFormat", d.outputFormat, OutputFormat.values()),
                    jpegQuality = o.optInt("jpegQuality", d.jpegQuality).coerceIn(50, 100),
                    maxMegapixelsDevice = o.optInt("maxMegapixelsDevice", d.maxMegapixelsDevice).coerceAtLeast(0),
                    correctRelief = o.optBoolean("correctRelief", d.correctRelief),
                    removeGlare = o.optBoolean("removeGlare", d.removeGlare),
                    flattenLight = o.optBoolean("flattenLight", d.flattenLight),
                    autoCrop = o.optBoolean("autoCrop", d.autoCrop),
                    autoStraighten = o.optBoolean("autoStraighten", d.autoStraighten),
                    sharpenScanLook = o.optBoolean("sharpenScanLook", d.sharpenScanLook),
                )
            } catch (e: Exception) { d }
        }
    }
}

class SettingsStore(context: Context) {
    private val prefs = context.getSharedPreferences("settings", Context.MODE_PRIVATE)
    private val _state = MutableStateFlow(AppSettings.fromJson(prefs.getString("json", null)))
    val state: StateFlow<AppSettings> = _state

    fun update(f: (AppSettings) -> AppSettings) {
        val n = f(_state.value)
        _state.value = n
        prefs.edit().putString("json", n.toJson()).apply()
    }

    fun reset() = update { AppSettings() }
}
