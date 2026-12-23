package com.gentlegiant2.textureextractor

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
import kotlin.math.roundToInt

/** A finished merge on disk: its sizes, its crop and its maps. With tiled, the seamless copy of them (see Seamless). */
class ScanResult(val dir: File, val tiled: Boolean = false) {
    private val o = JSONObject(File(dir, if (tiled) Seamless.DETAILS else "merge.json").readText())
    // AI normals: when switched on and made, its two maps stand in for the measured ones.
    private val aiMaps = if (tiled) null else AiNormals.details(dir)
    /** True when the normal and height maps are the AI's guess. */
    val ai = if (tiled) o.optBoolean("ai_maps") else aiMaps != null
    /** True when the relief was measured the new way, see MergeJob.setNewMethod. */
    val newMethod = o.optBoolean("new_method")
    val colorFile = File(dir, if (tiled) Seamless.COLOR else MergeJob.MERGED)
    val normalFile = File(dir, if (tiled) Seamless.NORMAL else if (aiMaps != null) AiNormals.NORMAL else MergeJob.NORMAL)
    /** True when the roughness map shown has the grain detail added, see Grain. */
    val grain: Boolean = if (tiled) o.optBoolean("grain") else Grain.on(dir) && Grain.ready(dir)
    val roughFile = File(dir, if (tiled) Seamless.ROUGH else if (grain) Grain.FILE else MergeJob.ROUGH)
    private val heightFile = File(dir, if (tiled) Seamless.HEIGHT else if (aiMaps != null) AiNormals.HEIGHT else MergeJob.HEIGHT)
    val width = o.getInt("width")
    val height = o.getInt("height")
    val mapWidth = o.getInt("map_width")
    val mapHeight = o.getInt("map_height")
    val heightRangeMm = (aiMaps ?: o).getDouble("height_range_mm")
    val mmPerMapPixel = o.getDouble("mm_per_map_pixel")
    val guessed = o.optBoolean("maps_guessed")
    val roughness = o.getDouble("roughness")
    val roughnessMeasured = o.getDouble("roughness_measured")
    /** How much steeper than in reality the normal map is. */
    var normalStrength = if (aiMaps != null) 1 else o.optInt("normal_strength", 1)
        private set
    /** Sweep frames that helped, 0 if there was no sweep or none could be placed. */
    val sweepUsed = o.optInt("sweep_used")
    /** Share of the light in the photos that came from the room and not the flash. */
    val roomLight = o.optDouble("room_light", 0.0)
    /** How much of the shape was measured from the shots' angles, because the room light drowned the flash. */
    val fromAngles = o.optDouble("shape_from_angles", 0.0)
    val whiteFromFlash = o.optBoolean("white_from_flash")
    val positions = o.getInt("positions")
    val positionsUsed = o.getInt("positions_used")
    val frames = o.getInt("frames_used")
    val seconds = o.getInt("seconds")
    val full = Rect(0, 0, width, height)
    /** The area the merge picked by itself (smart crop). */
    val auto: Rect = o.getJSONArray("crop").let { a ->
        Rect(a.getInt(0), a.getInt(1), a.getInt(0) + a.getInt(2), a.getInt(1) + a.getInt(3)).apply { if (!intersect(full) || width() < 16 || height() < 16) set(full) }
    }

    /** The area chosen by hand on the crop screen, if any. Kept as fractions, so it survives a new merge. */
    private val custom: Rect? = if (tiled) null else try {
        val c = JSONObject(File(dir, CROP_FILE).readText())
        Rect((c.getDouble("left") * width).roundToInt(), (c.getDouble("top") * height).roundToInt(),
            (c.getDouble("right") * width).roundToInt(), (c.getDouble("bottom") * height).roundToInt())
            .takeIf { it.intersect(full) && it.width() >= 16 && it.height() >= 16 }
    } catch (e: Exception) { null }

    /** The part of the scan that is the texture. A tile is already cut, so all of it is used. */
    fun area() = Rect(if (tiled) full else custom ?: auto)

    /** Remembers a new area. Choosing the automatic one goes back to following the merge. */
    fun setArea(r: Rect) {
        File(dir, CARD_FILE).delete()   // The library's picture of the old area.
        val file = File(dir, CROP_FILE)
        if (r == auto) file.delete()
        else file.writeText(JSONObject()
            .put("left", r.left / width.toDouble()).put("top", r.top / height.toDouble())
            .put("right", r.right / width.toDouble()).put("bottom", r.bottom / height.toDouble()).toString())
    }

    /** The same area in the smaller normal and height maps. */
    fun onMap(r: Rect): Rect {
        // Whole numbers, so that the whole picture is exactly the whole map.
        fun at(v: Int) = (v.toLong() * mapWidth / width).toInt()
        fun down(v: Int) = (v.toLong() * mapHeight / height).toInt()
        val left = at(r.left).coerceIn(0, mapWidth - 2)
        val top = down(r.top).coerceIn(0, mapHeight - 2)
        return Rect(left, top, at(r.right).coerceIn(left + 1, mapWidth), down(r.bottom).coerceIn(top + 1, mapHeight))
    }

    fun heights(): ShortBuffer = RandomAccessFile(heightFile, "r").use { f ->
        f.channel.map(FileChannel.MapMode.READ_ONLY, 0, f.length()).order(ByteOrder.LITTLE_ENDIAN).asShortBuffer()
    }

    /** Heights as an ordinary gray picture, for looking at. The darkest and lightest parts of the area set the range, but
     *  never less than 1 mm (0.3 mm for the old method), or the tiny errors of a flat surface would look like hills. */
    fun heightPicture(area: Rect): Bitmap {
        val h = heights()
        val seen = IntArray(65536)
        var count = 0
        for (y in area.top until area.bottom step 4) for (x in area.left until area.right step 4) {
            seen[h.get(y * mapWidth + x).toInt() and 0xffff]++
            count++
        }
        fun at(part: Double): Int { var n = 0; for (i in seen.indices) { n += seen[i]; if (n > part * count) return i }; return 65535 }
        val least = ((if (newMethod || ai) 1.0 else 0.3) / max(heightRangeMm, 0.01) * 65535).toInt()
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

    /** Draws the normal map again from the heights, at another strength. Only for the scan's own maps, not a tile. */
    fun makeNormals(strength: Int) {
        check(!ai) { "not for AI normals" }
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
    fun texture(file: File, area: Rect, limit: Int): Bitmap {
        val long = max(area.width(), area.height())
        var sample = 1
        while (long / (sample * 2) >= limit) sample *= 2
        val d = BitmapRegionDecoder.newInstance(file.path)
        val part = try { d.decodeRegion(area, BitmapFactory.Options().apply { inSampleSize = sample }) } finally { d.recycle() }
        val s = minOf(1f, limit / max(part.width, part.height).toFloat())
        val out = Bitmap.createBitmap(part, 0, 0, part.width, part.height, Matrix().apply { setScale(s, -s) }, true)
        if (out !== part) part.recycle()
        return out
    }

    companion object {
        const val CROP_FILE = "crop.json"
        const val CARD_FILE = "card.jpg"
    }
}
