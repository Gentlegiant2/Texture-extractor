package com.gentlegiant2.textureextractor

import android.annotation.SuppressLint
import android.app.Activity
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.os.Bundle
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.Toast
import java.io.File
import kotlin.concurrent.thread
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

/** Picks by hand which part of a merged scan is the texture. */
class CropActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val result = try { ScanResult(File(intent.getStringExtra(ResultActivity.DIR)!!)) } catch (e: Exception) {
            Toast.makeText(this, "Could not open this result", Toast.LENGTH_LONG).show()
            finish()
            return
        }
        val size = label("", 12f, Ui.DIM).apply { gravity = Gravity.CENTER; setPadding(dp(12), dp(10), dp(12), dp(10)) }
        val view = CropView(this, result.width.toFloat(), result.height.toFloat()) { box ->
            size.text = "${box.width.roundToInt()} × ${box.height.roundToInt()} px · drag corners, edges or the middle"
        }
        val shapes = Segmented(this, listOf("Free", "Square"), height = 44) { view.square = it == 1 }
        fun show(r: Rect) {
            view.box = CropBox(r.left.toFloat(), r.top.toFloat(), r.right.toFloat(), r.bottom.toFloat())
            val square = abs(r.width() - r.height()) <= 1
            shapes.selected = if (square) 1 else 0
            view.square = square
        }
        show(savedInstanceState?.getIntArray(BOX)?.let { Rect(it[0], it[1], it[2], it[3]) } ?: result.area())
        cropView = view

        val top = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(8), dp(16), dp(8))
            addView(pill("Cancel", 0, Ui.DIM, 44) { finish() }, LinearLayout.LayoutParams(WRAP_CONTENT, dp(44)))
            addView(label("Crop", 16f, medium = true).apply { gravity = Gravity.CENTER }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            addView(pill("Done", Ui.ACCENT, Ui.ON_ACCENT, 40, 20) {
                try {
                    result.setArea(view.pixels())
                    finish()
                } catch (e: Exception) {
                    Toast.makeText(context, "Could not save the crop: ${e.message ?: e}", Toast.LENGTH_LONG).show()
                }
            }, LinearLayout.LayoutParams(WRAP_CONTENT, dp(40)))
        }
        val bottom = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), 0, dp(20), dp(16))
            addView(size)
            addView(shapes)
            addView(LinearLayout(context).apply {
                addView(pill("Auto crop", Ui.SURFACE, Ui.TEXT) { show(result.auto) }, LinearLayout.LayoutParams(0, dp(48), 1f))
                addView(pill("Whole scan", Ui.SURFACE, Ui.TEXT) { show(result.full) },
                    LinearLayout.LayoutParams(0, dp(48), 1f).apply { leftMargin = dp(10) })
            }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(10) })
        }
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Ui.BG)
            addView(top)
            addView(view, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
            addView(bottom)
            clearOfBars()
        })

        thread {
            var sample = 1
            while (max(result.width, result.height) / (sample * 2) >= 1600) sample *= 2
            val picture = try {
                BitmapFactory.decodeFile(result.colorFile.path, BitmapFactory.Options().apply { inSampleSize = sample })
            } catch (e: OutOfMemoryError) { null }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                if (picture != null) view.picture = picture
                else Toast.makeText(this, "Could not load the picture", Toast.LENGTH_LONG).show()
            }
        }
    }

    private var cropView: CropView? = null

    override fun onSaveInstanceState(out: Bundle) {
        super.onSaveInstanceState(out)
        cropView?.pixels()?.let { out.putIntArray(BOX, intArrayOf(it.left, it.top, it.right, it.bottom)) }
    }

    private companion object { const val BOX = "box" }
}

