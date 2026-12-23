package com.gentlegiant2.textureextractor

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import org.json.JSONObject
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Smoothing: takes grain out of the normal map while keeping its edges, and smooths the height and roughness maps with
 * it, see smooth.h. The amount is chosen per scan in the 3D view. The maps as measured stay as they are, and the smooth
 * ones sit beside them.
 */
object Smooth {
    const val NORMAL = "smooth_normal.png"
    const val HEIGHT = "smooth_height.r16"
    const val ROUGH = "smooth_roughness.png"
    /** How much, 0 to 100. No file means none. */
    private const val AMOUNT = "smooth.txt"
    /** Written last: what the smooth maps were made from. */
    private const val MADE = "smooth.json"

    fun amount(dir: File): Int = try { File(dir, AMOUNT).readText().trim().toInt().coerceIn(0, 100) } catch (e: Exception) { 0 }

    fun set(dir: File, amount: Int) {
        if (amount > 0) File(dir, AMOUNT).writeText(amount.toString()) else File(dir, AMOUNT).delete()
    }

    /** Which files at which amount. Any of them changing means the smooth maps are out of date. */
    private fun from(amount: Int, sources: List<File>) =
        "$amount " + sources.joinToString(" ") { "${it.name}:${it.lastModified()}:${it.length()}" }

    fun isReady(dir: File, amount: Int, sources: List<File>): Boolean = try {
        JSONObject(File(dir, MADE).readText()).getString("from") == from(amount, sources) &&
            listOf(NORMAL, HEIGHT, ROUGH).all { File(dir, it).exists() }
    } catch (e: Exception) { false }

    /** Makes the smooth maps of a result that wants them, which can take a few seconds. */
    @Synchronized fun make(r: ScanResult) {
        val dir = r.dir
        if (isReady(dir, r.smooth, r.measured)) return
        File(dir, MADE).delete()
        val (normalFile, heightFile, roughFile) = r.measured
        val from = from(r.smooth, r.measured)
        val asIs = BitmapFactory.Options().apply { inMutable = true; inPreferredConfig = Bitmap.Config.ARGB_8888 }
        val normal = BitmapFactory.decodeFile(normalFile.path, asIs) ?: error("No normal map")
        var rough: Bitmap? = null
        try {
            rough = BitmapFactory.decodeFile(roughFile.path, asIs) ?: error("No roughness map")
            val size = normal.width * normal.height
            check(rough.width == normal.width && rough.height == normal.height && heightFile.length() == size * 2L) { "the maps do not fit" }
            val heights = ByteBuffer.allocateDirect(size * 2).order(ByteOrder.nativeOrder())
            RandomAccessFile(heightFile, "r").use { f -> while (heights.hasRemaining()) check(f.channel.read(heights) >= 0) { "reading failed" } }
            check(NativeShrink.smooth(normal, heights, rough, r.smooth / 100f)) { "smoothing failed" }
            heights.position(0)
            save(File(dir, NORMAL)) { out -> check(normal.compress(Bitmap.CompressFormat.PNG, 100, out)) { "writing failed" } }
            save(File(dir, ROUGH)) { out -> check(rough.compress(Bitmap.CompressFormat.PNG, 100, out)) { "writing failed" } }
            save(File(dir, HEIGHT)) { out -> while (heights.hasRemaining()) out.channel.write(heights) }
            File(dir, MADE).writeText(JSONObject().put("from", from).toString())
        } finally {
            normal.recycle()
            rough?.recycle()
        }
    }

    /** Writes under another name first, so a half written file is never taken for a whole one. */
    private fun save(file: File, write: (java.io.FileOutputStream) -> Unit) {
        val part = File(file.path + ".tmp")
        try {
            part.outputStream().use(write)
            check(part.renameTo(file)) { "saving failed" }
        } finally {
            part.delete()
        }
    }
}
