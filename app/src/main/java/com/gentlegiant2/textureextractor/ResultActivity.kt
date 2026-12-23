package com.gentlegiant2.textureextractor

import android.annotation.SuppressLint
import android.app.Activity
import android.app.AlertDialog
import android.content.ContentValues
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BitmapRegionDecoder
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Rect
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import android.view.MotionEvent
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.io.OutputStream
import kotlin.concurrent.thread
import kotlin.math.max

/** Merges a scan if needed, then shows its color, normal, height and roughness maps. */
class ResultActivity : Activity() {
    companion object {
        const val DIR = "dir"
        const val TITLE = "title"
        private val MAPS = listOf("Color", "Normal", "Height", "Roughness")
    }

    private lateinit var dir: File
    private lateinit var info: TextView
    private lateinit var stage: FrameLayout
    private lateinit var mapButton: Button
    private lateinit var cropButton: Button
    private lateinit var seamlessButton: Button
    private lateinit var compare: Button
    private lateinit var model: Button
    private lateinit var save: Button
    private lateinit var again: Button
    private lateinit var export: Button
    private lateinit var strength: Button
    private val ticker = Handler(Looper.getMainLooper())
    private var viewer: CompareView? = null
    private var result: ScanResult? = null    // The scan's own maps
    private var shown: ScanResult? = null     // The ones on screen: the same, or the seamless tile
    private var seamless = false
    private var waiting = false
    private var map = 0
    private var crop = true

    @SuppressLint("ClickableViewAccessibility")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        dir = File(intent.getStringExtra(DIR)!!)
        crop = ScanResult.cropOn(this)
        seamless = Seamless.on(this)
        val pad = (12 * resources.displayMetrics.density).toInt()

        info = TextView(this).apply {
            textSize = 14f
            setTextColor(Color.WHITE)
            setPadding(pad, pad, pad, pad)
        }
        stage = FrameLayout(this)
        mapButton = button("") {
            map = (map + 1) % MAPS.size
            labels()
            if (shown?.tiled == true) viewer?.forget(repeated())
            viewer?.index = picture()
        }
        cropButton = button("") {
            crop = !crop
            ScanResult.setCrop(this, crop)
            labels()
            if (seamless) show()   // The tile has to be cut again.
            else {
                result?.let { viewer?.bounds = it.area(crop) }
                viewer?.forget(files() + 1)   // The height picture's contrast depends on the area.
            }
        }
        seamlessButton = button("") {
            seamless = !seamless
            Seamless.set(this, seamless)
            labels()
            show()
        }
        model = button("View in 3D") {
            startActivity(Intent(this, ModelActivity::class.java).putExtra(DIR, dir.path)
                .putExtra(ModelActivity.TILED, shown?.tiled == true))
        }
        compare = button("Hold: unmerged") {}.apply {
            setOnTouchListener { v, e ->
                when (e.actionMasked) {
                    MotionEvent.ACTION_DOWN -> { viewer?.index = if (shown?.tiled == true) repeated() else 1; v.isPressed = true }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { viewer?.index = picture(); v.isPressed = false }
                }
                true
            }
        }
        save = button("Save to gallery") { saveToGallery() }
        again = button("Merge again") { begin() }
        export = button("Export test data") { startExport() }
        strength = button("") { changeStrength() }
        labels()
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            fitsSystemWindows = true
            setBackgroundColor(Color.BLACK)
            addView(info, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            addView(stage, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
            for (row in listOf(listOf(mapButton, cropButton, seamlessButton), listOf(model, compare), listOf(strength, save), listOf(again, export)))
                addView(LinearLayout(context).apply {
                    for (b in row) addView(b, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
                }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        })
        if (MergeJob.isRunning(dir)) watch() else if (MergeJob.isReady(dir)) show() else begin()
    }

    private fun button(label: String, action: () -> Unit) = Button(this).apply {
        text = label
        setOnClickListener { action() }
    }

    override fun onDestroy() { ticker.removeCallbacksAndMessages(null); super.onDestroy() }

    // Picture numbers in the viewer: the color files (merged, and unmerged unless it is a tile), then normal, height,
    // roughness, and for a tile the current map repeated.
    private fun files() = if (shown?.tiled == true) 1 else 2
    private fun picture() = if (map == 0) 0 else files() + map - 1
    private fun repeated() = files() + 3

    private fun labels() {
        strength.text = "Normals: ${result?.normalStrength ?: 1}x"
        mapButton.text = "Map: ${MAPS[map]}"
        cropButton.text = if (crop) "Crop: on" else "Crop: off"
        seamlessButton.text = if (seamless) "Seamless: on" else "Seamless: off"
        compare.text = if (seamless) "Hold: repeated" else "Hold: unmerged"
    }

    private fun buttons(ready: Boolean, retry: Boolean) {
        for (b in listOf(mapButton, cropButton, seamlessButton, model, compare, save, strength)) b.isEnabled = ready
        export.isEnabled = ready && !ExportJob.isRunning()
        again.isEnabled = retry
    }

    /** Steps through 1, 2, 4 and 8 times the real steepness. Saving and 3D use the same map. */
    private fun changeStrength() {
        val r = result ?: return
        val next = if (r.normalStrength >= 8) 1 else r.normalStrength * 2
        buttons(ready = false, retry = false)
        strength.text = "Working"
        thread {
            val problem = try { r.makeNormals(next); null
            } catch (e: Exception) { "Could not change it: ${e.message ?: e}"
            } catch (e: OutOfMemoryError) { "Not enough memory. Close other apps and try again" }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                if (problem != null) Toast.makeText(this, problem, Toast.LENGTH_LONG).show()
                labels()
                if (seamless) show()
                else {
                    viewer?.forget(files())
                    buttons(ready = true, retry = true)
                }
            }
        }
    }

