package com.gentlegiant2.textureextractor

import android.annotation.SuppressLint
import android.app.Activity
import android.graphics.Bitmap
import android.graphics.drawable.GradientDrawable
import android.opengl.GLES30.*
import android.opengl.GLSurfaceView
import android.opengl.GLUtils
import android.opengl.Matrix
import android.os.Bundle
import android.view.Gravity
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import android.view.WindowInsets
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.Button
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10
import kotlin.concurrent.thread
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.atan
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.log2
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt
import kotlin.math.tan

/** Shows a scan's color, normal, height and roughness maps on 3D shapes. */
class ModelActivity : Activity() {
    companion object {
        /** Intent flag: show the seamless tile. */
        const val TILED = "tiled"
        private const val PLANE = 2
        private const val MONKEY = 4

        /** The angle a shape is first seen from, in degrees down and right. */
        private fun view(shape: Int) = when (shape) {
            PLANE -> 15f to -28f    // It has only one side to look at, so that side starts towards the light.
            MONKEY -> 8f to -25f    // Facing the viewer.
            else -> 25f to 35f
        }
        private const val SCENE = "scene"
        /** Degrees two fingers must turn before the shape follows. */
        private const val TWIST = 9f
        private const val SOFT = "background_blur"
        private const val LAMP = "lamp"
        /** How tall the menu's pages are, in dp. Longer ones scroll. */
        private const val PAGE = 208
        /** How far each shape's front is from its middle, in the order of Models.NAMES. */
        private val DEPTHS = floatArrayOf(0.78f, 1.05f, 0f, 0.7f, 0.7f)
        private const val MAKING = "Making the seamless tile…"
        private const val PREPARING = "Preparing the maps…"
        /** The surroundings in assets/env, after the built in plain light. */
        private val SCENES = listOf("plain", "studio", "park", "sunset", "warehouse")
    }

    /**
     * The light, as set in the Lighting tab: percentages, but size is the spotlight's cone in degrees less 5 and
     * distance a place on its slider. The spotlight keeps its own, darker surroundings.
     */
    private data class Lamp(val spot: Boolean = false, val brightness: Int = 100, val warmth: Int = 0, val hardness: Int = 100,
                            val size: Int = 25, val distance: Int = 40, val sunAmbient: Int = 100, val spotAmbient: Int = 35) {
        val ambient get() = if (spot) spotAmbient else sunAmbient

        fun withAmbient(v: Int) = if (spot) copy(spotAmbient = v) else copy(sunAmbient = v)

        fun text() = listOf(if (spot) 1 else 0, brightness, warmth, hardness, size, distance, sunAmbient, spotAmbient).joinToString(",")

        companion object {
            fun of(text: String?): Lamp {
                val v = text?.split(",")?.mapNotNull { it.toIntOrNull() }
                return if (v == null || v.size != 8) Lamp() else Lamp(v[0] == 1, v[1], v[2], v[3], v[4], v[5], v[6], v[7])
            }

            /** From the middle of the shape, in model units. */
            fun far(distance: Int) = 2f * 4f.pow(distance / 100f)
        }
    }

    /** A photographed surrounding, as tools/make_env.cpp writes it. */
    private class Surrounding(bytes: ByteArray) {
        private val data = ByteBuffer.allocateDirect(bytes.size).order(ByteOrder.nativeOrder()).apply { put(bytes); position(0) }
        val width = data.getInt(4)
        val height = data.getInt(8)
        val levels = data.getInt(12)
        val matte = FloatArray(27) { data.getFloat(16 + it * 4) }
        val sun = FloatArray(3) { data.getFloat(124 + it * 4) }
        val sunColor = FloatArray(3) { data.getFloat(136 + it * 4) }
        /** How far to turn it so the light starts out at the upper left, in radians. */
        val yaw = data.getFloat(148)

        private fun start(level: Int): Int {
            var at = 152
            for (i in 0 until level) at += (width shr i) * (height shr i) * 4
            return at
        }

        fun pixels(level: Int): ByteBuffer = data.duplicate().order(ByteOrder.nativeOrder()).apply { position(start(level)) }

        /** The middle of a small level, for the button that picks this place. */
        fun thumbnail(): Bitmap {
            val level = min(3, levels - 1)
            val w = width shr level
            val h = height shr level
            val b = Bitmap.createBitmap(h, h, Bitmap.Config.ARGB_8888)
            for (y in 0 until h) for (x in 0 until h) {
                // Three numbers of 9 bits share one exponent.
                val v = data.getInt(start(level) + (y * w + (w - h) / 2 + x) * 4)
                val scale = 2f.pow((v ushr 27) - 24) * 0.8f
                fun tone(part: Int): Int {
                    val c = part * scale
                    val t = c * (2.51f * c + 0.03f) / (c * (2.43f * c + 0.59f) + 0.14f)
                    return (t.coerceIn(0f, 1f).pow(1 / 2.2f) * 255).roundToInt()
                }
                b.setPixel(x, y, (0xff shl 24) or (tone(v and 511) shl 16) or (tone((v shr 9) and 511) shl 8) or tone((v shr 18) and 511))
            }
            return b
        }
    }

    /** span is how many times as wide as the scan the texture is: more than 1 for a seamless tile. */
    private class Maps(val color: Bitmap, val normal: Bitmap, val rough: Bitmap, val height: ByteBuffer, val hw: Int, val hh: Int,
                       val aspect: Double, val liftPerWidth: Double, val span: Double, val tiled: Boolean,
                       /** A small copy of the color picture, for the UV editor. */
                       val preview: Bitmap)

