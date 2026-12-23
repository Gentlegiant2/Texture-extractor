package com.gentlegiant2.textureextractor

import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.acos
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.round
import kotlin.math.sin

/**
 * How the phone is turned, compared with how it should be held. A turn is a 3 x 3 matrix, row by row, that takes phone
 * directions to world ones with the world's z up, as Android's rotation vector gives it. The camera looks along the
 * phone's -z.
 */
class Level {
    /**
     * Degrees the screen leans away from where it should face, towards the right and the top of the screen, and degrees
     * the phone is turned counterclockwise. twist is null while there is nothing to compare it with.
     */
    class Off(val right: Float, val up: Float, val twist: Float?) {
        val tilt get() = hypot(right, up)
    }

    /** How the scan is held, once chosen. */
    private var aim: FloatArray? = null
    private var lostHeading = false
    val isSet get() = aim != null

    /** Takes the way the phone is held now, made exactly level or upright if it is close to that. */
    fun hold(now: FloatArray) {
        aim = straightened(now)
        lostHeading = false
    }

    /** The sensor started over, so directions along the ground may have moved. */
    fun restarted() { lostHeading = aim != null }

    /** Null when there is nothing to aim for: no way chosen yet, and the phone is near neither level nor upright. */
    fun read(now: FloatArray): Off? {
        val held = aim
        if (held == null) {
            val n = column(now, 2)
            val target = square(n, NEAR) ?: return null
            // Against a wall gravity also shows which way is up.
            val twist = if (abs(target[2]) < 0.5f) degrees(offSquare(atan2(now[6].toDouble(), now[7].toDouble()))) else null
            return lean(now, target, twist)
        }
        val ref = if (lostHeading) turned(held, now).also { aim = it; lostHeading = false } else held
        val twist = atan2(
            (dot(column(ref, 1), column(now, 0)) - dot(column(ref, 0), column(now, 1))).toDouble(),
            (dot(column(ref, 0), column(now, 0)) + dot(column(ref, 1), column(now, 1))).toDouble())
        return lean(now, column(ref, 2), degrees(twist))
    }

    private fun lean(now: FloatArray, target: FloatArray, twist: Float?): Off {
        val x = dot(target, column(now, 0))
        val y = dot(target, column(now, 1))
        val across = hypot(x, y)
        val angle = degrees(acos(dot(target, column(now, 2)).coerceIn(-1f, 1f).toDouble()))
        return if (across < 1e-6f) Off(0f, 0f, twist) else Off(angle * x / across, angle * y / across, twist)
    }

    /** Where the screen would face if it were exactly level or upright, when n is within the angle of one of those. */
    private fun square(n: FloatArray, within: Double): FloatArray? {
        val flat = hypot(n[0], n[1])
        return when {
            abs(n[2]) > cos(within) -> floatArrayOf(0f, 0f, if (n[2] > 0) 1f else -1f)
            abs(n[2]) < sin(within) -> floatArrayOf(n[0] / flat, n[1] / flat, 0f)
            else -> null
        }
    }

    private fun straightened(now: FloatArray): FloatArray {
        val n = column(now, 2)
        val target = square(n, SNAP) ?: return now.copyOf()
        // The smallest turn that takes n to the target.
        val v = floatArrayOf(n[1] * target[2] - n[2] * target[1], n[2] * target[0] - n[0] * target[2], n[0] * target[1] - n[1] * target[0])
        val k = 1 / (1 + dot(n, target))
        val q = floatArrayOf(
            1 - k * (v[1] * v[1] + v[2] * v[2]), -v[2] + k * v[0] * v[1], v[1] + k * v[0] * v[2],
            v[2] + k * v[0] * v[1], 1 - k * (v[0] * v[0] + v[2] * v[2]), -v[0] + k * v[1] * v[2],
            -v[1] + k * v[0] * v[2], v[0] + k * v[1] * v[2], 1 - k * (v[0] * v[0] + v[1] * v[1]))
        val level = times(q, now)
        if (abs(target[2]) > 0.5f) return level
        // Upright against a wall, so portrait or landscape can be made exact too.
        val off = offSquare(atan2(level[6].toDouble(), level[7].toDouble()))
        return if (abs(off) < SNAP) times(level, aboutZ(-off)) else level
    }

    /** The held way turned about the vertical, to face the way the phone faces now. */
    private fun turned(held: FloatArray, now: FloatArray): FloatArray {
        val k = if (hypot(held[0], held[3]) >= hypot(held[1], held[4])) 0 else 1
        val by = atan2(now[3 + k].toDouble(), now[k].toDouble()) - atan2(held[3 + k].toDouble(), held[k].toDouble())
        return times(aboutZ(by), held)
    }

    private fun offSquare(a: Double) = a - round(a / (PI / 2)) * (PI / 2)
    private fun degrees(a: Double) = (a * 180 / PI).toFloat().let { if (it > 180) it - 360 else it }
    private fun column(m: FloatArray, j: Int) = floatArrayOf(m[j], m[3 + j], m[6 + j])
    private fun dot(a: FloatArray, b: FloatArray) = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
    private fun aboutZ(a: Double): FloatArray {
        val c = cos(a).toFloat()
        val s = sin(a).toFloat()
        return floatArrayOf(c, -s, 0f, s, c, 0f, 0f, 0f, 1f)
    }
    private fun times(a: FloatArray, b: FloatArray) = FloatArray(9) { i ->
        a[i / 3 * 3] * b[i % 3] + a[i / 3 * 3 + 1] * b[3 + i % 3] + a[i / 3 * 3 + 2] * b[6 + i % 3]
    }

    private companion object {
        /** Held this close to level or upright, it was meant to be exactly that. */
        const val SNAP = 15 * PI / 180
        /** Before a way is chosen, the level shows from this close. */
        const val NEAR = 35 * PI / 180
    }
}
