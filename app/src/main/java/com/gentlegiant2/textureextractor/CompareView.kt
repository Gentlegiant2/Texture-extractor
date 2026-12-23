package com.gentlegiant2.textureextractor

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BitmapRegionDecoder
import android.graphics.Canvas
import android.graphics.ColorFilter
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

/**
 * Zoom and pan over several pictures of the same area. The files are too large to load whole, so only the visible part
 * is read in detail. Pictures given as loaders are smaller, and are loaded whole when first shown.
 */
class CompareView(context: Context, files: List<File>, private val loaders: List<() -> Bitmap>) : View(context) {
    private class Detail(val bitmap: Bitmap, val area: Rect, val index: Int)

    private val worker = Executors.newSingleThreadExecutor()
    private val paint = Paint(Paint.FILTER_BITMAP_FLAG)
    private val paths = files.map { it.path }
    private val decoders = arrayOfNulls<BitmapRegionDecoder>(files.size)
    private val overview = arrayOfNulls<Bitmap>(files.size + loaders.size)
    private var detail: Detail? = null
    private var request = 0
    private var imageW = 0
    private var imageH = 0
    private var scale = 0f          // Screen pixels per image pixel.
    private var centerX = 0f
    private var centerY = 0f

    /** Which picture is showing: the files first, then the loaders. */
    var index = 0
        set(value) { if (field != value) { field = value; invalidate(); load() } }

    /** Color settings to show the pictures with. */
    var colors: ColorFilter? = null
        set(value) { field = value; paint.colorFilter = value; invalidate() }

    /** Only this part is shown. */
    var bounds = Rect()
        set(value) { if (field != value) { field = value; scale = 0f; detail = null; fit(); invalidate(); load() } }

    /** Drops a loaded picture, so it is made again when next shown. */
    fun forget(i: Int) { overview[i] = null; if (index == i) load() }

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
                    if (bounds.isEmpty) bounds = Rect(0, 0, imageW, imageH)
                    if (scale == 0f) fit()
                    invalidate()
                    load()
                }
            }
        }
    }

    private fun fitScale() = min(width / bounds.width().toFloat(), height / bounds.height().toFloat())

    private fun fit() {
        if (bounds.isEmpty || width == 0) return
        scale = fitScale()
        centerX = bounds.exactCenterX()
        centerY = bounds.exactCenterY()
    }

    override fun onSizeChanged(w: Int, h: Int, oldW: Int, oldH: Int) { fit(); load() }

    override fun onDetachedFromWindow() {
        super.onDetachedFromWindow()
        worker.execute { decoders.forEach { it?.recycle() } }
        worker.shutdown()
    }

    private fun visible() = Rect(
        max(bounds.left, (centerX - width / 2f / scale).toInt()), max(bounds.top, (centerY - height / 2f / scale).toInt()),
        min(bounds.right, (centerX + width / 2f / scale).toInt() + 1), min(bounds.bottom, (centerY + height / 2f / scale).toInt() + 1))

    /** Reads the visible part in the background. Newer requests replace older ones. */
    private fun load() {
        if (worker.isShutdown) return
        if (index >= decoders.size) { loadWhole(index); return }
        val d = decoders[index] ?: return
        if (scale <= 0f) return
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

    private fun loadWhole(i: Int) {
        if (overview[i] != null) return
        // These are big, so keep only the one on screen.
        for (k in decoders.size until overview.size) if (k != i) overview[k] = null
        worker.execute {
            val b = try { loaders[i - decoders.size]() } catch (e: Exception) { null } catch (e: OutOfMemoryError) { null }
            if (b != null) post { if (index == i) { overview[i] = b; invalidate() } }
        }
    }

    private fun place(r: Rect) = RectF(
        (r.left - centerX) * scale + width / 2f, (r.top - centerY) * scale + height / 2f,
        (r.right - centerX) * scale + width / 2f, (r.bottom - centerY) * scale + height / 2f)

    override fun onDraw(canvas: Canvas) {
        if (scale <= 0f) return
        canvas.clipRect(place(bounds))
        overview[index]?.let { canvas.drawBitmap(it, null, place(Rect(0, 0, imageW, imageH)), paint) }
        detail?.takeIf { it.index == index }?.let { canvas.drawBitmap(it.bitmap, null, place(it.area), paint) }
    }

    private fun changed() {
        val halfW = min(bounds.width() / 2f, width / 2f / scale)
        val halfH = min(bounds.height() / 2f, height / 2f / scale)
        centerX = centerX.coerceIn(bounds.left + halfW, max(bounds.left + halfW, bounds.right - halfW))
        centerY = centerY.coerceIn(bounds.top + halfH, max(bounds.top + halfH, bounds.bottom - halfH))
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
