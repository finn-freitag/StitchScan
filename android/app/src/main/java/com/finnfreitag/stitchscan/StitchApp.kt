package com.finnfreitag.stitchscan

import android.app.Application
import androidx.lifecycle.DefaultLifecycleObserver
import androidx.lifecycle.LifecycleOwner
import androidx.lifecycle.ProcessLifecycleOwner
import com.finnfreitag.stitchscan.data.ScanState
import com.finnfreitag.stitchscan.data.ScanStore
import com.finnfreitag.stitchscan.data.SettingsStore
import com.finnfreitag.stitchscan.export.Exporter
import com.finnfreitag.stitchscan.process.Processor
import java.io.File

class StitchApp : Application() {
    lateinit var settings: SettingsStore
    lateinit var scans: ScanStore
    lateinit var processor: Processor
    lateinit var exporter: Exporter
    @Volatile var isInForeground = false

    override fun onCreate() {
        super.onCreate()
        settings = SettingsStore(this)
        scans = ScanStore(this)
        processor = Processor(this, scans)
        exporter = Exporter(this, scans)
        // scans that were processing when the app was killed
        for (s in scans.scans.value) if (s.state == ScanState.PROCESSING) {
            scans.update(s.id) {
                it.copy(state = if (it.resultFile != null) ScanState.DONE else ScanState.FAILED,
                    error = "Processing was interrupted. Please start it again.")
            }
        }
        File(cacheDir, "export").deleteRecursively()
        ProcessLifecycleOwner.get().lifecycle.addObserver(object : DefaultLifecycleObserver {
            override fun onStart(owner: LifecycleOwner) { isInForeground = true }
            override fun onStop(owner: LifecycleOwner) { isInForeground = false }
        })
    }
}
