package com.finnfreitag.stitchscan.ui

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
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.ScreenRotation
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import com.finnfreitag.stitchscan.StitchApp
import com.finnfreitag.stitchscan.capture.CameraSpecs
import com.finnfreitag.stitchscan.capture.GridPlan
import com.finnfreitag.stitchscan.data.CaptureMode

private data class Preset(val name: String, val w: Double, val h: Double)

private val presets = listOf(
    Preset("A4", 21.0, 29.7), Preset("A3", 29.7, 42.0), Preset("A2", 42.0, 59.4),
    Preset("A1", 59.4, 84.1), Preset("A0", 84.1, 118.9), Preset("1 m²", 100.0, 100.0),
)

@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
fun NewScanScreen(onStart: (String) -> Unit, onBack: () -> Unit) {
    val context = LocalContext.current
    val app = context.applicationContext as StitchApp
    val settings by app.settings.state.collectAsState()
    val specs = remember { runCatching { CameraSpecs.query(context) }.getOrNull() }
    var wText by remember { mutableStateOf("84.1") }
    var hText by remember { mutableStateOf("59.4") }
    var mode by remember { mutableStateOf(settings.captureMode) }
    val w = wText.replace(',', '.').toDoubleOrNull()
    val h = hText.replace(',', '.').toDoubleOrNull()
    val valid = w != null && h != null && w in 5.0..500.0 && h in 5.0..500.0
    val plan = if (valid && specs != null) GridPlan.compute(w!!, h!!, specs, settings.targetDpi, settings.overlapPct) else null

    Scaffold(topBar = {
        TopAppBar(title = { Text("New scan") }, navigationIcon = {
            IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") }
        })
    }) { pad ->
        Column(Modifier.fillMaxSize().padding(pad).padding(16.dp).verticalScroll(rememberScrollState())) {
            Text("Size of the paper", style = MaterialTheme.typography.titleMedium)
            Spacer(Modifier.height(8.dp))
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                presets.forEach { p ->
                    val sel = (w == p.w && h == p.h) || (w == p.h && h == p.w)
                    FilterChip(selected = sel, onClick = {
                        // keep the current orientation
                        val landscape = (w ?: 1.0) > (h ?: 0.0)
                        val (a, b) = if (landscape) Pair(maxOf(p.w, p.h), minOf(p.w, p.h)) else Pair(minOf(p.w, p.h), maxOf(p.w, p.h))
                        wText = fmt(a); hText = fmt(b)
                    }, label = { Text(p.name) })
                }
            }
            Spacer(Modifier.height(8.dp))
            Row(verticalAlignment = Alignment.CenterVertically) {
                OutlinedTextField(wText, { wText = it }, label = { Text("Width (cm)") }, singleLine = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal), modifier = Modifier.weight(1f))
                Spacer(Modifier.width(8.dp))
                OutlinedTextField(hText, { hText = it }, label = { Text("Height (cm)") }, singleLine = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal), modifier = Modifier.weight(1f))
                IconButton(onClick = { val t = wText; wText = hText; hText = t }) { Icon(Icons.Filled.ScreenRotation, "Swap") }
            }
            Text("Measure roughly – a little larger is fine.", style = MaterialTheme.typography.bodySmall)

            Spacer(Modifier.height(20.dp))
            Text("How to take the photos", style = MaterialTheme.typography.titleMedium)
            ModeRow(mode == CaptureMode.GRID, "Guided grid (recommended)",
                "The app shows where to point the camera next and takes the photos automatically.") { mode = CaptureMode.GRID }
            ModeRow(mode == CaptureMode.SWEEP, "Sweep",
                "Move slowly over the paper in rows; photos are taken whenever enough new area is visible.") { mode = CaptureMode.SWEEP }
            ModeRow(mode == CaptureMode.FREE, "Free",
                "Take the photos yourself. The app shows the overlap with the previous photo.") { mode = CaptureMode.FREE }

            Spacer(Modifier.height(16.dp))
            if (plan != null) {
                Card(Modifier.fillMaxWidth()) {
                    Column(Modifier.padding(16.dp)) {
                        if (mode == CaptureMode.GRID) {
                            Text("${plan.cols} × ${plan.rows} = ${plan.count} photos", style = MaterialTheme.typography.titleMedium)
                        } else {
                            Text("About ${plan.count} photos", style = MaterialTheme.typography.titleMedium)
                        }
                        Text("Hold the phone about ${plan.heightCm.toInt()} cm above the paper, parallel to it.")
                        Text("Result: about ${plan.effectiveDpi} dpi" +
                            if (plan.effectiveDpi < settings.targetDpi * 0.9) " (camera limit)" else "")
                        Spacer(Modifier.height(6.dp))
                        Text("Tips: even daylight works best – avoid direct lamps that reflect on glossy paper. " +
                            "Flatten the paper as much as possible.", style = MaterialTheme.typography.bodySmall)
                    }
                }
            }
            Spacer(Modifier.height(20.dp))
            Button(
                onClick = {
                    val s = app.scans.create(w!!, h!!, plan?.rows ?: 0, plan?.cols ?: 0, mode, settings)
                    if (mode != settings.captureMode) app.settings.update { it.copy(captureMode = mode) }
                    onStart(s.id)
                },
                enabled = valid,
                modifier = Modifier.fillMaxWidth().height(52.dp)
            ) { Text("Start") }
        }
    }
}

@Composable
private fun ModeRow(selected: Boolean, title: String, text: String, onClick: () -> Unit) {
    Row(Modifier.fillMaxWidth().padding(vertical = 4.dp), verticalAlignment = Alignment.Top) {
        RadioButton(selected = selected, onClick = onClick)
        Column(Modifier.padding(top = 12.dp)) {
            Text(title, style = MaterialTheme.typography.bodyLarge)
            Text(text, style = MaterialTheme.typography.bodySmall)
        }
    }
}

private fun fmt(v: Double) = if (v == Math.floor(v)) v.toInt().toString() else "%.1f".format(java.util.Locale.ROOT, v)