    private lateinit var surface: GLSurfaceView
    private lateinit var note: TextView
    private lateinit var pull: PullSheet
    private lateinit var seamlessChoice: Segmented
    private lateinit var turnSlider: Slider
    private lateinit var blurSlider: Slider
    private lateinit var uv: UvView
    private val uvNames = ArrayList<Button>()
    private lateinit var uvRow: LinearLayout
    /** The layout of each shape's parts on the texture. */
    private lateinit var layouts: List<List<Place>>
    private val renderer by lazy {
        fun text(name: String) = assets.open(name).bufferedReader().use { it.readText() }
        Renderer(text("model.vert"), text("model.frag"), text("sky.vert"), text("sky.frag")) { problem ->
            runOnUiThread { say(problem) }
        }
    }
    private var maps: Maps? = null
    /** The maps the drawing thread has been given. */
    private var uploaded: Maps? = null
    private var loading = 0
    /** Show the seamless tile instead of the scan as it is. */
    private var seamless = false
    private var shape = 1
    private var building = 0
    private var moveLight = false
    private var scene = 0
    private lateinit var dir: File
    private var colors = ColorLook()
    /** Set while a slider is moved by the program, which must not count as a choice. */
    private var syncing = false
    private val chips = ArrayList<Pair<ImageView, TextView>>()

    @SuppressLint("ClickableViewAccessibility")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val prefs = getSharedPreferences("settings", MODE_PRIVATE)
        scene = prefs.getInt(SCENE, 0).coerceIn(0, SCENES.size - 1)
        renderer.soft = prefs.getInt(SOFT, 35) / 100f
        renderer.lamp = Lamp.of(prefs.getString(LAMP, null))
        shape = savedInstanceState?.getInt("shape") ?: 1
        seamless = savedInstanceState?.getBoolean("seamless") ?: intent.getBooleanExtra(TILED, false)
        dir = File(intent.getStringExtra(ResultActivity.DIR)!!)
        colors = ColorLook.of(dir)
        renderer.tune = colors
        layouts = UvFile.load(dir)
        renderer.layouts = layouts

        surface = object : GLSurfaceView(this) {
            private var x = 0f
            private var y = 0f
            private var fingers = 0
            private var two = false
            private var angle = 0f
            private var twisted = 0f
            private val pinch = ScaleGestureDetector(context, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
                override fun onScale(d: ScaleGestureDetector): Boolean {
                    renderer.distance = (renderer.distance / d.scaleFactor).coerceIn(1.9f, 8f)
                    requestRender()
                    return true
                }
            })

