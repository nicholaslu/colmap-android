package sfm.engine.test

import android.Manifest
import android.app.Activity
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.ServiceConnection
import android.os.Build
import android.os.Bundle
import android.os.IBinder
import android.view.WindowInsets
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.ScrollView
import android.widget.Spinner
import android.widget.TextView
import java.io.File

/**
 * Minimal test screen. Datasets are folders under
 *   /sdcard/Android/data/sfm.engine.test/files/datasets/<name>/
 * each with images/ (<stamp ns>.jpg), intrinsics.json and optionally priors.txt
 * and options_extra.txt. The job runs in SfmService (process ":sfm").
 * The engine library itself is loaded only in the ":sfm" process.
 */
class MainActivity : Activity() {
    private lateinit var status: TextView
    private lateinit var result: TextView
    private lateinit var bar: ProgressBar
    private lateinit var datasets: Spinner
    private lateinit var mapper: RadioGroup
    private var bound = false
    private var finished = true

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            when (i.action) {
                SfmService.ACTION_PROGRESS -> {
                    val stage = i.getIntExtra("stage", 0)
                    val frac = i.getDoubleExtra("fraction", 0.0)
                    bar.progress = ((stage + frac) / 5.0 * 1000).toInt()
                    status.text = String.format(
                        "%.0f s  %s %.0f%%\n%s\nthermal status %d, battery %.1f °C",
                        i.getDoubleExtra("elapsed_s", 0.0), stageName(stage), frac * 100,
                        i.getStringExtra("message"), i.getIntExtra("thermal", -1),
                        i.getDoubleExtra("battery_c", 0.0))
                }
                SfmService.ACTION_DONE -> {
                    finished = true
                    bar.progress = 1000
                    status.text = "done"
                    result.text = i.getStringExtra("summary")
                    unbind()
                }
            }
        }
    }

    private val conn = object : ServiceConnection {
        override fun onServiceConnected(n: ComponentName?, b: IBinder?) {}
        override fun onServiceDisconnected(n: ComponentName?) {
            if (!finished) {
                finished = true
                status.text = "engine process died (native crash or killed by the system)"
            }
            unbind()
        }
    }

    private fun stageName(s: Int) = arrayOf("setup", "features", "matching", "mapping", "output").getOrElse(s) { "?" }

    private fun root(): File = File(getExternalFilesDir(null), "datasets").apply { mkdirs() }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val pad = (12 * resources.displayMetrics.density).toInt()
        val col = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(pad, pad, pad, pad) }
        col.addView(TextView(this).apply { text = "SfM test"; textSize = 22f; setPadding(0, 0, 0, pad) })
        col.addView(TextView(this).apply { text = "Datasets in ${root().absolutePath}" })
        datasets = Spinner(this)
        col.addView(datasets)
        mapper = RadioGroup(this).apply { orientation = RadioGroup.HORIZONTAL }
        val inc = RadioButton(this).apply { text = "incremental"; id = 1 }
        val glo = RadioButton(this).apply { text = "global"; id = 2 }
        mapper.addView(inc); mapper.addView(glo); mapper.check(1)
        col.addView(mapper)
        val row = LinearLayout(this)
        row.addView(Button(this).apply { text = "Start"; setOnClickListener { start() } })
        row.addView(Button(this).apply { text = "Cancel"; setOnClickListener { cancel() } })
        row.addView(Button(this).apply { text = "Refresh"; setOnClickListener { refresh() } })
        col.addView(row)
        bar = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply { max = 1000 }
        col.addView(bar, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        status = TextView(this)
        col.addView(status)
        result = TextView(this).apply { setTextIsSelectable(true); typeface = android.graphics.Typeface.MONOSPACE; textSize = 11f }
        col.addView(result)
        val scroll = ScrollView(this).apply { addView(col) }
        // Android 15+ draws apps targeting SDK 35 edge to edge: keep content clear of the system bars.
        if (Build.VERSION.SDK_INT >= 35) {
            scroll.setOnApplyWindowInsetsListener { v, ins ->
                val b = ins.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                v.setPadding(b.left, b.top, b.right, b.bottom)
                ins
            }
        }
        setContentView(scroll)
        @Suppress("DEPRECATION") // dark status bar icons on the light background
        window.decorView.systemUiVisibility = android.view.View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR

        val filter = IntentFilter().apply {
            addAction(SfmService.ACTION_PROGRESS); addAction(SfmService.ACTION_DONE)
        }
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED)
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        } else {
            @Suppress("UnspecifiedRegisterReceiverFlag")
            registerReceiver(receiver, filter)
        }
        refresh()
    }

    private fun refresh() {
        val names = root().listFiles { f -> File(f, "intrinsics.json").isFile }?.map { it.name }?.sorted() ?: emptyList()
        datasets.adapter = ArrayAdapter(this, android.R.layout.simple_spinner_dropdown_item, names)
        status.text = if (names.isEmpty()) "no datasets (each needs images/ and intrinsics.json)"
                      else "${names.size} dataset(s)"
    }

    private fun start() {
        val name = datasets.selectedItem as? String ?: return
        if (!finished) return
        finished = false
        result.text = ""
        status.text = "starting"
        val i = Intent(this, SfmService::class.java).setAction(SfmService.ACTION_START)
            .putExtra(SfmService.EXTRA_DATASET, File(root(), name).absolutePath)
            .putExtra(SfmService.EXTRA_MAPPER, if (mapper.checkedRadioButtonId == 2) "global" else "incremental")
        startForegroundService(i)
        bound = bindService(Intent(this, SfmService::class.java), conn, 0)
    }

    private fun cancel() {
        startService(Intent(this, SfmService::class.java).setAction(SfmService.ACTION_CANCEL))
        status.text = "cancelling…"
    }

    private fun unbind() {
        if (bound) { unbindService(conn); bound = false }
    }

    override fun onDestroy() {
        unregisterReceiver(receiver)
        unbind()
        super.onDestroy()
    }
}
