package com.finnfreitag.stitchscan.process

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat
import com.finnfreitag.stitchscan.MainActivity
import com.finnfreitag.stitchscan.R
import com.finnfreitag.stitchscan.StitchApp
import com.finnfreitag.stitchscan.data.ScanState
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicInteger

/** Foreground service so processing continues with the screen off or the app in the background. */
class ProcessingService : Service() {
    private val executor = Executors.newSingleThreadExecutor()
    private val pending = AtomicInteger(0)
    private var wakeLock: PowerManager.WakeLock? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(NotificationChannel(CHANNEL, "Processing", NotificationManager.IMPORTANCE_LOW))
        nm.createNotificationChannel(NotificationChannel(CHANNEL_DONE, "Finished scans", NotificationManager.IMPORTANCE_DEFAULT))
        wakeLock = (getSystemService(Context.POWER_SERVICE) as PowerManager)
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "StitchScan:processing").apply { setReferenceCounted(false) }
    }

    private fun notification(text: String, progress: Int): Notification {
        val pi = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
        return NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_notification)
            .setContentTitle("Stitching scan")
            .setContentText(text)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setProgress(100, progress, progress <= 0)
            .setContentIntent(pi)
            .build()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val app = application as StitchApp
        val type = if (Build.VERSION.SDK_INT >= 29) ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC else 0
        ServiceCompat.startForeground(this, NOTIF_ID, notification("Starting…", 0), type)
        if (intent?.action == ACTION_CANCEL) {
            app.processor.cancelRequested = true
            if (pending.get() == 0) {
                ServiceCompat.stopForeground(this, ServiceCompat.STOP_FOREGROUND_REMOVE)
                stopSelf()
            }
            return START_NOT_STICKY
        }
        val scanId = intent?.getStringExtra(EXTRA_SCAN) ?: return START_NOT_STICKY
        val full = intent.getBooleanExtra(EXTRA_FULL, true)
        app.scans.update(scanId) { it.copy(state = ScanState.PROCESSING, error = null) }
        pending.incrementAndGet()
        wakeLock?.acquire(4 * 60 * 60 * 1000L)
        executor.execute {
            val nm = getSystemService(NotificationManager::class.java)
            val watcher = Thread {
                try {
                    while (!Thread.currentThread().isInterrupted) {
                        app.processor.progress.value?.let {
                            nm.notify(NOTIF_ID, notification("${it.stage} (${if (it.where == "server") "server" else "this device"})",
                                (it.fraction * 100).toInt()))
                        }
                        Thread.sleep(1000)
                    }
                } catch (_: InterruptedException) {
                }
            }.apply { start() }
            try {
                app.processor.run(scanId, full, app.settings.state.value)
            } finally {
                watcher.interrupt()
            }
            val s = app.scans.get(scanId)
            if (s != null && !app.isInForeground) {
                val ok = s.state == ScanState.DONE && s.error == null
                val pi = PendingIntent.getActivity(this, 1,
                    Intent(this, MainActivity::class.java).putExtra(EXTRA_SCAN, scanId), PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
                nm.notify(scanId.hashCode(), NotificationCompat.Builder(this, CHANNEL_DONE)
                    .setSmallIcon(R.drawable.ic_notification)
                    .setContentTitle(if (ok) "Scan ready" else "Scan failed")
                    .setContentText(if (ok) s.name else (s.error ?: s.name))
                    .setAutoCancel(true).setContentIntent(pi).build())
            }
            if (pending.decrementAndGet() == 0) {
                wakeLock?.release()
                ServiceCompat.stopForeground(this, ServiceCompat.STOP_FOREGROUND_REMOVE)
                stopSelf()
            }
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        executor.shutdown()
        wakeLock?.release()
        super.onDestroy()
    }

    companion object {
        const val CHANNEL = "processing"
        const val CHANNEL_DONE = "done"
        const val NOTIF_ID = 1
        const val EXTRA_SCAN = "scan"
        const val EXTRA_FULL = "full"
        const val ACTION_CANCEL = "cancel"

        fun start(context: Context, scanId: String, full: Boolean) {
            ContextCompat.startForegroundService(context,
                Intent(context, ProcessingService::class.java).putExtra(EXTRA_SCAN, scanId).putExtra(EXTRA_FULL, full))
        }

        fun cancel(context: Context) {
            ContextCompat.startForegroundService(context, Intent(context, ProcessingService::class.java).setAction(ACTION_CANCEL))
        }
    }
}
