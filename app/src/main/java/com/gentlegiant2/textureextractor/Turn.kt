package com.gentlegiant2.textureextractor

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BitmapRegionDecoder
import android.graphics.Rect
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.roundToInt

/**
 * A rotated crop: the picture and maps cut to the turned box and stood upright, kept next to the merged ones, which
 * stay as they are. Everything else then uses these as if they were the scan.
 */
object Turn {
    const val COLOR = "turned_color.jpg"
    const val SINGLE = "turned_single.jpg"
    const val NORMAL = "turned_normal.png"
    const val HEIGHT = "turned_height.r16"
    const val ROUGH = "turned_roughness.png"
    /** Written last: the sizes, and what these were cut from. */
    private const val MADE = "turned.json"

    /** sources are the merged color, unmerged, normal, height and roughness files. */
    private fun from(t: Turned, sources: List<File>) = "${t.x} ${t.y} ${t.width} ${t.height} ${t.angle} " +
        sources.joinToString(" ") { "${it.name}:${it.lastModified()}:${it.length()}" }

    /** The sizes of the files on disk, if they were cut with this crop from these sources. */
    fun made(dir: File, t: Turned, sources: List<File>): JSONObject? = try {
        JSONObject(File(dir, MADE).readText()).takeIf { o ->
            o.getString("from") == from(t, sources) && listOf(COLOR, NORMAL, HEIGHT, ROUGH).all { File(dir, it).exists() }
        }
    } catch (e: Exception) { null }

    fun forget(dir: File) {
        for (name in listOf(MADE, COLOR, SINGLE, NORMAL, HEIGHT, ROUGH)) File(dir, name).delete()
    }

    /** r is a result whose turn has not been done. Takes a few seconds. */
    @Synchronized fun make(r: ScanResult) {
        val t = r.turn ?: return
        val dir = r.dir
        val sources = r.turnSources
        if (made(dir, t, sources) != null) return
        File(dir, MADE).delete()
        val from = from(t, sources)
        val (color, single, normal, height, rough) = sources
        val width = max(16, t.width.roundToInt())
        val high = max(16, t.height.roundToInt())
        val toMapX = r.mapWidth / r.mergedWidth.toFloat()
        val toMapY = r.mapHeight / r.mergedHeight.toFloat()
        val mapW = max(2, (width * toMapX).roundToInt())
        val mapH = max(2, (high * toMapY).roundToInt())

        /** Reads only the part of the file that the box reaches, and writes the box. */
        fun picture(source: File, to: String, w: Int, h: Int, sx: Float, sy: Float, kind: Int, format: Bitmap.CompressFormat) {
            val d = BitmapRegionDecoder.newInstance(source.path)
            var part: Bitmap? = null
            var out: Bitmap? = null
            try {
                val (rx, ry) = t.reach()
                val area = Rect(floor((t.x - rx) * sx).toInt() - 3, floor((t.y - ry) * sy).toInt() - 3,
                    ceil((t.x + rx) * sx).toInt() + 3, ceil((t.y + ry) * sy).toInt() + 3)
                check(area.intersect(0, 0, d.width, d.height)) { "the crop is outside the picture" }
                val cut = d.decodeRegion(area, BitmapFactory.Options().apply { inPreferredConfig = Bitmap.Config.ARGB_8888 })
                part = cut
                val box = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
                out = box
                check(NativeShrink.turn(cut, box, t.x * sx - area.left, t.y * sy - area.top, t.angle, kind)) { "turning failed" }
                cut.recycle()
                val quality = if (format == Bitmap.CompressFormat.JPEG) 97 else 100
                save(File(dir, to)) { check(box.compress(format, quality, it)) { "writing failed" } }
            } finally {
                d.recycle()
                part?.recycle()
                out?.recycle()
            }
        }
        picture(color, COLOR, width, high, 1f, 1f, 0, Bitmap.CompressFormat.JPEG)
        if (single.exists()) picture(single, SINGLE, width, high, 1f, 1f, 0, Bitmap.CompressFormat.JPEG)
        picture(normal, NORMAL, mapW, mapH, toMapX, toMapY, 1, Bitmap.CompressFormat.PNG)
        picture(rough, ROUGH, mapW, mapH, toMapX, toMapY, 2, Bitmap.CompressFormat.PNG)

        val heights = RandomAccessFile(height, "r").use { it.channel.map(FileChannel.MapMode.READ_ONLY, 0, it.length()) }
        val turned = ByteBuffer.allocateDirect(mapW * mapH * 2).order(ByteOrder.nativeOrder())
        check(NativeShrink.turnHeights(heights, r.mapWidth, r.mapHeight, turned, mapW, mapH, t.x * toMapX, t.y * toMapY, t.angle)) {
            "turning the height map failed"
        }
        save(File(dir, HEIGHT)) { out -> while (turned.hasRemaining()) out.channel.write(turned) }

        val json = JSONObject().put("from", from).put("width", width).put("height", high).put("map_width", mapW).put("map_height", mapH)
        save(File(dir, MADE)) { it.write(json.toString().toByteArray()) }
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
