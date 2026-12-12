package com.finnfreitag.stitchscan.ui

import android.graphics.BitmapFactory
import androidx.compose.foundation.Image
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.DocumentScanner
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.Card
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.produceState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import com.finnfreitag.stitchscan.StitchApp
import com.finnfreitag.stitchscan.data.Scan
import com.finnfreitag.stitchscan.data.ScanState
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun HomeScreen(onNew: () -> Unit, onOpen: (String) -> Unit, onSettings: () -> Unit) {
    val app = LocalContext.current.applicationContext as StitchApp
    val scans by app.scans.scans.collectAsState()
    val progress by app.processor.progress.collectAsState()
    Scaffold(
        topBar = {
            TopAppBar(title = { Text("StitchScan") }, actions = {
                IconButton(onClick = onSettings) { Icon(Icons.Filled.Settings, "Settings") }
            })
        },
        floatingActionButton = {
            ExtendedFloatingActionButton(onClick = onNew, icon = { Icon(Icons.Filled.Add, null) }, text = { Text("New scan") })
        }
    ) { pad ->
        if (scans.isEmpty()) {
            Column(Modifier.fillMaxSize().padding(pad).padding(32.dp), verticalArrangement = Arrangement.Center,
                horizontalAlignment = Alignment.CenterHorizontally) {
                Icon(Icons.Filled.DocumentScanner, null, Modifier.size(72.dp), tint = MaterialTheme.colorScheme.primary)
                Spacer(Modifier.height(16.dp))
                Text("Scan large documents, maps and charts", style = MaterialTheme.typography.titleMedium, textAlign = TextAlign.Center)
                Spacer(Modifier.height(8.dp))
                Text("Take many overlapping photos – StitchScan combines them into one distortion-free, evenly lit high resolution image.",
                    textAlign = TextAlign.Center, style = MaterialTheme.typography.bodyMedium)
            }
        } else {
            LazyColumn(Modifier.fillMaxSize().padding(pad), contentPadding = androidx.compose.foundation.layout.PaddingValues(12.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)) {
                items(scans, key = { it.id }) { s ->
                    ScanCard(app, s, if (progress?.scanId == s.id) progress?.fraction else null) { onOpen(s.id) }
                }
                item { Spacer(Modifier.height(80.dp)) }
            }
        }
    }
}

@Composable
private fun ScanCard(app: StitchApp, s: Scan, fraction: Double?, onClick: () -> Unit) {
    val thumb by produceState<ImageBitmap?>(null, s.id, s.resultFile, s.photos.size, s.state) {
        value = withContext(Dispatchers.IO) { loadThumb(app, s) }
    }
    Card(Modifier.fillMaxWidth().clickable(onClick = onClick)) {
        Row(Modifier.padding(10.dp), verticalAlignment = Alignment.CenterVertically) {
            Surface(Modifier.size(72.dp).clip(RoundedCornerShape(8.dp)), color = MaterialTheme.colorScheme.surfaceVariant) {
                thumb?.let { Image(it, null, contentScale = ContentScale.Crop) }
            }
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Text(s.name, style = MaterialTheme.typography.titleMedium)
                val status = when (s.state) {
                    ScanState.CAPTURING -> "${s.photos.size} photos – not processed yet"
                    ScanState.PROCESSING -> "Processing…"
                    ScanState.DONE -> {
                        val r = s.result?.optJSONObject("render")
                        val size = s.physicalSizeMM()?.let { (w, h) -> " · %.0f × %.0f cm".format(w / 10, h / 10) } ?: ""
                        "${r?.optInt("width")} × ${r?.optInt("height")} px$size"
                    }
                    ScanState.FAILED -> "Failed: ${s.error ?: ""}"
                }
                Text(status, style = MaterialTheme.typography.bodySmall, maxLines = 2)
                if (fraction != null) {
                    Spacer(Modifier.height(6.dp))
                    LinearProgressIndicator(progress = { fraction.toFloat() }, modifier = Modifier.fillMaxWidth())
                }
            }
        }
    }
}

private fun loadThumb(app: StitchApp, s: Scan): ImageBitmap? {
    val dir = app.scans.dir(s.id)
    val f = listOf(File(dir, "result_preview.jpg"), File(dir, "analyze_preview.jpg")).firstOrNull { it.exists() }
        ?: s.photos.firstOrNull()?.let { app.scans.photoFile(s, it) }?.takeIf { it.exists() } ?: return null
    val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
    BitmapFactory.decodeFile(f.absolutePath, o)
    var sample = 1
    while (o.outWidth / sample > 300 || o.outHeight / sample > 300) sample *= 2
    return BitmapFactory.decodeFile(f.absolutePath, BitmapFactory.Options().apply { inSampleSize = sample })?.asImageBitmap()
}
