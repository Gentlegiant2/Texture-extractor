package com.gentlegiant2.textureextractor

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapShader
import android.graphics.Canvas
import android.graphics.ColorMatrix
import android.graphics.ColorMatrixColorFilter
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Shader
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import kotlin.math.atan2
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min

/**
 * The UV editor: the texture, repeating as it does on the shape, with the outlines of the shape's parts on it. One
 * finger moves the chosen part, or the corner or side it starts on. Two fingers also resize and turn the part, and a tap
 * chooses one.
 */
@SuppressLint("ViewConstructor", "ClickableViewAccessibility")
class UvView(context: Context, private val picked: (Int) -> Unit, private val moved: (List<Place>) -> Unit) : View(context) {
    private var shape = 0
    private var parts = emptyList<Part>()
    private var places = emptyList<Place>()
    /** The part being edited, or -1 for all of them. */
    var chosen = 0
        set(value) { field = value; fit() }
    private var picture: Bitmap? = null
    private var aspect = 1.0
    private var span = 1.0
    private var tiled = false
    var zoom = 1.0
        set(value) { field = value; fit() }

    // The view looks at (ox, oy) on the texture, k pixels to a texture width. y runs up.
    private var ox = 0.5
    private var oy = 0.5
    private var k = 1.0
    private val ground = Paint(Paint.FILTER_BITMAP_FLAG)
    private val line = Paint(Paint.ANTI_ALIAS_FLAG)
    private val name = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Ui.TEXT
        textSize = dp(13).toFloat()
        textAlign = Paint.Align.CENTER
        typeface = Ui.medium
        setShadowLayer(dp(3).toFloat(), 0f, 0f, 0xff000000.toInt())
    }

    init {
        roundCorners(dp(12))
        setBackgroundColor(Ui.TRACK)
        contentDescription = "Texture layout"
    }

    /** The maps as shown: a small copy of the color picture (row 0 at the bottom), and their proportions. */
    fun setPicture(color: Bitmap, ratio: Double, wide: Double, tile: Boolean) {
        picture = color
        aspect = ratio
        span = wide
        tiled = tile
        val mode = if (tile) Shader.TileMode.REPEAT else Shader.TileMode.MIRROR
        ground.shader = BitmapShader(color, mode, mode)
        fit()
    }

    /** The same color settings as on the shape. */
    fun tint(look: ColorLook) {
        val m = look.matrix()
        ground.colorFilter = ColorMatrixColorFilter(ColorMatrix(FloatArray(20) {
            val row = it / 5
            val from = it % 5
            when {
                row == 3 -> if (from == 3) 1f else 0f
                from < 3 -> m[row * 4 + from]
                from == 4 -> m[row * 4 + 3] * 255
                else -> 0f
            }
        }))
        invalidate()
    }

    fun edit(index: Int, now: List<Place>) {
        if (shape != index) start = null
        shape = index
        parts = Models.parts(index, aspect)
        places = now
        fit()
    }

    /** A part's corners on the texture, in texture widths, going round from the bottom left. */
    private fun corners(i: Int): Array<DoubleArray> {
        val m = UvMap.matrix(shape, parts[i], places[i], zoom, span, aspect, tiled)
        val w = parts[i].width
        val h = parts[i].height
        return arrayOf(0.0 to 0.0, w to 0.0, w to h, 0.0 to h).map { (a, b) ->
            doubleArrayOf(m[0] * a + m[1] * b + m[2] + m[6] * a * b, (m[3] * a + m[4] * b + m[5] + m[7] * a * b) / aspect)
        }.toTypedArray()
    }

    /** The points that can be dragged: each corner by itself, then each side with both of its corners. */
    private val handles = listOf(listOf(0), listOf(1), listOf(2), listOf(3), listOf(0, 1), listOf(1, 2), listOf(2, 3), listOf(3, 0))

    /** Where a handle is on the screen. */
    private fun spot(c: Array<DoubleArray>, handle: List<Int>) =
        sx(handle.sumOf { c[it][0] } / handle.size) to sy(handle.sumOf { c[it][1] } / handle.size)

    /** The part and handle under a finger, if any. Corners win over sides. */
    private fun grab(x: Float, y: Float): Pair<Int, List<Int>>? {
        var best: Pair<Int, List<Int>>? = null
        var near = dp(24).toFloat()
        for (i in editing()) {
            val c = corners(i)
            for (handle in handles) {
                val at = spot(c, handle)
                val far = hypot(at.first - x, at.second - y) + if (handle.size > 1) dp(6) else 0
                if (far < near) { near = far; best = i to handle }
            }
        }
        return best
    }

    /** A movement on the texture, as parts of a part's width and height before it was turned. */
    private fun within(i: Int, p: Place, dx: Double, dy: Double): Pair<Double, Double> {
        val m = UvMap.matrix(shape, parts[i], p.copy(warp = Place.FLAT), zoom, span, aspect, tiled)
        fun along(u: Double, v: Double) = (dx * u + dy * v) / (u * u + v * v)
        return along(m[0] * parts[i].width, m[3] * parts[i].width / aspect) to
            along(m[1] * parts[i].height, m[4] * parts[i].height / aspect)
    }

    private fun editing() = if (chosen < 0) parts.indices.toList() else listOf(chosen.coerceAtMost(parts.size - 1))

    /** Frames the chosen outline, and at least one whole copy of the texture. */
    private fun fit() {
        if (width == 0 || parts.isEmpty()) return invalidate()
        var left = 0.0
        var right = 1.0
        var bottom = 0.0
        var top = 1 / aspect
        for (i in editing()) for (p in corners(i)) {
            left = min(left, p[0]); right = max(right, p[0])
            bottom = min(bottom, p[1]); top = max(top, p[1])
        }
        ox = (left + right) / 2
        oy = (bottom + top) / 2
        k = min(width / ((right - left) * 1.2), height / ((top - bottom) * 1.2))
        invalidate()
    }

    private fun sx(x: Double) = (width / 2 + (x - ox) * k).toFloat()
    private fun sy(y: Double) = (height / 2 - (y - oy) * k).toFloat()

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) = fit()

    override fun onDraw(canvas: Canvas) {
        val b = picture ?: return
        val place = Matrix()
        place.setScale((k / b.width).toFloat(), (-k / aspect / b.height).toFloat())
        place.postTranslate(sx(0.0), sy(0.0))
        ground.shader.setLocalMatrix(place)
        canvas.drawPaint(ground)
        canvas.drawColor(0x40000000)    // So that the outlines stand out.
        if (parts.isEmpty()) return
        val editing = editing()
        // The chosen outlines last, on top of the others.
        for (i in parts.indices.sortedBy { it in editing }) {
            val on = i in editing
            val c = corners(i)
            val path = Path()
            path.moveTo(sx(c[0][0]), sy(c[0][1]))
            for (p in 1..3) path.lineTo(sx(c[p][0]), sy(c[p][1]))
            path.close()
            if (on) {
                line.style = Paint.Style.FILL
                line.color = (Ui.ACCENT and 0xffffff) or 0x22000000
                canvas.drawPath(path, line)
            }
            line.style = Paint.Style.STROKE
            line.strokeWidth = dp(if (on) 2 else 1).toFloat()
            line.color = if (on) Ui.ACCENT else 0x99FFFFFF.toInt()
            canvas.drawPath(path, line)
            if (!on) continue
            // A thick stretch marks the part's top, to show which way up it is.
            line.strokeWidth = dp(5).toFloat()
            fun top(t: Double) = c[3][0] + (c[2][0] - c[3][0]) * t to c[3][1] + (c[2][1] - c[3][1]) * t
            val from = top(0.4)
            val to = top(0.6)
            canvas.drawLine(sx(from.first), sy(from.second), sx(to.first), sy(to.second), line)
            if (chosen >= 0 && parts.size > 1)
                canvas.drawText(parts[i].name, sx(c.sumOf { it[0] } / 4), sy(c.sumOf { it[1] } / 4) + dp(5), name)
            line.style = Paint.Style.FILL
            for (handle in handles) {
                val at = spot(c, handle)
                val held = grabbed?.let { it.first == i && it.second == handle } == true
                val r = dp(if (held) 10 else if (handle.size == 1) 7 else 5).toFloat()
                line.color = 0xff000000.toInt()
                canvas.drawCircle(at.first, at.second, r + dp(1.5f), line)
                line.color = if (held) Ui.TEXT else Ui.ACCENT
                canvas.drawCircle(at.first, at.second, r, line)
            }
        }
    }

    /** Whether a touch is inside a part's outline, whatever its shape. */
    private fun inside(i: Int, x: Double, y: Double): Boolean {
        val c = corners(i)
        var odd = false
        for (n in 0..3) {
            val p = c[n]
            val q = c[(n + 1) % 4]
            if ((p[1] > y) != (q[1] > y) && x < p[0] + (y - p[1]) / (q[1] - p[1]) * (q[0] - p[0])) odd = !odd
        }
        return odd
    }

    /** Where everything was when the fingers last changed. Moves are measured from there. */
    private var start: List<Place>? = null
    private var fingers = 0
    private var fromX = 0f
    private var fromY = 0f
    private var apart = 0f
    private var angle = 0f
    private var twisted = 0f
    private var tapping = false
    /** The corner or side being dragged, and the part it belongs to. */
    private var grabbed: Pair<Int, List<Int>>? = null
    private val slop = ViewConfiguration.get(context).scaledTouchSlop

    private companion object {
        /** Degrees two fingers must turn before the part follows. */
        const val TWIST = 4f
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        // Dragging here must not pull the menu down.
        if (e.actionMasked == MotionEvent.ACTION_DOWN) parent.requestDisallowInterceptTouchEvent(true)
        if (parts.isEmpty()) return true
        val lifted = if (e.actionMasked == MotionEvent.ACTION_POINTER_UP) e.actionIndex else -1
        val down = (0 until e.pointerCount).filter { it != lifted }.take(2)
        val two = down.size > 1
        val mx = if (two) (e.getX(down[0]) + e.getX(down[1])) / 2 else e.getX(down[0])
        val my = if (two) (e.getY(down[0]) + e.getY(down[1])) / 2 else e.getY(down[0])
        val gap = if (two) hypot(e.getX(down[1]) - e.getX(down[0]), e.getY(down[1]) - e.getY(down[0])) else 0f
        val now = if (two) Math.toDegrees(atan2(e.getY(down[1]) - e.getY(down[0]), e.getX(down[1]) - e.getX(down[0])).toDouble()).toFloat() else 0f

        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_POINTER_UP -> {
                tapping = e.actionMasked == MotionEvent.ACTION_DOWN
                start = places
                // A second finger lets go of the point: two fingers work on the whole part.
                grabbed = if (e.actionMasked == MotionEvent.ACTION_DOWN) grab(e.x, e.y) else null
                invalidate()
                fingers = down.size
                fromX = mx
                fromY = my
                apart = gap
                angle = now
                twisted = 0f
            }
            MotionEvent.ACTION_MOVE -> {
                val base = start ?: return true
                if (tapping && hypot(mx - fromX, my - fromY) < slop) return true
                tapping = false
                var turn = 0f
                if (fingers > 1) {
                    var d = now - angle
                    if (d > 180) d -= 360
                    if (d < -180) d += 360
                    angle = now
                    twisted += d
                    // Only after a clear twist, or every pinch would turn it a little. The screen's y points down.
                    if (kotlin.math.abs(twisted) > TWIST) turn = -(twisted - TWIST * kotlin.math.sign(twisted))
                }
                val grow = if (fingers > 1 && apart > 0) gap / apart else 1f
                val dx = (mx - fromX) / k * span
                val dy = -(my - fromY) / k * span
                val which = editing()
                val point = grabbed
                places = if (point != null) {
                    // The point moves as far as the finger does. With All chosen, every part's does the same.
                    val (i, handle) = point
                    val by = within(i, base[i], (mx - fromX) / k, -(my - fromY) / k)
                    base.mapIndexed { n, p -> if (n in which) p.dragged(handle, by.first, by.second) else p }
                } else base.mapIndexed { i, p ->
                    if (i !in which) p else p.copy(
                        x = (p.x + dx).coerceIn(-50.0, 50.0), y = (p.y + dy).coerceIn(-50.0, 50.0),
                        size = (p.size * grow).coerceIn(Place.SMALLEST, Place.BIGGEST),
                        turn = if (turn == 0f) p.turn else Place.snap(p.turn + turn))
                }
                moved(places)
                invalidate()
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                start = null
                val held = grabbed
                grabbed = null
                invalidate()
                if (tapping && held == null && e.actionMasked == MotionEvent.ACTION_UP) {
                    val x = ox + (e.x - width / 2) / k
                    val y = oy - (e.y - height / 2) / k
                    val under = parts.indices.filter { inside(it, x, y) }
                    // Parts lie on top of each other at first: another tap takes the next one.
                    if (under.isNotEmpty()) {
                        chosen = under[(under.indexOf(chosen) + 1) % under.size]
                        picked(chosen)
                    }
                } else if (editing().any { i -> corners(i).any { sx(it[0]) !in 0f..width.toFloat() || sy(it[1]) !in 0f..height.toFloat() } }) {
                    fit()    // Something was moved or grown out of sight.
                }
            }
        }
        return true
    }
}

