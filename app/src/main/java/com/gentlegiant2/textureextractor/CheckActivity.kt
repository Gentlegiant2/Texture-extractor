package com.gentlegiant2.textureextractor

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Typeface
import android.os.Bundle
import android.view.Gravity
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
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
        runButton = pill("Run camera check", Ui.ACCENT, Ui.ON_ACCENT, 52, 16) { start() }
        shareButton = pill("Share report", Ui.SURFACE, Ui.TEXT, 52, 16) { share() }.apply { usable(false) }
        output = label("", 12f).apply {
            typeface = Typeface.MONOSPACE
            setTextIsSelectable(true)
            setPadding(dp(16), dp(16), dp(16), dp(16))
            text = "Texture Extractor ${version()}\n\n" +
                "Hold the phone about 15 cm above a textured surface, in normal room light, " +
                "then tap Run camera check. The flash will turn on. Keep still until it says Done.\n\n" +
                "No photos are saved."
        }
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Ui.BG)
            addView(LinearLayout(context).apply {
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(8), dp(8), dp(8), dp(8))
                addView(iconButton(R.drawable.ic_back, "Back") { finish() }, LinearLayout.LayoutParams(dp(44), dp(44)))
                addView(label("Camera check", 16f, medium = true).apply { setPadding(dp(8), 0, 0, 0) })
            })
            addView(ScrollView(context).apply {
                background = rounded(Ui.SURFACE, dp(16))
                addView(output)
            }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f).apply { leftMargin = dp(16); rightMargin = dp(16) })
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(dp(16), dp(12), dp(16), dp(16))
                addView(runButton, LinearLayout.LayoutParams(MATCH_PARENT, dp(52)))
                addView(shareButton, LinearLayout.LayoutParams(MATCH_PARENT, dp(52)).apply { topMargin = dp(10) })
            })
            clearOfBars()
        })
    }

    private fun version() = packageManager.getPackageInfo(packageName, 0).versionName

    private fun start() {
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.CAMERA), 1)
            return
        }
        runButton.usable(false)
        shareButton.usable(false)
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
                runButton.usable(true)
                shareButton.usable(true)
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
