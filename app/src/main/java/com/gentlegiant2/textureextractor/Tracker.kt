package com.gentlegiant2.textureextractor

import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.roundToInt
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
        private const val MARGIN = REKEY + RANGE + 6
        private const val LOCK = 0.5        // Below this score the surface is not recognised.
        private const val FRESH = 0.8       // Below this the key may be getting old.
        private const val DOUBT = 0.004     // Taken off the score per squared pixel away from the expected shift.
        private const val EVERY = 2         // Every second pixel each way is compared.
    }

    /** Total content shift since the start. */
    var x = 0.0; private set
    var y = 0.0; private set
    /** Shift since the previous frame. */
    var speed = 0.0; private set
    /** False when the surface has too little detail, or the phone moved too fast to follow. */
    var locked = false; private set

    private class Match(val score: Double, val dx: Double, val dy: Double)

    private var key: FloatArray? = null     // The picture the position is measured from.
    private var last: FloatArray? = null    // The frame before this one.
    private var keyX = 0.0
    private var keyY = 0.0
    private var vx = 0.0                    // The shift of the last frame, expected to go on.
    private var vy = 0.0

    fun update(luma: FloatArray) {
        val cur = highPass(luma)
        val ref = key
        val prev = last
        last = cur
        if (ref == null || prev == null) { key = cur; locked = false; return }

        // Against the key, so that a phone held still does not creep.
        var m = match(ref, cur, x - keyX + vx, y - keyY + vy)
        val far = abs(m.dx) > REKEY || abs(m.dy) > REKEY
        if (far || m.score < FRESH) {
            // The phone has moved on, twisted or changed height: the frame just before looks the most like this one.
            val near = match(prev, cur, vx, vy)
            if (near.score >= LOCK && (far || m.score < LOCK || near.score > m.score + 0.05)) {
                key = prev
                keyX = x
                keyY = y
                m = near
            }
        }
        if (m.score < LOCK) {
            // Lost: keep the last known position and start following again from here.
            locked = false
            speed = 0.0
            vx = 0.0
            vy = 0.0
            key = cur
            keyX = x
            keyY = y
            return
        }
        vx = keyX + m.dx - x
        vy = keyY + m.dy - y
        speed = hypot(vx, vy)
        x += vx
        y += vy
        locked = true
    }

    /**
     * Where [cur] fits [ref] best, looked for around the expected shift. A repeating surface fits in many places,
     * so of two near equal ones the one closer to what was expected wins.
     */
    private fun match(ref: FloatArray, cur: FloatArray, ex: Double, ey: Double): Match {
        val cx = ex.roundToInt()
        val cy = ey.roundToInt()
        var best = -2.0
        var bx = 0
        var by = 0
        val scores = Array(2 * RANGE + 1) { DoubleArray(2 * RANGE + 1) }
        for (j in 0..2 * RANGE) for (i in 0..2 * RANGE) {
            val s = score(ref, cur, cx + i - RANGE, cy + j - RANGE)
            scores[j][i] = s
            val offX = cx + i - RANGE - ex
            val offY = cy + j - RANGE - ey
            val judged = s - DOUBT * (offX * offX + offY * offY)
            if (judged > best) { best = judged; bx = i; by = j }
        }
        val row = scores[by]
        val sx = if (bx in 1 until 2 * RANGE) peak(row[bx - 1], row[bx], row[bx + 1]) else 0.0
        val sy = if (by in 1 until 2 * RANGE) peak(scores[by - 1][bx], row[bx], scores[by + 1][bx]) else 0.0
        return Match(row[bx], cx + bx - RANGE + sx, cy + by - RANGE + sy)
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
                xx += EVERY
            }
            yy += EVERY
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
