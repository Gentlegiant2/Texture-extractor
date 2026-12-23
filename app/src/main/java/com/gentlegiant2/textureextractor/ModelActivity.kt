package com.gentlegiant2.textureextractor

import android.annotation.SuppressLint
import android.app.Activity
import android.graphics.Bitmap
import android.graphics.Color
import android.opengl.GLES30.*
import android.opengl.GLSurfaceView
import android.opengl.GLUtils
import android.opengl.Matrix
import android.os.Bundle
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10
import kotlin.concurrent.thread
import kotlin.math.atan
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.sin
import kotlin.math.tan

/** Shows a scan's color, normal, height and roughness maps on 3D shapes. */
class ModelActivity : Activity() {
    companion object {
        /** Intent flag: show the seamless tile. */
        const val TILED = "tiled"
        private const val PLANE = 2
        private const val SCENE = "scene"
        /** The surroundings in assets/env, after the built in plain light. */
        private val SCENES = listOf("plain", "studio", "park", "sunset", "warehouse")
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

        fun pixels(level: Int): ByteBuffer {
            var at = 152
            for (i in 0 until level) at += (width shr i) * (height shr i) * 4
            return data.duplicate().order(ByteOrder.nativeOrder()).apply { position(at) }
        }
    }

    private class Maps(val color: Bitmap, val normal: Bitmap, val rough: Bitmap, val height: ByteBuffer, val hw: Int, val hh: Int,
                       val aspect: Double, val liftPerWidth: Double, val tiled: Boolean)

    private lateinit var surface: GLSurfaceView
    private lateinit var note: TextView
    private val renderer by lazy {
        fun text(name: String) = assets.open(name).bufferedReader().use { it.readText() }
        Renderer(text("model.vert"), text("model.frag"), text("sky.vert"), text("sky.frag")) { problem ->
            runOnUiThread { note.text = problem }
        }
    }
    private var maps: Maps? = null
    private var shape = 1
    private var repeat = 1
    private var building = 0
    private var moveLight = false
    private var scene = 0
    private val shapeButtons = ArrayList<Button>()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val pad = (12 * resources.displayMetrics.density).toInt()
        surface = object : GLSurfaceView(this) {
            private var x = 0f
            private var y = 0f
            private var fingers = 0
            private var two = false
            private val pinch = ScaleGestureDetector(context, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
                override fun onScale(d: ScaleGestureDetector): Boolean {
                    renderer.distance = (renderer.distance / d.scaleFactor).coerceIn(1.9f, 8f)
                    requestRender()
                    return true
                }
            })

