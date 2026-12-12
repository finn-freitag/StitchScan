package com.finnfreitag.stitchscan.capture

import android.Manifest
import android.content.pm.PackageManager
import android.view.MotionEvent
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.camera.camera2.interop.ExperimentalCamera2Interop
import androidx.camera.view.PreviewView
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.Undo
import androidx.compose.material.icons.filled.Check
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.FlashlightOff
import androidx.compose.material.icons.filled.FlashlightOn
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.FilledTonalIconButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.content.ContextCompat
import androidx.lifecycle.compose.LocalLifecycleOwner
import com.finnfreitag.stitchscan.StitchApp
import com.finnfreitag.stitchscan.data.CaptureMode
import kotlin.math.min

private val Good = Color(0xFF4CAF50)
private val Warn = Color(0xFFFFC107)

@androidx.annotation.OptIn(ExperimentalCamera2Interop::class)
@Composable
fun CaptureScreen(scanId: String, onFinish: () -> Unit, onCancel: () -> Unit) {
    val context = LocalContext.current
    val app = context.applicationContext as StitchApp
    val scan = remember { app.scans.get(scanId) }
    if (scan == null) {
        LaunchedEffect(Unit) { onCancel() }
        return
    }
    var granted by remember {
        mutableStateOf(ContextCompat.checkSelfPermission(context, Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED)
    }
    val launcher = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { granted = it }
    LaunchedEffect(Unit) { if (!granted) launcher.launch(Manifest.permission.CAMERA) }
    if (!granted) {
        Column(Modifier.fillMaxSize().padding(32.dp), verticalArrangement = Arrangement.Center,
            horizontalAlignment = Alignment.CenterHorizontally) {
            Text("StitchScan needs the camera to take the photos.", textAlign = TextAlign.Center)
            Spacer(Modifier.height(16.dp))
            Button(onClick = { launcher.launch(Manifest.permission.CAMERA) }) { Text("Allow camera") }
            TextButton(onClick = onCancel) { Text("Back") }
        }
        return
    }

    val settings = app.settings.state.value
    val specs = remember { CameraSpecs.query(context) }
    val plan = remember {
        if (scan.mode == CaptureMode.GRID)
            GridPlan.compute(scan.widthCm, scan.heightCm, specs, settings.targetDpi, settings.overlapPct)
        else null
    }
    val controller = remember {
        CaptureController(context, app.scans, scanId, specs, plan, settings.overlapPct / 100.0, settings.autoCapture)
    }
    DisposableEffect(Unit) { onDispose { controller.release() } }
    val st by controller.state.collectAsState()
    val lifecycleOwner = LocalLifecycleOwner.current
    var torch by remember { mutableStateOf(false) }
    var confirmExit by remember { mutableStateOf(false) }
    BackHandler { confirmExit = true }

    Box(Modifier.fillMaxSize().background(Color.Black)) {
        AndroidView(
            modifier = Modifier.fillMaxSize(),
            factory = { ctx ->
                PreviewView(ctx).apply {
                    scaleType = PreviewView.ScaleType.FIT_CENTER
                    controller.bind(lifecycleOwner, this)
                    setOnTouchListener { v, e ->
                        if (e.action == MotionEvent.ACTION_UP) {
                            controller.tapToFocus(this, e.x, e.y)
                            v.performClick()
                        }
                        true
                    }
                }
            }
        )

        // guidance overlay: center reticle and the target of the next photo
        Canvas(Modifier.fillMaxSize()) {
            val c = Offset(size.width / 2, size.height / 2)
            // preview is 3:4 fit-center; frame size in px
            val fw = min(size.width, size.height * 3f / 4f)
            val fh = fw * 4f / 3f
            val color = if (st.onTarget) Good else Color.White
            drawCircle(color, radius = fw * 0.05f, center = c, style = Stroke(width = 3.dp.toPx()))
            drawLine(color, c - Offset(fw * 0.09f, 0f), c - Offset(fw * 0.055f, 0f), 3.dp.toPx())
            drawLine(color, c + Offset(fw * 0.055f, 0f), c + Offset(fw * 0.09f, 0f), 3.dp.toPx())
            drawLine(color, c - Offset(0f, fw * 0.09f), c - Offset(0f, fw * 0.055f), 3.dp.toPx())
            drawLine(color, c + Offset(0f, fw * 0.055f), c + Offset(0f, fw * 0.09f), 3.dp.toPx())
            if (st.hasTarget && st.tracking) {
                val t = c + Offset((st.targetX * fw).toFloat(), (st.targetY * fh).toFloat())
                val tc = Offset(t.x.coerceIn(24f, size.width - 24f), t.y.coerceIn(24f, size.height - 24f))
                drawCircle(if (st.onTarget) Good else Warn, radius = fw * 0.06f, center = tc, style = Stroke(width = 4.dp.toPx()))
                if (!st.onTarget) drawLine(Warn.copy(alpha = 0.7f), c, tc, 2.dp.toPx())
            }
        }

        // top: progress and messages
        Column(
            Modifier.fillMaxWidth().statusBarsPadding().padding(12.dp)
                .background(Color.Black.copy(alpha = 0.55f), RoundedCornerShape(12.dp)).padding(12.dp)
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                val total = plan?.count
                Text(
                    if (total != null) "Photo ${min(st.photos + 1, total)} of $total" else "${st.photos} photos",
                    color = Color.White, fontWeight = FontWeight.Bold, fontSize = 18.sp
                )
                Spacer(Modifier.weight(1f))
                if (plan != null) Text("hold ~${plan.heightCm.toInt()} cm high", color = Color.White.copy(alpha = 0.8f), fontSize = 13.sp)
            }
            Spacer(Modifier.height(4.dp))
            val msg = when {
                st.capturing -> "Capturing…"
                !st.sharp && st.photos > 0 -> "Image is blurry – hold steady or tap to focus"
                else -> st.message
            }
            Text(msg, color = if (st.onTarget) Good else Color.White, fontSize = 15.sp)
            st.lastError?.let { Text(it, color = Color(0xFFFF8A80), fontSize = 13.sp) }
        }

        // bottom: grid map, controls
        Column(
            Modifier.align(Alignment.BottomCenter).fillMaxWidth().navigationBarsPadding().padding(12.dp),
            horizontalAlignment = Alignment.CenterHorizontally
        ) {
            if (plan != null && plan.count > 1) GridMap(plan, st.photos)
            Spacer(Modifier.height(12.dp))
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceEvenly) {
                FilledTonalIconButton(onClick = { controller.undo() }, enabled = st.photos > 0) {
                    Icon(Icons.AutoMirrored.Filled.Undo, "Undo last photo")
                }
                FilledTonalIconButton(onClick = { torch = !torch; controller.setTorch(torch) }) {
                    Icon(if (torch) Icons.Filled.FlashlightOn else Icons.Filled.FlashlightOff, "Light")
                }
                // shutter
                Box(
                    Modifier.size(76.dp).clip(CircleShape).border(4.dp, Color.White, CircleShape).padding(6.dp)
                        .clip(CircleShape).background(if (st.capturing) Color.Gray else Color.White)
                        .then(Modifier),
                    contentAlignment = Alignment.Center
                ) {
                    IconButton(onClick = { controller.capture() }, modifier = Modifier.fillMaxSize()) {}
                }
                FilledTonalIconButton(onClick = { confirmExit = true }) { Icon(Icons.Filled.Close, "Cancel") }
                FilledTonalIconButton(onClick = onFinish, enabled = st.photos >= 2 || (st.photos == 1 && plan?.count == 1)) {
                    Icon(Icons.Filled.Check, "Finish")
                }
            }
        }
    }

    if (confirmExit) {
        AlertDialog(
            onDismissRequest = { confirmExit = false },
            title = { Text("Leave capture?") },
            text = { Text("The photos taken so far are kept. You can continue this scan later or process it now.") },
            confirmButton = { TextButton(onClick = { confirmExit = false; onCancel() }) { Text("Leave") } },
            dismissButton = { TextButton(onClick = { confirmExit = false }) { Text("Stay") } },
        )
    }
}

@Composable
private fun GridMap(plan: GridPlan, done: Int) {
    val cell = when {
        plan.cols <= 6 -> 22.dp
        plan.cols <= 10 -> 16.dp
        else -> 10.dp
    }
    Column(
        Modifier.background(Color.Black.copy(alpha = 0.55f), RoundedCornerShape(8.dp)).padding(6.dp),
        verticalArrangement = Arrangement.spacedBy(2.dp)
    ) {
        for (r in 0 until plan.rows) {
            Row(horizontalArrangement = Arrangement.spacedBy(2.dp)) {
                for (c in 0 until plan.cols) {
                    // index of this cell in serpentine order
                    val idx = r * plan.cols + if (r % 2 == 0) c else plan.cols - 1 - c
                    val color = when {
                        idx < done -> Good
                        idx == done -> Warn
                        else -> Color.White.copy(alpha = 0.25f)
                    }
                    Box(Modifier.width(cell).height(cell * 4 / 3).background(color, RoundedCornerShape(2.dp)))
                }
            }
        }
    }
}
