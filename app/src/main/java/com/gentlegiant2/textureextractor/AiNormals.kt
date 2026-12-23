package com.gentlegiant2.textureextractor

import ai.onnxruntime.OnnxTensor
import ai.onnxruntime.OrtEnvironment
import ai.onnxruntime.OrtSession
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import kotlin.concurrent.thread
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

class NativeAi {
    companion object { init { System.loadLibrary("merge") } }
    external fun create(picture: Bitmap): Long
    external fun destroy(handle: Long)
    external fun tiles(handle: Long): Int
    external fun tile(handle: Long, index: Int, input: ByteBuffer)
    external fun add(handle: Long, index: Int, answer: ByteBuffer)
    external fun finish(handle: Long, normals: Bitmap, height: ByteBuffer, leastRange: Double, measured: ByteBuffer?, measuredRange: Double, angles: Float): Double
}

/** Normal and height maps guessed from the color picture by the DeepBump network, kept next to the measured ones, which
 *  are never touched. Everything about the AI is in this file, ai.h and ai_jni.cpp. To take it out again, see
 *  "AI normals" in CLAUDE.md.
 *
 *  The network's file is not part of the app or of this code: DeepBump is under the GPL. The phone downloads it from its
 *  author's page the first time it is needed. */
object AiNormals {
    const val NORMAL = "ai_normal.png"
    const val HEIGHT = "ai_height.r16"
    private const val DETAILS = "ai.json"
    private const val SWITCH = "ai_on"
    private const val MODEL = "deepbump256.onnx"
    private const val MODEL_URL = "https://raw.githubusercontent.com/HugoTini/DeepBump/fad19ba87daed12b1d0410a57e74f3d79e82f78d/deepbump256.onnx"
    private const val MODEL_BYTES = 26706979L
    private const val MODEL_SHA256 = "3a2ababc5fa652b19040a0f3d639b71826368e52ad805cf70ffb0e7c96a54d67"
    private const val SIDE = 3072           // The longest side the network is given.
    private const val TILE = 256
    private const val VERSION = 2           // Raise this when the AI maps improve, so older ones are made again.

    fun on(d: File) = File(d, SWITCH).exists()
    fun set(d: File, on: Boolean) { if (on) File(d, SWITCH).createNewFile() else File(d, SWITCH).delete() }

    /** What is known about the AI maps, or null if the switch is off or they were not made from the current picture. */
    fun details(d: File): JSONObject? = if (!on(d)) null else try {
        val o = JSONObject(File(d, DETAILS).readText())
        val merge = JSONObject(File(d, "merge.json").readText())
        o.takeIf {
            it.getInt("version") == VERSION && it.getLong("picture") == File(d, MergeJob.MERGED).lastModified() &&
                it.getInt("map_width") == merge.getInt("map_width") && it.getInt("map_height") == merge.getInt("map_height") &&
                it.optDouble("angles", 0.0) == merge.optDouble("shape_from_angles", 0.0) &&
                File(d, NORMAL).exists() && File(d, HEIGHT).exists()
        }
    } catch (e: Exception) { null }

    @Volatile private var dir: File? = null
    @Volatile private var cancelled = false
    @Volatile var progress = 0; private set
    @Volatile var downloading = false; private set
    /** The last run was cancelled, so there is nothing to show for it. */
    @Volatile var stopped = false; private set
    private val problems = HashMap<String, String>()

    fun isRunning(d: File) = dir == d
    fun cancel(d: File) { if (dir == d) cancelled = true }

    /** Why the last run on this scan failed. Asking forgets it. */
    @Synchronized fun takeProblem(d: File): String? = problems.remove(d.path)

    /** False if it is already busy with a scan. */
    @Synchronized fun start(context: Context, d: File): Boolean {
        if (dir != null) return false
        dir = d
        cancelled = false
        stopped = false
        progress = 0
        downloading = false
        problems.remove(d.path)
        val app = context.applicationContext
        thread(name = "ai") {
            val problem = try {
                run(app, d)
                null
            } catch (e: OutOfMemoryError) {
                "Not enough memory. Close other apps and try again"
            } catch (e: Throwable) {
                e.message ?: e.toString()
            }
            synchronized(this) {
                if (problem != null && !cancelled) problems[d.path] = problem
                stopped = cancelled
                dir = null
            }
        }
        return true
    }

    private fun sha256(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { from ->
            val part = ByteArray(1 shl 16)
            while (true) { val n = from.read(part); if (n < 0) break; digest.update(part, 0, n) }
        }
        return digest.digest().joinToString("") { "%02x".format(it) }
    }

