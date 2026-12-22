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
import android.widget.TextView
import java.io.File
import kotlin.concurrent.thread
import kotlin.math.ceil
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min

class ScanActivity : Activity(), ScanCamera.Listener, TextureView.SurfaceTextureListener {
    private lateinit var preview: TextureView
    private lateinit var status: TextView
    private lateinit var info: TextView
    private lateinit var map: MapView
    private lateinit var detail: ImageView
    private lateinit var dir: File
    private var camera: ScanCamera? = null
    private var shots: List<Pair<Double, Double>> = emptyList()
    private var auto = true
    private var resumed = false
    private var problemUntil = 0L

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        dir = ScanStore.newDir(this)
        val dp = resources.displayMetrics.density
        val pad = (12 * dp).toInt()

        preview = TextureView(this).apply {
            surfaceTextureListener = this@ScanActivity
            setOnClickListener { camera?.shootNow() }
        }
        status = TextView(this).apply {
            textSize = 22f
            setTextColor(Color.WHITE)
            gravity = Gravity.CENTER
            setPadding(pad, pad, pad, pad)
            setBackgroundColor(0xa0000000.toInt())
            text = "Starting camera"
        }
        map = MapView(this)
        detail = ImageView(this)
        val corner = (110 * dp).toInt()
        val mapSize = (150 * dp).toInt()
        val frame = object : FrameLayout(this) {
            // The preview is 3:4, so the box has to be too or the picture would stretch.
            override fun onMeasure(w: Int, h: Int) {
                val width = MeasureSpec.getSize(w)
                super.onMeasure(w, MeasureSpec.makeMeasureSpec(width * 4 / 3, MeasureSpec.EXACTLY))
            }
        }.apply {
            addView(preview, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            addView(status, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.TOP))
            addView(map, FrameLayout.LayoutParams(mapSize, mapSize, Gravity.BOTTOM or Gravity.START))
            addView(detail, FrameLayout.LayoutParams(corner, corner, Gravity.BOTTOM or Gravity.END))
        }
        info = TextView(this).apply {
            textSize = 16f
            setTextColor(Color.WHITE)
            setPadding(pad, pad, pad, pad)
        }
        val autoButton = Button(this).apply {
            text = "Auto: on"
            setOnClickListener {
                auto = !auto
                camera?.auto = auto
                text = if (auto) "Auto: on" else "Auto: off"
            }
        }
        val finishButton = Button(this).apply {
            text = "Finish"
            setOnClickListener { finish() }
        }
        val buttons = LinearLayout(this).apply {
            addView(autoButton, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            addView(finishButton, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
        }
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            fitsSystemWindows = true
            setBackgroundColor(Color.BLACK)
            addView(frame, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            addView(info, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
            addView(buttons, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        })
        showProgress()
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.CAMERA), 1)
        }
    }

    override fun onRequestPermissionsResult(code: Int, permissions: Array<out String>, results: IntArray) {
        super.onRequestPermissionsResult(code, permissions, results)
        if (results.firstOrNull() == PackageManager.PERMISSION_GRANTED) startCamera()
        else status.text = "Camera access is needed. Allow it in Settings > Apps > Texture Extractor > Permissions"
    }

    override fun onResume() { super.onResume(); resumed = true; startCamera() }
    override fun onPause() { resumed = false; stopCamera(); super.onPause() }

    override fun onSurfaceTextureAvailable(s: SurfaceTexture, w: Int, h: Int) = startCamera()
    override fun onSurfaceTextureSizeChanged(s: SurfaceTexture, w: Int, h: Int) {}
    override fun onSurfaceTextureUpdated(s: SurfaceTexture) {}
    override fun onSurfaceTextureDestroyed(s: SurfaceTexture): Boolean { stopCamera(); return true }

    private fun startCamera() {
        val texture = preview.surfaceTexture ?: return
        if (camera != null || !resumed ||
            checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) return
        try {
            camera = ScanCamera(applicationContext, texture, dir, shots, this).also {
                it.auto = auto
                it.open()
            }
        } catch (e: Exception) {
            status.text = "Could not start the camera: ${e.message ?: e}"
        }
    }

    private fun stopCamera() { camera?.close(); camera = null }

    override fun onStatus(message: String, distanceCm: Double?, x: Double, y: Double) = runOnUiThread {
        if (SystemClock.elapsedRealtime() < problemUntil) return@runOnUiThread
        val distance = distanceCm?.let {
            val advice = if (it < 12) ", back up a bit" else if (it > 19) ", closer for more detail" else ""
            "\nabout ${it.toInt()} cm$advice"
        } ?: ""
        status.text = message + distance + if (tooFar(x, y)) "\nToo far from the other shots. Move back" else ""
        map.move(x, y)
    }

    /** Shots that barely overlap the rest cannot add detail to them. */
    private fun tooFar(x: Double, y: Double): Boolean {
        if (shots.isEmpty()) return false
        val cx = shots.map { it.first }.sorted()[shots.size / 2]
        val cy = shots.map { it.second }.sorted()[shots.size / 2]
        return hypot(x - cx, y - cy) > 10
    }

    override fun onShot(shots: List<Pair<Double, Double>>, detail: Bitmap) = runOnUiThread {
        getSystemService(Vibrator::class.java).vibrate(VibrationEffect.createOneShot(60, VibrationEffect.DEFAULT_AMPLITUDE))
        this.shots = shots
        this.detail.setImageBitmap(detail)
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
        val c = Coverage(shots)
        info.text = "${shots.size} shots (about ${Coverage.RECOMMENDED} recommended)\n" +
            "Normals: ${c.normals}    Resolution: ${c.resolution}\n${c.hint}\n\nTap the picture to shoot by hand"
        map.show(shots)
    }

    /**
     * Map of the scanned area. Each shot adds the patch it covered, and the view zooms out to fit everything.
     * The outlined box and ring show where the phone is now.
     */
    class MapView(context: Context) : View(context) {
        private companion object {
            // Half the area one shot covers at 15 cm, in cm.
            const val HALF_W = 8.1
            const val HALF_H = 10.8
        }

        private var shots: List<Pair<Double, Double>> = emptyList()
        private var nowX = 0.0
        private var nowY = 0.0
        // What the map shows now: its center and pixels per cm. These glide towards their targets.
        private var viewX = 0.0
        private var viewY = 0.0
        private var zoom = 0.0
        private val patch = Paint().apply { color = 0x30ffb300 }
        private val grid = Paint().apply { color = 0x30ffffff; strokeWidth = 1f }
        private val dot = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xffffb300.toInt() }
        private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.WHITE
            style = Paint.Style.STROKE
            strokeWidth = 4f
        }

        init { setBackgroundColor(0xa0000000.toInt()) }

        fun show(s: List<Pair<Double, Double>>) { shots = s; invalidate() }
        fun move(nx: Double, ny: Double) { nowX = nx; nowY = ny; invalidate() }

        override fun onDraw(canvas: Canvas) {
            val all = shots + (nowX to nowY)
            val left = all.minOf { it.first } - HALF_W
            val right = all.maxOf { it.first } + HALF_W
            val bottom = all.minOf { it.second } - HALF_H
            val top = all.maxOf { it.second } + HALF_H
            val wantZoom = min(width / (right - left), height / (top - bottom)) * 0.94
            val glide = if (zoom == 0.0) 1.0 else 0.2
            zoom += (wantZoom - zoom) * glide
            viewX += ((left + right) / 2 - viewX) * glide
            viewY += ((bottom + top) / 2 - viewY) * glide

            fun px(v: Double) = (width / 2 + (v - viewX) * zoom).toFloat()
            fun py(v: Double) = (height / 2 - (v - viewY) * zoom).toFloat()
            // Lines every 5 cm make the zooming easy to see.
            val reach = max(width, height) / 2 / zoom
            var g = ceil((viewX - reach) / 5) * 5
            while (g < viewX + reach) { canvas.drawLine(px(g), 0f, px(g), height.toFloat(), grid); g += 5 }
            g = ceil((viewY - reach) / 5) * 5
            while (g < viewY + reach) { canvas.drawLine(0f, py(g), width.toFloat(), py(g), grid); g += 5 }
            for ((sx, sy) in shots)
                canvas.drawRect(px(sx - HALF_W), py(sy + HALF_H), px(sx + HALF_W), py(sy - HALF_H), patch)
            for ((sx, sy) in shots) canvas.drawCircle(px(sx), py(sy), width / 40f, dot)
            canvas.drawRect(px(nowX - HALF_W), py(nowY + HALF_H), px(nowX + HALF_W), py(nowY - HALF_H), ring)
            canvas.drawCircle(px(nowX), py(nowY), width / 20f, ring)
        }
    }
}
