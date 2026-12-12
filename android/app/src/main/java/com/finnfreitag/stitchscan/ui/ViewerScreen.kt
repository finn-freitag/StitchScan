package com.finnfreitag.stitchscan.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.FilledTonalIconButton
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import com.davemorrissey.labs.subscaleview.ImageSource
import com.davemorrissey.labs.subscaleview.SubsamplingScaleImageView
import com.finnfreitag.stitchscan.StitchApp

/** Deep zoom viewer: tiles are decoded on demand, so even huge results stay smooth. */
@Composable
fun ViewerScreen(scanId: String, onBack: () -> Unit) {
    val app = LocalContext.current.applicationContext as StitchApp
    val scan = app.scans.get(scanId)
    val file = scan?.let { app.exporter.resultFile(it) }
    Box(Modifier.fillMaxSize().background(Color.Black)) {
        if (file == null) {
            Text("No result yet.", color = Color.White, modifier = Modifier.align(Alignment.Center))
        } else {
            AndroidView(
                modifier = Modifier.fillMaxSize(),
                factory = { ctx ->
                    SubsamplingScaleImageView(ctx).apply {
                        setMinimumTileDpi(160)
                        maxScale = 8f
                        setDoubleTapZoomStyle(SubsamplingScaleImageView.ZOOM_FOCUS_CENTER)
                        setImage(ImageSource.uri(android.net.Uri.fromFile(file)).tilingEnabled())
                    }
                },
            )
        }
        FilledTonalIconButton(onClick = onBack, modifier = Modifier.statusBarsPadding().padding(12.dp)) {
            Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back")
        }
    }
}