    /** The network's file, downloaded and checked if it is not here yet. */
    private fun model(context: Context): File {
        val file = File(context.filesDir, MODEL)
        if (file.length() == MODEL_BYTES) return file
        downloading = true
        val part = File(context.filesDir, "$MODEL.part")
        try {
            val connection = URL(MODEL_URL).openConnection() as HttpURLConnection
            connection.connectTimeout = 20_000
            connection.readTimeout = 30_000
            try {
                if (connection.responseCode != 200) throw IOException("the server answered ${connection.responseCode}")
                connection.inputStream.use { from ->
                    FileOutputStream(part).use { to ->
                        val bytes = ByteArray(1 shl 16)
                        var total = 0L
                        while (true) {
                            val n = from.read(bytes)
                            if (n < 0) break
                            check(!cancelled) { "stopped" }
                            total += n
                            check(total <= MODEL_BYTES) { "the file is not the expected one" }
                            to.write(bytes, 0, n)
                            progress = (total * 100 / MODEL_BYTES).toInt()
                        }
                    }
                }
            } finally {
                connection.disconnect()
            }
            check(part.length() == MODEL_BYTES && sha256(part) == MODEL_SHA256) { "the file is not the expected one" }
            check(part.renameTo(file)) { "saving failed" }
            return file
        } catch (e: IOException) {
            throw IOException("Could not download the AI model. It needs internet the first time (${e.message ?: e})")
        } finally {
            part.delete()
            downloading = false
            progress = 0
        }
    }

    /** The color picture at the size the network sees it. */
    private fun picture(file: File, side: Int): Bitmap {
        val size = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(file.path, size)
        val scale = min(1f, side / max(size.outWidth, size.outHeight).toFloat())
        val w = (size.outWidth * scale).roundToInt()
        val h = (size.outHeight * scale).roundToInt()
        var sample = 1
        while (size.outWidth / (sample * 2) >= w && size.outHeight / (sample * 2) >= h) sample *= 2
        val read = checkNotNull(BitmapFactory.decodeFile(file.path, BitmapFactory.Options().apply {
            inSampleSize = sample
            inPreferredConfig = Bitmap.Config.ARGB_8888
        })) { "the color picture could not be read" }
        val scaled = Bitmap.createScaledBitmap(read, w, h, true)
        if (scaled !== read) read.recycle()
        return scaled
    }

    private fun direct(floats: Int) = ByteBuffer.allocateDirect(floats * 4).order(ByteOrder.nativeOrder())

    private fun run(context: Context, d: File) {
        val model = model(context)
        val merge = JSONObject(File(d, "merge.json").readText())
        val mapW = merge.getInt("map_width")
        val mapH = merge.getInt("map_height")
        val mmPerPixel = merge.getDouble("mm_per_map_pixel")
        val color = File(d, MergeJob.MERGED)
        val made = color.lastModified()
        // A shape measured from the shots' angles is geometry, not a guess, so it goes underneath.
        val angles = merge.optDouble("shape_from_angles", 0.0)
        val measured = if (angles > 0) ByteBuffer.allocateDirect(mapW * mapH * 2).also { b ->
            FileInputStream(File(d, MergeJob.HEIGHT)).channel.use { c -> while (b.hasRemaining()) check(c.read(b) >= 0) { "the height map is cut short" } }
        } else null

        val native = NativeAi()
        val small = picture(color, min(max(mapW, mapH), SIDE))
        val job = native.create(small)
        small.recycle()
        check(job != 0L) { "not enough memory" }
        try {
            val environment = OrtEnvironment.getEnvironment()
            OrtSession.SessionOptions().use { options ->
                options.setIntraOpNumThreads(4)
                environment.createSession(model.path, options).use { session ->
                    val name = session.inputNames.iterator().next()
                    val input = direct(TILE * TILE)
                    val answer = direct(3 * TILE * TILE)
                    val tiles = native.tiles(job)
                    for (i in 0 until tiles) {
                        check(!cancelled) { "stopped" }
                        native.tile(job, i, input)
                        OnnxTensor.createTensor(environment, input.asFloatBuffer(), longArrayOf(1, 1, TILE.toLong(), TILE.toLong())).use { tensor ->
                            session.run(mapOf(name to tensor)).use { result ->
                                val out = (result.get(0) as OnnxTensor).floatBuffer
                                check(out.remaining() == 3 * TILE * TILE) { "the model answered in an unexpected shape" }
                                answer.asFloatBuffer().put(out)
                            }
                        }
                        native.add(job, i, answer)
                        progress = (i + 1) * 95 / tiles
                    }
                }
            }

            val normal = Bitmap.createBitmap(mapW, mapH, Bitmap.Config.ARGB_8888)
            val normalPart = File(d, "$NORMAL.tmp")
            val heightPart = File(d, "$HEIGHT.tmp")
            try {
                val height = ByteBuffer.allocateDirect(mapW * mapH * 2)
                val measuredRange = if (measured != null) merge.getDouble("height_range_mm") / mmPerPixel else 0.0
                val range = native.finish(job, normal, height, 0.3 / mmPerPixel, measured, measuredRange, angles.toFloat())
                check(range >= 0) { "making the maps failed" }
                FileOutputStream(heightPart).channel.use { c -> while (height.hasRemaining()) c.write(height) }
                check(normalPart.outputStream().buffered().use { normal.compress(Bitmap.CompressFormat.PNG, 100, it) }) { "writing failed" }
                File(d, DETAILS).delete()
                check(normalPart.renameTo(File(d, NORMAL)) && heightPart.renameTo(File(d, HEIGHT))) { "saving failed" }
                // Written last: it says the two maps are whole.
                File(d, DETAILS).writeText(JSONObject().put("version", VERSION).put("picture", made)
                    .put("map_width", mapW).put("map_height", mapH).put("height_range_mm", range * mmPerPixel).put("angles", angles).toString())
            } finally {
                normal.recycle()
                normalPart.delete()
                heightPart.delete()
            }
            progress = 100
        } finally {
            native.destroy(job)
        }
    }
}
