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

/**
 * A finished merge on disk: its sizes, its crop and its maps. With tiled, the seamless copy of them (see Seamless). With
 * asMerged, the maps without the crop's rotation, which the crop screen works on.
 */
class ScanResult(val dir: File, val tiled: Boolean = false, private val asMerged: Boolean = false) {
    private val o = JSONObject(File(dir, if (tiled) Seamless.DETAILS else "merge.json").readText())
    // AI normals: when switched on and made, its two maps stand in for the measured ones.
    private val aiMaps = if (tiled) null else AiNormals.details(dir)
    /** True when the normal and height maps are the AI's guess. */
    val ai = if (tiled) o.optBoolean("ai_maps") else aiMaps != null
    /** True when the relief was measured the new way, see MergeJob.setNewMethod. */
    val newMethod = o.optBoolean("new_method")
    /** True when the roughness map shown has the grain detail added, see Grain. */
    val grain: Boolean = if (tiled) o.optBoolean("grain") else Grain.on(dir) && Grain.ready(dir)

    val mergedWidth = o.getInt("width")
    val mergedHeight = o.getInt("height")
    /** The crop picked by hand, as written by setCrop. */
    private val crop: JSONObject? = if (tiled) null else try { JSONObject(File(dir, CROP_FILE).readText()) } catch (e: Exception) { null }
    /** The rotated crop, or null when the picture is not turned. */
    val turn: Turned? = crop?.let { c ->
        try {
            val angle = c.optDouble("angle", 0.0).toFloat()
            if (angle == 0f) null else Turned(
                ((c.getDouble("left") + c.getDouble("right")) / 2 * mergedWidth).toFloat(),
                ((c.getDouble("top") + c.getDouble("bottom")) / 2 * mergedHeight).toFloat(),
                ((c.getDouble("right") - c.getDouble("left")) * mergedWidth).toFloat(),
                ((c.getDouble("bottom") - c.getDouble("top")) * mergedHeight).toFloat(), angle,
            ).fitted(mergedWidth.toFloat(), mergedHeight.toFloat())
        } catch (e: Exception) { null }
    }
    private val whole = listOf(
        File(dir, if (tiled) Seamless.NORMAL else if (aiMaps != null) AiNormals.NORMAL else MergeJob.NORMAL),
        File(dir, if (tiled) Seamless.HEIGHT else if (aiMaps != null) AiNormals.HEIGHT else MergeJob.HEIGHT),
        File(dir, if (tiled) Seamless.ROUGH else if (grain) Grain.FILE else MergeJob.ROUGH))
    /** What a rotated crop is cut from: color, unmerged color, normals, height, roughness. */
    val turnSources get() = listOf(File(dir, MergeJob.MERGED), File(dir, MergeJob.SINGLE)) + whole
    /** The rotated crop's own files, once they are made. */
    private val turned: JSONObject? = if (asMerged) null else turn?.let { Turn.made(dir, it, turnSources) }
    /** True when the rotated crop is still to be cut, which prepared does. */
    val unturned = !asMerged && turn != null && turned == null

    val colorFile = File(dir, if (turned != null) Turn.COLOR else if (tiled) Seamless.COLOR else MergeJob.MERGED)
    /** The unmerged picture, to compare with. */
    val singleFile = File(dir, if (turned != null) Turn.SINGLE else MergeJob.SINGLE)
    /** The normal, height and roughness maps before any smoothing. For a tile, the tile's own, which have it already. */
    val measured = if (turned != null) listOf(File(dir, Turn.NORMAL), File(dir, Turn.HEIGHT), File(dir, Turn.ROUGH)) else whole
    /** How much the maps are smoothed, 0 to 100, see Smooth. */
    val smooth = if (tiled) o.optInt("smooth") else Smooth.amount(dir)
    private val smoothed = !tiled && !unturned && smooth > 0 && Smooth.isReady(dir, smooth, measured)
    /** True when smoothing is wanted and still to be done, which prepared does. */
    val unsmoothed = !tiled && !asMerged && smooth > 0 && !smoothed
    val normalFile = if (smoothed) File(dir, Smooth.NORMAL) else measured[0]
    private val heightFile = if (smoothed) File(dir, Smooth.HEIGHT) else measured[1]
    val roughFile = if (smoothed) File(dir, Smooth.ROUGH) else measured[2]
    val width = turned?.getInt("width") ?: mergedWidth
    val height = turned?.getInt("height") ?: mergedHeight
    val mapWidth = turned?.getInt("map_width") ?: o.getInt("map_width")
    val mapHeight = turned?.getInt("map_height") ?: o.getInt("map_height")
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
    /** False for a scan lit by the room alone. */
    val flash = o.optBoolean("flash", true)
    val positions = o.getInt("positions")
    val positionsUsed = o.getInt("positions_used")
    val frames = o.getInt("frames_used")
    val seconds = o.getInt("seconds")
    val full = Rect(0, 0, width, height)
    /** The area the merge picked by itself (smart crop). A rotated crop is already cut, so then it is everything. */
    val auto: Rect = if (turned != null) Rect(full) else o.getJSONArray("crop").let { a ->
        Rect(a.getInt(0), a.getInt(1), a.getInt(0) + a.getInt(2), a.getInt(1) + a.getInt(3)).apply { if (!intersect(full) || width() < 16 || height() < 16) set(full) }
    }

