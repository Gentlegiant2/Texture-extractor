package com.gentlegiant2.textureextractor

import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin

/**
 * The rectangle being cropped, in picture pixels, and how dragging changes it. Plain Kotlin, so it can be tested off
 * the phone.
 */
data class CropBox(val left: Float, val top: Float, val right: Float, val bottom: Float) {
    val width get() = right - left
    val height get() = bottom - top

    /**
     * This box after what is held has been dragged by dx, dy. h says which side is held sideways (-1 left, 1 right,
     * 0 neither) and v up and down (-1 top, 1 bottom). With neither, the whole box moves. No side gets shorter than least.
     */
    fun drag(h: Int, v: Int, dx: Float, dy: Float, square: Boolean, imageW: Float, imageH: Float, least: Float): CropBox {
        if (h == 0 && v == 0) {
            val x = (left + dx).coerceIn(0f, max(0f, imageW - width))
            val y = (top + dy).coerceIn(0f, max(0f, imageH - height))
            return CropBox(x, y, x + width, y + height)
        }
        if (!square) return CropBox(
            if (h < 0) (left + dx).coerceIn(0f, max(0f, right - least)) else left,
            if (v < 0) (top + dy).coerceIn(0f, max(0f, bottom - least)) else top,
            if (h > 0) (right + dx).coerceIn(min(imageW, left + least), imageW) else right,
            if (v > 0) (bottom + dy).coerceIn(min(imageH, top + least), imageH) else bottom,
        )
        // Square: one side length. At a corner, the direction dragged farther decides it.
        val wanted = when {
            h != 0 && v != 0 -> if (abs(dx) > abs(dy)) width + h * dx else height + v * dy
            h != 0 -> width + h * dx
            else -> height + v * dy
        }
        // Room from the fixed side towards the held one. Where neither is held, the box grows both ways.
        val roomX = when (h) { 1 -> imageW - left; -1 -> right; else -> imageW }
        val roomY = when (v) { 1 -> imageH - top; -1 -> bottom; else -> imageH }
        val most = min(roomX, roomY)
        val side = wanted.coerceIn(min(least, most), most)
        val x = when (h) { 1 -> left; -1 -> right - side; else -> ((left + right - side) / 2).coerceIn(0f, max(0f, imageW - side)) }
        val y = when (v) { 1 -> top; -1 -> bottom - side; else -> ((top + bottom - side) / 2).coerceIn(0f, max(0f, imageH - side)) }
        return CropBox(x, y, x + side, y + side)
    }

    /** The largest square in the middle of this box. */
    fun squared(): CropBox {
        val side = min(width, height)
        val x = left + (width - side) / 2
        val y = top + (height - side) / 2
        return CropBox(x, y, x + side, y + side)
    }
}

/**
 * A crop of a picture that may be turned: the picture turns clockwise by angle degrees about its own middle while the box
 * stays upright. x and y say where the box's middle lies on the picture as merged, so width, height and x, y describe the
 * same patch of surface at any angle. Plain Kotlin, like CropBox.
 */
data class Turned(val x: Float, val y: Float, val width: Float, val height: Float, val angle: Float) {
    private val c get() = cosine(angle)
    private val s get() = sine(angle)

    /** How far the box reaches from its middle, sideways and up and down, measured along the merged picture's own sides. */
    fun reach() = (width * abs(c) + height * abs(s)) / 2 to (width * abs(s) + height * abs(c)) / 2

    /** This crop made to lie wholly inside the picture: smaller if it must be, then moved in from the edges. */
    fun fitted(imageW: Float, imageH: Float): Turned {
        val (rx, ry) = reach()
        val k = minOf(1f, imageW / 2 / rx, imageH / 2 / ry)
        val inX = (rx * k).coerceAtMost(imageW / 2)
        val inY = (ry * k).coerceAtMost(imageH / 2)
        return Turned(x.coerceIn(inX, imageW - inX), y.coerceIn(inY, imageH - inY), width * k, height * k, angle)
    }

    /** The box on the turned picture, counted from the top left of the frame around it. */
    fun box(imageW: Float, imageH: Float): CropBox {
        val (frameW, frameH) = frame(imageW, imageH, angle)
        val dx = x - imageW / 2
        val dy = y - imageH / 2
        val cx = frameW / 2 + dx * c - dy * s
        val cy = frameH / 2 + dx * s + dy * c
        return CropBox(cx - width / 2, cy - height / 2, cx + width / 2, cy + height / 2)
    }

    companion object {
        // Quarter turns are exact.
        private fun cosine(angle: Float) = cos(Math.toRadians(angle.toDouble())).toFloat().let { if (abs(it) < 1e-6f) 0f else it }
        private fun sine(angle: Float) = sin(Math.toRadians(angle.toDouble())).toFloat().let { if (abs(it) < 1e-6f) 0f else it }

        /** The size of the upright frame around the turned picture. */
        fun frame(imageW: Float, imageH: Float, angle: Float): Pair<Float, Float> {
            val c = abs(cosine(angle))
            val s = abs(sine(angle))
            return imageW * c + imageH * s to imageW * s + imageH * c
        }

        /** The crop for a box on the turned picture, the other way round from box(). */
        fun of(box: CropBox, angle: Float, imageW: Float, imageH: Float): Turned {
            val (frameW, frameH) = frame(imageW, imageH, angle)
            val dx = (box.left + box.right - frameW) / 2
            val dy = (box.top + box.bottom - frameH) / 2
            val c = cosine(angle)
            val s = sine(angle)
            return Turned(imageW / 2 + dx * c + dy * s, imageH / 2 - dx * s + dy * c, box.width, box.height, angle)
        }

        /** Whether all of a box on the turned picture lies on the picture, give or take half a pixel. */
        fun holds(box: CropBox, angle: Float, imageW: Float, imageH: Float): Boolean {
            val t = of(box, angle, imageW, imageH)
            val (rx, ry) = t.reach()
            return t.x - rx >= -0.5f && t.x + rx <= imageW + 0.5f && t.y - ry >= -0.5f && t.y + ry <= imageH + 0.5f
        }

        /** CropBox.drag on a turned picture: the box goes as far as it can without leaving the picture. */
        fun drag(start: CropBox, h: Int, v: Int, dx: Float, dy: Float, square: Boolean, angle: Float, imageW: Float, imageH: Float,
                 least: Float): CropBox {
            val (frameW, frameH) = frame(imageW, imageH, angle)
            fun move(from: CropBox, x: Float, y: Float): CropBox {
                val to = from.drag(h, v, x, y, square, frameW, frameH, least)
                if (holds(to, angle, imageW, imageH)) return to
                // Everything between two boxes that fit also fits, so halving finds how far it can go.
                var low = 0f
                var high = 1f
                var best = from
                repeat(16) {
                    val t = (low + high) / 2
                    fun part(a: Float, b: Float) = a + (b - a) * t
                    val b = CropBox(part(from.left, to.left), part(from.top, to.top), part(from.right, to.right), part(from.bottom, to.bottom))
                    if (holds(b, angle, imageW, imageH)) { best = b; low = t } else high = t
                }
                return best
            }
            // Sideways first and then up and down, so that the box slides along a slanted edge. A square has one size.
            return if (square && (h != 0 || v != 0)) move(start, dx, dy) else move(move(start, dx, 0f), 0f, dy)
        }
    }
}
