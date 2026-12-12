package com.finnfreitag.stitchscan.ui

import android.graphics.BitmapFactory
import android.widget.Toast
import androidx.compose.foundation.Image
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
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
import androidx.compose.material.icons.automirrored.filled.RotateLeft
import androidx.compose.material.icons.automirrored.filled.RotateRight
import androidx.compose.material.icons.filled.CameraAlt
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.Download
import androidx.compose.material.icons.filled.Edit
import androidx.compose.material.icons.filled.PictureAsPdf
import androidx.compose.material.icons.filled.Share
import androidx.compose.material.icons.filled.ZoomIn
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.AssistChip
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import com.finnfreitag.stitchscan.StitchApp
import com.finnfreitag.stitchscan.data.ColorMode
import com.finnfreitag.stitchscan.data.OutputFormat
import com.finnfreitag.stitchscan.data.Scan
import com.finnfreitag.stitchscan.data.ScanState
import com.finnfreitag.stitchscan.process.ProcessingService
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
fun ScanScreen(scanId: String, autoProcess: Boolean, onBack: () -> Unit, onCapture: () -> Unit, onView: () -> Unit) {
    val context = LocalContext.current
    val app = context.applicationContext as StitchApp
    val scans by app.scans.scans.collectAsState()
    val scan = scans.firstOrNull { it.id == scanId }
    val progress by app.processor.progress.collectAsState()
    val scope = rememberCoroutineScope()
    var started by remember { mutableStateOf(false) }
    var confirmDelete by remember { mutableStateOf(false) }
    var rename by remember { mutableStateOf<String?>(null) }
    var sizeDialog by remember { mutableStateOf(false) }

    LaunchedEffect(autoProcess) {
        if (autoProcess && !started && scan != null && scan.state == ScanState.CAPTURING) {
            started = true
            ProcessingService.start(context, scanId, full = true)
        }
    }
    if (scan == null) {
        LaunchedEffect(Unit) { onBack() }
        return
    }

    fun rerender(f: (Scan) -> Scan) {
        app.scans.update(scanId, f)
        ProcessingService.start(context, scanId, full = false)
    }

    fun act(label: String, block: suspend () -> Unit) {
        scope.launch {
            try {
                block()
            } catch (e: Exception) {
                Toast.makeText(context, "$label failed: ${e.message}", Toast.LENGTH_LONG).show()
            }
        }
    }

    Scaffold(topBar = {
        TopAppBar(
            title = { Text(scan.name, maxLines = 1) },
            navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") } },
            actions = {
                IconButton(onClick = { rename = scan.name }) { Icon(Icons.Filled.Edit, "Rename") }
                IconButton(onClick = { confirmDelete = true }) { Icon(Icons.Filled.Delete, "Delete") }
            }
        )
    }) { pad ->
        Column(Modifier.fillMaxSize().padding(pad).padding(16.dp).verticalScroll(rememberScrollState())) {
            val busy = scan.state == ScanState.PROCESSING
            val p = progress?.takeIf { it.scanId == scanId }

            // preview
            val previewKey = listOf(scan.resultFile, scan.result?.toString()?.hashCode(), scan.state)
            val preview by produceState<ImageBitmap?>(null, previewKey) {
                value = withContext(Dispatchers.IO) { loadPreview(app, scan) }
            }
            preview?.let { bmp ->
                Card(Modifier.fillMaxWidth().clickable(enabled = scan.state == ScanState.DONE) { onView() }) {
                    Image(bmp, "Result", Modifier.fillMaxWidth().aspectRatio(bmp.width.toFloat() / bmp.height),
                        contentScale = ContentScale.Fit)
                }
                Spacer(Modifier.height(8.dp))
            }

            if (busy) {
                Text(p?.stage?.ifBlank { "Processing…" } ?: "Waiting…", style = MaterialTheme.typography.titleMedium)
                Spacer(Modifier.height(6.dp))
                if (p != null) LinearProgressIndicator(progress = { p.fraction.toFloat() }, modifier = Modifier.fillMaxWidth())
                else LinearProgressIndicator(Modifier.fillMaxWidth())
                Text(if (p?.where == "server") "Processing on your server" else "Processing on this device – you can leave the app meanwhile",
                    style = MaterialTheme.typography.bodySmall)
                Spacer(Modifier.height(8.dp))
                OutlinedButton(onClick = { ProcessingService.cancel(context) }) { Text("Cancel") }
            }

            scan.error?.let {
                Spacer(Modifier.height(8.dp))
                Text(it, color = MaterialTheme.colorScheme.error)
            }

            when (scan.state) {
                ScanState.CAPTURING, ScanState.FAILED -> {
                    Spacer(Modifier.height(12.dp))
                    Text("${scan.photos.size} photos", style = MaterialTheme.typography.titleMedium)
                    Spacer(Modifier.height(12.dp))
                    Button(onClick = { ProcessingService.start(context, scanId, true) }, enabled = scan.photos.size >= 2,
                        modifier = Modifier.fillMaxWidth()) { Text(if (scan.state == ScanState.FAILED) "Try again" else "Stitch photos") }
                    Spacer(Modifier.height(8.dp))
                    OutlinedButton(onClick = onCapture, modifier = Modifier.fillMaxWidth()) {
                        Icon(Icons.Filled.CameraAlt, null); Spacer(Modifier.width(8.dp)); Text("Continue taking photos")
                    }
                }
                ScanState.DONE -> {
                    val a = scan.result?.optJSONObject("analyze")
                    val r = scan.result?.optJSONObject("render")
                    Text("${r?.optInt("width")} × ${r?.optInt("height")} px · ${a?.optInt("imagesUsed")}/${a?.optInt("imagesTotal")} photos used",
                        style = MaterialTheme.typography.bodyMedium)
                    val size = app.exporter.pageSizeMM(scan)
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        val known = scan.knownWidthMM > 0 || scan.physicalSizeMM() != null
                        Text("Size: %.1f × %.1f cm".format(size.first / 10, size.second / 10) +
                            (if (scan.knownWidthMM > 0) "" else if (known) " (estimated)" else " (unknown, 300 dpi assumed)"),
                            style = MaterialTheme.typography.bodyMedium, modifier = Modifier.weight(1f))
                        TextButton(onClick = { sizeDialog = true }) { Text("Set") }
                    }
                    a?.optJSONArray("warnings")?.let { ws ->
                        for (i in 0 until ws.length()) Text("⚠ " + ws.getString(i), style = MaterialTheme.typography.bodySmall)
                    }

                    Spacer(Modifier.height(12.dp))
                    Text("Look", style = MaterialTheme.typography.titleSmall)
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        FilterChip(scan.colorMode == ColorMode.TRUE_COLOR, enabled = !busy,
                            onClick = { if (scan.colorMode != ColorMode.TRUE_COLOR) rerender { it.copy(colorMode = ColorMode.TRUE_COLOR) } },
                            label = { Text("True colors") })
                        FilterChip(scan.colorMode == ColorMode.SCAN, enabled = !busy,
                            onClick = { if (scan.colorMode != ColorMode.SCAN) rerender { it.copy(colorMode = ColorMode.SCAN) } },
                            label = { Text("Scan look (white paper)") })
                    }
                    Text("Format", style = MaterialTheme.typography.titleSmall)
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.Center) {
                        FilterChip(scan.format == OutputFormat.JPEG, enabled = !busy,
                            onClick = { if (scan.format != OutputFormat.JPEG) rerender { it.copy(format = OutputFormat.JPEG) } },
                            label = { Text("JPEG") })
                        FilterChip(scan.format == OutputFormat.PNG, enabled = !busy,
                            onClick = { if (scan.format != OutputFormat.PNG) rerender { it.copy(format = OutputFormat.PNG) } },
                            label = { Text("PNG (lossless)") })
                        FilterChip(scan.crop, enabled = !busy, onClick = { rerender { it.copy(crop = !it.crop) } },
                            label = { Text("Crop to paper") })
                        IconButton(enabled = !busy, onClick = { rerender { it.copy(rotate = (it.rotate + 3) % 4) } }) {
                            Icon(Icons.AutoMirrored.Filled.RotateLeft, "Rotate left")
                        }
                        IconButton(enabled = !busy, onClick = { rerender { it.copy(rotate = (it.rotate + 1) % 4) } }) {
                            Icon(Icons.AutoMirrored.Filled.RotateRight, "Rotate right")
                        }
                    }

                    Spacer(Modifier.height(16.dp))
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        AssistChip(onClick = onView, enabled = !busy, label = { Text("View") }, leadingIcon = { Icon(Icons.Filled.ZoomIn, null) })
                        AssistChip(enabled = !busy, onClick = {
                            act("Saving") {
                                withContext(Dispatchers.IO) { app.exporter.saveImageToGallery(scan) }
                                Toast.makeText(context, "Saved to Pictures/StitchScan", Toast.LENGTH_SHORT).show()
                            }
                        }, label = { Text("Save image") }, leadingIcon = { Icon(Icons.Filled.Download, null) })
                        AssistChip(enabled = !busy, onClick = {
                            act("PDF") {
                                withContext(Dispatchers.IO) { app.exporter.savePdfToDownloads(scan) }
                                Toast.makeText(context, "PDF saved to Downloads/StitchScan", Toast.LENGTH_SHORT).show()
                            }
                        }, label = { Text("Save PDF") }, leadingIcon = { Icon(Icons.Filled.PictureAsPdf, null) })
                        AssistChip(enabled = !busy, onClick = {
                            act("Sharing") {
                                val i = withContext(Dispatchers.IO) { app.exporter.shareIntent(scan, pdf = false) }
                                context.startActivity(i)
                            }
                        }, label = { Text("Share image") }, leadingIcon = { Icon(Icons.Filled.Share, null) })
                        AssistChip(enabled = !busy, onClick = {
                            act("Sharing") {
                                val i = withContext(Dispatchers.IO) { app.exporter.shareIntent(scan, pdf = true) }
                                context.startActivity(i)
                            }
                        }, label = { Text("Share PDF") }, leadingIcon = { Icon(Icons.Filled.Share, null) })
                    }
                    Spacer(Modifier.height(16.dp))
                    OutlinedButton(onClick = { ProcessingService.start(context, scanId, true) }, enabled = !busy,
                        modifier = Modifier.fillMaxWidth()) { Text("Stitch again from the photos") }
                    OutlinedButton(onClick = onCapture, enabled = !busy, modifier = Modifier.fillMaxWidth()) { Text("Add more photos") }
                }
                ScanState.PROCESSING -> {}
            }
        }
    }

    if (confirmDelete) {
        AlertDialog(
            onDismissRequest = { confirmDelete = false },
            title = { Text("Delete scan?") },
            text = { Text("The photos and the result are deleted from this device.") },
            confirmButton = {
                TextButton(onClick = {
                    confirmDelete = false
                    if (scan.state == ScanState.PROCESSING) ProcessingService.cancel(context)
                    app.scans.delete(scanId)
                    onBack()
                }) { Text("Delete") }
            },
            dismissButton = { TextButton(onClick = { confirmDelete = false }) { Text("Cancel") } },
        )
    }
    rename?.let { cur ->
        AlertDialog(
            onDismissRequest = { rename = null },
            title = { Text("Rename") },
            text = { OutlinedTextField(cur, { rename = it }, singleLine = true) },
            confirmButton = {
                TextButton(onClick = {
                    val n = cur.trim()
                    if (n.isNotEmpty()) app.scans.update(scanId) { it.copy(name = n) }
                    rename = null
                }) { Text("OK") }
            },
            dismissButton = { TextButton(onClick = { rename = null }) { Text("Cancel") } },
        )
    }
    if (sizeDialog) {
        val cur = app.exporter.pageSizeMM(scan)
        var t by remember { mutableStateOf("%.1f".format(java.util.Locale.ROOT, cur.first / 10)) }
        AlertDialog(
            onDismissRequest = { sizeDialog = false },
            title = { Text("Real width") },
            text = {
                Column {
                    Text("Measure the width of the result (as shown) for an exact real-world size in the PDF.")
                    Spacer(Modifier.height(8.dp))
                    OutlinedTextField(t, { t = it }, label = { Text("Width (cm)") }, singleLine = true,
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal))
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    t.replace(',', '.').toDoubleOrNull()?.takeIf { it > 0 }?.let { cm ->
                        app.scans.update(scanId) { it.copy(knownWidthMM = cm * 10) }
                    }
                    sizeDialog = false
                }) { Text("OK") }
            },
            dismissButton = {
                TextButton(onClick = {
                    app.scans.update(scanId) { it.copy(knownWidthMM = 0.0) }
                    sizeDialog = false
                }) { Text("Use estimate") }
            },
        )
    }
}

private fun loadPreview(app: StitchApp, s: Scan): ImageBitmap? {
    val dir = app.scans.dir(s.id)
    val f = listOf(File(dir, "result_preview.jpg"), File(dir, "analyze_preview.jpg")).firstOrNull { it.exists() } ?: return null
    return BitmapFactory.decodeFile(f.absolutePath)?.asImageBitmap()
}