    /** The area chosen by hand on the crop screen, if any. Kept as fractions, so it survives a new merge. */
    private val custom: Rect? = if (turned != null) null else crop?.let { c -> try {
        Rect((c.getDouble("left") * width).roundToInt(), (c.getDouble("top") * height).roundToInt(),
            (c.getDouble("right") * width).roundToInt(), (c.getDouble("bottom") * height).roundToInt())
            .takeIf { it.intersect(full) && it.width() >= 16 && it.height() >= 16 }
    } catch (e: Exception) { null } }

    /** The part of the scan that is the texture. A tile is already cut, so all of it is used. */
    fun area() = Rect(if (tiled) full else custom ?: auto)

    /** The crop as the crop screen shows it. Only for a result made asMerged. */
    fun selection(): Turned = turn ?: area().let { Turned(it.exactCenterX(), it.exactCenterY(), it.width().toFloat(), it.height().toFloat(), 0f) }

    /** Remembers a new crop. Choosing the automatic one goes back to following the merge. Only for a result made asMerged. */
    fun setCrop(t: Turned) {
        File(dir, CARD_FILE).delete()   // The library's picture of the old area.
        val file = File(dir, CROP_FILE)
        var left = t.x - t.width / 2
        var top = t.y - t.height / 2
        var right = left + t.width
        var bottom = top + t.height
        if (t.angle == 0f) {
            Turn.forget(dir)
            // Whole pixels.
            val w = t.width.roundToInt().coerceAtMost(mergedWidth)
            val h = t.height.roundToInt().coerceAtMost(mergedHeight)
            val x = left.roundToInt().coerceIn(0, mergedWidth - w)
            val y = top.roundToInt().coerceIn(0, mergedHeight - h)
            if (Rect(x, y, x + w, y + h) == auto) { file.delete(); return }
            left = x.toFloat(); top = y.toFloat(); right = (x + w).toFloat(); bottom = (y + h).toFloat()
        }
        // For a turned crop these are the box before turning, which may reach past the picture's sides.
        file.writeText(JSONObject()
            .put("left", left / mergedWidth.toDouble()).put("top", top / mergedHeight.toDouble())
            .put("right", right / mergedWidth.toDouble()).put("bottom", bottom / mergedHeight.toDouble())
            .put("angle", t.angle.toDouble()).toString())
    }

    /** Gives up on the rotation, keeping the box. */
    fun dropTurn() {
        val c = crop ?: return
        File(dir, CARD_FILE).delete()
        File(dir, CROP_FILE).writeText(c.put("angle", 0).toString())
        Turn.forget(dir)
    }

    /** True when the rotated crop or the smoothing still has to be done. */
    val pending get() = unturned || unsmoothed

    /** This result with its rotation and smoothing done, which can take a few seconds. */
    fun prepared(): ScanResult {
        var r = this
        if (r.unturned) { Turn.make(r); r = ScanResult(dir) }
        if (r.unsmoothed) { Smooth.make(r); r = ScanResult(dir) }
        return r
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
        // The maps of the whole merge, also when this result shows a rotated crop of them.
        val b = Bitmap.createBitmap(o.getInt("map_width"), o.getInt("map_height"), Bitmap.Config.ARGB_8888)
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
