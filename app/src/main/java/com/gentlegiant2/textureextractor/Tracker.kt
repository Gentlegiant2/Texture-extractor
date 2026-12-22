package com.gentlegiant2.textureextractor

import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.sqrt

/**
 * Follows how the surface slides through small brightness images (W x H), to estimate how far the phone moved.
 * Shifts are in pixels of the small image. Plain Kotlin, so it can be tested off the phone.
 */
class Tracker {
    companion object {
        const val W = 160
        const val H = 120
        private const val BLUR = 6
        private const val RANGE = 10
        private const val REKEY = 8
        private const val MARGIN = REKEY + RANGE + 2
    }

    /** Total content shift since the start. */
    var x = 0.0; private set
    var y = 0.0; private set
    /** Shift since the previous frame. */
    var speed = 0.0; private set
    /** False when the surface has too little detail, or the phone moved too fast to follow. */
    var locked = false; private set

    private var key: FloatArray? = null
    private var keyX = 0.0
    private var keyY = 0.0
    private var lastDx = 0
    private var lastDy = 0

    fun update(luma: FloatArray) {
        val cur = highPass(luma)
        val ref = key
        if (ref == null) { rekey(cur); locked = false; return }

        var best = -2.0
        var bx = 0
        var by = 0
        val scores = Array(2 * RANGE + 1) { DoubleArray(2 * RANGE + 1) }
        for (j in 0..2 * RANGE) for (i in 0..2 * RANGE) {
            val s = score(ref, cur, lastDx + i - RANGE, lastDy + j - RANGE)
            scores[j][i] = s
            if (s > best) { best = s; bx = i; by = j }
        }
        if (best < 0.5) {
            // Lost: keep the last known position and start following again from here.
            locked = false
            speed = 0.0
            rekey(cur)
            return
        }
        val row = scores[by]
        val sx = if (bx in 1 until 2 * RANGE) peak(row[bx - 1], row[bx], row[bx + 1]) else 0.0
        val sy = if (by in 1 until 2 * RANGE) peak(scores[by - 1][bx], row[bx], scores[by + 1][bx]) else 0.0
        lastDx += bx - RANGE
        lastDy += by - RANGE
        val nx = keyX + lastDx + sx
        val ny = keyY + lastDy + sy
        speed = hypot(nx - x, ny - y)
        x = nx
        y = ny
        locked = true
        if (abs(lastDx) > REKEY || abs(lastDy) > REKEY) rekey(cur)
    }

    private fun rekey(cur: FloatArray) {
        key = cur
        keyX = x
        keyY = y
        lastDx = 0
        lastDy = 0
    }

    private fun peak(a: Double, b: Double, c: Double): Double {
        val d = a - 2 * b + c
        return if (d < -1e-9) (0.5 * (a - c) / d).coerceIn(-0.5, 0.5) else 0.0
    }

    /** Correlation between the reference and the current image shifted by (dx, dy). */
    private fun score(ref: FloatArray, cur: FloatArray, dx: Int, dy: Int): Double {
        // Past the margin the shifted samples would leave the image.
        if (abs(dx) > MARGIN || abs(dy) > MARGIN) return -1.0
        var n = 0; var sa = 0f; var sb = 0f; var saa = 0f; var sbb = 0f; var sab = 0f
        var yy = MARGIN
        while (yy < H - MARGIN) {
            var xx = MARGIN
            while (xx < W - MARGIN) {
                val a = ref[yy * W + xx]
                val b = cur[(yy + dy) * W + xx + dx]
                sa += a; sb += b; saa += a * a; sbb += b * b; sab += a * b; n++
                xx += 3
            }
            yy += 3
        }
        val va = saa - sa * sa / n
        val vb = sbb - sb * sb / n
        if (va < 0.05 * n || vb < 0.05 * n) return -1.0
        return (sab - sa * sb / n) / sqrt(va.toDouble() * vb)
    }

    /** Removes the flash's glow, which moves with the phone and would otherwise look like "no movement". */
    private fun highPass(src: FloatArray): FloatArray {
        val sum = DoubleArray((W + 1) * (H + 1))
        for (j in 0 until H) {
            var row = 0.0
            for (i in 0 until W) {
                row += src[j * W + i]
                sum[(j + 1) * (W + 1) + i + 1] = sum[j * (W + 1) + i + 1] + row
            }
        }
        return FloatArray(W * H) { k ->
            val i = k % W
            val j = k / W
            val x0 = maxOf(0, i - BLUR); val x1 = minOf(W, i + BLUR + 1)
            val y0 = maxOf(0, j - BLUR); val y1 = minOf(H, j + BLUR + 1)
            val t = sum[y1 * (W + 1) + x1] - sum[y0 * (W + 1) + x1] - sum[y1 * (W + 1) + x0] + sum[y0 * (W + 1) + x0]
            (src[k] - t / ((x1 - x0) * (y1 - y0))).toFloat()
        }
    }
}
