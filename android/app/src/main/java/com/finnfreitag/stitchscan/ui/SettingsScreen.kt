package com.finnfreitag.stitchscan.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import com.finnfreitag.stitchscan.BuildConfig
import com.finnfreitag.stitchscan.NativeLib
import com.finnfreitag.stitchscan.StitchApp
import com.finnfreitag.stitchscan.data.CaptureMode
import com.finnfreitag.stitchscan.data.ColorMode
import com.finnfreitag.stitchscan.data.OutputFormat
import com.finnfreitag.stitchscan.data.ProcessingTarget
import com.finnfreitag.stitchscan.process.ServerClient
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.roundToInt

@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
fun SettingsScreen(onBack: () -> Unit) {
    val app = LocalContext.current.applicationContext as StitchApp
    val s by app.settings.state.collectAsState()
    val scope = rememberCoroutineScope()
    var serverTest by remember { mutableStateOf<String?>(null) }
    var confirmReset by remember { mutableStateOf(false) }
    fun set(f: (com.finnfreitag.stitchscan.data.AppSettings) -> com.finnfreitag.stitchscan.data.AppSettings) = app.settings.update(f)

    Scaffold(topBar = {
        TopAppBar(title = { Text("Settings") }, navigationIcon = {
            IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") }
        })
    }) { pad ->
        Column(Modifier.fillMaxSize().padding(pad).padding(horizontal = 16.dp).verticalScroll(rememberScrollState())) {
            Text("The defaults give the best results for most documents.", style = MaterialTheme.typography.bodySmall)

            Section("Capture")
            Label("Default capture mode")
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Chip(s.captureMode == CaptureMode.GRID, "Guided grid") { set { it.copy(captureMode = CaptureMode.GRID) } }
                Chip(s.captureMode == CaptureMode.SWEEP, "Sweep") { set { it.copy(captureMode = CaptureMode.SWEEP) } }
                Chip(s.captureMode == CaptureMode.FREE, "Free") { set { it.copy(captureMode = CaptureMode.FREE) } }
            }
            Label("Target resolution: ${s.targetDpi} dpi")
            Slider(s.targetDpi.toFloat(), { v -> set { it.copy(targetDpi = (v / 50).roundToInt() * 50) } }, valueRange = 150f..600f, steps = 8)
            Text("Higher means more photos taken closer to the paper.", style = MaterialTheme.typography.bodySmall)
            Label("Overlap between photos: ${s.overlapPct} %")
            Slider(s.overlapPct.toFloat(), { v -> set { it.copy(overlapPct = (v / 5).roundToInt() * 5) } }, valueRange = 25f..60f, steps = 6)
            Toggle("Take photos automatically (guided grid)", s.autoCapture) { v -> set { it.copy(autoCapture = v) } }

            Section("Processing")
            Label("Where to stitch")
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Chip(s.processing == ProcessingTarget.AUTO, "Automatic") { set { it.copy(processing = ProcessingTarget.AUTO) } }
                Chip(s.processing == ProcessingTarget.DEVICE, "This device") { set { it.copy(processing = ProcessingTarget.DEVICE) } }
                Chip(s.processing == ProcessingTarget.SERVER, "Server") { set { it.copy(processing = ProcessingTarget.SERVER) } }
            }
            Text("Automatic uses your server when it is reachable, otherwise this device.", style = MaterialTheme.typography.bodySmall)
            Spacer(Modifier.height(8.dp))
            OutlinedTextField(s.serverUrl, { v -> set { it.copy(serverUrl = v.trim()) } }, label = { Text("Server URL") },
                placeholder = { Text("https://stitch.example.com") }, singleLine = true, modifier = Modifier.fillMaxWidth(),
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri))
            OutlinedTextField(s.serverToken, { v -> set { it.copy(serverToken = v.trim()) } }, label = { Text("Access token (optional)") },
                singleLine = true, modifier = Modifier.fillMaxWidth(), visualTransformation = PasswordVisualTransformation())
            Row(verticalAlignment = Alignment.CenterVertically) {
                TextButton(enabled = s.serverConfigured, onClick = {
                    serverTest = "Testing…"
                    scope.launch {
                        serverTest = withContext(Dispatchers.IO) {
                            runCatching { ServerClient(s.serverUrl, s.serverToken).info() }
                                .fold({ "Connected: ${it.optString("name")} ${it.optString("version")}" }, { "Failed: ${it.message}" })
                        }
                    }
                }) { Text("Test connection") }
                serverTest?.let { Text(it, style = MaterialTheme.typography.bodySmall) }
            }
            Label("Maximum result size on this device")
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                for ((mp, name) in listOf(0 to "Automatic", 50 to "50 MP", 100 to "100 MP", 200 to "200 MP")) {
                    Chip(s.maxMegapixelsDevice == mp, name) { set { it.copy(maxMegapixelsDevice = mp) } }
                }
            }

            Section("Result")
            Label("Default look")
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Chip(s.colorMode == ColorMode.TRUE_COLOR, "True colors") { set { it.copy(colorMode = ColorMode.TRUE_COLOR) } }
                Chip(s.colorMode == ColorMode.SCAN, "Scan look") { set { it.copy(colorMode = ColorMode.SCAN) } }
            }
            Label("Default format")
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Chip(s.outputFormat == OutputFormat.JPEG, "JPEG") { set { it.copy(outputFormat = OutputFormat.JPEG) } }
                Chip(s.outputFormat == OutputFormat.PNG, "PNG") { set { it.copy(outputFormat = OutputFormat.PNG) } }
            }
            Label("JPEG quality: ${s.jpegQuality}")
            Slider(s.jpegQuality.toFloat(), { v -> set { it.copy(jpegQuality = v.roundToInt()) } }, valueRange = 70f..100f)
            Toggle("Sharpen text (scan look)", s.sharpenScanLook) { v -> set { it.copy(sharpenScanLook = v) } }

            Section("Corrections")
            Toggle("Correct waves and creases of the paper", s.correctRelief) { v -> set { it.copy(correctRelief = v) } }
            Toggle("Remove reflections (glare)", s.removeGlare) { v -> set { it.copy(removeGlare = v) } }
            Toggle("Even out lighting and shadows", s.flattenLight) { v -> set { it.copy(flattenLight = v) } }
            Toggle("Crop to the paper", s.autoCrop) { v -> set { it.copy(autoCrop = v) } }
            Toggle("Straighten", s.autoStraighten) { v -> set { it.copy(autoStraighten = v) } }

            Spacer(Modifier.height(16.dp))
            OutlinedButton(onClick = { confirmReset = true }) { Text("Reset to defaults") }
            Spacer(Modifier.height(16.dp))
            Text("StitchScan ${BuildConfig.VERSION_NAME} · core ${runCatching { NativeLib.version() }.getOrDefault("?")}",
                style = MaterialTheme.typography.bodySmall)
            Spacer(Modifier.height(32.dp))
        }
    }
    if (confirmReset) {
        AlertDialog(
            onDismissRequest = { confirmReset = false },
            title = { Text("Reset settings?") },
            text = { Text("All settings return to their defaults. The server address is cleared too.") },
            confirmButton = { TextButton(onClick = { app.settings.reset(); confirmReset = false }) { Text("Reset") } },
            dismissButton = { TextButton(onClick = { confirmReset = false }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun Section(title: String) {
    Spacer(Modifier.height(20.dp))
    HorizontalDivider()
    Spacer(Modifier.height(12.dp))
    Text(title, style = MaterialTheme.typography.titleMedium, color = MaterialTheme.colorScheme.primary)
}

@Composable
private fun Label(text: String) {
    Spacer(Modifier.height(10.dp))
    Text(text, style = MaterialTheme.typography.bodyLarge)
}

@Composable
private fun Chip(selected: Boolean, text: String, onClick: () -> Unit) {
    FilterChip(selected = selected, onClick = onClick, label = { Text(text) })
}

@Composable
private fun Toggle(text: String, value: Boolean, onChange: (Boolean) -> Unit) {
    Row(Modifier.fillMaxWidth().clickable { onChange(!value) }.padding(vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
        Text(text, Modifier.weight(1f))
        Switch(value, onChange)
    }
}
