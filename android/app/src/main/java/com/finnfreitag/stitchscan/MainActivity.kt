package com.finnfreitag.stitchscan

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.navigation.NavType
import androidx.navigation.compose.NavHost
import androidx.navigation.navArgument
import androidx.navigation.compose.composable
import androidx.navigation.compose.rememberNavController
import com.finnfreitag.stitchscan.capture.CaptureScreen
import com.finnfreitag.stitchscan.process.ProcessingService
import com.finnfreitag.stitchscan.ui.HomeScreen
import com.finnfreitag.stitchscan.ui.NewScanScreen
import com.finnfreitag.stitchscan.ui.ScanScreen
import com.finnfreitag.stitchscan.ui.SettingsScreen
import com.finnfreitag.stitchscan.ui.ViewerScreen

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        if (android.os.Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) != android.content.pm.PackageManager.PERMISSION_GRANTED
        ) {
            registerForActivityResult(androidx.activity.result.contract.ActivityResultContracts.RequestPermission()) {}
                .launch(android.Manifest.permission.POST_NOTIFICATIONS)
        }
        val openScan = intent?.getStringExtra(ProcessingService.EXTRA_SCAN)
        setContent { StitchTheme { AppNav(openScan) } }
    }
}

@Composable
fun StitchTheme(content: @Composable () -> Unit) {
    val dark = isSystemInDarkTheme()
    val ctx = LocalContext.current
    val scheme = if (android.os.Build.VERSION.SDK_INT >= 31) {
        if (dark) dynamicDarkColorScheme(ctx) else dynamicLightColorScheme(ctx)
    } else if (dark) darkColorScheme(primary = Color(0xFF8AB4F8)) else lightColorScheme(primary = Color(0xFF1A5FB4))
    MaterialTheme(colorScheme = scheme, content = content)
}

@Composable
fun AppNav(openScan: String?) {
    val nav = rememberNavController()
    LaunchedEffect(openScan) { if (openScan != null) nav.navigate("scan/$openScan") }
    NavHost(nav, startDestination = "home") {
        composable("home") {
            HomeScreen(
                onNew = { nav.navigate("new") },
                onOpen = { nav.navigate("scan/$it") },
                onSettings = { nav.navigate("settings") },
            )
        }
        composable("new") {
            NewScanScreen(
                onStart = { id -> nav.navigate("capture/$id") { popUpTo("home") } },
                onBack = { nav.popBackStack() },
            )
        }
        composable("capture/{id}") { e ->
            val id = e.arguments?.getString("id")!!
            CaptureScreen(
                scanId = id,
                onFinish = { nav.navigate("scan/$id?process=true") { popUpTo("home") } },
                onCancel = { nav.navigate("scan/$id") { popUpTo("home") } },
            )
        }
        composable(
            "scan/{id}?process={process}",
            arguments = listOf(navArgument("process") { type = NavType.StringType; defaultValue = "false" }),
        ) { e ->
            val id = e.arguments?.getString("id")!!
            val process = e.arguments?.getString("process") == "true"
            ScanScreen(
                scanId = id,
                autoProcess = process,
                onBack = { nav.popBackStack("home", inclusive = false) },
                onCapture = { nav.navigate("capture/$id") },
                onView = { nav.navigate("viewer/$id") },
            )
        }
        composable("viewer/{id}") { e ->
            ViewerScreen(e.arguments?.getString("id")!!, onBack = { nav.popBackStack() })
        }
        composable("settings") { SettingsScreen(onBack = { nav.popBackStack() }) }
    }
}
