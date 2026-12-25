package com.gentlegiant2.textureextractor

import android.annotation.SuppressLint
import android.app.Activity
import android.content.ContentValues
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BitmapRegionDecoder
import android.graphics.Canvas
import android.graphics.ColorMatrixColorFilter
import android.graphics.Rect
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import android.text.TextUtils
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.io.OutputStream
import kotlin.concurrent.thread
import kotlin.math.max
import kotlin.math.roundToInt

/** Merges a scan if needed, then shows its color, normal, height and roughness maps. */
class ResultActivity : Activity() {
    companion object {
        const val DIR = "dir"
        const val TITLE = "title"
        private val MAPS = listOf("Color", "Normal", "Height", "Rough")
    }

    private lateinit var dir: File
    private lateinit var subtitle: TextView
    private lateinit var holder: FrameLayout
    private lateinit var message: TextView
    private lateinit var bar: ProgressBar
    private lateinit var retry: View
    private lateinit var compare: TextView
    private lateinit var notice: TextView
    private lateinit var maps: Segmented
    private lateinit var cropTool: Tool
    private lateinit var seamlessTool: Tool
    private lateinit var modelTool: Tool
    private lateinit var saveTool: Tool
    private val ticker = Handler(Looper.getMainLooper())
    private var viewer: CompareView? = null
    private var result: ScanResult? = null    // The scan's own maps
    private var shown: ScanResult? = null     // The ones on screen: the same, or the seamless tile
    private var shownArea: Rect? = null       // The part of the scan that was on screen
    private var shownSmooth = 0
    private var shownTurn: Turned? = null
    private var seamless = false
    private var waiting = false               // For a merge
    private var working = false               // On the tile or the normal map
    private var saving = false
    private var map = 0

    @SuppressLint("ClickableViewAccessibility")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        dir = File(intent.getStringExtra(DIR)!!)
        seamless = Seamless.on(this)
        map = savedInstanceState?.getInt("map") ?: 0