    private fun begin() {
        if (!MergeJob.start(dir)) {
            info.text = "Another scan is being merged. Try again when it's done"
            buttons(viewer != null, true)
            return
        }
        watch()
    }

    private fun watch() {
        stage.removeAllViews()
        viewer = null
        waiting = true
        buttons(ready = false, retry = false)
        tick()
    }

    private fun tick() {
        if (!waiting) return
        if (MergeJob.isRunning(dir)) {
            info.text = "Merging, ${MergeJob.progress()}%\nKeep the app open. This can take a minute or more"
            ticker.postDelayed({ tick() }, 300)
            return
        }
        waiting = false
        val error = MergeJob.error(dir)
        if (error != null) {
            info.text = error
            buttons(ready = false, retry = true)
        } else show()
    }

    private fun show() {
        val r = try { ScanResult(dir) } catch (e: Exception) {
            info.text = "Could not open this result. Merge it again"
            buttons(ready = false, retry = true)
            return
        }
        result = r
        labels()
        if (seamless && !Seamless.isReady(r, crop)) {
            makeTile(r)
            return
        }
        val t = if (seamless) try { ScanResult(dir, tiled = true) } catch (e: Exception) { r } else r
        shown = t
        info.text = "${intent.getStringExtra(TITLE)}: ${r.width} x ${r.height} (%.0f MP), used ".format(r.width.toLong() * r.height / 1e6) +
            "${r.positionsUsed} of ${r.positions} shots, ${r.seconds} s\n" +
            (if (r.guessed) "Relief is only guessed. Scan at least 3 positions to measure it\n"
            else "Relief: about %.2f mm from lowest to highest\n".format(r.heightRangeMm)) +
            (if (r.guessed) "" else "Shine: %s, measured on %.0f%% of the area and estimated elsewhere\n".format(
                if (r.roughness < 0.35) "glossy" else if (r.roughness < 0.6) "satin" else "matte", r.roughnessMeasured * 100)) +
            (if (r.sweepUsed > 0) "Shine sweep: ${r.sweepUsed} frames used\n" else "") +
            (if (t.tiled) "Seamless tile: ${t.width} x ${t.height}\n" else "") +
            "Pinch or double-tap to zoom, then drag"
        stage.removeAllViews()
        val colors = if (t.tiled) listOf(t.colorFile) else listOf(t.colorFile, File(dir, MergeJob.SINGLE))
        val others = listOf<() -> Bitmap>(
            { BitmapFactory.decodeFile(t.normalFile.path) },
            { t.heightPicture(t.onMap(t.area(crop))) },
            { BitmapFactory.decodeFile(t.roughFile.path) },
        )
        val loaders = if (t.tiled) others + listOf({ fourTimes(t) }) else others
        viewer = CompareView(this, colors, loaders).also {
            it.bounds = t.area(crop)
            it.index = picture()
            stage.addView(it, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        }
        buttons(ready = true, retry = true)
    }

    /** Cutting the tile takes a few seconds, so it happens in the background. */
    private fun makeTile(r: ScanResult) {
        stage.removeAllViews()
        viewer = null
        shown = null
        buttons(ready = false, retry = false)
        info.text = "Making the seamless tile. This takes a few seconds"
        val cropped = crop
        thread {
            val problem = try {
                Seamless.make(r, cropped)
                if (Seamless.isReady(r, cropped)) null else "Could not make a seamless tile"
            } catch (e: Exception) { "Could not make a seamless tile: ${e.message ?: e}"
            } catch (e: OutOfMemoryError) { "Not enough memory. Close other apps and try again" }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                if (problem != null) {
                    Toast.makeText(this, problem, Toast.LENGTH_LONG).show()
                    seamless = false
                    Seamless.set(this, false)
                }
                show()
            }
        }
    }

