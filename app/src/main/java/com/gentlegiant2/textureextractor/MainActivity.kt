package com.gentlegiant2.textureextractor

import android.app.Activity
import android.content.Intent
import android.content.res.ColorStateList
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BitmapRegionDecoder
import android.graphics.Rect
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.util.concurrent.Executors
import kotlin.concurrent.thread
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

/** The library: every saved scan as a card, and the button for a new one. */
class MainActivity : Activity() {
    private companion object {
        const val MODE = "mode"
        const val HEIGHT = "height_cm"
    }

    private lateinit var grid: LinearLayout
    private lateinit var count: TextView
    private val pictures = Executors.newSingleThreadExecutor()
    @Volatile private var generation = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val prefs = getSharedPreferences("settings", MODE_PRIVATE)
        var mode = ScanMode.entries.getOrElse(prefs.getInt(MODE, 0)) { ScanMode.NORMAL }
        var high = prefs.getInt(HEIGHT, ScanMode.NORMAL.distance.toInt()).coerceIn(ScanSetup.LOWEST, ScanSetup.HIGHEST)
        lateinit var heightButton: Button
        heightButton = pill("Height $high cm", Ui.SURFACE, Ui.TEXT, 56, 16, 15f) {
            chooseHeight(high) {
                high = it
                prefs.edit().putInt(HEIGHT, it).apply()
                heightButton.text = "Height $it cm"
            }
        }
        heightButton.visibility = if (mode == ScanMode.NORMAL) View.VISIBLE else View.GONE