        subtitle = label("", 12f, Ui.DIM).apply { maxLines = 1; ellipsize = TextUtils.TruncateAt.END }
        val header = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(8), dp(8), dp(8))
            addView(iconButton(R.drawable.ic_back, "Back") { finish() }, LinearLayout.LayoutParams(dp(44), dp(44)))
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(dp(8), 0, dp(8), 0)
                addView(label(intent.getStringExtra(TITLE) ?: "", 16f, medium = true))
                addView(subtitle)
            }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            addView(iconButton(R.drawable.ic_more_vert, "More") { menu() }, LinearLayout.LayoutParams(dp(44), dp(44)))
        }

        message = label("", 14f, Ui.DIM).apply { gravity = Gravity.CENTER; setLineSpacing(0f, 1.3f) }
        bar = progressLine()
        retry = pill("Try again", Ui.RAISED, Ui.TEXT) { begin() }
        val middle = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setPadding(dp(40), 0, dp(40), 0)
            addView(message)
            addView(bar, LinearLayout.LayoutParams(MATCH_PARENT, dp(6)).apply { topMargin = dp(16) })
            addView(retry, LinearLayout.LayoutParams(WRAP_CONTENT, dp(48)).apply { topMargin = dp(16) })
        }
        compare = label("", 13f, medium = true).apply {
            background = pressable(rounded(Ui.GLASS, dp(22)), dp(22))
            setPadding(dp(16), dp(12), dp(16), dp(12))
            isClickable = true
            setOnTouchListener { v, e ->
                when (e.actionMasked) {
                    MotionEvent.ACTION_DOWN -> { viewer?.index = if (shown?.tiled == true) repeated() else 1; v.isPressed = true }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { viewer?.index = picture(); v.isPressed = false }
                }
                true
            }
        }
        notice = label("", 13f, medium = true).apply {
            background = rounded(Ui.GLASS, dp(18))
            setPadding(dp(16), dp(8), dp(16), dp(8))
            visibility = View.GONE
        }
        holder = FrameLayout(this)
        val stage = FrameLayout(this).apply {
            addView(holder, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            addView(middle, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.CENTER))
            addView(compare, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.BOTTOM or Gravity.END)
                .apply { setMargins(0, 0, dp(12), dp(12)) })
            addView(notice, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.CENTER_HORIZONTAL)
                .apply { topMargin = dp(12) })
        }

        maps = Segmented(this, MAPS, bright = true, fill = Ui.SURFACE, height = 40) {
            map = it
            showColors()
            if (shown?.tiled == true) viewer?.forget(repeated())
            viewer?.index = picture()
        }
        maps.selected = map
        cropTool = Tool(this, R.drawable.ic_crop, "Crop") {
            startActivity(Intent(this, CropActivity::class.java).putExtra(DIR, dir.path))
        }
        seamlessTool = Tool(this, R.drawable.ic_seamless, "Seamless") {
            seamless = !seamless
            Seamless.set(this, seamless)
            labels()
            show()
        }
        modelTool = Tool(this, R.drawable.ic_cube, "3D view") {
            startActivity(Intent(this, ModelActivity::class.java).putExtra(DIR, dir.path)
                .putExtra(ModelActivity.TILED, shown?.tiled == true))
        }
        saveTool = Tool(this, R.drawable.ic_save, "Save") { saveToGallery() }
        val footer = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(12), dp(16), dp(10))
            addView(maps)
            addView(LinearLayout(context).apply {
                for (t in listOf(cropTool, seamlessTool, modelTool, saveTool)) addView(t, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(8) })
        }

        labels()
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Ui.BG)
            addView(header)
            addView(stage, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
            addView(footer)
            clearOfBars()
        })
        if (ExportJob.isRunning()) watchExport()
        if (MergeJob.isRunning(dir)) watch() else if (MergeJob.isReady(dir)) show() else begin()
    }

    override fun onResume() {
        super.onResume()
        showColors()    // They may have been changed in the 3D view.
        // The crop screen may have picked another area or turned it, and the 3D view may have switched seamless or changed
        // the smoothing.
        val before = shownArea ?: return
        if (waiting || working) return
        val now = try { ScanResult(dir) } catch (e: Exception) { return }
        val wanted = Seamless.on(this)
        if (now.area() != before || now.turn != shownTurn || now.smooth != shownSmooth || wanted != seamless) {
            seamless = wanted
            show()
        }
    }

    override fun onSaveInstanceState(out: Bundle) {
        super.onSaveInstanceState(out)
        out.putInt("map", map)
    }

    override fun onDestroy() { ticker.removeCallbacksAndMessages(null); super.onDestroy() }

    // Picture numbers in the viewer: the color files (merged, and unmerged unless it is a tile), then normal, height,
    // roughness, and for a tile the current map repeated.
    private fun files() = if (shown?.tiled == true) 1 else 2
    private fun picture() = if (map == 0) 0 else files() + map - 1
    private fun repeated() = files() + 3

    private fun labels() {
        seamlessTool.tint(if (seamless) Ui.ACCENT else Ui.TEXT)
        seamlessTool.isSelected = seamless
        compare.text = if (seamless) "Hold to see it repeated" else "Hold to see unmerged"
    }

    /** The settings picked in the 3D view, for the color picture. The other maps are shown as they are. */
    private fun showColors() {
        val look = ColorLook.of(dir)
        viewer?.colors = if (map != 0 || look.neutral) null else {
            val m = look.matrix()
            ColorMatrixColorFilter(floatArrayOf(
                m[0], m[1], m[2], 0f, m[3] * 255,
                m[4], m[5], m[6], 0f, m[7] * 255,
                m[8], m[9], m[10], 0f, m[11] * 255,
                0f, 0f, 0f, 1f, 0f))
        }
    }

    /** Which controls can be used now. */
    private fun ready(on: Boolean) {
        for (v in listOf(maps, cropTool, seamlessTool, modelTool)) {
            v.usable(on)
            if (v is Segmented) for (i in 0 until v.childCount) v.getChildAt(i).isEnabled = on
        }
        saveTool.usable(on && !saving)
        compare.visibility = if (on) View.VISIBLE else View.GONE
    }

    /** Text in the middle of the picture area, or nothing. */
    private fun say(text: String?, progress: Int? = null, again: Boolean = false) {
        message.text = text ?: ""
        message.visibility = if (text != null) View.VISIBLE else View.GONE
        bar.visibility = if (progress != null) View.VISIBLE else View.GONE
        bar.progress = progress ?: 0
        retry.visibility = if (again) View.VISIBLE else View.GONE
    }

    private fun menu() {
        val sheet = Sheet(this)
        val r = result
        if (r != null && viewer != null) {
            sheet.item(R.drawable.ic_info, "Details") { details(r) }
            if (!r.ai) sheet.item(R.drawable.ic_strength, "Normal strength", "${r.normalStrength}×") { strengthMenu(r) }
            if (!saving && !working) sheet.item(R.drawable.ic_cube, "Export material") { materialMenu() }
        }
        if (!waiting && !working) {
            sheet.item(R.drawable.ic_method, "New method", if (MergeJob.newMethod(dir)) "On" else "Off") { switchMethod() }
            sheet.item(R.drawable.ic_ai, "AI normals", if (AiNormals.on(dir)) "On" else "Off") { switchAi() }    // AI normals
            sheet.item(R.drawable.ic_grain, "Grain detail", if (Grain.on(dir)) "On" else "Off") { switchGrain() }
            if (r != null) sheet.item(R.drawable.ic_refresh, "Merge again") { MergeJob.forgetAside(dir); begin() }
            if (MergeJob.isReady(dir) && !ExportJob.isRunning()) sheet.item(R.drawable.ic_export, "Export test data") { startExport() }
        }
        sheet.item(R.drawable.ic_trash, "Delete scan", color = Ui.DANGER) { confirmDelete() }.show()
    }

    private fun details(r: ScanResult) {
        val t = shown ?: r
        val lines = mutableListOf(
            "Merged picture: ${r.mergedWidth} × ${r.mergedHeight} px (%.0f MP)".format(r.mergedWidth.toLong() * r.mergedHeight / 1e6),
            "Texture: ${t.area().width()} × ${t.area().height()} px" + if (t.tiled) ", seamless" else "",
            "Used ${r.positionsUsed} of ${r.positions} shots, merged in ${r.seconds} s",
            if (r.guessed) "Relief is only guessed. Scan at least 3 positions to measure it"
            else "Relief: about %.2f mm from lowest to highest".format(r.heightRangeMm),
        )
        if (!r.flash) lines += "Scanned without flash: shine isn't measured, and the shape comes only from the angles of your shots"
        else if (!r.guessed) lines += if (r.roughnessMeasured < 0.005) "Shine: ${shine(r)}, one value for the whole surface"
            else "Shine: %s, worked out from places that look alike. The flash's reflection passed over %.0f%% of the area".format(shine(r), r.roughnessMeasured * 100)
        if (r.flash && r.roomLight > 0.55) lines += "Room light was %.0f%% of the light, so ".format(r.roomLight * 100) +
            (when {
                r.fromAngles >= 0.99 -> "shine is one value and the shape is measured from the angles of your shots. "
                r.fromAngles > 0 -> "shine is evened out and the shape is partly measured from the angles of your shots. "
                else -> "shine and fine relief are evened out. "
            }) +
            "Dim it or scan lower for shine and finer detail"
        if (t.grain) lines += "Grain detail: the fine variation in the roughness map is a guess from the color, not measured"
        if (r.sweepUsed > 0) lines += "Shine sweep: ${r.sweepUsed} frames used"
        lines += "Measured with the ${if (r.newMethod) "new" else "old"} method"
        // AI normals
        if (t.ai) lines += (if (r.fromAngles > 0) "In the normal and height maps shown, the shape is measured and the fine detail is an AI guess from the color picture"
            else "The normal and height maps shown are an AI guess from the color picture, not measured") + " (DeepBump by Hugo Tini)"
        Sheet(this).title("Details").text(lines.joinToString("\n")).show()
    }

    private fun shine(r: ScanResult) = if (r.roughness < 0.35) "glossy" else if (r.roughness < 0.6) "satin" else "matte"

    private fun strengthMenu(r: ScanResult) {
        val steps = listOf(1, 2, 4, 8)
        var close = {}
        val choice = Segmented(this, steps.map { "$it×" }, height = 44) {
            close()
            if (steps[it] != r.normalStrength) changeStrength(r, steps[it])
        }
        choice.selected = steps.indexOf(r.normalStrength)
        val sheet = Sheet(this).title("Normal strength")
            .text("How much steeper the normal map is than the real surface. Saving and 3D use the same map.")
            .view(choice)
        close = { sheet.dismiss() }
        sheet.show()
    }

    private fun changeStrength(r: ScanResult, next: Int) {
        working = true
        ready(false)
        notice.text = "Updating the normal map"
        notice.visibility = View.VISIBLE
        thread {
            val problem = try { r.makeNormals(next); null
            } catch (e: Exception) { "Could not change it: ${e.message ?: e}"
            } catch (e: OutOfMemoryError) { "Not enough memory. Close other apps and try again" }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                working = false
                notice.visibility = View.GONE
                if (problem != null) Toast.makeText(this, problem, Toast.LENGTH_LONG).show()
                // The tile, a rotated crop and smooth maps are all made from the normal map, so they follow the new one.
                if (seamless || r.smooth > 0 || r.turn != null) show()
                else {
                    viewer?.forget(files())
                    ready(true)
                }
            }
        }
    }

    private fun toast(text: String) = Toast.makeText(this, text, Toast.LENGTH_LONG).show()

    /** New method: on measures the relief from the flash's own light and keeps flat things flat, off is the way before. */
    private fun switchMethod() {
        if (MergeJob.isBusy()) return toast("Another scan is being merged. Try again when it's done")
        MergeJob.setNewMethod(dir, !MergeJob.newMethod(dir))
        if (MergeJob.isReady(dir)) show() else begin()    // Instant if both ways have been made before.
    }

    /** Grain detail: the roughness map with variation from the color added, see Grain. */
    private fun switchGrain() {
        Grain.set(dir, !Grain.on(dir))
        if (MergeJob.isReady(dir)) show()
    }

    private fun makeGrain() {
        working = true
        ready(false)
        say("Adding grain detail\nThis takes a few seconds")
        thread {
            val problem = try { Grain.make(dir); null
            } catch (e: Exception) { "Grain detail turned off. ${e.message ?: e}"
            } catch (e: OutOfMemoryError) { "Grain detail turned off. Not enough memory" }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                working = false
                if (problem != null) {
                    Grain.set(dir, false)
                    toast(problem)
                }
                show()
            }
        }
    }

    // AI normals, up to the next comment.
    private fun switchAi() {
        val on = !AiNormals.on(dir)
        AiNormals.set(dir, on)
        if (!on) AiNormals.cancel(dir)
        if (MergeJob.isReady(dir)) show()
    }

    private fun makeAi() {
        if (!AiNormals.isRunning(dir) && !AiNormals.start(this, dir)) return toast("AI normals are being made for another scan")
        ticker.removeCallbacks(aiTick)
        aiTick.run()
    }

    private val aiTick: Runnable = object : Runnable {
        override fun run() {
            if (AiNormals.isRunning(dir)) {
                notice.text = (if (AiNormals.downloading) "Downloading the AI model" else "Making AI normals") + ", ${AiNormals.progress}%"
                notice.visibility = View.VISIBLE
                ticker.postDelayed(this, 300)
                return
            }
            notice.visibility = View.GONE
            val problem = AiNormals.takeProblem(dir)
            if (problem != null) {
                AiNormals.set(dir, false)
                toast("AI normals turned off. $problem")
            } else if (!waiting && !working && AiNormals.on(dir) && MergeJob.isReady(dir) &&
                (AiNormals.details(dir) != null || AiNormals.stopped)) show()
        }
    }

    // The merge.
    private fun begin() {
        AiNormals.cancel(dir)    // AI normals: the picture they are made from is about to change.
        if (!MergeJob.start(dir)) {
            if (viewer != null) Toast.makeText(this, "Another scan is being merged. Try again when it's done", Toast.LENGTH_LONG).show()
            else {
                subtitle.text = "Not merged"
                ready(false)
                say("Another scan is being merged. Try again when it's done", again = true)
            }
            return
        }
        watch()
    }

    private fun watch() {
        holder.removeAllViews()
        viewer = null
        shownArea = null
        waiting = true
        ready(false)
        subtitle.text = "Merging"
        tick()
    }

    private fun tick() {
        if (!waiting) return
        if (MergeJob.isRunning(dir)) {
            val done = MergeJob.progress()
            say("Merging, $done%\nKeep the app open. This can take a minute or more", done)
            ticker.postDelayed({ tick() }, 300)
            return
        }
        waiting = false
        val error = MergeJob.error(dir)
        if (error != null) {
            subtitle.text = "Not merged"
            say(error, again = true)
        } else show()
    }

    private fun show() {
        val r = try { ScanResult(dir) } catch (e: Exception) {
            subtitle.text = "Not merged"
            ready(false)
            say("Could not open this result. Merge it again", again = true)
            return
        }
        result = r
        labels()
        if (Grain.on(dir) && !Grain.ready(dir)) {
            holder.removeAllViews()
            viewer = null
            shown = null
            shownArea = null
            makeGrain()
            return
        }
        if (seamless && (r.pending || !Seamless.isReady(r))) {
            makeTile(r)
            return
        }
        if (!seamless && r.pending) {
            prepare(r)
            return
        }
        val t = if (seamless) try { ScanResult(dir, tiled = true) } catch (e: Exception) { r } else r
        shown = t
        shownArea = r.area()
        shownSmooth = r.smooth
        shownTurn = r.turn
        val area = t.area()
        subtitle.text = "${area.width()} × ${area.height()} · " +
            (if (t.ai) "AI normals · " else if (r.guessed) "relief guessed" else "relief %.1f mm · ".format(r.heightRangeMm)) +
            (if (!r.flash) "no flash" else if (r.guessed && !t.ai) "" else shine(r)) +
            (if (!r.newMethod && !t.ai) " · old method" else "") +
            (if (t.smooth > 0) " · smoothed" else "") +
            (if (t.tiled) " · seamless" else "")
        say(null)
        holder.removeAllViews()
        val colors = if (t.tiled) listOf(t.colorFile) else listOf(t.colorFile, t.singleFile)
        val others = listOf<() -> Bitmap>(
            { BitmapFactory.decodeFile(t.normalFile.path) },
            { t.heightPicture(t.onMap(t.area())) },
            { BitmapFactory.decodeFile(t.roughFile.path) },
        )
        val loaders = if (t.tiled) others + listOf({ fourTimes(t) }) else others
        viewer = CompareView(this, colors, loaders).also {
            it.bounds = area
            it.index = picture()
            viewer = it
            showColors()
            holder.addView(it, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        }
        ready(true)
        if (AiNormals.on(dir) && !r.ai) makeAi()    // AI normals
    }

    /** Cutting the tile takes a few seconds, so it happens in the background. */
    private fun makeTile(r: ScanResult) {
        holder.removeAllViews()
        viewer = null
        shown = null
        shownArea = null
        working = true
        ready(false)
        say("Making the seamless tile\nThis takes a few seconds")
        thread {
            val problem = try {
                // The rotation and smoothing first: the tile is cut from their results, and checked against them.
                val own = r.prepared()
                Seamless.make(own)
                if (Seamless.isReady(own)) null else "Could not make a seamless tile"
            } catch (e: Exception) { "Could not make a seamless tile: ${e.message ?: e}"
            } catch (e: OutOfMemoryError) { "Not enough memory. Close other apps and try again" }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                working = false
                if (problem != null) {
                    Toast.makeText(this, problem, Toast.LENGTH_LONG).show()
                    seamless = false
                    Seamless.set(this, false)
                }
                show()
            }
        }
    }

    /** Cuts a rotated crop and smooths the maps, as far as either is wanted. */
    private fun prepare(r: ScanResult) {
        holder.removeAllViews()
        viewer = null
        shown = null
        shownArea = null
        working = true
        ready(false)
        say((if (r.unturned) "Rotating the crop" else "Smoothing the maps") + "\nThis takes a few seconds")
        thread {
            val problem = try { r.prepared(); null
            } catch (e: Exception) { e.message ?: e.toString()
            } catch (e: OutOfMemoryError) { "Not enough memory" }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                working = false
                if (problem != null) {
                    // Whatever could not be done is switched off, so that the scan still shows.
                    val now = ScanResult(dir)
                    if (now.unturned) {
                        now.dropTurn()
                        toast("Rotation removed. $problem")
                    } else {
                        Smooth.set(dir, 0)
                        toast("Smoothing turned off. $problem")
                    }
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

    private fun confirmDelete() {
        if (MergeJob.isRunning(dir)) {
            Toast.makeText(this, "This scan is being merged right now", Toast.LENGTH_SHORT).show()
            return
        }
        AiNormals.cancel(dir)    // AI normals
        Sheet(this).title("Delete this scan?")
            .text("The scan and its photos will be removed. This can't be undone. Pictures already saved to the gallery stay.")
            .confirm("Delete", Ui.DANGER) {
                dir.deleteRecursively()
                finish()
            }
            .show()
    }

    /** Saves a small copy of the scan for tuning the app away from the phone. */
    private fun startExport() {
        if (!ExportJob.start(applicationContext, dir)) {
            Toast.makeText(this, "An export is already running", Toast.LENGTH_SHORT).show()
            return
        }
        watchExport()
    }

    private fun watchExport() {
        if (ExportJob.isRunning()) {
            notice.text = "Exporting, ${ExportJob.progress}%"
            notice.visibility = View.VISIBLE
            ticker.postDelayed({ watchExport() }, 300)
            return
        }
        notice.visibility = View.GONE
        val problem = ExportJob.problem
        val files = ExportJob.files
        val sheet = Sheet(this).title(if (problem == null) "Test data saved" else "Export failed")
            .text(problem ?: ("Saved ${files.size} ${if (files.size == 1) "file" else "files"}, ${ScanStore.size(ExportJob.bytes)} in total, to " +
                "Download/Texture Extractor. They contain small copies of this scan's photos"))
        if (problem == null) sheet.view(pill("Share", Ui.ACCENT, Ui.ON_ACCENT) {
            sheet.dismiss()
            startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND_MULTIPLE).setType("application/zip")
                .putParcelableArrayListExtra(Intent.EXTRA_STREAM, ArrayList(files))
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), "Share test data"))
        })
        sheet.show()
    }

    private fun saveToGallery() {
        val r = shown ?: return
        saving = true
        saveTool.usable(false)
        saveTool.name("Saving")
        thread {
            val message = try {
                val name = "texture-${dir.name}" + (if (r.ai) "-ai" else "") + (if (r.tiled) "-seamless" else "")
                val picture = r.area()
                val whole = picture == r.full
                val look = ColorLook.of(dir)
                export("$name-color.jpg", "image/jpeg") { out ->
                    if (!look.neutral) adjusted(r.colorFile, picture.takeUnless { whole }, look, r.tiled, out)
                    else if (whole) r.colorFile.inputStream().use { it.copyTo(out) }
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
                saving = false
                saveTool.name("Save")
                saveTool.usable(viewer != null)
            }
        }
    }

    /** Choose a size, then the program the material is for. */
    private fun materialMenu() {
        val r = shown ?: return
        val settings = getSharedPreferences("settings", MODE_PRIVATE)
        val sizes = MaterialExport.SIZES
        val choice = Segmented(this, sizes.map { it.first }, height = 44) { settings.edit().putInt("export_size", sizes[it].second).apply() }
        choice.selected = sizes.indexOfFirst { it.second == settings.getInt("export_size", 0) }.coerceAtLeast(0)
        val area = r.area()
        val mm = r.onMap(area).let { it.width() * r.mmPerMapPixel to it.height() * r.mmPerMapPixel }
        val sheet = Sheet(this).title("Export material", "%d × %d px, %.1f × %.1f cm".format(area.width(), area.height(), mm.first / 10, mm.second / 10))
            .view(choice)
        for (target in MaterialExport.Target.entries)
            sheet.item(R.drawable.ic_cube, target.title, target.kind) { exportMaterial(r, target, sizes[choice.selected].second) }
        sheet.show()
    }

    private fun exportMaterial(r: ScanResult, target: MaterialExport.Target, limit: Int) {
        saving = true
        saveTool.usable(false)
        saveTool.name("Exporting")
        Toast.makeText(this, "Exporting for ${target.title}", Toast.LENGTH_SHORT).show()
        thread {
            var saved: MaterialExport.Saved? = null
            val problem = try { saved = MaterialExport.write(applicationContext, r, target, limit); null }
            catch (e: Exception) { "Could not export: ${e.message ?: e}" }
            catch (e: OutOfMemoryError) { "Not enough memory. Pick a smaller size or close other apps" }
            runOnUiThread {
                saving = false
                saveTool.name("Save")
                saveTool.usable(viewer != null)
                if (isDestroyed || isFinishing) {
                    Toast.makeText(applicationContext, problem ?: "Saved to Download/Texture Extractor", Toast.LENGTH_LONG).show()
                    return@runOnUiThread
                }
                val done = saved
                if (done == null) {
                    Sheet(this).title("Export failed").text(problem ?: "").show()
                    return@runOnUiThread
                }
                val sheet = Sheet(this).title("Saved for ${target.title}").text("${done.name} is in Download/Texture Extractor. ${target.hint}")
                sheet.view(pill("Share", Ui.ACCENT, Ui.ON_ACCENT) {
                    sheet.dismiss()
                    startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND).setType(done.type)
                        .putExtra(Intent.EXTRA_STREAM, done.uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), "Share material"))
                })
                sheet.show()
            }
        }
    }

    private fun part(file: File, area: Rect, format: Bitmap.CompressFormat, quality: Int, out: OutputStream) {
        val d = BitmapRegionDecoder.newInstance(file.path)
        val b = try { d.decodeRegion(area, null) } finally { d.recycle() }
        try { check(b.compress(format, quality, out)) { "writing failed" } } finally { b.recycle() }
    }

    /** The color picture, or a part of it, with the settings picked in the 3D view. */
    private fun adjusted(file: File, area: Rect?, look: ColorLook, tiled: Boolean, out: OutputStream) {
        var b = if (area == null) BitmapFactory.decodeFile(file.path, BitmapFactory.Options().apply { inMutable = true })
        else BitmapRegionDecoder.newInstance(file.path).let { d -> try { d.decodeRegion(area, null) } finally { d.recycle() } }
        try {
            if (!b.isMutable || b.config != Bitmap.Config.ARGB_8888) {
                val copy = b.copy(Bitmap.Config.ARGB_8888, true)
                b.recycle()
                b = copy
            }
            // About one pixel of the picture the 3D view shows, which is at most 4096 wide.
            val radius = max(1, (max(b.width, b.height) / 4096f).roundToInt())
            check(NativeShrink.adjust(b, look.matrix(), look.sharpen, radius, tiled)) { "changing the colors failed" }
            check(b.compress(Bitmap.CompressFormat.JPEG, 97, out)) { "writing failed" }
        } finally {
            b.recycle()
        }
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
