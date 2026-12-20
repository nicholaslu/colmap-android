package sfm.engine.test

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.os.BatteryManager
import android.os.Binder
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import android.os.SystemClock
import org.json.JSONObject
import sfm.engine.SfmNative
import java.io.File
import java.io.PrintWriter
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Foreground service that runs one SfM job in the ":sfm" process.
 * Progress, thermal state and the result are sent as package-local broadcasts
 * and written to <output>/progress.csv.
 */
class SfmService : Service() {
    companion object {
        const val ACTION_START = "sfm.engine.test.START"
        const val ACTION_CANCEL = "sfm.engine.test.CANCEL"
        const val ACTION_PROGRESS = "sfm.engine.test.PROGRESS"
        const val ACTION_DONE = "sfm.engine.test.DONE"
        const val EXTRA_DATASET = "dataset"
        const val EXTRA_MAPPER = "mapper"
        private const val CHANNEL = "sfm"
        private const val NOTE_ID = 1

        /** Options text for a dataset folder: images/, intrinsics.json, optional priors.txt, options_extra.txt. */
        fun buildOptions(dataset: File, mapper: String, out: File): String {
            val intr = JSONObject(File(dataset, "intrinsics.json").readText())
            val sb = StringBuilder()
            sb.append("image_dir=").append(File(dataset, "images").absolutePath).append('\n')
            sb.append("output_dir=").append(out.absolutePath).append('\n')
            for (k in listOf("fx", "fy", "cx", "cy", "k1", "k2", "p1", "p2", "k3"))
                sb.append(k).append('=').append(intr.getDouble(k)).append('\n')
            sb.append("pixel_origin=opencv\n")
            sb.append("mapper=").append(mapper).append('\n')
            val priors = File(dataset, "priors.txt")
            if (priors.isFile) sb.append("priors=").append(priors.absolutePath).append('\n')
            val extra = File(dataset, "options_extra.txt")
            if (extra.isFile) sb.append(extra.readText()).append('\n')
            return sb.toString()
        }
    }

    @Volatile private var handle = 0L
    @Volatile private var running = false
    private var wakeLock: PowerManager.WakeLock? = null