        val header = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(20), dp(20), dp(16), dp(14))
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                addView(label("Textures", 30f, medium = true))
                count = label("", 13f, Ui.DIM)
                addView(count)
            }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            addView(iconButton(R.drawable.ic_more, "More", Ui.SURFACE) { menu() }, LinearLayout.LayoutParams(dp(44), dp(44)))
        }
        grid = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(14), 0, dp(14), dp(8))
        }
        val modes = Segmented(this, ScanMode.entries.map { it.title }, fill = Ui.SURFACE, height = 44) {
            mode = ScanMode.entries[it]
            prefs.edit().putInt(MODE, it).apply()
            heightButton.visibility = if (mode == ScanMode.NORMAL) View.VISIBLE else View.GONE
        }
        modes.selected = mode.ordinal
        val start = LinearLayout(this).apply {
            gravity = Gravity.CENTER
            background = pressable(rounded(Ui.ACCENT, dp(16)), dp(16))
            isClickable = true
            isFocusable = true
            contentDescription = "New scan"
            addView(ImageView(context).apply { setImageResource(R.drawable.ic_plus); imageTintList = ColorStateList.valueOf(Ui.ON_ACCENT) },
                LinearLayout.LayoutParams(dp(22), dp(22)))
            addView(label("New scan", 17f, Ui.ON_ACCENT, medium = true).apply { setPadding(dp(8), 0, 0, 0) })
            setOnClickListener {
                startActivity(Intent(context, ScanActivity::class.java).putExtra(ScanActivity.MODE, mode.name)
                    .putExtra(ScanActivity.HEIGHT, high.toDouble()))
            }
        }

        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Ui.BG)
            addView(header)
            addView(ScrollView(context).apply { addView(grid) }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
            addView(View(context).apply { setBackgroundColor(Ui.TRACK) }, LinearLayout.LayoutParams(MATCH_PARENT, dp(1)))
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(dp(20), dp(12), dp(20), dp(16))
                addView(modes)
                addView(LinearLayout(context).apply {
                    addView(heightButton, LinearLayout.LayoutParams(WRAP_CONTENT, dp(56)).apply { rightMargin = dp(10) })
                    addView(start, LinearLayout.LayoutParams(0, dp(56), 1f))
                }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(12) })
            })
            clearOfBars()
        })
    }

    override fun onResume() { super.onResume(); refresh() }

    override fun onDestroy() { generation++; pictures.shutdown(); super.onDestroy() }

    /** How high above the surface the phone is held for a normal scan. */
    private fun chooseHeight(now: Int, chosen: (Int) -> Unit) {
        val covers = label("", 13f, Ui.DIM)
        fun describe(cm: Int) {
            val setup = ScanSetup(ScanMode.NORMAL, cm.toDouble())
            covers.text = "One photo covers about ${(2 * setup.halfWidth).roundToInt()} × ${(2 * setup.halfHeight).roundToInt()} cm"
        }
        describe(now)
        val slider = Slider(this, "Height above the surface", ScanSetup.HIGHEST - ScanSetup.LOWEST, now - ScanSetup.LOWEST,
            { "${it + ScanSetup.LOWEST} cm" }) {
            describe(it + ScanSetup.LOWEST)
            chosen(it + ScanSetup.LOWEST)
        }
        val sheet = Sheet(this).title("Scan height").text("Higher covers more in each photo. Lower shows finer detail.")
        sheet.view(slider).view(covers).view(pill("Done", Ui.ACCENT, Ui.ON_ACCENT) { sheet.dismiss() }).show()
    }

    private fun menu() {
        val version = packageManager.getPackageInfo(packageName, 0).versionName
        Sheet(this).title("Texture Extractor", "Version $version")
            .item(R.drawable.ic_camera, "Camera check") { startActivity(Intent(this, CheckActivity::class.java)) }
            .show()
    }

    private fun refresh() {
        val id = ++generation
        thread {
            val scans = ScanStore.list(this)
            val merged = scans.associate { it.dir to it.merged }
            runOnUiThread { if (id == generation && !isDestroyed) show(id, scans, merged) }
        }
    }

    private fun show(id: Int, scans: List<ScanStore.Scan>, merged: Map<File, Boolean>) {
        count.text = if (scans.isEmpty()) "No scans yet"
        else "${scans.size} ${if (scans.size == 1) "scan" else "scans"} · ${ScanStore.size(scans.sumOf { it.bytes })}"
        grid.removeAllViews()
        if (scans.isEmpty()) {
            grid.addView(label("Point the camera at a floor, a wall or a fabric and tap New scan.", 15f, Ui.DIM).apply {
                gravity = Gravity.CENTER
                setPadding(dp(32), dp(96), dp(32), 0)
            })
            return
        }
        for (pair in scans.chunked(2)) {
            val row = LinearLayout(this)
            for (scan in pair) row.addView(card(id, scan, merged[scan.dir] == true), LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            if (pair.size == 1) row.addView(View(this), LinearLayout.LayoutParams(0, 0, 1f))
            grid.addView(row, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        }
    }

    private fun card(id: Int, scan: ScanStore.Scan, merged: Boolean) = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(6), dp(6), dp(6), dp(12))
        background = pressable(null, dp(18))
        isClickable = true
        isFocusable = true
        setOnClickListener { if (scan.positions > 0) open(scan) else actions(scan) }
        setOnLongClickListener { actions(scan); true }

        val picture = ImageView(context).apply { scaleType = ImageView.ScaleType.CENTER_CROP }
        val square = object : FrameLayout(context) {
            override fun onMeasure(w: Int, h: Int) = super.onMeasure(w, w)
        }.apply {
            background = rounded(Ui.SURFACE, dp(14))
            roundCorners(dp(14))
            addView(picture, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            val chip = when {
                scan.positions == 0 -> "Empty"
                !merged -> "Not merged"
                Seamless.exists(scan.dir) -> "Seamless"
                else -> null
            }
            if (chip != null) addView(label(chip, 11f, if (chip == "Seamless") Ui.ACCENT else Ui.TEXT, medium = true).apply {
                background = rounded(Ui.GLASS, dp(8))
                setPadding(dp(8), dp(3), dp(8), dp(3))
            }, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.START).apply { setMargins(dp(8), dp(8), 0, 0) })
        }
        addView(square, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        addView(label(scan.title, 14f, medium = true).apply { setPadding(dp(2), dp(8), 0, 0) })
        val shots = "${scan.positions} ${if (scan.positions == 1) "shot" else "shots"}"
        addView(label("$shots · ${ScanStore.size(scan.bytes)}" + if (scan.closeUp) " · macro" else "", 12f, Ui.DIM)
            .apply { setPadding(dp(2), 0, 0, 0) })
        if (!pictures.isShutdown) pictures.execute {
            if (id != generation) return@execute
            val b = picture(scan.dir, merged) ?: return@execute
            runOnUiThread { picture.setImageBitmap(b) }
        }
    }

    /** A small square picture of the chosen area, kept next to the scan so it is only made once. */
    private fun picture(dir: File, merged: Boolean): Bitmap? = try {
        val first = File(dir, "thumb.jpg")
        if (!merged) BitmapFactory.decodeFile(first.path) else {
            val card = File(dir, ScanResult.CARD_FILE)
            val newest = max(File(dir, MergeJob.MERGED).lastModified(), File(dir, ScanResult.CROP_FILE).lastModified())
            val kept = if (card.lastModified() >= newest) BitmapFactory.decodeFile(card.path) else null
            kept ?: run {
                val r = ScanResult(dir)
                val area = r.area()
                val side = min(area.width(), area.height())
                val left = area.centerX() - side / 2
                val top = area.centerY() - side / 2
                var sample = 1
                while (side / (sample * 2) >= 480) sample *= 2
                val d = BitmapRegionDecoder.newInstance(r.colorFile.path)
                val b = try {
                    d.decodeRegion(Rect(left, top, left + side, top + side), BitmapFactory.Options().apply { inSampleSize = sample })
                } finally {
                    d.recycle()
                }
                card.outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 90, it) }
                // Stamped with what it was made from, so a later change is noticed.
                card.setLastModified(max(newest, System.currentTimeMillis()))
                b
            }
        }
    } catch (e: Exception) { null } catch (e: OutOfMemoryError) { null }

    private fun open(scan: ScanStore.Scan) = startActivity(Intent(this, ResultActivity::class.java)
        .putExtra(ResultActivity.DIR, scan.dir.path).putExtra(ResultActivity.TITLE, scan.title))

    private fun actions(scan: ScanStore.Scan) {
        val sheet = Sheet(this).title(scan.title, "${scan.positions} shots, ${ScanStore.size(scan.bytes)}")
        if (scan.positions > 0) sheet.item(R.drawable.ic_info, "Open") { open(scan) }
        sheet.item(R.drawable.ic_trash, "Delete", color = Ui.DANGER) { confirmDelete(scan) }.show()
    }

    private fun confirmDelete(scan: ScanStore.Scan) {
        if (MergeJob.isRunning(scan.dir)) {
            Toast.makeText(this, "This scan is being merged right now", Toast.LENGTH_SHORT).show()
            return
        }
        Sheet(this).title("Delete this scan?")
            .text("The scan from ${scan.title} and its photos will be removed. This frees ${ScanStore.size(scan.bytes)} and can't be undone.")
            .confirm("Delete", Ui.DANGER) { thread { scan.dir.deleteRecursively(); runOnUiThread { if (!isDestroyed) refresh() } } }
            .show()
    }
}
