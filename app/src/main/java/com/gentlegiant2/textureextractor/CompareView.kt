package com.gentlegiant2.textureextractor

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BitmapRegionDecoder
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import java.io.File
import java.util.concurrent.Executors
import kotlin.math.max
import kotlin.math.min

/** Zoom and pan over two images of the same size, too large to load whole. Only the visible part is read in detail. */
class CompareView(context: Context, files: List<File>) : View(context) {
    private class Detail(val bitmap: Bitmap, val area: Rect, val index: Int)

    private val worker = Executors.newSingleThreadExecutor()
    private val paint = Paint(Paint.FILTER_BITMAP_FLAG)
    private val paths = files.map { it.path }
    private val decoders = arrayOfNulls<BitmapRegionDecoder>(files.size)
    private val overview = arrayOfNulls<Bitmap>(files.size)
    private var detail: Detail? = null
    private var request = 0
    private var imageW = 0
    private var imageH = 0
    private var scale = 0f          // Screen pixels per image pixel.
    private var centerX = 0f
    private var centerY = 0f

    /** Which of the two images is showing. */
    var index = 0
        set(value) { if (field != value) { field = value; invalidate(); load() } }

    init {
        worker.execute {
            for ((i, path) in paths.withIndex()) {
                val d = try { BitmapRegionDecoder.newInstance(path) } catch (e: Exception) { null } ?: continue
                val small = BitmapFactory.decodeFile(path, BitmapFactory.Options().apply { inSampleSize = 8 })
                post {
                    decoders[i] = d
                    overview[i] = small
                    imageW = d.width
                    imageH = d.height
                    if (scale == 0f) fit()
                    invalidate()
                    load()
                }
            }
        }
    }

    private fun fitScale() = min(width / imageW.toFloat(), height / imageH.toFloat())

    private fun fit() {
        if (imageW == 0 || width == 0) return
        scale = fitScale()
        centerX = imageW / 2f
        centerY = imageH / 2f
    }

    override fun onSizeChanged(w: Int, h: Int, oldW: Int, oldH: Int) { fit(); load() }

    override fun onDetachedFromWindow() {
        super.onDetachedFromWindow()
        worker.execute { decoders.forEach { it?.recycle() } }
        worker.shutdown()
    }

    private fun visible() = Rect(
        max(0, (centerX - width / 2f / scale).toInt()), max(0, (centerY - height / 2f / scale).toInt()),
        min(imageW, (centerX + width / 2f / scale).toInt() + 1), min(imageH, (centerY + height / 2f / scale).toInt() + 1))

    /** Reads the visible part in the background. Newer requests replace older ones. */
    private fun load() {
        val d = decoders[index] ?: return
        if (scale <= 0f || worker.isShutdown) return
        val area = visible()
        if (area.isEmpty) return
        val which = index
        val id = ++request
        var sample = 1
        while (sample * 2 * scale <= 1f) sample *= 2
        worker.execute {
            if (id != request) return@execute
            val b = try {
                d.decodeRegion(area, BitmapFactory.Options().apply { inSampleSize = sample })
            } catch (e: Exception) { null } ?: return@execute
            post { if (which == index) { detail = Detail(b, area, which); invalidate() } }
        }
    }

    private fun place(r: Rect) = RectF(
        (r.left - centerX) * scale + width / 2f, (r.top - centerY) * scale + height / 2f,
        (r.right - centerX) * scale + width / 2f, (r.bottom - centerY) * scale + height / 2f)

    override fun onDraw(canvas: Canvas) {
        if (scale <= 0f) return
        overview[index]?.let { canvas.drawBitmap(it, null, place(Rect(0, 0, imageW, imageH)), paint) }
        detail?.takeIf { it.index == index }?.let { canvas.drawBitmap(it.bitmap, null, place(it.area), paint) }
    }

    private fun changed() {
        val halfW = min(imageW / 2f, width / 2f / scale)
        val halfH = min(imageH / 2f, height / 2f / scale)
        centerX = centerX.coerceIn(halfW, imageW - halfW)
        centerY = centerY.coerceIn(halfH, imageH - halfH)
        invalidate()
        load()
    }

    private fun zoomAt(x: Float, y: Float, wanted: Float) {
        if (scale <= 0f) return
        val next = wanted.coerceIn(fitScale(), 8f)
        // Keep the point under the finger in place.
        centerX += (x - width / 2f) * (1 / scale - 1 / next)
        centerY += (y - height / 2f) * (1 / scale - 1 / next)
        scale = next
        changed()
    }

    private val pinch = ScaleGestureDetector(context, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
        override fun onScale(d: ScaleGestureDetector): Boolean { zoomAt(d.focusX, d.focusY, scale * d.scaleFactor); return true }
    })
    private val drag = GestureDetector(context, object : GestureDetector.SimpleOnGestureListener() {
        override fun onDown(e: MotionEvent) = true
        override fun onScroll(first: MotionEvent?, e: MotionEvent, dx: Float, dy: Float): Boolean {
            if (scale <= 0f) return true
            centerX += dx / scale
            centerY += dy / scale
            changed()
            return true
        }
        override fun onDoubleTap(e: MotionEvent): Boolean {
            if (scale > 0f) zoomAt(e.x, e.y, if (scale < fitScale() * 1.5f) 2f else fitScale())
            return true
        }
    })

    @Suppress("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        pinch.onTouchEvent(e)
        drag.onTouchEvent(e)
        return true
    }
}
