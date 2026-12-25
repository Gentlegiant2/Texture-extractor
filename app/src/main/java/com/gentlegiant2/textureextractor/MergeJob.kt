package com.gentlegiant2.textureextractor

import android.graphics.Bitmap
import android.os.SystemClock
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.nio.ByteBuffer
import kotlin.concurrent.thread

class NativeMerger {
    companion object { init { System.loadLibrary("merge") } }
    external fun create(): Long
    external fun destroy(handle: Long)
    external fun progress(handle: Long): Int
    external fun prepare(handle: Long, files: Array<String>, positions: IntArray, places: DoubleArray, optics: DoubleArray): String
    /** Adds the flash-off photos and the shine sweep. Call it before prepare. See jni.cpp for what the numbers mean. */
    external fun extras(handle: Long, darks: Array<String>, darkNumbers: DoubleArray, sweep: String, sizes: IntArray, sweepNumbers: DoubleArray, exposures: DoubleArray)
    /** The way to measure the relief, see Merger::newMethod. Call it before prepare. */
    external fun method(handle: Long, newMethod: Boolean)
    /** False for a scan lit by the room alone. Call it before prepare. */
    external fun flash(handle: Long, used: Boolean)
    external fun stats(handle: Long): DoubleArray
    external fun maps(handle: Long, normal: Bitmap, height: ByteBuffer, rough: ByteBuffer): Boolean
    external fun render(handle: Long, merged: Boolean, bitmap: Bitmap): Boolean
}

/** Merges one scan at a time. It lives outside any screen, so leaving the result page does not lose the work. */
object MergeJob {
    const val MERGED = "merged.jpg"
    const val SINGLE = "single.jpg"
    const val NORMAL = "normal.png"
    const val ROUGH = "roughness.png"
    /** 16 bit heights, little endian, row by row, the same size as the normal map. */
    const val HEIGHT = "height.r16"
    private const val MAX_POSITIONS = 40
    /** Raise this when merging improves, so older results are redone when opened. */
    private const val ENGINE = 10
    /** A file of this name in a scan means the "New method" switch is off for it. */
    private const val OLD_METHOD = "old_method"
    /** What a merge makes that depends on the method. The color picture hardly does, so it stays where it is. */
    private val METHOD_FILES = listOf("merge.json", NORMAL, ROUGH, HEIGHT)

    @Volatile private var dir: File? = null
    @Volatile private var native: NativeMerger? = null
    private var handle = 0L
    private val errors = HashMap<String, String>()

    fun isRunning(d: File) = dir == d

    /** True while any scan is being merged. */
    fun isBusy() = dir != null

    fun newMethod(d: File) = !File(d, OLD_METHOD).exists()

    private fun aside(d: File, newMethod: Boolean) = File(d, if (newMethod) "method_new" else "method_old")

    /** Turns the New method switch of a scan. The maps of the other way are kept aside, so that going back and forth is
     *  instant once both have been made. If they are not there yet the scan needs a merge (isReady says so). */
    @Synchronized fun setNewMethod(d: File, on: Boolean) {
        if (dir == d || on == newMethod(d)) return
        val keep = aside(d, !on)
        keep.deleteRecursively()
        if (isReady(d)) {
            keep.mkdirs()
            for (name in METHOD_FILES) File(d, name).renameTo(File(keep, name))
        }
        File(d, "merge.json").delete()
        Grain.forget(d)
        val back = aside(d, on)
        val whole = METHOD_FILES.all { File(back, it).exists() } && try {
            JSONObject(File(back, "merge.json").readText()).optInt("engine") >= ENGINE
        } catch (e: Exception) { false }
        // merge.json goes last, so a result is never taken for whole before it is.
        if (whole) for (name in METHOD_FILES.sortedBy { it == "merge.json" }) File(back, name).renameTo(File(d, name))
        back.deleteRecursively()
        if (on) File(d, OLD_METHOD).delete() else File(d, OLD_METHOD).createNewFile()
    }

    /** Forgets the maps kept aside, when the scan is merged afresh. */
    fun forgetAside(d: File) {
        aside(d, true).deleteRecursively()
        aside(d, false).deleteRecursively()
    }