    override fun onBind(intent: Intent?): IBinder = Binder() // lets the UI notice a crash

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_CANCEL -> {
                val h = handle
                if (h != 0L) SfmNative.cancel(h)
                if (!running) stopSelf()
            }
            ACTION_START -> if (!running) {
                running = true
                startInForeground("starting")
                val ds = File(intent.getStringExtra(EXTRA_DATASET)!!)
                val mapper = intent.getStringExtra(EXTRA_MAPPER) ?: "incremental"
                Thread({ runJob(ds, mapper) }, "sfm-job").start()
            }
        }
        return START_NOT_STICKY
    }

    private fun runJob(ds: File, mapper: String) {
        val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
        wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "sfm:job").apply { acquire(3 * 3600_000L) }
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val out = File(ds, "out_${mapper}_$stamp")
        out.mkdirs()
        val csv = PrintWriter(File(out, "progress.csv"))
        shareOverAdb(out)
        csv.println("t_s,stage,fraction,thermal_status,battery_temp_c,message")
        val t0 = SystemClock.elapsedRealtime()
        var maxThermal = -1
        var maxBatt = -1000.0
        var lastNote = 0L
        var rc = SfmNative.ERR_INTERNAL
        var report = "{}"
        var error = ""
        try {
            val opts = buildOptions(ds, mapper, out)
            File(out, "options.txt").writeText(opts)
            val h = SfmNative.create()
            handle = h
            rc = SfmNative.run(h, opts) { stage, frac, msg ->
                val now = SystemClock.elapsedRealtime()
                val th = if (Build.VERSION.SDK_INT >= 29) pm.currentThermalStatus else -1
                val bt = batteryTempC()
                maxThermal = maxOf(maxThermal, th)
                maxBatt = maxOf(maxBatt, bt)
                csv.printf(Locale.US, "%.1f,%d,%.4f,%d,%.1f,\"%s\"%n", (now - t0) / 1000.0, stage,
                    frac, th, bt, msg.replace('"', '\''))
                if (now - lastNote > 1000) {
                    lastNote = now
                    csv.flush()
                    val text = "${SfmNative.STAGES.getOrElse(stage) { "?" }} ${(frac * 100).toInt()}%  $msg"
                    notify(text, ongoing = true)
                    sendBroadcast(Intent(ACTION_PROGRESS).setPackage(packageName)
                        .putExtra("stage", stage).putExtra("fraction", frac)
                        .putExtra("message", msg).putExtra("thermal", th).putExtra("battery_c", bt)
                        .putExtra("elapsed_s", (now - t0) / 1000.0))
                }
            }
            report = SfmNative.report(h)
            error = SfmNative.lastError(h)
            handle = 0L
            SfmNative.destroy(h)
        } catch (t: Throwable) {
            error = "app: $t"
        } finally {
            csv.close()
            val summary = JSONObject()
                .put("rc", rc).put("error", error).put("output_dir", out.absolutePath)
                .put("wall_s", (SystemClock.elapsedRealtime() - t0) / 1000.0)
                .put("max_thermal_status", maxThermal).put("max_battery_temp_c", maxBatt)
                .put("device", Build.MANUFACTURER + " " + Build.MODEL)
                .put("library", SfmNative.version())
            try { summary.put("report", JSONObject(report)) } catch (_: Throwable) { summary.put("report_raw", report) }
            File(out, "app_summary.json").writeText(summary.toString(1))
            shareOverAdb(out)
            sendBroadcast(Intent(ACTION_DONE).setPackage(packageName).putExtra("summary", summary.toString(1)))
            wakeLock?.let { if (it.isHeld) it.release() }
            running = false
            stopForeground(STOP_FOREGROUND_DETACH)
            notify(if (rc == 0) "finished" else "ended: rc=$rc $error", ongoing = false)
            stopSelf()
        }
    }

    /** Test app only: let `adb pull` read the results (app files in Android/data are owner-only). */
    private fun shareOverAdb(dir: File) {
        dir.setReadable(true, false); dir.setExecutable(true, false)
        dir.walk().forEach { f ->
            f.setReadable(true, false)
            if (f.isDirectory) f.setExecutable(true, false)
        }
    }

    private fun batteryTempC(): Double {
        val i = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED)) ?: return -1.0
        return i.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, -10) / 10.0
    }

    private fun note(text: String, ongoing: Boolean): Notification {
        val nm = getSystemService(NotificationManager::class.java)
        if (nm.getNotificationChannel(CHANNEL) == null)
            nm.createNotificationChannel(NotificationChannel(CHANNEL, "SfM job", NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE)
        val b = Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_notify_sync)
            .setContentTitle("COLMAP Android test")
            .setContentText(text)
            .setOngoing(ongoing)
            .setOnlyAlertOnce(true)
            .setContentIntent(open)
        if (ongoing) {
            val cancel = PendingIntent.getService(this, 1,
                Intent(this, SfmService::class.java).setAction(ACTION_CANCEL), PendingIntent.FLAG_IMMUTABLE)
            b.addAction(Notification.Action.Builder(null, "Cancel", cancel).build())
        }
        return b.build()
    }

    private fun notify(text: String, ongoing: Boolean) =
        getSystemService(NotificationManager::class.java).notify(NOTE_ID, note(text, ongoing))

    private fun startInForeground(text: String) {
        val n = note(text, true)
        if (Build.VERSION.SDK_INT >= 29)
            startForeground(NOTE_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        else startForeground(NOTE_ID, n)
    }

    override fun onTimeout(startId: Int, fgsType: Int) { // Android 15 dataSync limit
        val h = handle
        if (h != 0L) SfmNative.cancel(h)
    }
}