            @SuppressLint("ClickableViewAccessibility")
            override fun onTouchEvent(e: MotionEvent): Boolean {
                pinch.onTouchEvent(e)
                val count = e.pointerCount
                if (e.actionMasked == MotionEvent.ACTION_DOWN) two = false
                if (count > 1) two = true
                // The middle of the first two fingers.
                val mx = if (count > 1) (e.getX(0) + e.getX(1)) / 2 else e.x
                val my = if (count > 1) (e.getY(0) + e.getY(1)) / 2 else e.y
                // Skip the jump when a finger is added or lifted.
                if (e.actionMasked == MotionEvent.ACTION_MOVE && count == fingers) {
                    val dx = (mx - x) / width
                    val dy = (my - y) / width
                    // A finger left over after moving the view must not turn the shape.
                    if (count > 1) renderer.pan(dx, dy)
                    else if (!two) { if (moveLight) renderer.aimLight(dx * 4, dy * 4) else renderer.turn(dx * 4, dy * 4) }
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
        note = TextView(this).apply { textSize = 16f; setTextColor(Color.WHITE); setPadding(pad, pad, pad, pad); text = "Loading" }

        val shapes = Models.NAMES.mapIndexed { i, name -> button(name) {
            // The plane has only one side to look at, so start with that side towards the light.
            if ((i == PLANE) != (shape == PLANE)) if (i == PLANE) renderer.face(15f, -28f) else renderer.face(25f, 35f)
            shape = i
            renderer.recenter()
            rebuild()
        }.also { shapeButtons += it } }
        val look = button("Look: textured") {}.apply {
            setOnClickListener {
                renderer.look = (renderer.look + 1) % 3
                text = "Look: " + listOf("textured", "plain", "normals")[renderer.look]
                surface.requestRender()
            }
        }
        val drag = button("Drag: turn") {}.apply {
            setOnClickListener { moveLight = !moveLight; text = if (moveLight) "Drag: light" else "Drag: turn" }
        }
        val times = button("Repeat: 1x") {}.apply {
            setOnClickListener { repeat = if (repeat == 4) 1 else repeat * 2; text = "Repeat: ${repeat}x"; rebuild() }
        }
        val prefs = getSharedPreferences("settings", MODE_PRIVATE)
        scene = prefs.getInt(SCENE, 0).coerceIn(0, SCENES.size - 1)
        val around = button("Scene: ${SCENES[scene]}") {}.apply {
            setOnClickListener {
                scene = (scene + 1) % SCENES.size
                prefs.edit().putInt(SCENE, scene).apply()
                text = "Scene: ${SCENES[scene]}"
                surround()
            }
        }
        surround()
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            fitsSystemWindows = true
            setBackgroundColor(0xff17171a.toInt())
            addView(FrameLayout(context).apply {
                addView(surface, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
                addView(note, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
            // Relief at 100% and shine in the middle are what was measured.
            addView(slider("Relief", 300, 100, { "$it%" }) { renderer.depth = it / 100f })
            addView(slider("Shine", 100, 50, { if (it == 50) "as scanned" else "%+d".format(it * 2 - 100) }) { renderer.shine = (it - 50) / 50f })
            for (row in listOf(shapes, listOf(look, drag, times, around))) addView(LinearLayout(context).apply {
                for (b in row) addView(b, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        })
        load()
    }

    private fun button(label: String, action: () -> Unit) = Button(this).apply {
        text = label
        textSize = 13f
        setOnClickListener { action() }
    }

    private fun slider(name: String, top: Int, start: Int, show: (Int) -> String, set: (Int) -> Unit) = LinearLayout(this).apply {
        val pad = (12 * resources.displayMetrics.density).toInt()
        setPadding(pad, pad / 2, pad, pad / 2)
        val label = TextView(context).apply { setTextColor(Color.WHITE); text = "$name ${show(start)}" }
        addView(label, LinearLayout.LayoutParams(pad * 8, WRAP_CONTENT))
        addView(SeekBar(context).apply {
            max = top
            progress = start
            set(start)
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(s: SeekBar, v: Int, user: Boolean) { set(v); label.text = "$name ${show(v)}"; surface.requestRender() }
                override fun onStartTrackingTouch(s: SeekBar) {}
                override fun onStopTrackingTouch(s: SeekBar) {}
            })
        }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
    }

    /** Hands the chosen surrounding to the drawing thread. The files are small enough to read right here. */
    private fun surround() {
        val room = try {
            if (scene == 0) null else Surrounding(assets.open("env/${SCENES[scene]}.env").use { it.readBytes() })
        } catch (e: Exception) {
            note.text = "Could not load the scene: ${e.message ?: e}"
            return
        }
        surface.queueEvent { renderer.setSurrounding(room) }
        surface.requestRender()
    }

    private fun load() = thread {
        try {
            val r = ScanResult(File(intent.getStringExtra(ResultActivity.DIR)!!), intent.getBooleanExtra(TILED, false))
            val area = r.area(ScanResult.cropOn(this))
            val map = r.onMap(area)
            val color = r.texture(r.colorFile, area, 4096)
            val normal = r.texture(r.normalFile, map, 4096)
            val rough = r.texture(r.roughFile, map, 2048)
            // Heights only move the mesh, so a small averaged copy is enough. Row 0 is the bottom.
            val step = max(1, (max(map.width(), map.height()) + 1023) / 1024)
            val w = map.width() / step
            val h = map.height() / step
            val source = r.heights()
            val height = ByteBuffer.allocateDirect(w * h)
            for (y in h - 1 downTo 0) for (x in 0 until w) {
                var sum = 0L
                for (j in 0 until step) for (i in 0 until step)
                    sum += source.get((map.top + y * step + j) * r.mapWidth + map.left + x * step + i).toInt() and 0xffff
                height.put((sum / (step * step) / 257).toByte())
            }
            height.position(0)
            // Real size: the scan distance and the lens give millimeters per pixel.
            val widthMm = map.width() * r.mmPerMapPixel
            val m = Maps(color, normal, rough, height, w, h, area.width() / area.height().toDouble(), r.heightRangeMm / widthMm, r.tiled)
            runOnUiThread { maps = m; rebuild() }
        } catch (e: Exception) {
            runOnUiThread { note.text = "Could not load the maps: ${e.message ?: e}" }
        } catch (e: OutOfMemoryError) {
            runOnUiThread { note.text = "Not enough memory. Close other apps and try again" }
        }
    }

    private fun rebuild() {
        val m = maps ?: return
        shapeButtons.forEachIndexed { i, b -> b.isSelected = i == shape; b.alpha = if (i == shape) 1f else 0.6f }
        val id = ++building
        val index = shape
        val copies = repeat
        // At 1x, one copy of the texture spans one side of the cube.
        val across = repeat / 1.56
        val up = across * m.aspect
        thread {
            val mesh = Models.build(index, across, up, copies)
            runOnUiThread {
                if (id != building) return@runOnUiThread
                note.text = "Drag to turn, pinch to zoom, two fingers to move"
                surface.queueEvent {
                    if (!renderer.hasMaps) renderer.setMaps(m.color, m.normal, m.rough, m.height, m.hw, m.hh, m.tiled)
                    renderer.setMesh(mesh, across.toFloat(), up.toFloat(), (m.liftPerWidth / across).toFloat(), if (index == PLANE) 0.5f else 2f)
                }
                surface.requestRender()
            }
        }
    }

    override fun onResume() { super.onResume(); surface.onResume() }
    override fun onPause() { surface.onPause(); super.onPause() }

    /** Everything here except the plain settings runs on the drawing thread. */
    private class Renderer(private val vertex: String, private val fragment: String, private val skyVertex: String,
                           private val skyFragment: String, private val report: (String) -> Unit) : GLSurfaceView.Renderer {
        @Volatile var look = 0
        @Volatile var depth = 1f
        @Volatile var shine = 0f
        @Volatile var distance = 4.2f
        var hasMaps = false; private set
        private var tiled = false

        private val turn = FloatArray(16)
        init { face(25f, 35f) }
        private var lightX = -0.7f
        private var lightY = 0.75f
        private var panX = 0f
        private var panY = 0f
        private var room: Surrounding? = null
        private var yaw = 0f
        private var sky = 0
        private var envTexture = 0
        private var program = 0
        private var array = 0
        private val buffers = IntArray(2)
        private var count = 0
        private var aspect = 1f
        private var across = 1f
        private var up = 1f
        private var lift = 0f
        private var blur = 2f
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

        /** Moves the view, by a distance measured in screen widths. */
        @Synchronized fun pan(dx: Float, dy: Float) {
            // How wide the screen is at the shape's distance: 40 degrees across when upright.
            val wide = 2 * distance * tan(Math.toRadians(20.0)).toFloat() * max(1f, aspect)
            panX = (panX - dx * wide).coerceIn(-1.6f, 1.6f)
            panY = (panY + dy * wide).coerceIn(-1.6f, 1.6f)
        }

        @Synchronized fun recenter() { panX = 0f; panY = 0f }

        /** In a surrounding, dragging the light turns everything around the shape. */
        @Synchronized fun aimLight(dx: Float, dy: Float) {
            if (room != null) { yaw -= dx; return }
            lightX = (lightX + dx).coerceIn(-1.5f, 1.5f)
            lightY = (lightY - dy).coerceIn(-1.5f, 1.5f)
        }

        /** A tile repeats as it is. Other scans are mirrored every second time, so their edges meet. */
        fun setMaps(color: Bitmap, normal: Bitmap, rough: Bitmap, height: ByteBuffer, w: Int, h: Int, tile: Boolean) {
            hasMaps = true
            tiled = tile
            val wrap = if (tile) GL_REPEAT else GL_CLAMP_TO_EDGE
            // Kept, because Android may throw away everything on the graphics chip and ask for it again.
            pendingMaps = {
                val ids = IntArray(4)
                glGenTextures(4, ids, 0)
                val most = FloatArray(1)
                glGetFloatv(0x84FF, most, 0)     // Sharper textures at a slant, where supported.
                while (glGetError() != GL_NO_ERROR) { /* Not supported everywhere, and not needed. */ }
                for (i in 0..3) {
                    glActiveTexture(GL_TEXTURE0 + i)
                    glBindTexture(GL_TEXTURE_2D, ids[i])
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
            synchronized(this) { room = next; if (next != null) yaw = next.yaw }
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

        fun setMesh(mesh: Mesh, across: Float, up: Float, lift: Float, blur: Float) {
            this.blur = blur
            this.across = across
            this.up = up
            this.lift = lift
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
                val c = cos(yaw)
                val s = sin(yaw)
                floatArrayOf(c, 0f, -s, 0f, 1f, 0f, s, 0f, c).copyInto(spin)
                if (around != null) {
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
                glDrawArrays(GL_TRIANGLES, 0, 3)
                glEnable(GL_DEPTH_TEST)
            }
            glUseProgram(program)
            Matrix.perspectiveM(projection, 0, fov.toFloat(), aspect, 0.1f, 30f)
            Matrix.setLookAtM(view, 0, x, y, distance, x, y, 0f, 0f, 1f, 0f)
            Matrix.multiplyMM(both, 0, projection, 0, view, 0)
            glUniformMatrix4fv(at("uViewProjection"), 1, false, both, 0)
            glUniformMatrix3fv(at("uTurn"), 1, false, turned, 0)
            glUniform3fv(at("uLight"), 1, light, 0)
            glUniform3fv(at("uLightColor"), 1, around?.sunColor ?: floatArrayOf(2.7f, 2.6f, 2.45f), 0)
            glUniform1i(at("uRoom"), if (around != null) 1 else 0)
            glUniformMatrix3fv(at("uEnvTurn"), 1, false, spin, 0)
            if (around != null) glUniform3fv(at("uSH"), 9, around.matte, 0)
            glUniform1i(at("uEnv"), 4)
            glUniform2f(at("uRepeat"), across, up)
            glUniform1f(at("uLift"), lift * depth)
            glUniform3f(at("uEye"), x, y, distance)
            glUniform1f(at("uDepth"), depth)
            glUniform1f(at("uShine"), shine)
            glUniform1f(at("uBlur"), blur)
            glUniform1i(at("uLook"), look)
            glUniform1i(at("uTiled"), if (tiled) 1 else 0)
            glUniform1i(at("uColor"), 0)
            glUniform1i(at("uNormal"), 1)
            glUniform1i(at("uHeight"), 2)
            glUniform1i(at("uRough"), 3)
            glBindVertexArray(array)
            glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_INT, 0)
        }
    }
}
