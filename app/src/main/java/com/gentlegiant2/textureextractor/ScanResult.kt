package com.gentlegiant2.textureextractor

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BitmapRegionDecoder
import android.graphics.Matrix
import android.graphics.Rect
import org.json.JSONObject
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteOrder
import java.nio.ShortBuffer
import java.nio.channels.FileChannel
import kotlin.math.max

/** A finished merge on disk: its sizes, its crop and its maps. */
class ScanResult(val dir: File) {
    private val o = JSONObject(File(dir, "merge.json").readText())
    val width = o.getInt("width")
    val height = o.getInt("height")
    val mapWidth = o.getInt("map_width")
    val mapHeight = o.getInt("map_height")
    val heightRangeMm = o.getDouble("height_range_mm")
    val mmPerMapPixel = o.getDouble("mm_per_map_pixel")
    val guessed = o.optBoolean("maps_guessed")
    val roughness = o.getDouble("roughness")
    val roughnessMeasured = o.getDouble("roughness_measured")
    /** How much steeper than in reality the normal map is. */
    var normalStrength = o.optInt("normal_strength", 1)
        private set
    /** Sweep frames that helped, 0 if there was no sweep or none could be placed. */
    val sweepUsed = o.optInt("sweep_used")
    val whiteFromFlash = o.optBoolean("white_from_flash")
    val positions = o.getInt("positions")
    val positionsUsed = o.getInt("positions_used")
    val frames = o.getInt("frames_used")
    val seconds = o.getInt("seconds")
    val full = Rect(0, 0, width, height)
    val crop: Rect = o.getJSONArray("crop").let { a ->
        Rect(a.getInt(0), a.getInt(1), a.getInt(0) + a.getInt(2), a.getInt(1) + a.getInt(3)).apply { if (!intersect(full) || width() < 16 || height() < 16) set(full) }
    }

    fun area(cropped: Boolean) = Rect(if (cropped) crop else full)

    /** The same area in the smaller normal and height maps. */
    fun onMap(r: Rect): Rect {
        val s = mapWidth / width.toDouble()
        val left = (r.left * s).toInt().coerceIn(0, mapWidth - 2)
        val top = (r.top * s).toInt().coerceIn(0, mapHeight - 2)
        return Rect(left, top, (r.right * s).toInt().coerceIn(left + 1, mapWidth), (r.bottom * s).toInt().coerceIn(top + 1, mapHeight))
    }

    fun heights(): ShortBuffer = RandomAccessFile(File(dir, MergeJob.HEIGHT), "r").use { f ->
        f.channel.map(FileChannel.MapMode.READ_ONLY, 0, f.length()).order(ByteOrder.LITTLE_ENDIAN).asShortBuffer()
    }

    /** Heights as an ordinary gray picture, for looking at. The darkest and lightest parts of the area set the range, but
     *  never less than 0.3 mm, or the tiny errors of a flat surface would look like hills. */
    fun heightPicture(area: Rect): Bitmap {
        val h = heights()
        val seen = IntArray(65536)
        var count = 0
        for (y in area.top until area.bottom step 4) for (x in area.left until area.right step 4) {
            seen[h.get(y * mapWidth + x).toInt() and 0xffff]++
            count++
        }
        fun at(part: Double): Int { var n = 0; for (i in seen.indices) { n += seen[i]; if (n > part * count) return i }; return 65535 }
        val least = (0.3 / max(heightRangeMm, 0.01) * 65535).toInt()
        val a = at(0.002)
        val b0 = at(0.998)
        val low = if (b0 - a < least) (a + b0 - least) / 2 else a
        val high = max(low + 1, if (b0 - a < least) low + least else b0)
        val b = Bitmap.createBitmap(mapWidth, mapHeight, Bitmap.Config.ARGB_8888)
        val row = IntArray(mapWidth)
        for (y in 0 until mapHeight) {
            for (x in row.indices) {
                val v = (((h.get(y * mapWidth + x).toInt() and 0xffff) - low) * 255 / (high - low)).coerceIn(0, 255)
                row[x] = (0xff shl 24) or (v shl 16) or (v shl 8) or v
            }
            b.setPixels(row, 0, mapWidth, 0, y, mapWidth, 1)
        }
        return b
    }

    /** Draws the normal map again from the heights, at another strength. */
    fun makeNormals(strength: Int) {
        val b = Bitmap.createBitmap(mapWidth, mapHeight, Bitmap.Config.ARGB_8888)
        try {
            val h = RandomAccessFile(File(dir, MergeJob.HEIGHT), "r").use { it.channel.map(FileChannel.MapMode.READ_ONLY, 0, it.length()) }
            check(NativeShrink.normals(h, (strength * heightRangeMm / 65535 / mmPerMapPixel).toFloat(), b)) { "the height map does not fit" }
            val file = File(dir, "${MergeJob.NORMAL}.tmp")
            check(file.outputStream().buffered().use { b.compress(Bitmap.CompressFormat.PNG, 100, it) }) { "writing failed" }
            check(file.renameTo(File(dir, MergeJob.NORMAL))) { "saving failed" }
        } finally {
            b.recycle()
        }
        File(dir, "merge.json").writeText(o.put("normal_strength", strength).toString())
        normalStrength = strength
    }

    /** Part of a picture, no larger than limit on its long side, flipped so row 0 is the bottom, as OpenGL wants. */
    fun texture(file: String, area: Rect, limit: Int): Bitmap {
        val long = max(area.width(), area.height())
        var sample = 1
        while (long / (sample * 2) >= limit) sample *= 2
        val d = BitmapRegionDecoder.newInstance(File(dir, file).path)
        val part = try { d.decodeRegion(area, BitmapFactory.Options().apply { inSampleSize = sample }) } finally { d.recycle() }
        val s = minOf(1f, limit / max(part.width, part.height).toFloat())
        val out = Bitmap.createBitmap(part, 0, 0, part.width, part.height, Matrix().apply { setScale(s, -s) }, true)
        if (out !== part) part.recycle()
        return out
    }

    companion object {
        private const val CROP = "smart_crop"
        private fun prefs(c: Context) = c.getSharedPreferences("settings", Context.MODE_PRIVATE)
        fun cropOn(c: Context) = prefs(c).getBoolean(CROP, true)
        fun setCrop(c: Context, on: Boolean) = prefs(c).edit().putBoolean(CROP, on).apply()
    }
}
