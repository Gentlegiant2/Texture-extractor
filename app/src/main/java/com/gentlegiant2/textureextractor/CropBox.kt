package com.gentlegiant2.textureextractor

import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min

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