    /** The current map of the tile side by side with itself, to show that the edges meet. */
    private fun fourTimes(t: ScanResult): Bitmap {
        val limit = 2000
        fun read(file: File): Bitmap {
            var sample = 1
            while (max(t.width, t.height) / sample > limit) sample *= 2
            return BitmapFactory.decodeFile(file.path, BitmapFactory.Options().apply { inSampleSize = sample })
        }
        val one = when (map) {
            1 -> read(t.normalFile)
            2 -> {
                val whole = t.heightPicture(t.onMap(t.full))
                val s = minOf(1f, limit / max(whole.width, whole.height).toFloat())
                Bitmap.createScaledBitmap(whole, (whole.width * s).toInt(), (whole.height * s).toInt(), true)
                    .also { if (it !== whole) whole.recycle() }
            }
            3 -> read(t.roughFile)
            else -> read(t.colorFile)
        }
        val four = Bitmap.createBitmap(one.width * 2, one.height * 2, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(four)
        for (y in 0..1) for (x in 0..1)
            canvas.drawBitmap(one, null, Rect(x * one.width, y * one.height, (x + 1) * one.width, (y + 1) * one.height), null)
        one.recycle()
        return four
    }

    /** Saves a small copy of the scan for tuning the app away from the phone. */
    private fun startExport() {
        if (!ExportJob.start(applicationContext, dir)) {
            Toast.makeText(this, "An export is already running", Toast.LENGTH_SHORT).show()
            return
        }
        export.isEnabled = false
        watchExport()
    }

    private fun watchExport() {
        if (ExportJob.isRunning()) {
            export.text = "Exporting, ${ExportJob.progress}%"
            ticker.postDelayed({ watchExport() }, 300)
            return
        }
        export.text = "Export test data"
        export.isEnabled = viewer != null
        val problem = ExportJob.problem
        val files = ExportJob.files
        AlertDialog.Builder(this)
            .setMessage(problem ?: ("Saved ${files.size} ${if (files.size == 1) "file" else "files"}, ${ScanStore.size(ExportJob.bytes)} in total, to " +
                "Download/Texture Extractor. They contain small copies of this scan's photos"))
            .setPositiveButton("OK", null)
            .apply {
                if (problem == null) setNeutralButton("Share") { _, _ ->
                    startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND_MULTIPLE).setType("application/zip")
                        .putParcelableArrayListExtra(Intent.EXTRA_STREAM, ArrayList(files))
                        .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), "Share test data"))
                }
            }
            .show()
    }

    private fun saveToGallery() {
        val r = shown ?: return
        val cropped = crop
        save.isEnabled = false
        save.text = "Saving"
        thread {
            val message = try {
                val name = "texture-${dir.name}" + if (r.tiled) "-seamless" else ""
                val picture = r.area(cropped)
                val whole = picture == r.full
                export("$name-color.jpg", "image/jpeg") { out ->
                    if (whole) r.colorFile.inputStream().use { it.copyTo(out) }
                    else part(r.colorFile, picture, Bitmap.CompressFormat.JPEG, 97, out)
                }
                val area = r.onMap(picture)
                for ((label, file) in listOf("normal" to r.normalFile, "roughness" to r.roughFile))
                    export("$name-$label.png", "image/png") { out ->
                        if (whole) file.inputStream().use { it.copyTo(out) }
                        else part(file, area, Bitmap.CompressFormat.PNG, 100, out)
                    }
                export("$name-height.png", "image/png") { out ->
                    val h = r.heights()
                    Png16.write(out, area.width(), area.height()) { y, row ->
                        h.position((area.top + y) * r.mapWidth + area.left)
                        h.get(row)
                    }
                }
                "Saved color, normal, height and roughness to Pictures/Texture Extractor"
            } catch (e: Exception) { "Could not save: ${e.message ?: e}"
            } catch (e: OutOfMemoryError) { "Not enough memory. Close other apps and try again" }
            runOnUiThread {
                Toast.makeText(this, message, Toast.LENGTH_LONG).show()
                save.text = "Save to gallery"
                save.isEnabled = viewer != null
            }
        }
    }

    private fun part(file: File, area: Rect, format: Bitmap.CompressFormat, quality: Int, out: OutputStream) {
        val d = BitmapRegionDecoder.newInstance(file.path)
        val b = try { d.decodeRegion(area, null) } finally { d.recycle() }
        try { check(b.compress(format, quality, out)) { "writing failed" } } finally { b.recycle() }
    }

    private fun export(name: String, type: String, write: (OutputStream) -> Unit) {
        val values = ContentValues().apply {
            put(MediaStore.Images.Media.DISPLAY_NAME, name)
            put(MediaStore.Images.Media.MIME_TYPE, type)
            put(MediaStore.Images.Media.RELATIVE_PATH, "Pictures/Texture Extractor")
        }
        val uri = contentResolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)!!
        try {
            contentResolver.openOutputStream(uri)!!.buffered(1 shl 16).use(write)
        } catch (e: Throwable) {
            contentResolver.delete(uri, null, null)
            throw e
        }
    }
}
