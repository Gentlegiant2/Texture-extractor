package com.gentlegiant2.textureextractor

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BitmapRegionDecoder
import android.graphics.Rect
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.max
import kotlin.math.roundToInt
import kotlin.math.sqrt

class NativeTiler {
    companion object { init { System.loadLibrary("merge") } }
    /** normals is the normal map at the same size. The tile is about grow times as wide and as tall as the picture. */
    external fun plan(small: Bitmap, normals: Bitmap, grow: Float): Long
    external fun free(plan: Long)
    external fun size(plan: Long, width: Int, height: Int): IntArray
    /** kind: 0 color, 1 normals, 2 gray. */
    external fun draw(plan: Long, kind: Int, from: Bitmap, to: Bitmap): Boolean
    external fun heights(plan: Long, from: ByteBuffer, width: Int, height: Int, to: ByteBuffer): Boolean
}

/** A larger texture that repeats without seams, built from a result's maps and kept next to them. See tile.h. */
object Seamless {
    const val COLOR = "seamless_color.jpg"
    const val NORMAL = "seamless_normal.png"
    const val ROUGH = "seamless_roughness.png"
    const val HEIGHT = "seamless_height.r16"
    /** Written last: a copy of merge.json with the tile's sizes, and what it was cut from. */
    const val DETAILS = "seamless.json"
    /** Raise this when tiling improves, so older tiles are cut again. */
    private const val VERSION = 2
    /** The long side of the copy that the tile is planned on. */
    private const val SMALL = 768
    /** The tile is up to twice as wide and tall as the area it is built from, within this many pixels if it can be. */
    private const val MOST = 100_000_000f
    private const val ON = "seamless"

    private fun prefs(c: Context) = c.getSharedPreferences("settings", Context.MODE_PRIVATE)
    fun on(c: Context) = prefs(c).getBoolean(ON, false)
    fun set(c: Context, on: Boolean) = prefs(c).edit().putBoolean(ON, on).apply()

    /** True when a tile has been cut from this scan at some point. */
    fun exists(dir: File) = File(dir, DETAILS).exists()

    /** True when the tile on disk was cut from this result, from the same area. */
    fun isReady(r: ScanResult): Boolean = try {
        val o = JSONObject(File(r.dir, DETAILS).readText())
        o.optInt("tile_version") == VERSION && o.optString("tile_area") == r.area().flattenToString() &&
            o.optLong("tile_source") == r.colorFile.lastModified() && o.optInt("normal_strength", 1) == r.normalStrength &&
            o.optBoolean("ai_maps") == r.ai && o.optBoolean("new_method") == r.newMethod && o.optBoolean("grain") == r.grain &&
            o.optInt("smooth") == r.smooth
    } catch (e: Exception) { false }

    /** own is the scan's own result, not a tile. Takes a few seconds. */
    @Synchronized fun make(own: ScanResult) {
        val r = own.prepared()
        if (isReady(r)) return
        val details = File(r.dir, DETAILS)
        details.delete()
        val source = r.colorFile.lastModified()
        val json = JSONObject(File(r.dir, "merge.json").readText())
        val area = r.area()
        val map = r.onMap(area)
        val tiler = NativeTiler()

        val scale = SMALL / max(area.width(), area.height()).toFloat()
        val smallWidth = max(1, (area.width() * scale).roundToInt())
        val smallHeight = max(1, (area.height() * scale).roundToInt())
        fun copy(file: File, part: Rect): Bitmap {
            var sample = 1
            while (max(part.width(), part.height()) / (sample * 2) >= SMALL) sample *= 2
            val decoded = decode(file, part, sample)
            val scaled = Bitmap.createScaledBitmap(decoded, smallWidth, smallHeight, true)
            if (scaled !== decoded) decoded.recycle()
            return scaled
        }
        val small = copy(r.colorFile, area)
        val smallNormals = copy(r.normalFile, map)
        val grow = sqrt(MOST / (area.width().toFloat() * area.height())).coerceIn(1.25f, 2f)
        val plan = tiler.plan(small, smallNormals, grow)
        small.recycle()
        smallNormals.recycle()
        check(plan != 0L) { "the scan is too small" }

        try {
            fun picture(from: File, part: Rect, to: String, kind: Int, format: Bitmap.CompressFormat, quality: Int): IntArray {
                val whole = decode(from, part, 1)
                val size = tiler.size(plan, whole.width, whole.height)
                val tile = Bitmap.createBitmap(size[0], size[1], Bitmap.Config.ARGB_8888)
                try {
                    check(tiler.draw(plan, kind, whole, tile)) { "tiling failed" }
                    whole.recycle()
                    save(File(r.dir, to)) { out -> check(tile.compress(format, quality, out)) { "writing failed" } }
                } finally {
                    whole.recycle()
                    tile.recycle()
                }
                return size
            }
            val size = picture(r.colorFile, area, COLOR, 0, Bitmap.CompressFormat.JPEG, 97)
            val mapSize = picture(r.normalFile, map, NORMAL, 1, Bitmap.CompressFormat.PNG, 100)
            picture(r.roughFile, map, ROUGH, 2, Bitmap.CompressFormat.PNG, 100)

            val heights = r.heights()
            val from = ByteBuffer.allocateDirect(map.width() * map.height() * 2).order(ByteOrder.nativeOrder())
            val row = ShortArray(map.width())
            val values = from.asShortBuffer()
            for (y in 0 until map.height()) {
                heights.position((map.top + y) * r.mapWidth + map.left)
                heights.get(row)
                values.put(row)
            }
            val to = ByteBuffer.allocateDirect(mapSize[0] * mapSize[1] * 2).order(ByteOrder.nativeOrder())
            check(tiler.heights(plan, from, map.width(), map.height(), to)) { "tiling the height map failed" }
            save(File(r.dir, HEIGHT)) { out -> while (to.hasRemaining()) out.channel.write(to) }

            json.put("height_range_mm", r.heightRangeMm).put("normal_strength", r.normalStrength).put("ai_maps", r.ai).put("grain", r.grain)
                .put("smooth", r.smooth)
            json.put("width", size[0]).put("height", size[1]).put("map_width", mapSize[0]).put("map_height", mapSize[1])
                .put("crop", JSONArray(listOf(0, 0, size[0], size[1])))
                .put("tile_version", VERSION).put("tile_area", area.flattenToString()).put("tile_source", source)
            save(details) { it.write(json.toString().toByteArray()) }
        } finally {
            tiler.free(plan)
        }
    }

    private fun decode(file: File, part: Rect, sample: Int): Bitmap {
        val d = BitmapRegionDecoder.newInstance(file.path)
        return try {
            d.decodeRegion(part, BitmapFactory.Options().apply { inSampleSize = sample; inPreferredConfig = Bitmap.Config.ARGB_8888 })
        } finally {
            d.recycle()
        }
    }

    /** Writes under another name first, so a half written file is never taken for a whole one. */
    private fun save(file: File, write: (FileOutputStream) -> Unit) {
        val part = File(file.path + ".tmp")
        try {
            FileOutputStream(part).use(write)
            check(part.renameTo(file)) { "saving failed" }
        } finally {
            part.delete()
        }
    }
}