            override fun onTouchEvent(e: MotionEvent): Boolean {
                pinch.onTouchEvent(e)
                val count = e.pointerCount
                if (e.actionMasked == MotionEvent.ACTION_DOWN) two = false
                if (count > 1) two = true
                // The middle of the first two fingers.
                val mx = if (count > 1) (e.getX(0) + e.getX(1)) / 2 else e.x
                val my = if (count > 1) (e.getY(0) + e.getY(1)) / 2 else e.y
                // Twisting two fingers rolls the shape. Only after a clear twist, or every pinch would spin it a little.
                if (count > 1) {
                    val now = Math.toDegrees(atan2(e.getY(1) - e.getY(0), e.getX(1) - e.getX(0)).toDouble()).toFloat()
                    if (e.actionMasked == MotionEvent.ACTION_MOVE && count == fingers) {
                        var d = now - angle
                        if (d > 180) d -= 360
                        if (d < -180) d += 360
                        if (abs(twisted) < TWIST) twisted += d else renderer.roll(-d)    // The screen's y points down.
                    } else twisted = 0f
                    angle = now
                }
                // Skip the jump when a finger is added or lifted.
                if (e.actionMasked == MotionEvent.ACTION_MOVE && count == fingers) {
                    val dx = (mx - x) / width
                    val dy = (my - y) / width
                    // A finger left over after moving the view must not turn the shape.
                    if (count > 1) renderer.pan(dx, dy)
                    else if (!two) {
                        if (moveLight) { renderer.aimLight(dx * 4, dy * 4); showRotation() }
                        else renderer.turn(dx * 4, dy * 4)
                    }
                    requestRender()
                }
                fingers = if (e.actionMasked == MotionEvent.ACTION_POINTER_UP) 0 else count
                x = mx
                y = my
                return true
            }
        }.apply {
            setEGLContextClientVersion(3)
            setEGLConfigChooser(8, 8, 8, 8, 24, 0)
            preserveEGLContextOnPause = true
            setRenderer(renderer)
            renderMode = GLSurfaceView.RENDERMODE_WHEN_DIRTY
        }
        note = label("Loading", 13f, medium = true).apply {
            gravity = Gravity.CENTER
            background = rounded(Ui.GLASS, dp(18))
            setPadding(dp(16), dp(10), dp(16), dp(10))
        }

        val shapes = Segmented(this, Models.NAMES, bright = true, fill = Ui.GLASS, height = 36, round = 22) { i ->
            if (view(i) != view(shape)) view(i).let { renderer.face(it.first, it.second) }
            shape = i
            renderer.recenter()
            showParts(0)
            rebuild()
        }
        shapes.selected = shape
        view(shape).let { renderer.face(it.first, it.second) }
        val overlay = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(12), dp(8), dp(12), 0)
            addView(iconButton(R.drawable.ic_back, "Back", Ui.GLASS) { finish() }, LinearLayout.LayoutParams(dp(44), dp(44)))
            addView(shapes, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f).apply { leftMargin = dp(10) })
            clearOfBars(bottom = false)
        }
        val material = materialPane()
        val lighting = lightingPane()
        val pages = listOf(material, lighting, colorPane(), uvPane())
        val panes = FrameLayout(this).apply { for (page in pages) addView(page) }
        // Always the same height, so that switching tabs does not move the 3D view.
        val scroll = ScrollView(this).apply {
            isScrollbarFadingEnabled = false
            overScrollMode = View.OVER_SCROLL_NEVER
            addView(panes, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        }
        val tabs = LinearLayout(this)
        val tabViews = ArrayList<Pair<TextView, View>>()
        fun choose(tab: Int) {
            for ((i, t) in tabViews.withIndex()) {
                t.first.setTextColor(if (i == tab) Ui.TEXT else Ui.DIM)
                t.first.isSelected = i == tab
                t.second.visibility = if (i == tab) View.VISIBLE else View.INVISIBLE
            }
            for ((i, page) in pages.withIndex()) page.visibility = if (i == tab) View.VISIBLE else View.GONE
            scroll.scrollTo(0, 0)
        }
        for ((i, name) in listOf("Material", "Lighting", "Color", "UV").withIndex()) {
            val text = label(name, 14f, medium = true).apply { gravity = Gravity.CENTER }
            val line = View(this).apply { background = rounded(Ui.ACCENT, dp(1)) }
            tabViews += text to line
            tabs.addView(LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                background = pressable(null, dp(8))
                isClickable = true
                isFocusable = true
                addView(text, LinearLayout.LayoutParams(WRAP_CONTENT, dp(36)))
                addView(line, LinearLayout.LayoutParams(MATCH_PARENT, dp(2)))
                setOnClickListener { choose(i) }
            }, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { rightMargin = dp(24) })
        }
        choose(savedInstanceState?.getInt("tab") ?: 0)
        currentTab = { max(0, tabViews.indexOfFirst { it.first.isSelected }) }

        val sheet = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Ui.SURFACE)
            setPadding(dp(20), 0, dp(20), dp(8))
            addView(tabs)
            addView(View(context).apply { setBackgroundColor(Ui.RAISED) }, LinearLayout.LayoutParams(MATCH_PARENT, dp(1)))
            val tall = min(dp(PAGE), (resources.displayMetrics.heightPixels * 0.3f).toInt())
            addView(scroll, LinearLayout.LayoutParams(MATCH_PARENT, tall).apply { topMargin = dp(8) })
            clearOfBars(top = false)
        }
        pull = PullSheet(this, sheet) { covered ->
            // Keep the shape and the hint in the part that can be seen.
            if (surface.height > 0) renderer.raise = covered / surface.height.toFloat()
            val bar = note.rootWindowInsets?.getInsets(WindowInsets.Type.systemBars())?.bottom ?: 0
            note.translationY = -max(covered, bar).toFloat()
            surface.requestRender()
        }
        pull.scroller = scroll
        pull.tuck(savedInstanceState?.getBoolean("tucked") ?: false, animate = false)
        setContentView(FrameLayout(this).apply {
            setBackgroundColor(Ui.BG)
            isMotionEventSplittingEnabled = false    // A second finger stays with whatever the first one touched.
            addView(surface, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            addView(overlay, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.TOP))
            addView(note, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL)
                .apply { setMargins(dp(16), 0, dp(16), dp(40)) })
            addView(pull, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.BOTTOM))
        })
        surround()
        pickScene(scene)
        showParts(savedInstanceState?.getInt("part") ?: 0)
        load()
    }

    private var currentTab: () -> Int = { 0 }

    override fun onSaveInstanceState(out: Bundle) {
        super.onSaveInstanceState(out)
        out.putInt("shape", shape)
        out.putInt("tab", currentTab())
        out.putInt("part", uv.chosen)
        out.putBoolean("tucked", pull.tucked)
        out.putBoolean("seamless", seamless)
    }

    private fun materialPane() = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(label("Seamless tiling", 13f, Ui.DIM), LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            seamlessChoice = Segmented(context, listOf("Off", "On"), height = 36) { setSeamless(it == 1) }
            seamlessChoice.selected = if (seamless) 1 else 0
            addView(seamlessChoice, LinearLayout.LayoutParams(dp(180), WRAP_CONTENT))
        })
        // 10% to 1000% with even steps in proportion, and in the middle the scan at its own size.
        fun size(v: Int) = 10.0.pow((v - 100) / 100.0)
        addView(Slider(context, "Texture size", 200, 100, { "%.0f%%".format(size(it) * 100) }) {
            renderer.zoom = size(it).toFloat()
            uv.zoom = size(it)
            surface.requestRender()
        }.oneLine(84, 46), LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(4) })
        // Relief at 100% and shine in the middle are what was measured.
        addView(Slider(context, "Relief", 300, 100, { "$it%" }) { renderer.depth = it / 100f; surface.requestRender() }.oneLine(84, 46))
        // Kept with the scan. The maps are made again when the finger lifts.
        val smoothing = Slider(context, "Smoothing", 100, Smooth.amount(dir), { if (it == 0) "Off" else "$it%" }) {}
        smoothing.released = { if (it != Smooth.amount(dir)) { Smooth.set(dir, it); load() } }
        addView(smoothing.oneLine(84, 46))
        addView(Slider(context, "Shine", 100, 50, { if (it == 50) "0" else "%+d".format(it * 2 - 100) }) {
            renderer.shine = (it - 50) / 50f
            surface.requestRender()
        }.oneLine(84, 46))
        addView(Segmented(context, listOf("Textured", "Clay", "Normals")) {
            renderer.look = it
            surface.requestRender()
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(6) })
    }

    /** The same setting as the Seamless button on the scan's screen. */
    private fun setSeamless(on: Boolean) {
        if (on == seamless) return
        seamless = on
        Seamless.set(this, on)
        load()
    }

    private fun colorPane() = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        val sliders = ArrayList<Pair<Slider, Int>>()    // Each with the place on it that changes nothing.
        fun setting(name: String, least: Int, now: Int, set: (Int) -> ColorLook) {
            fun amount(v: Int) = if (v + least > 0) "+${v + least}" else "${v + least}"
            val slider = Slider(context, name, 100 - least, now - least, ::amount) {
                colors = set(it + least)
                renderer.tune = colors
                uv.tint(colors)
                surface.requestRender()
            }.oneLine()
            sliders += slider to -least
            addView(slider)
        }
        setting("Brightness", -100, colors.brightness) { colors.copy(brightness = it) }
        setting("Contrast", -100, colors.contrast) { colors.copy(contrast = it) }
        setting("Saturation", -100, colors.saturation) { colors.copy(saturation = it) }
        setting("Warmth", -100, colors.warmth) { colors.copy(warmth = it) }
        setting("Sharpness", 0, colors.sharpness) { colors.copy(sharpness = it) }
        addView(pill("Reset", Ui.RAISED, Ui.TEXT, 36, 18, 13f) { for ((slider, rest) in sliders) slider.progress = rest },
            LinearLayout.LayoutParams(WRAP_CONTENT, dp(36)).apply { topMargin = dp(6); gravity = Gravity.END })
    }

    private fun uvPane() = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        uvRow = LinearLayout(context)
        addView(LinearLayout(context).apply {
            addView(HorizontalScrollView(context).apply {
                isHorizontalScrollBarEnabled = false
                addView(uvRow)
            }, LinearLayout.LayoutParams(0, dp(34), 1f))
            addView(pill("Reset", Ui.RAISED, Ui.TEXT, 34, 17, 13f) {
                layouts = layouts.mapIndexed { i, was -> if (i != shape) was else was.mapIndexed { k, place ->
                    if (uv.chosen < 0 || uv.chosen == k) Place() else place
                } }
                renderer.layouts = layouts
                uv.edit(shape, layouts[shape])
                surface.requestRender()
            }, LinearLayout.LayoutParams(WRAP_CONTENT, dp(34)).apply { leftMargin = dp(6) })
        })
        uv = UvView(context, { markPart() }) { places ->
            layouts = layouts.mapIndexed { i, was -> if (i == shape) places else was }
            renderer.layouts = layouts
            surface.requestRender()
        }
        uv.tint(colors)
        // Once one finger is on the editor, the other may land outside it.
        isMotionEventSplittingEnabled = false
        addView(uv, LinearLayout.LayoutParams(MATCH_PARENT, dp(PAGE - 42)).apply { topMargin = dp(8) })
    }

    /** Lists the shape's parts, and All when there is more than one, and picks one to edit. */
    private fun showParts(part: Int) {
        val parts = Models.parts(shape, 1.0)
        uvRow.removeAllViews()
        uvNames.clear()
        val names = parts.map { it.name } + if (parts.size > 1) listOf("All") else emptyList()
        for ((i, name) in names.withIndex()) {
            val button = pill(name, Ui.BG, Ui.DIM, 34, 17, 13f) {
                uv.chosen = if (i < parts.size) i else -1
                markPart()
            }
            uvNames += button
            uvRow.addView(button, LinearLayout.LayoutParams(WRAP_CONTENT, dp(34)).apply { rightMargin = dp(6) })
        }
        uv.chosen = if (part < 0 && parts.size > 1) -1 else part.coerceIn(0, parts.size - 1)
        uv.edit(shape, layouts[shape])
        markPart()
    }

    private fun markPart() {
        for ((i, button) in uvNames.withIndex()) {
            val on = i == if (uv.chosen < 0) uvNames.size - 1 else uv.chosen
            button.isSelected = on
            button.background = pressable(rounded(if (on) Ui.TEXT else Ui.BG, dp(17)), dp(17))
            button.setTextColor(if (on) Ui.BG else Ui.DIM)
        }
    }

    private fun lightingPane() = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        addView(LinearLayout(context).apply {
            for ((i, name) in SCENES.withIndex()) {
                val picture = ImageView(context).apply {
                    scaleType = ImageView.ScaleType.CENTER_CROP
                    roundCorners(dp(20))
                    if (i == 0) background = GradientDrawable().apply {
                        gradientType = GradientDrawable.RADIAL_GRADIENT
                        colors = intArrayOf(0xff8a93a3.toInt(), 0xff23262c.toInt())
                        gradientRadius = dp(30).toFloat()
                        setGradientCenter(0.35f, 0.3f)
                        cornerRadius = dp(20).toFloat()
                    }
                }
                val caption = label(name.replaceFirstChar { it.uppercase() }, 11f, Ui.DIM, medium = true).apply { gravity = Gravity.CENTER }
                chips += picture to caption
                addView(LinearLayout(context).apply {
                    orientation = LinearLayout.VERTICAL
                    gravity = Gravity.CENTER_HORIZONTAL
                    background = pressable(null, dp(12))
                    isClickable = true
                    isFocusable = true
                    addView(picture, LinearLayout.LayoutParams(dp(40), dp(40)))
                    addView(caption, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(2) })
                    setOnClickListener {
                        if (scene == i) return@setOnClickListener
                        scene = i
                        getSharedPreferences("settings", MODE_PRIVATE).edit().putInt(SCENE, i).apply()
                        renderer.turnAround = 0f
                        surround()
                        pickScene(i)
                    }
                }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            }
        })
        val spotOnly = ArrayList<View>()
        val sliders = ArrayList<Pair<Slider, (Lamp) -> Int>>()    // Each with where it stands for a given light.
        fun change(next: Lamp) {
            renderer.lamp = next
            getSharedPreferences("settings", MODE_PRIVATE).edit().putString(LAMP, next.text()).apply()
            surface.requestRender()
        }
        fun show() {
            val now = renderer.lamp
            for ((slider, of) in sliders) slider.progress = of(now)
            for (view in spotOnly) view.visibility = if (now.spot) View.VISIBLE else View.GONE
        }
        fun setting(name: String, most: Int, of: (Lamp) -> Int, shown: (Int) -> String, set: (Lamp, Int) -> Lamp): Slider {
            val slider = Slider(context, name, most, of(renderer.lamp), shown) { change(set(renderer.lamp, it)) }.oneLine(84, 46)
            sliders += slider to of
            addView(slider)
            return slider
        }
        addView(LinearLayout(context).apply {
            val kind = Segmented(context, listOf("Sun", "Spotlight"), height = 34) {
                change(renderer.lamp.copy(spot = it == 1))
                show()
            }
            kind.selected = if (renderer.lamp.spot) 1 else 0
            addView(kind, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            val drag = Segmented(context, listOf("Turn model", "Move light"), height = 34) { moveLight = it == 1 }
            drag.selected = if (moveLight) 1 else 0
            addView(drag, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1.3f).apply { leftMargin = dp(8) })
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(6); bottomMargin = dp(2) })
        spotOnly += setting("Spot size", 115, { it.size }, { "${it + 5}°" }) { lamp, v -> lamp.copy(size = v) }
        spotOnly += setting("Distance", 100, { it.distance }, { "%.0f%%".format(100 * Lamp.far(it) / Lamp.far(Lamp().distance)) }) { lamp, v ->
            lamp.copy(distance = v)
        }
        setting("Hardness", 100, { it.hardness }, { "$it%" }) { lamp, v -> lamp.copy(hardness = v) }
        setting("Brightness", 300, { it.brightness }, { "$it%" }) { lamp, v -> lamp.copy(brightness = v) }
        setting("Warmth", 200, { it.warmth + 100 }, { "%+d".format(it - 100) }) { lamp, v -> lamp.copy(warmth = v - 100) }
        setting("Ambient", 200, { it.ambient }, { "$it%" }) { lamp, v -> lamp.withAmbient(v) }
        turnSlider = Slider(context, "Rotate", 360, 0, { "$it°" }) {
            if (!syncing) {
                renderer.turnAround = (it * PI / 180).toFloat()
                surface.requestRender()
            }
        }.oneLine(84, 46)
        addView(turnSlider)
        blurSlider = Slider(context, "Blur", 100, (renderer.soft * 100).roundToInt(), { "$it%" }) {
            renderer.soft = it / 100f
            getSharedPreferences("settings", MODE_PRIVATE).edit().putInt(SOFT, it).apply()
            surface.requestRender()
        }.oneLine(84, 46)
        addView(blurSlider)
        addView(pill("Reset light", Ui.RAISED, Ui.TEXT, 36, 18, 13f) {
            change(Lamp(spot = renderer.lamp.spot))
            show()
        }, LinearLayout.LayoutParams(WRAP_CONTENT, dp(36)).apply { topMargin = dp(6); gravity = Gravity.END })
        show()
        // Small pictures of the places.
        thread {
            for (i in 1 until SCENES.size) {
                val b = try { Surrounding(assets.open("env/${SCENES[i]}.env").use { it.readBytes() }).thumbnail() } catch (e: Exception) { continue }
                runOnUiThread { chips[i].first.setImageBitmap(b) }
            }
        }
    }

    /** Marks the chosen place. The plain light has nothing to turn or blur. */
    private fun pickScene(i: Int) {
        for ((k, chip) in chips.withIndex()) {
            val (picture, caption) = chip
            picture.foreground = if (k == i) GradientDrawable().apply { this.shape = GradientDrawable.OVAL; setStroke(dp(2), Ui.ACCENT) } else null
            caption.setTextColor(if (k == i) Ui.ACCENT else Ui.DIM)
            (picture.parent as View).isSelected = k == i
        }
        turnSlider.active(i != 0)
        blurSlider.active(i != 0)
        showRotation()
    }

    /** Dragging the light turns the surroundings too, so the slider follows. */
    private fun showRotation() {
        syncing = true
        val degrees = Math.toDegrees(renderer.turnAround.toDouble())
        turnSlider.progress = ((degrees % 360 + 360) % 360).roundToInt()
        syncing = false
    }

    private fun say(problem: String) {
        note.animate().cancel()
        note.alpha = 1f
        note.text = problem
    }

    /** Hands the chosen surrounding to the drawing thread. The files are small enough to read right here. */
    private fun surround() {
        val room = try {
            if (scene == 0) null else Surrounding(assets.open("env/${SCENES[scene]}.env").use { it.readBytes() })
        } catch (e: Exception) {
            say("Could not load the scene: ${e.message ?: e}")
            return
        }
        surface.queueEvent { renderer.setSurrounding(room) }
        surface.requestRender()
    }

    private fun load() {
        val id = ++loading
        val tile = seamless
        thread { read(id, tile) }
    }

    private fun read(id: Int, tile: Boolean) {
        try {
            val dir = File(intent.getStringExtra(ResultActivity.DIR)!!)
            var own = ScanResult(dir)
            if (own.pending) {    // The tile too is cut from, and checked against, the finished maps.
                runOnUiThread { if (id == loading) say(PREPARING) }
                own = own.prepared()
            }
            if (tile && !Seamless.isReady(own)) {
                runOnUiThread { if (id == loading) say(MAKING) }
                Seamless.make(own)
                check(Seamless.isReady(own)) { "tiling failed" }
            }
            val r = if (tile) ScanResult(dir, tiled = true) else own
            val area = r.area()
            val map = r.onMap(area)
            val color = r.texture(r.colorFile, area, 4096)
            val normal = r.texture(r.normalFile, map, 4096)
            val rough = r.texture(r.roughFile, map, 2048)
            // Heights only move the mesh, so a small averaged copy is enough. Row 0 is the bottom.
            val step = max(1, (max(map.width(), map.height()) + 1023) / 1024)
            val w = max(1, map.width() / step)
            val h = max(1, map.height() / step)
            val source = r.heights()
            val height = ByteBuffer.allocateDirect(w * h)
            for (y in h - 1 downTo 0) for (x in 0 until w) {
                var sum = 0L
                var n = 0
                for (j in 0 until step) for (i in 0 until step) {
                    if (x * step + i >= map.width() || y * step + j >= map.height()) continue
                    sum += source.get((map.top + y * step + j) * r.mapWidth + map.left + x * step + i).toInt() and 0xffff
                    n++
                }
                height.put((sum / max(1, n) / 257).toByte())
            }
            height.position(0)
            // Real size: the scan distance and the lens give millimeters per pixel.
            val widthMm = map.width() * r.mmPerMapPixel
            val m = Maps(color, normal, rough, height, w, h, area.width() / area.height().toDouble(), r.heightRangeMm / widthMm, area.width() / own.area().width().toDouble(), r.tiled, small(color))
            runOnUiThread { if (id == loading) { maps = m; rebuild() } }
        } catch (e: Exception) {
            runOnUiThread { if (id == loading) failed(tile, "Could not load the maps: ${e.message ?: e}") }
        } catch (e: OutOfMemoryError) {
            runOnUiThread { if (id == loading) failed(tile, "Not enough memory. Close other apps and try again") }
        }
    }

    private fun small(b: Bitmap): Bitmap {
        val s = min(1f, 1024f / max(b.width, b.height))
        val out = if (s == 1f) b else Bitmap.createScaledBitmap(b, max(1, (b.width * s).roundToInt()), max(1, (b.height * s).roundToInt()), true)
        out.setHasMipMap(true)    // Many repeats of it may be squeezed into the editor.
        return out
    }

    /** A tile that cannot be made is switched off again, so that the scan itself still shows. */
    private fun failed(tile: Boolean, problem: String) {
        say(problem)
        if (!tile) return
        note.animate().alpha(0f).setStartDelay(5000).setDuration(600)
        seamlessChoice.selected = 0
        setSeamless(false)
    }

    private fun rebuild() {
        val m = maps ?: return
        val id = ++building
        val index = shape
        thread {
            val mesh = Models.build(index, m.aspect) { assets.open("monkey.mesh").use { it.readBytes() } }
            runOnUiThread {
                if (id != building) return@runOnUiThread
                uv.setPicture(m.preview, m.aspect, m.span, m.tiled)
                uv.edit(index, layouts[index])
                if (note.text.toString() == "Loading") {
                    say("Drag to turn · two fingers to move, zoom or twist")
                    note.animate().alpha(0f).setStartDelay(3500).setDuration(600)
                } else if (note.text.toString() == MAKING || note.text.toString() == PREPARING) note.animate().alpha(0f).setStartDelay(0).setDuration(300)
                val fresh = uploaded !== m
                uploaded = m
                surface.queueEvent {
                    if (fresh) renderer.setMaps(m.color, m.normal, m.rough, m.height, m.hw, m.hh, m.span, m.tiled)
                    renderer.setMesh(mesh, index, m.aspect, m.liftPerWidth)
                }
                surface.requestRender()
            }
        }
    }

    override fun onResume() { super.onResume(); surface.onResume() }
    override fun onPause() {
        colors.save(dir)    // The result screen reads them when it comes back.
        UvFile.save(dir, layouts)
        surface.onPause()
        super.onPause()
    }

    /** Everything here except the plain settings runs on the drawing thread. */
    private class Renderer(private val vertex: String, private val fragment: String, private val skyVertex: String,
                           private val skyFragment: String, private val report: (String) -> Unit) : GLSurfaceView.Renderer {
        @Volatile var look = 0
        @Volatile var tune = ColorLook()
        @Volatile var depth = 1f
        @Volatile var shine = 0f
        @Volatile var distance = 4.2f
        /** How big the texture is shown, 1 being the scan once across a side of the cube. */
        @Volatile var zoom = 1f
        /** Where each shape's parts lie on the texture. */
        @Volatile var layouts: List<List<Place>> = emptyList()
        private var span = 1.0
        private var ends = IntArray(0)
        /** How far the surroundings are turned from where they start, in radians. */
        @Volatile var turnAround = 0f
        /** How far out of focus the background is, 0 to 1. */
        @Volatile var soft = 0.35f
        @Volatile var lamp = Lamp()
        /** How far up the middle of the view is moved, as a part of its height, to clear the menu. */
        @Volatile var raise = 0f
        private var hasMaps = false
        private val textures = IntArray(4)
        private var tiled = false

        private val turn = FloatArray(16)
        init { face(25f, 35f) }
        private var lightX = -0.7f
        private var lightY = 0.75f
        private var panX = 0f
        private var panY = 0f
        private var room: Surrounding? = null
        private var sky = 0
        private var envTexture = 0
        private var program = 0
        private var array = 0
        private val buffers = IntArray(2)
        private var count = 0
        private var aspect = 1f
        private var shape = 1
        private var shapeAspect = 1.0
        private var liftPerWidth = 0.0
        private var pendingMesh: (() -> Unit)? = null
        private var pendingMaps: (() -> Unit)? = null
        private val names = HashMap<String, Int>()

        /** Starts over from a fixed angle, in degrees down and right. */
        @Synchronized fun face(down: Float, right: Float) {
            Matrix.setIdentityM(turn, 0)
            Matrix.rotateM(turn, 0, down, 1f, 0f, 0f)
            Matrix.rotateM(turn, 0, right, 0f, 1f, 0f)
        }

        /** Turns around the screen's own axes, so dragging always feels the same. */
        @Synchronized fun turn(dx: Float, dy: Float) {
            val r = FloatArray(16)
            Matrix.setIdentityM(r, 0)
            Matrix.rotateM(r, 0, Math.toDegrees(dy.toDouble()).toFloat(), 1f, 0f, 0f)
            Matrix.rotateM(r, 0, Math.toDegrees(dx.toDouble()).toFloat(), 0f, 1f, 0f)
            val o = FloatArray(16)
            Matrix.multiplyMM(o, 0, r, 0, turn, 0)
            o.copyInto(turn)
        }

        /** Rolls around the line of sight, counterclockwise as seen. */
        @Synchronized fun roll(degrees: Float) {
            val r = FloatArray(16)
            Matrix.setIdentityM(r, 0)
            Matrix.rotateM(r, 0, degrees, 0f, 0f, 1f)
            val o = FloatArray(16)
            Matrix.multiplyMM(o, 0, r, 0, turn, 0)
            o.copyInto(turn)
        }

        /** Moves the view, by a distance measured in screen widths. */
        @Synchronized fun pan(dx: Float, dy: Float) {
            // How wide the screen is at the shape's distance: 40 degrees across when upright.
            val wide = 2 * distance * tan(Math.toRadians(20.0)).toFloat() * max(1f, aspect)
            panX = (panX - dx * wide).coerceIn(-1.6f, 1.6f)
            panY = (panY + dy * wide).coerceIn(-1.6f, 1.6f)
        }

        @Synchronized fun recenter() { panX = 0f; panY = 0f }

        /** In a surrounding, dragging the sun turns everything around the shape. A spotlight moves by itself. */
        @Synchronized fun aimLight(dx: Float, dy: Float) {
            if (room != null && !lamp.spot) { turnAround -= dx; return }
            lightX = (lightX + dx).coerceIn(-1.5f, 1.5f)
            lightY = (lightY - dy).coerceIn(-1.5f, 1.5f)
        }

        /** A tile repeats as it is. Other scans are mirrored every second time, so their edges meet. */
        fun setMaps(color: Bitmap, normal: Bitmap, rough: Bitmap, height: ByteBuffer, w: Int, h: Int, wide: Double, tile: Boolean) {
            hasMaps = true
            span = wide
            tiled = tile
            val wrap = if (tile) GL_REPEAT else GL_CLAMP_TO_EDGE
            // Kept, because Android may throw away everything on the graphics chip and ask for it again.
            pendingMaps = {
                glDeleteTextures(4, textures, 0)     // The ones shown before, if any.
                glGenTextures(4, textures, 0)
                val most = FloatArray(1)
                glGetFloatv(0x84FF, most, 0)     // Sharper textures at a slant, where supported.
                while (glGetError() != GL_NO_ERROR) { /* Not supported everywhere, and not needed. */ }
                for (i in 0..3) {
                    glActiveTexture(GL_TEXTURE0 + i)
                    glBindTexture(GL_TEXTURE_2D, textures[i])
                    when (i) {
                        0 -> GLUtils.texImage2D(GL_TEXTURE_2D, 0, color, 0)
                        1 -> GLUtils.texImage2D(GL_TEXTURE_2D, 0, normal, 0)
                        3 -> GLUtils.texImage2D(GL_TEXTURE_2D, 0, rough, 0)
                        else -> {
                            glPixelStorei(GL_UNPACK_ALIGNMENT, 1)
                            glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, height)
                        }
                    }
                    glGenerateMipmap(GL_TEXTURE_2D)
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR)
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR)
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap)
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap)
                    if (i != 2 && most[0] > 1) glTexParameterf(GL_TEXTURE_2D, 0x84FE, minOf(8f, most[0]))
                }
            }
            if (program != 0) pendingMaps?.invoke()
        }

        fun setSurrounding(next: Surrounding?) {
            synchronized(this) { room = next }
            upload()
        }

        private fun upload() {
            val r = room ?: return
            if (program == 0) return
            glActiveTexture(GL_TEXTURE4)
            glBindTexture(GL_TEXTURE_2D, envTexture)
            for (i in 0 until r.levels)
                glTexImage2D(GL_TEXTURE_2D, i, GL_RGB9_E5, r.width shr i, r.height shr i, 0, GL_RGB, GL_UNSIGNED_INT_5_9_9_9_REV, r.pixels(i))
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, r.levels - 1)
        }

        fun setMesh(mesh: Mesh, index: Int, textureAspect: Double, lift: Double) {
            shape = index
            shapeAspect = textureAspect
            liftPerWidth = lift
            val v = ByteBuffer.allocateDirect(mesh.vertices.size * 4).order(ByteOrder.nativeOrder()).asFloatBuffer().apply { put(mesh.vertices); position(0) }
            val n = ByteBuffer.allocateDirect(mesh.indices.size * 4).order(ByteOrder.nativeOrder()).asIntBuffer().apply { put(mesh.indices); position(0) }
            pendingMesh = {
                glBindVertexArray(array)
                glBindBuffer(GL_ARRAY_BUFFER, buffers[0])
                glBufferData(GL_ARRAY_BUFFER, mesh.vertices.size * 4, v, GL_STATIC_DRAW)
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1])
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, mesh.indices.size * 4, n, GL_STATIC_DRAW)
                var at = 0
                for ((i, size) in intArrayOf(3, 3, 4, 2).withIndex()) {
                    glEnableVertexAttribArray(i)
                    glVertexAttribPointer(i, size, GL_FLOAT, false, Models.STRIDE * 4, at)
                    at += size * 4
                }
                count = mesh.indices.size
                ends = mesh.ends
            }
            if (program != 0) pendingMesh?.invoke()
        }

        override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
            program = 0
            names.clear()
            fun shader(type: Int, source: String): Int {
                val s = glCreateShader(type)
                glShaderSource(s, source)
                glCompileShader(s)
                val ok = IntArray(1)
                glGetShaderiv(s, GL_COMPILE_STATUS, ok, 0)
                if (ok[0] == 0) report("3D view failed: ${glGetShaderInfoLog(s)}")
                return s
            }
            fun link(vertex: String, fragment: String): Int {
                val p = glCreateProgram()
                glAttachShader(p, shader(GL_VERTEX_SHADER, vertex))
                glAttachShader(p, shader(GL_FRAGMENT_SHADER, fragment))
                glLinkProgram(p)
                val ok = IntArray(1)
                glGetProgramiv(p, GL_LINK_STATUS, ok, 0)
                if (ok[0] != 0) return p
                report("3D view failed: ${glGetProgramInfoLog(p)}")
                return 0
            }
            sky = link(skyVertex, skyFragment)
            val p = link(vertex, fragment)
            if (p == 0) return
            program = p
            val a = IntArray(1)
            glGenVertexArrays(1, a, 0)
            array = a[0]
            glGenBuffers(2, buffers, 0)
            val t = IntArray(1)
            glGenTextures(1, t, 0)
            envTexture = t[0]
            textures.fill(0)    // A new surface has none of the old ones.
            glEnable(GL_DEPTH_TEST)
            glEnable(GL_CULL_FACE)
            glClearColor(0.09f, 0.09f, 0.10f, 1f)
            pendingMaps?.invoke()
            pendingMesh?.invoke()
            upload()
        }

        override fun onSurfaceChanged(gl: GL10?, width: Int, height: Int) {
            glViewport(0, 0, width, height)
            aspect = width / max(1, height).toFloat()
        }

        private fun at(name: String) = names.getOrPut(name) { glGetUniformLocation(program, name) }

        override fun onDrawFrame(gl: GL10?) {
            glClear(GL_COLOR_BUFFER_BIT or GL_DEPTH_BUFFER_BIT)
            if (program == 0 || count == 0 || !hasMaps) return
            val projection = FloatArray(16)
            val view = FloatArray(16)
            val both = FloatArray(16)
            // Fit the shape to the narrower side of the screen.
            val fov = if (aspect >= 1) 40.0 else Math.toDegrees(2 * atan(tan(Math.toRadians(20.0)) / aspect))
            val around: Surrounding?
            val lamp = this.lamp
            val turned = FloatArray(9)
            val spin = FloatArray(9)
            val light = FloatArray(3)
            val x: Float
            val y: Float
            synchronized(this) {
                around = room
                x = panX
                y = panY
                for (i in 0..8) turned[i] = turn[i / 3 * 4 + i % 3]
                val yaw = (around?.yaw ?: 0f) + turnAround
                val c = cos(yaw)
                val s = sin(yaw)
                floatArrayOf(c, 0f, -s, 0f, 1f, 0f, s, 0f, c).copyInto(spin)
                if (around != null && !lamp.spot) {
                    val sun = around.sun
                    floatArrayOf(c * sun[0] - s * sun[2], sun[1], s * sun[0] + c * sun[2]).copyInto(light)
                } else floatArrayOf(sin(lightX), sin(lightY), max(0.05f, cos(lightX) * cos(lightY))).copyInto(light)
            }
            if (around != null && sky != 0) {
                // The background takes in more than the shape's narrow view, so more of the place shows.
                val half = tan(Math.toRadians(30.0)).toFloat()
                glUseProgram(sky)
                glDisable(GL_DEPTH_TEST)
                glBindVertexArray(0)
                glActiveTexture(GL_TEXTURE4)
                glBindTexture(GL_TEXTURE_2D, envTexture)
                glUniform2f(glGetUniformLocation(sky, "uSpread"), half * max(1f, aspect), half * max(1f, 1 / aspect))
                glUniformMatrix3fv(glGetUniformLocation(sky, "uEnvTurn"), 1, false, spin, 0)
                glUniform1i(glGetUniformLocation(sky, "uEnv"), 4)
                glUniform1f(glGetUniformLocation(sky, "uSoft"), soft)
                glUniform1f(glGetUniformLocation(sky, "uDim"), min(1f, lamp.ambient / 100f))
                glDrawArrays(GL_TRIANGLES, 0, 3)
                glEnable(GL_DEPTH_TEST)
            }
            glUseProgram(program)
            Matrix.perspectiveM(projection, 0, fov.toFloat(), aspect, 0.1f, 30f)
            projection[9] = -raise
            Matrix.setLookAtM(view, 0, x, y, distance, x, y, 0f, 0f, 1f, 0f)
            Matrix.multiplyMM(both, 0, projection, 0, view, 0)
            // A seamless tile is wider than the scan, and takes that much more room, so the surface keeps its size.
            val size = zoom.toDouble()
            val copies = 1 / (size * span)    // Across a side of the cube.
            val across = UvMap.across(size, span)
            glUniformMatrix4fv(at("uViewProjection"), 1, false, both, 0)
            glUniformMatrix3fv(at("uTurn"), 1, false, turned, 0)
            glUniform3fv(at("uLight"), 1, light, 0)
            val key = (if (lamp.spot) null else around?.sunColor) ?: floatArrayOf(2.7f, 2.6f, 2.45f)
            val strength = lamp.brightness / 100f
            val warm = lamp.warmth / 100f
            glUniform3f(at("uLightColor"), key[0] * strength * (1 + 0.35f * warm), key[1] * strength * (1 + 0.03f * warm),
                key[2] * strength * (1 - 0.45f * warm))
            val hard = lamp.hardness / 100f
            val far = Lamp.far(lamp.distance)
            val reach = far / max(0.001f, sqrt(light[0] * light[0] + light[1] * light[1] + light[2] * light[2]))
            val half = Math.toRadians((lamp.size + 5) / 2.0).toFloat()
            val front = far - DEPTHS[shape]
            glUniform1i(at("uSpot"), if (lamp.spot) 1 else 0)
            glUniform3f(at("uSpotPos"), light[0] * reach, light[1] * reach, light[2] * reach)
            glUniform2f(at("uCone"), cos(half), cos(half * (0.1f + 0.88f * hard)))
            glUniform1f(at("uSpotFall"), front * front)
            glUniform1f(at("uSoftLight"), (1 - hard) * 0.5f)
            glUniform1f(at("uAmbient"), lamp.ambient / 100f)
            glUniform1i(at("uRoom"), if (around != null) 1 else 0)
            glUniformMatrix3fv(at("uEnvTurn"), 1, false, spin, 0)
            if (around != null) glUniform3fv(at("uSH"), 9, around.matte, 0)
            glUniform1i(at("uEnv"), 4)
            glUniform3f(at("uEye"), x, y, distance)
            glUniform1f(at("uDepth"), depth)
            glUniform1f(at("uShine"), shine)
            glUniform1i(at("uLook"), look)
            val tint = tune
            val rows = tint.matrix()
            // OpenGL takes a matrix column by column.
            glUniformMatrix3fv(at("uTune"), 1, false, FloatArray(9) { rows[it % 3 * 4 + it / 3] }, 0)
            glUniform3f(at("uTuneAdd"), rows[3], rows[7], rows[11])
            glUniform1f(at("uSharp"), tint.sharpen)
            glUniform1i(at("uTiled"), if (tiled) 1 else 0)
            glUniform1i(at("uColor"), 0)
            glUniform1i(at("uNormal"), 1)
            glUniform1i(at("uHeight"), 2)
            glUniform1i(at("uRough"), 3)
            glUniform1f(at("uAcross"), across.toFloat())
            glUniform1f(at("uAspect"), shapeAspect.toFloat())
            // Relief shrinks together with the picture.
            glUniform1f(at("uLift"), (liftPerWidth / across).toFloat() * depth)
            glBindVertexArray(array)
            // Each part has its own place on the texture, so they are drawn one by one.
            val places = layouts.getOrNull(shape)
            var from = 0
            for ((i, part) in Models.parts(shape, shapeAspect).withIndex()) {
                val to = ends.getOrNull(i) ?: break
                val place = places?.getOrNull(i) ?: Place()
                val m = UvMap.matrix(shape, part, place, size, span, shapeAspect, tiled)
                glUniformMatrix3fv(at("uPlace"), 1, false, floatArrayOf(m[0].toFloat(), m[3].toFloat(), 0f,
                    m[1].toFloat(), m[4].toFloat(), 0f, m[2].toFloat(), m[5].toFloat(), 1f), 0)
                glUniform2f(at("uCross"), m[6].toFloat(), m[7].toFloat())
                // The mesh follows a blurrier copy of the heights the more of them lie across it.
                glUniform1f(at("uBlur"), max(0f, (if (shape == PLANE) 0.5f else 2f) + log2(max(0.001, copies * sqrt(place.area())).toFloat())))
                glDrawElements(GL_TRIANGLES, to - from, GL_UNSIGNED_INT, from * 4)
                from = to
            }
        }
    }
}
