package com.gentlegiant2.textureextractor

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.view.View
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.min
import kotlin.math.roundToInt

/**
 * A spirit level over the camera picture. The bubble goes to the side that is farther from the surface and belongs in
 * the ring. The two bars belong in line with the marks outside them.
 */
class LevelView(context: Context) : View(context) {
    var off: Level.Off? = null
        set(value) {
            field = value
            invalidate()
        }

    private val px = resources.displayMetrics.density
    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
        setShadowLayer(3 * px, 0f, 0f, 0x99000000.toInt())
    }
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply { setShadowLayer(3 * px, 0f, 0f, 0x99000000.toInt()) }
    private val words = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.WHITE
        textSize = 13 * resources.displayMetrics.density * resources.configuration.fontScale
        textAlign = Paint.Align.CENTER
        setShadowLayer(3 * px, 0f, 0f, Color.BLACK)
    }

    override fun onDraw(canvas: Canvas) {
        val o = off ?: return
        val x = width / 2f
        val y = height / 2f
        val twist = o.twist
        val level = o.tilt < 4
        val straight = twist == null || abs(twist) < 5
        line.strokeWidth = 2 * px
        line.color = if (level) Ui.ACCENT else 0xccffffff.toInt()
        canvas.drawCircle(x, y, 17 * px, line)

        // 3 px for each degree, stopping where it would leave the middle of the picture.
        val far = hypot(o.right, o.up) * 3
        val scale = if (far > 0) 3 * px * min(1f, 56 / far) else 0f
        fill.color = if (level) Ui.ACCENT else Color.WHITE
        fill.alpha = if (level) 150 else 210
        canvas.drawCircle(x + o.right * scale, y - o.up * scale, 11 * px, fill)

        if (twist != null) {
            line.color = if (straight) Ui.ACCENT else 0xccffffff.toInt()
            for (side in intArrayOf(-1, 1)) canvas.drawLine(x + side * 66 * px, y, x + side * 76 * px, y, line)
            canvas.save()
            canvas.rotate(twist, x, y)
            line.strokeWidth = 3 * px
            for (side in intArrayOf(-1, 1)) canvas.drawLine(x + side * 34 * px, y, x + side * 60 * px, y, line)
            canvas.restore()
        }

        val say = listOfNotNull(
            if (level) null else "tilt ${o.tilt.roundToInt()}°",
            if (straight) null else "turn ${abs(twist!!).roundToInt()}°",
        ).joinToString("  ·  ")
        if (say.isNotEmpty()) canvas.drawText(say, x, y + 86 * px, words)
    }
}
