package com.gentlegiant2.textureextractor

import android.annotation.SuppressLint
import android.app.Activity
import android.content.ContentValues
import android.graphics.Color
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import android.view.Gravity
import android.view.MotionEvent
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import org.json.JSONObject
import java.io.File
import kotlin.concurrent.thread

/** Merges a scan if needed, then shows the result against a single shot. */
class ResultActivity : Activity() {
    companion object { const val DIR = "dir"; const val TITLE = "title" }

    private lateinit var dir: File
    private lateinit var info: TextView
    private lateinit var stage: FrameLayout
    private lateinit var compare: Button
    private lateinit var save: Button
    private lateinit var again: Button
    private val ticker = Handler(Looper.getMainLooper())
    private var viewer: CompareView? = null
    private var waiting = false

    @SuppressLint("ClickableViewAccessibility")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        dir = File(intent.getStringExtra(DIR)!!)
        val pad = (12 * resources.displayMetrics.density).toInt()

        info = TextView(this).apply {
            textSize = 16f
            setTextColor(Color.WHITE)
            setPadding(pad, pad, pad, pad)
        }
        stage = FrameLayout(this)
        compare = Button(this).apply {
            text = "Hold to see it without merging"
            setOnTouchListener { v, e ->
                when (e.actionMasked) {
                    MotionEvent.ACTION_DOWN -> { viewer?.index = 1; v.isPressed = true }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { viewer?.index = 0; v.isPressed = false }
                }
                true
            }
        }
        save = Button(this).apply { text = "Save to gallery"; setOnClickListener { saveToGallery() } }
        again = Button(this).apply { text = "Merge again"; setOnClickListener { begin() } }
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            fitsSystemWindows = true
            setBackgroundColor(Color.BLACK)
            addView(info, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            addView(stage, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
            addView(compare, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            addView(LinearLayout(context).apply {
                gravity = Gravity.CENTER
                addView(save, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
                addView(again, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        })
        if (MergeJob.isRunning(dir)) watch() else if (MergeJob.isReady(dir)) show() else begin()
    }

    override fun onDestroy() { ticker.removeCallbacksAndMessages(null); super.onDestroy() }

    private fun buttons(ready: Boolean, retry: Boolean) {
        compare.isEnabled = ready
        save.isEnabled = ready
        again.isEnabled = retry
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
        info.text = try {
            val o = JSONObject(File(dir, "merge.json").readText())
            val mp = o.getLong("width") * o.getLong("height") / 1e6
            "${intent.getStringExtra(TITLE)}: ${o.getInt("width")} x ${o.getInt("height")} (%.0f MP)\n".format(mp) +
                "Used ${o.getInt("positions_used")} of ${o.getInt("positions")} shots, " +
                "${o.getInt("frames_used")} RAW frames, ${o.getInt("seconds")} s\n" +
                (if (o.optBoolean("white_from_flash")) "Color set from the flash light\n" else "Color set by the camera\n") +
                "Pinch or double-tap to zoom, then drag to move around"
        } catch (e: Exception) { "Merged" }
        stage.removeAllViews()
        viewer = CompareView(this, listOf(File(dir, MergeJob.MERGED), File(dir, MergeJob.SINGLE))).also {
            stage.addView(it, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        }
        buttons(ready = true, retry = true)
    }

    private fun saveToGallery() {
        save.isEnabled = false
        thread {
            val message = try {
                val values = ContentValues().apply {
                    put(MediaStore.Images.Media.DISPLAY_NAME, "texture-${dir.name}.jpg")
                    put(MediaStore.Images.Media.MIME_TYPE, "image/jpeg")
                    put(MediaStore.Images.Media.RELATIVE_PATH, "Pictures/Texture Extractor")
                }
                val uri = contentResolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)!!
                try {
                    contentResolver.openOutputStream(uri)!!.use { out ->
                        File(dir, MergeJob.MERGED).inputStream().use { it.copyTo(out) }
                    }
                } catch (e: Exception) {
                    contentResolver.delete(uri, null, null)
                    throw e
                }
                "Saved to Pictures/Texture Extractor"
            } catch (e: Exception) { "Could not save: ${e.message ?: e}" }
            runOnUiThread {
                Toast.makeText(this, message, Toast.LENGTH_LONG).show()
                save.isEnabled = viewer != null
            }
        }
    }
}