/** The layouts made in the editor, kept with the scan. */
object UvFile {
    private const val FILE = "uv.json"

    /** One list of places for each shape in Models.NAMES, one place for each of its parts. */
    fun load(dir: File): List<List<Place>> {
        val o = try { JSONObject(File(dir, FILE).readText()) } catch (e: Exception) { null }
        return Models.NAMES.mapIndexed { shape, name ->
            val saved = o?.optJSONArray(name)
            List(Models.parts(shape, 1.0).size) { i ->
                val a = saved?.optJSONArray(i)
                if (a == null) Place() else Place(a.optDouble(0, 0.0), a.optDouble(1, 0.0),
                    a.optDouble(2, 1.0).coerceIn(Place.SMALLEST, Place.BIGGEST), a.optDouble(3, 0.0),
                    List(8) { n -> a.optDouble(4 + n, 0.0).coerceIn(-Place.FARTHEST, Place.FARTHEST) })
            }
        }
    }

    fun save(dir: File, layouts: List<List<Place>>) {
        val file = File(dir, FILE)
        try {
            val o = JSONObject()
            for ((shape, places) in layouts.withIndex()) {
                if (places.all { it == Place() }) continue
                o.put(Models.NAMES[shape], JSONArray(places.map { JSONArray(listOf(it.x, it.y, it.size, it.turn) + it.warp) }))
            }
            if (o.length() == 0) file.delete() else file.writeText(o.toString())
        } catch (_: Exception) { } // A full disk only loses the layout.
    }
}
