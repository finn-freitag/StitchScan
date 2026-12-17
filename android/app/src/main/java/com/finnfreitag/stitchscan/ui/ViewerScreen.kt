package com.finnfreitag.stitchscan.ui

import android.graphics.BitmapFactory
import android.net.Uri
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilledTonalIconButton
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.produceState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import com.davemorrissey.labs.subscaleview.ImageSource
import com.davemorrissey.labs.subscaleview.SubsamplingScaleImageView
import com.davemorrissey.labs.subscaleview.decoder.DecoderFactory
import com.davemorrissey.labs.subscaleview.decoder.ImageRegionDecoder
import com.finnfreitag.stitchscan.NativeLib
import com.finnfreitag.stitchscan.StitchApp
import com.finnfreitag.stitchscan.process.Processor
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.util.concurrent.Executors

/** Tiles are decoded in parallel (the default executor of the view is serial). */
private val tileExecutor = Executors.newFixedThreadPool(Runtime.getRuntime().availableProcessors().coerceIn(2, 4))
private val tilesBuild = Mutex()

private sealed interface ViewerSource {
    data class Pack(val tiles: File, val width: Int, val height: Int) : ViewerSource
    data class Plain(val file: File) : ViewerSource
}

/**
 * Makes sure the deep zoom tile pack of the result exists. Results from older
 * versions (or older servers) have none: it is built once from the result.
 */
private suspend fun viewerSource(dir: File, result: File): ViewerSource = withContext(Dispatchers.IO) {
    val tiles = File(dir, Processor.TILES_FILE)
    tilesBuild.withLock {
        if (!TilePack.isValidFor(tiles, result)) {
            tiles.delete()
            val r = runCatching { JSONObject(NativeLib.makeTiles(result.absolutePath, tiles.absolutePath)) }.getOrNull()
            if (r?.optBoolean("ok") != true) tiles.delete()
        }
    }
    runCatching {
        val p = TilePack.open(tiles)
        try { ViewerSource.Pack(tiles, p.width, p.height) } finally { p.close() }
    }.getOrElse { ViewerSource.Plain(result) }
}

/** Deep zoom viewer: only the tiles needed for the current view and zoom are decoded. */
@Composable
fun ViewerScreen(scanId: String, onBack: () -> Unit) {
    val app = LocalContext.current.applicationContext as StitchApp
    val scan = app.scans.get(scanId)
    val file = scan?.let { app.exporter.resultFile(it) }
    val dir = app.scans.dir(scanId)
    val preview by produceState<ImageBitmap?>(null, file) {
        value = withContext(Dispatchers.IO) {
            File(dir, "result_preview.jpg").takeIf { it.exists() }?.let { BitmapFactory.decodeFile(it.absolutePath)?.asImageBitmap() }
        }
    }
    val source by produceState<ViewerSource?>(null, file) {
        if (file != null) value = viewerSource(dir, file)
    }
    Box(Modifier.fillMaxSize().background(Color.Black)) {
        if (file == null) {
            Text("No result yet.", color = Color.White, modifier = Modifier.align(Alignment.Center))
        } else when (val src = source) {
            null -> {
                // building the tile pack (once per result): show the preview meanwhile
                preview?.let { Image(it, "Result", Modifier.fillMaxSize(), contentScale = ContentScale.Fit) }
                Row(Modifier.align(Alignment.BottomCenter).navigationBarsPadding().padding(16.dp)
                    .background(Color(0xAA000000), RoundedCornerShape(16.dp)).padding(horizontal = 14.dp, vertical = 8.dp),
                    verticalAlignment = Alignment.CenterVertically) {
                    CircularProgressIndicator(Modifier.size(16.dp), color = Color.White, strokeWidth = 2.dp)
                    Spacer(Modifier.width(10.dp))
                    Text("Preparing zoom…", color = Color.White)
                }
            }
            else -> AndroidView(
                modifier = Modifier.fillMaxSize(),
                factory = { ctx ->
                    SubsamplingScaleImageView(ctx).apply {
                        setMinimumTileDpi(160)
                        maxScale = 8f
                        setDoubleTapZoomStyle(SubsamplingScaleImageView.ZOOM_FOCUS_CENTER)
                        setExecutor(tileExecutor)
                        val previewFile = File(dir, "result_preview.jpg").takeIf { it.exists() }
                        when (src) {
                            is ViewerSource.Pack -> {
                                setRegionDecoderFactory(object : DecoderFactory<ImageRegionDecoder> {
                                    override fun make(): ImageRegionDecoder = TilePackDecoder()
                                })
                                orientation = SubsamplingScaleImageView.ORIENTATION_0
                                val main = ImageSource.uri(Uri.fromFile(src.tiles)).dimensions(src.width, src.height).tilingEnabled()
                                if (previewFile != null) setImage(main, ImageSource.uri(Uri.fromFile(previewFile)))
                                else setImage(main)
                            }
                            is ViewerSource.Plain -> setImage(ImageSource.uri(Uri.fromFile(src.file)).tilingEnabled())
                        }
                    }
                },
            )
        }
        FilledTonalIconButton(onClick = onBack, modifier = Modifier.statusBarsPadding().padding(12.dp)) {
            Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back")
        }
    }
}
