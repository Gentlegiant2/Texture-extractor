package com.gentlegiant2.textureextractor

import android.graphics.Bitmap
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.ByteBuffer

object NativeShrink {
    init { System.loadLibrary("merge") }
    external fun sweep(raw: ByteBuffer, stride: Int, w: Int, h: Int, filter: IntArray, black: FloatArray, white: Float, out: ByteArray): Float
    external fun size(path: String): IntArray?
    external fun photo(path: String, bitmap: Bitmap): Boolean
    external fun normals(height: ByteBuffer, slope: Float, bitmap: Bitmap): Boolean
    external fun grain(color: Bitmap, rough: Bitmap): Boolean
    /** Smooths the three maps in place, see smooth.h. heights is a direct buffer of 16 bit values. */
    external fun smooth(normals: Bitmap, heights: ByteBuffer, rough: Bitmap, amount: Float): Boolean
    /** Cuts a turned box with its middle at x, y out of from, filling to. kind: 0 color, 1 normals, 2 gray. See turn.h. */
    external fun turn(from: Bitmap, to: Bitmap, x: Float, y: Float, angle: Float, kind: Int): Boolean
    external fun turnHeights(from: ByteBuffer, width: Int, height: Int, to: ByteBuffer, outWidth: Int, outHeight: Int,
                             x: Float, y: Float, angle: Float): Boolean
    external fun adjust(bitmap: Bitmap, matrix: FloatArray, sharpen: Float, radius: Int, wrap: Boolean): Boolean
}

/**
 * The frames of a shine sweep: many small, dark pictures taken while the phone moves, which show where the flash's
 * reflection lights up. All frames sit one after the other in one file, with one line of details each in another.
 * See shrink.h for what the bytes mean.
 */
class Sweep(private val dir: File, private val rawWidth: Int, private val rawHeight: Int) {
    companion object {
        const val FRAMES = "sweep.bin"
        const val DETAILS = "sweep.jsonl"
        const val FORMAT = "sweep.json"
        const val MOST = 900
    }

    val greenWidth = rawWidth / 4
    val greenHeight = rawHeight / 4
    val colorWidth = rawWidth / 8
    val colorHeight = rawHeight / 8
    val bytes = greenWidth * greenHeight + 2 * colorWidth * colorHeight
    private val frames = File(dir, FRAMES)
    private val details = File(dir, DETAILS)

    fun lines(): List<String> = if (details.exists()) details.readLines().filter { it.isNotBlank() } else emptyList()

    /** Repairs the files after an interrupted write, and returns how many frames are there. */
    fun prepare(): Int {
        File(dir, FORMAT).writeText(JSONObject().put("raw_width", rawWidth).put("raw_height", rawHeight)
            .put("green_width", greenWidth).put("green_height", greenHeight)
            .put("color_width", colorWidth).put("color_height", colorHeight)
            .put("encoding", "255*sqrt(level), 255=blown out; green, red, blue").toString())
        val whole = (if (frames.exists()) frames.length() / bytes else 0).toInt()
        val lines = lines()
        val count = minOf(whole, lines.size)
        if (frames.exists()) RandomAccessFile(frames, "rw").use { it.setLength(count.toLong() * bytes) }
        if (lines.size != count) details.writeText(lines.take(count).joinToString("") { it + "\n" })
        return count
    }

    fun add(frame: ByteArray, info: JSONObject) {
        FileOutputStream(frames, true).use { it.write(frame, 0, bytes) }
        details.appendText(info.toString() + "\n")
    }

    /** One frame as a color picture with the same coding, for the export. */
    fun picture(file: RandomAccessFile, index: Int, buffer: ByteArray, bitmap: Bitmap) {
        file.seek(index.toLong() * bytes)
        file.readFully(buffer, 0, bytes)
        val red = greenWidth * greenHeight
        val blue = red + colorWidth * colorHeight
        val row = IntArray(greenWidth)
        for (y in 0 until greenHeight) {
            val c = minOf(y / 2, colorHeight - 1) * colorWidth
            for (x in row.indices) {
                val k = c + minOf(x / 2, colorWidth - 1)
                row[x] = (0xff shl 24) or ((buffer[red + k].toInt() and 0xff) shl 16) or
                    ((buffer[y * greenWidth + x].toInt() and 0xff) shl 8) or (buffer[blue + k].toInt() and 0xff)
            }
            bitmap.setPixels(row, 0, greenWidth, 0, y, greenWidth, 1)
        }
    }
}