    /** True when this scan has a result made by the current version. */
    fun isReady(d: File) = File(d, MERGED).exists() && try {
        JSONObject(File(d, "merge.json").readText()).optInt("engine", 1) >= ENGINE
    } catch (e: Exception) { false }

    /** The reason the last merge of this scan failed, if it did. */
    @Synchronized fun error(d: File): String? = errors[d.path]

    /** 0 to 100. */
    @Synchronized fun progress(): Int = native?.let { it.progress(handle) / 10 } ?: 0

    @Synchronized fun start(d: File): Boolean {
        if (dir != null) return false
        dir = d
        errors.remove(d.path)
        thread(name = "merge") {
            val problem = try {
                run(d)
            } catch (e: OutOfMemoryError) {
                "Not enough memory. Close other apps and try again"
            } catch (e: Throwable) {
                "Merge failed: ${e.message ?: e}"
            }
            synchronized(this) {
                if (problem != null) errors[d.path] = problem
                dir = null
            }
        }
        return true
    }

    private fun run(d: File): String? {
        val started = SystemClock.elapsedRealtime()
        val files = ArrayList<String>()
        val positions = ArrayList<Int>()
        val places = ArrayList<Double>()
        val exposures = ArrayList<Double>()
        val darks = ArrayList<String>()
        val darkNumbers = ArrayList<Double>()
        fun light(f: JSONObject) = f.optDouble("exposure_ns", 0.0) * f.optDouble("iso", 0.0) / 1e6
        val lens = JSONObject(File(d, "scan.json").readText())
        val usual = lens.optDouble("height_cm", 15.0)
        val lines = File(d, "shots.jsonl").readLines().filter { it.isNotBlank() }.take(MAX_POSITIONS)
        for (line in lines) {
            val o = JSONObject(line)
            val frames = o.getJSONArray("frames")
            for (i in 0 until frames.length()) {
                val frame = frames.getJSONObject(i)
                val name = frame.getString("file")
                if (name.contains("_dark")) {
                    darks += File(d, name).path
                    darkNumbers += o.getInt("position").toDouble()
                    darkNumbers += light(frame)
                }
                if (!name.contains("_lit")) continue
                exposures += light(frame)
                files += File(d, name).path
                positions += o.getInt("position")
                places += o.getDouble("x_cm")
                places += o.getDouble("y_cm")
                places += o.optDouble("distance_cm", usual)
            }
        }
        // Android lists focal length x and y, then the center x and y.
        fun at(list: String, i: Int) = lens.optJSONArray(list)?.optDouble(i, 0.0)?.takeIf { it.isFinite() } ?: 0.0
        val optics = doubleArrayOf(at("intrinsics", 0).takeIf { it > 0 } ?: 2829.0, at("intrinsics", 2), at("intrinsics", 3)) +
            DoubleArray(5) { at("distortion", it) }

        // Each sweep frame's number in the file, its place and its exposure.
        val sweepNumbers = ArrayList<Double>()
        var sizes = intArrayOf(0, 0, 0)
        val format = File(d, Sweep.FORMAT)
        if (format.exists()) {
            val f = JSONObject(format.readText())
            val green = f.getInt("green_width") * f.getInt("green_height")
            val bytes = green + 2 * f.getInt("color_width") * f.getInt("color_height")
            sizes = intArrayOf(f.getInt("green_width"), f.getInt("green_height"), bytes)
            val whole = File(d, Sweep.FRAMES).length() / bytes
            File(d, Sweep.DETAILS).readLines().filter { it.isNotBlank() }.forEachIndexed { i, line ->
                val o = JSONObject(line)
                if (i < whole) sweepNumbers += listOf(i.toDouble(), o.getDouble("x_cm"), o.getDouble("y_cm"), light(o))
            }
        }

        val merger = NativeMerger()
        synchronized(this) { handle = merger.create(); native = merger }
        try {
            val newMethod = newMethod(d)
            merger.method(handle, newMethod)
            val flash = lens.optBoolean("flash", true)
            merger.flash(handle, flash)
            merger.extras(handle, darks.toTypedArray(), darkNumbers.toDoubleArray(), File(d, Sweep.FRAMES).path, sizes, sweepNumbers.toDoubleArray(), exposures.toDoubleArray())
            val error = merger.prepare(handle, files.toTypedArray(), positions.toIntArray(), places.toDoubleArray(), optics)
            if (error.isNotEmpty()) return error
            val s = merger.stats(handle)
            val mapW = s[11].toInt()
            val mapH = s[12].toInt()
            var strength = 1
            val normal = Bitmap.createBitmap(mapW, mapH, Bitmap.Config.ARGB_8888)
            try {
                val height = ByteBuffer.allocateDirect(mapW * mapH * 2)
                val rough = ByteBuffer.allocateDirect(mapW * mapH)
                if (!merger.maps(handle, normal, height, rough)) return "Could not make the normal map"
                FileOutputStream(File(d, HEIGHT)).channel.use { c -> while (height.hasRemaining()) c.write(height) }
                // Nearly flat surfaces get stronger normals, or eight bits would round them away.
                strength = when { s[20] < 0.009 -> 8; s[20] < 0.018 -> 4; s[20] < 0.035 -> 2; else -> 1 }
                val slope = (strength * s[13] / 65535 / s[15]).toFloat()
                if (strength > 1 && !NativeShrink.normals(height, slope, normal)) return "Could not make the normal map"
                val ok = File(d, NORMAL).outputStream().buffered().use { normal.compress(Bitmap.CompressFormat.PNG, 100, it) }
                if (!ok) return "Could not save the normal map"
                Grain.forget(d)
                val row = IntArray(mapW)
                for (y in 0 until mapH) {
                    for (x in row.indices) { val v = rough.get(y * mapW + x).toInt() and 0xff; row[x] = (0xff shl 24) or (v shl 16) or (v shl 8) or v }
                    normal.setPixels(row, 0, mapW, 0, y, mapW, 1)
                }
                val saved = File(d, ROUGH).outputStream().buffered().use { normal.compress(Bitmap.CompressFormat.PNG, 100, it) }
                if (!saved) return "Could not save the roughness map"
            } finally {
                normal.recycle()
            }
            val bitmap = Bitmap.createBitmap(s[3].toInt(), s[4].toInt(), Bitmap.Config.ARGB_8888)
            val merged = File(d, "$MERGED.tmp")
            val single = File(d, "$SINGLE.tmp")
            try {
                for ((file, isMerged) in listOf(merged to true, single to false)) {
                    if (!merger.render(handle, isMerged, bitmap)) return "Could not draw the merged image"
                    val ok = file.outputStream().buffered().use { bitmap.compress(Bitmap.CompressFormat.JPEG, 97, it) }
                    if (!ok) return "Could not save the merged image"
                }
                File(d, "merge.json").writeText(JSONObject()
                    .put("positions", s[0].toInt()).put("positions_used", s[1].toInt()).put("frames_used", s[2].toInt())
                    .put("width", s[3].toInt()).put("height", s[4].toInt()).put("scale", s[5])
                    .put("white_from_flash", s[6] > 0)
                    .put("crop", JSONArray(s.slice(7..10).map { it.toInt() }))
                    .put("map_width", mapW).put("map_height", mapH)
                    .put("height_range_mm", s[13]).put("maps_guessed", s[14] > 0).put("mm_per_map_pixel", s[15])
                    .put("roughness", s[16]).put("roughness_measured", s[17]).put("lens_corrected", s[18] > 0).put("sweep_used", s[19].toInt()).put("room_light", s[21]).put("shape_from_angles", s[22]).put("normal_strength", strength).put("new_method", newMethod).put("flash", flash).put("engine", ENGINE)
                    .put("seconds", (SystemClock.elapsedRealtime() - started) / 1000).toString())
                // The merged image goes last, because its presence means the result is complete.
                if (!single.renameTo(File(d, SINGLE)) || !merged.renameTo(File(d, MERGED))) return "Could not save the merged image"
            } finally {
                bitmap.recycle()
                merged.delete()
                single.delete()
            }
            return null
        } finally {
            synchronized(this) { native = null; merger.destroy(handle); handle = 0 }
        }
    }
}
