package com.gentlegiant2.textureextractor

import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.roundToInt
import kotlin.math.sin

/**
 * Where one part of a shape's unwrap lies on the texture, compared with where it starts out. x and y move it, right and
 * up, in scan widths. size is how many times as big its outline is (a bigger outline shows the texture smaller on the
 * shape) and turn rotates the outline, in degrees counterclockwise.
 */
data class Place(val x: Double = 0.0, val y: Double = 0.0, val size: Double = 1.0, val turn: Double = 0.0) {
    companion object {
        const val SMALLEST = 0.1
        const val BIGGEST = 10.0

        /** A turn within a few degrees of upright or sideways is taken to be meant as exactly that. */
        fun snap(degrees: Double): Double {
            val turn = ((degrees % 360) + 540) % 360 - 180
            val square = (turn / 90).roundToInt() * 90.0
            return if (abs(turn - square) < 5) square else turn
        }
    }
}

/**
 * Puts a shape's unwrap on the texture. The 3D view and the UV editor both use it, so what is outlined is what is shown.
 * Plain Kotlin, so it can be tested off the phone.
 */
object UvMap {
    /**
     * From a vertex's texture position (a, b, in model units) to the maps' coordinates:
     * u = m[0] a + m[1] b + m[2], v = m[3] a + m[4] b + m[5].
     * zoom is the Texture size setting, span the maps' width in scan widths and aspect their width over height.
     */
    fun matrix(shape: Int, part: Part, place: Place, zoom: Double, span: Double, aspect: Double, tiled: Boolean): DoubleArray {
        val across = 1 / (zoom * span) / Models.SPAN
        val up = across * aspect
        // Going around a sphere or vase, a whole number has to fit, or there is a join. Turned any other way than
        // upright there is one regardless.
        val upright = abs(place.turn % 180) < 0.01
        val round = if (upright) Models.around(shape, across * place.size, tiled) / place.size else across
        val middle = Models.center(shape, aspect)
        // The part moves, grows and turns about its own middle.
        val a = part.width / 2
        val b = part.height / 2
        val u = (a - middle.first) * round + 0.5 + place.x / span
        val v = (b - middle.second) * up + 0.5 + place.y * aspect / span
        val c = cos(place.turn * PI / 180) * place.size
        val s = sin(place.turn * PI / 180) * place.size
        val m0 = c * round
        val m1 = -s * up / aspect
        val m3 = s * round * aspect
        val m4 = c * up
        return doubleArrayOf(m0, m1, u - m0 * a - m1 * b, m3, m4, v - m3 * a - m4 * b)
    }
}
