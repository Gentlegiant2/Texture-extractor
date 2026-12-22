package com.gentlegiant2.textureextractor

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Typeface
import android.os.Bundle
import android.view.WindowManager
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import kotlin.concurrent.thread

class CheckActivity : Activity() {
    private lateinit var output: TextView
    private lateinit var runButton: Button
    private lateinit var shareButton: Button

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val pad = (16 * resources.displayMetrics.density).toInt()

        runButton = Button(this).apply {
            text = "Run camera check"
            setOnClickListener { start() }
        }
        shareButton = Button(this).apply {
            text = "Share report"
            isEnabled = false
            setOnClickListener { share() }
        }
        output = TextView(this).apply {
            typeface = Typeface.MONOSPACE
            textSize = 12f
            setTextIsSelectable(true)
            text = "Texture Extractor ${version()}\n\n" +
                "Hold the phone about 15 cm above a textured surface, in normal room light, " +
                "then tap Run camera check. The flash will turn on. Keep still until it says Done.\n\n" +
                "No photos are saved."
        }
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad, pad, pad)
            addView(runButton)
            addView(shareButton)
            addView(ScrollView(context).apply { addView(output) },
                LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
        }
        setContentView(LinearLayout(this).apply {
            fitsSystemWindows = true
            addView(content, LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.MATCH_PARENT))
        })
    }

    private fun version() = packageManager.getPackageInfo(packageName, 0).versionName

    private fun start() {
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.CAMERA), 1)
            return
        }
        runButton.isEnabled = false
        shareButton.isEnabled = false
        output.text = "Texture Extractor ${version()}\n"
        thread {
            val log: (String) -> Unit = { line -> runOnUiThread { output.append(line + "\n") } }
            try {
                CameraCheck(applicationContext, log).run()
                log("\nDone. Tap Share report.")
            } catch (e: Exception) {
                log("\nStopped: $e")
            }
            runOnUiThread {
                runButton.isEnabled = true
                shareButton.isEnabled = true
            }
        }
    }

    override fun onRequestPermissionsResult(code: Int, permissions: Array<out String>, results: IntArray) {
        super.onRequestPermissionsResult(code, permissions, results)
        if (results.firstOrNull() == PackageManager.PERMISSION_GRANTED) start()
        else output.text = "Camera access is needed for the check. If Android no longer asks, " +
            "allow it in Settings > Apps > Texture Extractor > Permissions."
    }

    private fun share() {
        val send = Intent(Intent.ACTION_SEND).setType("text/plain")
            .putExtra(Intent.EXTRA_TEXT, output.text.toString())
        startActivity(Intent.createChooser(send, "Share report"))
    }
}