/** The picture with a box on it that can be dragged by its corners, edges or middle. */
private class CropView(context: Context, private val imageW: Float, private val imageH: Float, private val changed: (CropBox) -> Unit) :
    View(context) {
    var picture: Bitmap? = null
        set(value) { field = value; invalidate() }
    var box = CropBox(0f, 0f, imageW, imageH)
        set(value) { field = value; changed(value); invalidate() }
    var square = false
        set(value) {
            field = value
            if (value && abs(box.width - box.height) > 1.5f) box = box.squared()
        }

    /** The smallest side that can be picked. */
    private val least = min(256f, min(imageW, imageH))
    private var scale = 1f
    private var left0 = 0f
    private var top0 = 0f
    private var held: Pair<Int, Int>? = null
    private var start = box
    private var downX = 0f
    private var downY = 0f
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)

    init { contentDescription = "Crop box. Drag its corners, edges or middle" }

    override fun onSizeChanged(w: Int, h: Int, oldW: Int, oldH: Int) {
        val margin = dp(22).toFloat()
        scale = max(0.001f, min((w - 2 * margin) / imageW, (h - 2 * margin) / imageH))
        left0 = (w - imageW * scale) / 2
        top0 = (h - imageH * scale) / 2
    }

    private fun onScreen(b: CropBox) = RectF(left0 + b.left * scale, top0 + b.top * scale, left0 + b.right * scale, top0 + b.bottom * scale)

    /** The box in whole pixels of the merged picture. */
    fun pixels(): Rect {
        var width = box.width.roundToInt()
        var height = box.height.roundToInt()
        if (square) { width = min(width, height); height = width }
        val x = box.left.roundToInt().coerceIn(0, max(0, imageW.toInt() - width))
        val y = box.top.roundToInt().coerceIn(0, max(0, imageH.toInt() - height))
        return Rect(x, y, x + width, y + height)
    }

    override fun onDraw(canvas: Canvas) {
        val whole = onScreen(CropBox(0f, 0f, imageW, imageH))
        picture?.let { canvas.drawBitmap(it, null, whole, paint) }
        val r = onScreen(box)
        paint.style = Paint.Style.FILL
        paint.color = 0xb4000000.toInt()
        canvas.drawRect(whole.left, whole.top, whole.right, r.top, paint)
        canvas.drawRect(whole.left, r.bottom, whole.right, whole.bottom, paint)
        canvas.drawRect(whole.left, r.top, r.left, r.bottom, paint)
        canvas.drawRect(r.right, r.top, whole.right, r.bottom, paint)
        // Lines in thirds help to line things up.
        paint.color = 0x66ffffff
        paint.strokeWidth = dp(1).toFloat()
        for (i in 1..2) {
            val x = r.left + r.width() * i / 3
            val y = r.top + r.height() * i / 3
            canvas.drawLine(x, r.top, x, r.bottom, paint)
            canvas.drawLine(r.left, y, r.right, y, paint)
        }
        paint.style = Paint.Style.STROKE
        paint.color = 0xffffffff.toInt()
        canvas.drawRect(r, paint)
        // Handles on the corners and in the middle of each edge.
        paint.color = Ui.ACCENT
        paint.strokeWidth = dp(4).toFloat()
        paint.strokeCap = Paint.Cap.ROUND
        val long = min(dp(22).toFloat(), min(r.width(), r.height()) / 3)
        for ((x, sx) in listOf(r.left to 1, r.right to -1)) for ((y, sy) in listOf(r.top to 1, r.bottom to -1)) {
            canvas.drawLine(x, y, x + sx * long, y, paint)
            canvas.drawLine(x, y, x, y + sy * long, paint)
        }
        for (y in listOf(r.top, r.bottom)) canvas.drawLine(r.centerX() - long / 2, y, r.centerX() + long / 2, y, paint)
        for (x in listOf(r.left, r.right)) canvas.drawLine(x, r.centerY() - long / 2, x, r.centerY() + long / 2, paint)
        paint.strokeCap = Paint.Cap.BUTT
        paint.style = Paint.Style.FILL
    }

    /** What a finger at x, y takes hold of, or null if it is away from the box. */
    private fun hold(x: Float, y: Float): Pair<Int, Int>? {
        val r = onScreen(box)
        val near = dp(34).toFloat()
        if (x < r.left - near || x > r.right + near || y < r.top - near || y > r.bottom + near) return null
        // In a small box the edges reach less far in, so that the middle can still be moved.
        val inX = min(near, max(dp(10).toFloat(), r.width() / 3))
        val inY = min(near, max(dp(10).toFloat(), r.height() / 3))
        val h = if (x < r.left + inX) -1 else if (x > r.right - inX) 1 else 0
        val v = if (y < r.top + inY) -1 else if (y > r.bottom - inY) 1 else 0
        return h to v
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                held = hold(e.x, e.y)
                start = box
                downX = e.x
                downY = e.y
                return held != null
            }
            MotionEvent.ACTION_MOVE -> held?.let { (h, v) ->
                box = start.drag(h, v, (e.x - downX) / scale, (e.y - downY) / scale, square, imageW, imageH, least)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> held = null
        }
        return true
    }
}
