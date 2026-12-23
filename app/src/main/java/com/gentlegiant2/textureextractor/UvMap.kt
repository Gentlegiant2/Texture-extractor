package com.gentlegiant2.textureextractor

import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.roundToInt
import kotlin.math.sin

/**
 * Where one part of a shape's unwrap lies on the texture, compared with where it starts out. x and y move it, right and
 * up, in scan widths. size is how many times as big its outline is (a bigger outline shows the texture smaller on the
 * shape) and turn rotates the outline, in degrees counterclockwise. warp changes the outline's shape: how far each
 * corner has been dragged, right and up, as parts of the outline's own width and height before it was turned. The
 * corners go bottom left, bottom right, top right, top left.
 */
data class Place(val x: Double = 0.0, val y: Double = 0.0, val size: Double = 1.0, val turn: Double = 0.0,
                 val warp: List<Double> = FLAT) {
    /** A corner as parts of the outline's width and height. */
    fun corner(i: Int): Pair<Double, Double> = (if (i == 1 || i == 2) 1 else 0) + warp[2 * i] to (if (i >= 2) 1 else 0) + warp[2 * i + 1]

    /** This place with some corners dragged further. */
    fun dragged(corners: List<Int>, dx: Double, dy: Double) = copy(warp = warp.mapIndexed { n, v ->
        if (n / 2 in corners) (v + if (n % 2 == 0) dx else dy).coerceIn(-FARTHEST, FARTHEST) else v
    })

    /** How much of the texture the outline takes in, compared with how it started. */
    fun area(): Double {
        val c = List(4) { corner(it) }
        return abs(c.indices.sumOf { c[it].first * c[(it + 1) % 4].second - c[(it + 1) % 4].first * c[it].second }) / 2 * size * size
    }

    companion object {
        const val SMALLEST = 0.1
        const val BIGGEST = 10.0
        const val FARTHEST = 20.0
        val FLAT = List(8) { 0.0 }

        /** A turn within a few degrees of upright or sideways is taken to be meant as exactly that. */
        fun snap(degrees: Double): Double {
            val turn = ((degrees % 360) + 540) % 360 - 180
            val square = (turn / 90).roundToInt() * 90.0
            return if (abs(turn - square) < 3) square else turn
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
     * u = m[0] a + m[1] b + m[2] + m[6] a b, v = m[3] a + m[4] b + m[5] + m[7] a b.
     * That carries the part's corners to wherever they have been put, and spreads the rest evenly between them.
     * zoom is the Texture size setting, span the maps' width in scan widths and aspect their width over height.
     */
    fun matrix(shape: Int, part: Part, place: Place, zoom: Double, span: Double, aspect: Double, tiled: Boolean): DoubleArray {
        val across = across(zoom, span)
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
        val corners = List(4) {
            val (cx, cy) = place.corner(it)
            val da = cx * part.width - a
            val db = cy * part.height - b
            doubleArrayOf(u + c * round * da - s * up / aspect * db, v + s * round * aspect * da + c * up * db)
        }
        val (p, q, r, t) = corners    // Bottom left, bottom right, top right, top left.
        return doubleArrayOf(
            (q[0] - p[0]) / part.width, (t[0] - p[0]) / part.height, p[0],
            (q[1] - p[1]) / part.width, (t[1] - p[1]) / part.height, p[1],
            (r[0] - q[0] - t[0] + p[0]) / (part.width * part.height), (r[1] - q[1] - t[1] + p[1]) / (part.width * part.height))
    }

    /** How often the scan repeats per model unit along an untouched part. */
    fun across(zoom: Double, span: Double) = 1 / (zoom * span) / Models.SPAN
}
