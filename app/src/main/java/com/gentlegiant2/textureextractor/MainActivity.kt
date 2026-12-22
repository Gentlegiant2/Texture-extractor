package com.gentlegiant2.textureextractor

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.graphics.BitmapFactory
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.Button
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import java.io.File
import kotlin.concurrent.thread

class MainActivity : Activity() {
    private lateinit var list: LinearLayout
    private var pad = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        pad = (16 * resources.displayMetrics.density).toInt()
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val version = packageManager.getPackageInfo(packageName, 0).versionName
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad, pad, pad)
            addView(label("Texture Extractor $version", 22f))
            addView(label("New scan", 16f).apply { setPadding(0, pad, 0, 0) })
            addView(LinearLayout(context).apply {
                for (mode in ScanMode.entries) addView(Button(context).apply {
                    text = "${mode.title}\n${mode.distance.toInt()} cm away"
                    setOnClickListener { startActivity(Intent(context, ScanActivity::class.java).putExtra(ScanActivity.MODE, mode.name)) }
                }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            })
            addView(ScrollView(context).apply { addView(list) }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
            addView(Button(context).apply {
                text = "Camera check"
                setOnClickListener { startActivity(Intent(context, CheckActivity::class.java)) }
            })
        }
        setContentView(LinearLayout(this).apply {
            fitsSystemWindows = true
            addView(content, LinearLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        })
    }

    override fun onResume() { super.onResume(); refresh() }

    private fun label(value: String, size: Float) = TextView(this).apply { text = value; textSize = size }

    private fun refresh() = thread {
        val scans = ScanStore.list(this).map { it to BitmapFactory.decodeFile(File(it.dir, "thumb.jpg").path) }
        runOnUiThread {
            list.removeAllViews()
            val total = scans.sumOf { it.first.bytes }
            list.addView(label(
                if (scans.isEmpty()) "No scans yet" else "Saved scans, ${ScanStore.size(total)} in total", 16f
            ).apply { setPadding(0, pad, 0, pad) })
            for ((scan, thumb) in scans) list.addView(LinearLayout(this).apply {
                gravity = Gravity.CENTER_VERTICAL
                setPadding(0, pad / 2, 0, pad / 2)
                addView(ImageView(context).apply { setImageBitmap(thumb) }, LinearLayout.LayoutParams(pad * 4, pad * 5))
                addView(label("${scan.title}\n${scan.positions} shots, ${ScanStore.size(scan.bytes)}", 16f)
                    .apply { setPadding(pad, 0, 0, 0) }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
                if (scan.positions > 0) addView(Button(context).apply {
                    text = if (scan.merged) "Open" else "Merge"
                    setOnClickListener {
                        startActivity(Intent(context, ResultActivity::class.java)
                            .putExtra(ResultActivity.DIR, scan.dir.path).putExtra(ResultActivity.TITLE, scan.title))
                    }
                })
                addView(Button(context).apply { text = "Delete"; setOnClickListener { confirmDelete(scan, this) } })
            })
        }
    }

    private fun confirmDelete(scan: ScanStore.Scan, button: View) {
        if (MergeJob.isRunning(scan.dir)) {
            Toast.makeText(this, "This scan is being merged right now", Toast.LENGTH_SHORT).show()
            return
        }
        AlertDialog.Builder(this)
            .setMessage("Delete the scan from ${scan.title}? This frees ${ScanStore.size(scan.bytes)} and can't be undone.")
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Delete") { _, _ ->
                button.isEnabled = false
                thread { scan.dir.deleteRecursively(); refresh() }
            }
            .show()
    }
}
