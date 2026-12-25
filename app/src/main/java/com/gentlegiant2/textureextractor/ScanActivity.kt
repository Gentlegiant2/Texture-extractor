package com.gentlegiant2.textureextractor

import android.Manifest
import android.app.Activity
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.SurfaceTexture
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.LayerDrawable
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Bundle
import android.os.SystemClock
import android.os.VibrationEffect
import android.os.Vibrator
import android.view.Gravity
import android.view.TextureView
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import java.io.File
import kotlin.concurrent.thread
import kotlin.math.ceil
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

class ScanActivity : Activity(), ScanCamera.Listener, TextureView.SurfaceTextureListener, SensorEventListener {
    companion object { const val MODE = "mode" }

    private lateinit var setup: ScanSetup
    /** A normal scan takes no shots by itself until its height is set. */
    private var heightSet = false
    /** How far the surface is right now, going by the focus. */
    private var reading: Double? = null
    private lateinit var heightButton: Button
    private lateinit var preview: TextureView
    private lateinit var status: TextView
    private lateinit var count: TextView
    private lateinit var beside: TextView
    private lateinit var progress: ProgressBar
    private lateinit var hint: TextView
    private lateinit var caption: TextView
    private lateinit var map: MapView
    private lateinit var detail: ImageView
    private lateinit var dir: File
    private var camera: ScanCamera? = null
    private var shots: List<Pair<Double, Double>> = emptyList()
    private var auto = true
    private var resumed = false
    private var problemUntil = 0L
    private var sweeping = false
    private var sweepFrames = 0
    private lateinit var sweepTool: Tool
    private lateinit var autoButton: Button
    private lateinit var flashButton: Button
    private var flash = true
    private lateinit var shutter: View
    private val level = Level()
    private lateinit var levelView: LevelView
    /** How the phone is turned right now, once the sensor has said. */
    private val turn = FloatArray(9)
    private var turnKnown = false
    private var roomy = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val mode = ScanMode.valueOf(intent.getStringExtra(MODE) ?: ScanMode.NORMAL.name)
        setup = ScanSetup(mode)
        heightSet = mode != ScanMode.NORMAL
        dir = ScanStore.newDir(this)
        preview = TextureView(this).apply {
            surfaceTextureListener = this@ScanActivity
            setOnClickListener { takeShot() }
        }
        status = label("Starting camera", 15f, medium = true).apply {
            gravity = Gravity.CENTER
            background = rounded(Ui.GLASS, dp(22))
            setPadding(dp(16), dp(10), dp(16), dp(10))
        }
        autoButton = pill("Auto", Ui.ACCENT, Ui.ON_ACCENT, 44, 22, 13f) {
            auto = !auto
            camera?.auto = auto && heightSet
            showAuto()
        }
        flashButton = pill("Flash", Ui.ACCENT, Ui.ON_ACCENT, 44, 22, 13f) {
            flash = !flash
            camera?.useFlash(flash)
            showFlash()
            showProgress()
        }
        map = MapView(this, setup).apply {
            background = rounded(Ui.GLASS, dp(16))
            roundCorners(dp(16))
        }
        heightButton = pill("Set height", Ui.ACCENT, Ui.ON_ACCENT, 52, 26, 16f) { useHeight() }
        heightButton.visibility = if (heightSet) View.GONE else View.VISIBLE
        map.visibility = if (heightSet) View.VISIBLE else View.INVISIBLE
        detail = ImageView(this).apply {
            roundCorners(dp(16))
            foreground = rounded(0, dp(16), Color.WHITE, dp(2))
            contentDescription = "Sharpness check of the last shot"
            visibility = View.GONE
        }
        levelView = LevelView(this)
        val top = LinearLayout(this).apply {
            setPadding(dp(12), dp(8), dp(12), 0)
            addView(iconButton(R.drawable.ic_close, "Close", Ui.GLASS) { finish() }, LinearLayout.LayoutParams(dp(44), dp(44)))
            addView(FrameLayout(context).apply {
                addView(status, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.CENTER_HORIZONTAL))
            }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f).apply { leftMargin = dp(8); rightMargin = dp(8) })
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.END
                addView(autoButton, LinearLayout.LayoutParams(WRAP_CONTENT, dp(44)))
                addView(flashButton, LinearLayout.LayoutParams(WRAP_CONTENT, dp(44)).apply { topMargin = dp(8) })
            })
            clearOfBars(bottom = false)
        }
        val frame = object : FrameLayout(this) {
            // The preview is 3:4, so the box has to be too or the picture would stretch.
            override fun onMeasure(w: Int, h: Int) {
                val width = MeasureSpec.getSize(w)
                super.onMeasure(w, MeasureSpec.makeMeasureSpec(width * 4 / 3, MeasureSpec.EXACTLY))
            }
        }.apply {
            addView(preview, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            addView(levelView, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            addView(top, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.TOP))
            addView(map, FrameLayout.LayoutParams(dp(128), dp(128), Gravity.BOTTOM or Gravity.START)
                .apply { setMargins(dp(12), 0, 0, dp(12)) })
            addView(detail, FrameLayout.LayoutParams(dp(100), dp(100), Gravity.BOTTOM or Gravity.END)
                .apply { setMargins(0, 0, dp(12), dp(12)) })
            addView(heightButton, FrameLayout.LayoutParams(WRAP_CONTENT, dp(52), Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL)
                .apply { bottomMargin = dp(20) })
        }

        count = label("", 16f, medium = true)
        beside = label("", 12f, Ui.DIM)
        progress = progressLine()
        hint = label("", 14f)
        caption = label("", 12f, Ui.DIM)
        shutter = View(this).apply {
            val ring = GradientDrawable().apply { shape = GradientDrawable.OVAL; setColor(0); setStroke(dp(3), Ui.TEXT) }
            val disc = GradientDrawable().apply { shape = GradientDrawable.OVAL; setColor(Ui.TEXT) }
            val both = LayerDrawable(arrayOf(ring, disc)).apply { setLayerInset(1, dp(7), dp(7), dp(7), dp(7)) }
            background = pressable(both, dp(38))
            isClickable = true
            isFocusable = true
            contentDescription = "Take a shot now"
            setOnClickListener { takeShot() }
        }
        sweepTool = Tool(this, R.drawable.ic_sweep, "Shine sweep") { setSweep(!sweeping) }
        val finishTool = Tool(this, R.drawable.ic_check, "Finish") { finish() }.apply { tint(Ui.ACCENT) }
        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(12), dp(20), dp(12))
            addView(LinearLayout(context).apply {
                gravity = Gravity.BOTTOM
                addView(count, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
                addView(beside)
            })
            addView(progress, LinearLayout.LayoutParams(MATCH_PARENT, dp(6)).apply { topMargin = dp(8) })
            addView(hint, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(10) })
            addView(caption, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(4) })
            addView(View(context), LinearLayout.LayoutParams(0, 0, 1f))
            addView(LinearLayout(context).apply {
                gravity = Gravity.CENTER_VERTICAL
                addView(sweepTool, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
                addView(FrameLayout(context).apply {
                    addView(shutter, FrameLayout.LayoutParams(dp(76), dp(76), Gravity.CENTER))
                }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
                addView(finishTool, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            })
            clearOfBars(top = false)
        }
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Ui.BG)
            addView(frame, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            addView(panel, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        })
        showProgress()
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.CAMERA), 1)
        }
    }

    /** Takes the distance to the surface right now as the height of this scan. */
    private fun useHeight() {
        val now = reading
        if (now == null) {
            onProblem("Can't read the distance yet. Hold still a moment")
            return
        }
        // Far away the distance read from focus is rough, so a reading a bit past the limit counts as the limit.
        if (now < ScanSetup.LOWEST - 0.5 || now > ScanSetup.HIGHEST * 1.25) {
            onProblem("Hold it between ${ScanSetup.LOWEST} and ${ScanSetup.HIGHEST} cm, then set the height")
            return
        }
        settle(now)
    }

    private fun settle(cm: Double) {
        setup = ScanSetup(setup.mode, cm)
        heightSet = true
        // The way it is held now is the way to hold it for the rest of the scan.
        if (turnKnown) level.hold(turn)
        camera?.let {
            it.setup = setup
            it.auto = auto
        }
        map.setup = setup
        map.visibility = View.VISIBLE
        heightButton.visibility = View.GONE
        showProgress()
    }

    private fun takeShot() {
        if (sweeping) return
        // A shot taken by hand settles the height too.
        if (!heightSet) settle(reading ?: setup.distance)
        camera?.shootNow()
    }

    private fun showAuto() {
        val ink = if (auto) Ui.ON_ACCENT else Ui.TEXT
        autoButton.text = if (auto) "Auto" else "Auto off"
        autoButton.setTextColor(ink)
        autoButton.background = pressable(rounded(if (auto) Ui.ACCENT else Ui.GLASS, dp(22)), dp(22))
        autoButton.stateDescription = if (auto) "On" else "Off"
    }

    private fun showFlash() {
        val ink = if (flash) Ui.ON_ACCENT else Ui.TEXT
        flashButton.text = if (flash) "Flash" else "Flash off"
        flashButton.setTextColor(ink)
        flashButton.background = pressable(rounded(if (flash) Ui.ACCENT else Ui.GLASS, dp(22)), dp(22))
        flashButton.stateDescription = if (flash) "On" else "Off"
    }

    override fun onRequestPermissionsResult(code: Int, permissions: Array<out String>, results: IntArray) {
        super.onRequestPermissionsResult(code, permissions, results)
        if (results.firstOrNull() == PackageManager.PERMISSION_GRANTED) startCamera()
        else status.text = "Camera access is needed. Allow it in Settings > Apps > Texture Extractor > Permissions"
    }

    override fun onResume() {
        super.onResume()
        resumed = true
        level.restarted()
        val sensors = getSystemService(SensorManager::class.java)
        sensors.getDefaultSensor(Sensor.TYPE_GAME_ROTATION_VECTOR)?.let { sensors.registerListener(this, it, SensorManager.SENSOR_DELAY_UI) }
        startCamera()
    }

    override fun onPause() {
        resumed = false
        turnKnown = false
        getSystemService(SensorManager::class.java).unregisterListener(this)
        stopCamera()
        super.onPause()
    }

    override fun onSensorChanged(e: SensorEvent) {
        SensorManager.getRotationMatrixFromVector(turn, e.values)
        turnKnown = true
        val off = level.read(turn)
        levelView.off = off
        camera?.let {
            it.off = off
            it.offCounts = level.isSet
        }
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    override fun onSurfaceTextureAvailable(s: SurfaceTexture, w: Int, h: Int) = startCamera()
    override fun onSurfaceTextureSizeChanged(s: SurfaceTexture, w: Int, h: Int) {}
    override fun onSurfaceTextureUpdated(s: SurfaceTexture) {}
    override fun onSurfaceTextureDestroyed(s: SurfaceTexture): Boolean { stopCamera(); return true }

    private fun startCamera() {
        val texture = preview.surfaceTexture ?: return
        if (camera != null || !resumed ||
            checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) return
        try {
            camera = ScanCamera(applicationContext, texture, dir, setup, shots, flash, this).also {
                it.auto = auto && heightSet
                it.open()
            }
        } catch (e: Exception) {
            status.text = "Could not start the camera: ${e.message ?: e}"
        }
    }

    private fun stopCamera() {
        if (sweeping) setSweep(false)
        camera?.close()
        camera = null
    }

    private fun setSweep(on: Boolean) {
        sweeping = on
        camera?.sweep(on)
        detail.visibility = if (on || shots.isEmpty()) View.GONE else View.VISIBLE
        showProgress()
    }

    override fun onSweep(frames: Int, x: Double, y: Double) = runOnUiThread {
        sweepFrames = frames
        map.paint(x, y)
        showProgress()
    }

    override fun onSweepEnd() = runOnUiThread { if (sweeping) setSweep(false) }

    override fun onStatus(message: String, distanceCm: Double?, x: Double, y: Double) = runOnUiThread {
        reading = distanceCm
        if (SystemClock.elapsedRealtime() < problemUntil) return@runOnUiThread
        val distance = distanceCm?.let {
            val advice = if (!heightSet) "" else if (it < setup.nearest) ", back up a bit" else if (it > setup.farthest) ", closer for more detail" else ""
            (if (setup.mode == ScanMode.CLOSE) "\nabout %.1f cm".format(it) else "\nabout ${it.toInt()} cm") + advice
        } ?: ""
        val say = if (!heightSet && (message == "Ready" || message == "Hold still")) "Hold at your scan height" else message
        status.text = say + distance + when {
            sweeping || shots.isEmpty() -> ""
            nearest(x, y) > setup.reach -> "\nToo far from your last area. Move back a little"
            nearest(x, y) > setup.spacing -> "\nA big step. Smaller ones give more detail"
            else -> ""
        }
        map.move(x, y)
    }

    /** Distance to the closest shot. It has to overlap by about half, or a new one cannot be joined on. */
    private fun nearest(x: Double, y: Double) = shots.minOf { hypot(x - it.first, y - it.second) }

    override fun onShot(shots: List<Pair<Double, Double>>, detail: Bitmap, roomy: Boolean) = runOnUiThread {
        // A macro scan has no height to set, so its first shot says how to hold the phone.
        if (!level.isSet && turnKnown) level.hold(turn)
        if (roomy && !this.roomy) onProblem("Strong room light")
        this.roomy = roomy
        getSystemService(Vibrator::class.java).vibrate(VibrationEffect.createOneShot(60, VibrationEffect.DEFAULT_AMPLITUDE))
        this.shots = shots
        this.detail.setImageBitmap(detail)
        if (!sweeping) this.detail.visibility = View.VISIBLE
        if (shots.size == 1) preview.getBitmap(240, 320)?.let { thumb ->
            thread {
                try {
                    File(dir, "thumb.jpg").outputStream().use { thumb.compress(Bitmap.CompressFormat.JPEG, 85, it) }
                } catch (_: Exception) { } // Only a list picture, the scan itself is fine without it.
            }
        }
        showProgress()
    }

    override fun onProblem(message: String) = runOnUiThread {
        status.text = message
        problemUntil = SystemClock.elapsedRealtime() + 1800
    }

    override fun onFatal(message: String) = runOnUiThread {
        status.text = message
        problemUntil = Long.MAX_VALUE
    }

    private fun showProgress() {
        map.show(shots)
        sweepTool.usable(sweeping || (flash && shots.size >= 3))
        // A scan is lit one way from start to finish.
        flashButton.usable(shots.isEmpty())
        sweepTool.name(if (sweeping) "End sweep" else "Shine sweep")
        sweepTool.tint(if (sweeping) Ui.ACCENT else Ui.TEXT)
        shutter.usable(!sweeping)
        autoButton.usable(!sweeping)
        if (sweeping) {
            val painted = map.painted()
            count.text = "Shine sweep · $painted%"
            beside.text = "$sweepFrames frames"
            progress.progress = painted
            hint.text = if (roomy) "The room is too bright for the sweep to measure shine. Dim the light, or end the sweep"
                else "Move slowly in lanes about ${(setup.brush * 1.7).roundToInt()} cm apart, at the same height as the photos"
            caption.text = "Fill the map with blue, then end the sweep"
            return
        }
        val c = Coverage(shots, setup.step, setup.spacing)
        count.text = "${shots.size} ${if (shots.size == 1) "shot" else "shots"}"
        beside.text = "about ${Coverage.RECOMMENDED} recommended"
        progress.progress = min(100, shots.size * 100 / Coverage.RECOMMENDED)
        hint.text = when {
            !heightSet -> "Hold the phone level and as high as you want to scan from, then tap Set height"
            !flash && shots.size < 3 -> "No flash: the shape needs at least 3 shots from different places. Keep your shadow off the surface"
            roomy -> "The room light is much stronger than the flash, so shine can't be measured and fine detail suffers. Dim it or scan lower"
            else -> c.hint
        }
        val away = if (heightSet) "${setup.distance.toInt()} cm away" else "height not set"
        val relief = if (flash) "normals ${c.normals}" else "no flash"
        caption.text = "${setup.mode.title}, $away · $relief · resolution ${c.resolution}" +
            if (sweepFrames > 0) "\nSweep saved: $sweepFrames frames, ${map.painted()}% of the area" else ""
    }

    /**
     * Map of the scanned area. Each shot adds the patch it covered, and the view zooms out to fit everything.
     * The outlined box and ring show where the phone is now.
     */
    class MapView(context: Context, var setup: ScanSetup) : View(context) {
        private var shots: List<Pair<Double, Double>> = emptyList()
        private var nowX = 0.0
        private var nowY = 0.0
        // What the map shows now: its center and pixels per cm. These glide towards their targets.
        private var viewX = 0.0
        private var viewY = 0.0
        private var zoom = 0.0
        private val patch = Paint().apply { color = 0x30d4f25a }
        private val grid = Paint().apply { color = 0x30ffffff; strokeWidth = 1f }
        private val dot = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Ui.ACCENT }
        private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.WHITE
            style = Paint.Style.STROKE
            strokeWidth = 4f
        }

        // Small swept squares, sized to the height, and the part of them inside the area worth sweeping.
        private val square get() = setup.brush / 3.4
        private val swept = HashSet<Pair<Int, Int>>()
        private val wanted = HashSet<Pair<Int, Int>>()
        private val blue = Paint().apply { color = 0x9040a0ff.toInt() }

        fun show(s: List<Pair<Double, Double>>) {
            if (s.size != shots.size) {
                wanted.clear()
                // The outer edges of the photos are left out, because few photos overlap there.
                for ((x, y) in s) for (i in cell(x - setup.halfWidth * 0.6)..cell(x + setup.halfWidth * 0.6))
                    for (j in cell(y - setup.halfHeight * 0.6)..cell(y + setup.halfHeight * 0.6)) wanted += i to j
            }
            shots = s
            invalidate()
        }

        private fun cell(v: Double) = Math.floor(v / square).toInt()

        fun paint(x: Double, y: Double) {
            for (i in cell(x - setup.brush)..cell(x + setup.brush)) for (j in cell(y - setup.brush)..cell(y + setup.brush))
                if (hypot((i + 0.5) * square - x, (j + 0.5) * square - y) < setup.brush) swept += i to j
            invalidate()
        }

        fun painted() = if (wanted.isEmpty()) 0 else wanted.count { it in swept } * 100 / wanted.size
        fun move(nx: Double, ny: Double) { nowX = nx; nowY = ny; invalidate() }

        override fun onDraw(canvas: Canvas) {
            val all = shots + (nowX to nowY)
            val left = all.minOf { it.first } - setup.halfWidth
            val right = all.maxOf { it.first } + setup.halfWidth
            val bottom = all.minOf { it.second } - setup.halfHeight
            val top = all.maxOf { it.second } + setup.halfHeight
            val wantZoom = min(width / (right - left), height / (top - bottom)) * 0.94
            val glide = if (zoom == 0.0) 1.0 else 0.2
            zoom += (wantZoom - zoom) * glide
            viewX += ((left + right) / 2 - viewX) * glide
            viewY += ((bottom + top) / 2 - viewY) * glide

            fun px(v: Double) = (width / 2 + (v - viewX) * zoom).toFloat()
            fun py(v: Double) = (height / 2 - (v - viewY) * zoom).toFloat()
            // Lines every 5 cm make the zooming easy to see, farther apart when scanning from high up.
            val reach = max(width, height) / 2 / zoom
            val gap = if (setup.distance <= 40) 5.0 else if (setup.distance <= 100) 20.0 else 50.0
            var g = ceil((viewX - reach) / gap) * gap
            while (g < viewX + reach) { canvas.drawLine(px(g), 0f, px(g), height.toFloat(), grid); g += gap }
            g = ceil((viewY - reach) / gap) * gap
            while (g < viewY + reach) { canvas.drawLine(0f, py(g), width.toFloat(), py(g), grid); g += gap }
            for ((sx, sy) in shots)
                canvas.drawRect(px(sx - setup.halfWidth), py(sy + setup.halfHeight), px(sx + setup.halfWidth), py(sy - setup.halfHeight), patch)
            for ((i, j) in swept)
                canvas.drawRect(px(i * square), py((j + 1) * square), px((i + 1) * square), py(j * square), blue)
            for ((sx, sy) in shots) canvas.drawCircle(px(sx), py(sy), width / 40f, dot)
            canvas.drawRect(px(nowX - setup.halfWidth), py(nowY + setup.halfHeight), px(nowX + setup.halfWidth), py(nowY - setup.halfHeight), ring)
            canvas.drawCircle(px(nowX), py(nowY), width / 20f, ring)
        }
    }
}
