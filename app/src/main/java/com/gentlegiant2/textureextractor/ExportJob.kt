package com.gentlegiant2.textureextractor

import android.content.ContentValues
import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import android.provider.MediaStore
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.RandomAccessFile
import java.util.zip.Deflater
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import kotlin.concurrent.thread
import kotlin.math.ceil

/** Writes a small copy of a scan as zip files that are easy to send: details, half size photos and sweep frames. */
object ExportJob {
    private const val PART = 24_000_000L            // Most chats take files up to about 25 to 30 MB.
    private const val SWEEP_MOST = 60_000_000L

    @Volatile private var running = false
    @Volatile var progress = 0; private set
    @Volatile var problem: String? = null; private set
    @Volatile var files: List<Uri> = emptyList(); private set
    @Volatile var bytes = 0L; private set

    fun isRunning() = running

    @Synchronized fun start(context: Context, dir: File): Boolean {
        if (running) return false
        running = true
        progress = 0
        problem = null
        files = emptyList()
        bytes = 0
        thread(name = "export") {
            val out = Parts(context, "scan-${dir.name}")
            try {
                run(dir, out)
                out.close()
                files = out.uris
                bytes = out.total
            } catch (e: Throwable) {
                out.discard()
                problem = if (e is OutOfMemoryError) "Not enough memory. Close other apps and try again" else "Could not export: ${e.message ?: e}"
            }
            running = false
        }
        return true
    }

    /** Splits the entries over several complete zip files. */
    private class Parts(private val context: Context, private val name: String) {
        val uris = ArrayList<Uri>()
        var total = 0L
        private var zip: ZipOutputStream? = null
        private var size = 0L

        fun add(entry: String, data: ByteArray) {
            if (zip != null && size + data.size > PART) close()
            val z = zip ?: open()
            z.putNextEntry(ZipEntry(entry))
            z.write(data)
            z.closeEntry()
            size += data.size + 200
        }

        private fun open(): ZipOutputStream {
            val values = ContentValues().apply {
                put(MediaStore.Downloads.DISPLAY_NAME, "$name-part${uris.size + 1}.zip")
                put(MediaStore.Downloads.MIME_TYPE, "application/zip")
                put(MediaStore.Downloads.RELATIVE_PATH, "Download/Texture Extractor")
            }
            val uri = context.contentResolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values) ?: throw IllegalStateException("no access to Download")
            uris += uri
            size = 0
            return ZipOutputStream(context.contentResolver.openOutputStream(uri)!!.buffered(1 shl 16)).also {
                it.setLevel(Deflater.BEST_SPEED)
                zip = it
            }
        }

        fun close() { zip?.close(); zip = null; total += size }

        fun discard() {
            try { zip?.close() } catch (_: Exception) { }
            for (u in uris) try { context.contentResolver.delete(u, null, null) } catch (_: Exception) { }
        }
    }

    private fun run(dir: File, out: Parts) {
        for (name in listOf("scan.json", "shots.jsonl", "merge.json", ScanResult.CROP_FILE, Sweep.FORMAT, Sweep.DETAILS))
            File(dir, name).takeIf { it.exists() }?.let { out.add(name, it.readBytes()) }

        // The sharpest photo of each position, plus the ones without flash.
        val photos = (dir.list() ?: emptyArray()).filter { it.endsWith("_lit1.dng") || it.endsWith("_dark.dng") }.sorted()
        var bitmap: Bitmap? = null
        for ((i, name) in photos.withIndex()) {
            val path = File(dir, name).path
            val s = NativeShrink.size(path) ?: throw IllegalStateException("$name can't be read")
            val b = bitmap?.takeIf { it.width == s[0] / 2 && it.height == s[1] / 2 }
                ?: Bitmap.createBitmap(s[0] / 2, s[1] / 2, Bitmap.Config.ARGB_8888).also { bitmap?.recycle(); bitmap = it }
            check(NativeShrink.photo(path, b)) { "$name can't be read" }
            out.add(name.replace(".dng", ".jpg"), jpeg(b, 95))
            progress = 50 * (i + 1) / photos.size
        }
        bitmap?.recycle()

        val format = File(dir, Sweep.FORMAT)
        if (!format.exists() || !File(dir, Sweep.FRAMES).exists()) return
        val o = JSONObject(format.readText())
        val sweep = Sweep(dir, o.getInt("raw_width"), o.getInt("raw_height"))
        val count = minOf(sweep.lines().size, (File(dir, Sweep.FRAMES).length() / sweep.bytes).toInt())
        if (count == 0) return
        val buffer = ByteArray(sweep.bytes)
        val b = Bitmap.createBitmap(sweep.greenWidth, sweep.greenHeight, Bitmap.Config.ARGB_8888)
        RandomAccessFile(File(dir, Sweep.FRAMES), "r").use { file ->
            // Try a few frames to see how many fit.
            val tries = minOf(6, count)
            val average = (0 until tries).sumOf { sweep.picture(file, it * count / tries, buffer, b); jpeg(b, 90).size.toLong() } / tries
            val step = maxOf(1, ceil(average * count / SWEEP_MOST.toDouble()).toInt())
            for (i in 0 until count step step) {
                sweep.picture(file, i, buffer, b)
                out.add("sweep-%04d.jpg".format(i), jpeg(b, 90))
                progress = 50 + 50 * (i + 1) / count
            }
        }
        b.recycle()
    }

    private fun jpeg(b: Bitmap, quality: Int): ByteArray {
        val o = ByteArrayOutputStream(1 shl 20)
        check(b.compress(Bitmap.CompressFormat.JPEG, quality, o)) { "a picture could not be packed" }
        return o.toByteArray()
    }
}
