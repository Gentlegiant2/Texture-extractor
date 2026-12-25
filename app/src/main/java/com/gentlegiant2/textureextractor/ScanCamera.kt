package com.gentlegiant2.textureextractor

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.ImageFormat
import android.graphics.SurfaceTexture
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics as CC
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.CaptureFailure
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.DngCreator
import android.hardware.camera2.TotalCaptureResult
import android.hardware.camera2.params.OutputConfiguration
import android.hardware.camera2.params.SessionConfiguration
import android.hardware.camera2.params.TonemapCurve
import android.media.ExifInterface
import android.media.Image
import android.media.ImageReader
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.util.Size
import android.view.Surface
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.nio.ByteOrder
import java.util.concurrent.Executor
import java.util.concurrent.Executors
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.pow
import kotlin.math.sqrt

/**
 * Runs the camera during a scan: watches for a steady pause, focuses, takes a RAW burst and saves the sharpest frames.
 * All camera state lives on one handler thread. File work happens on the saver thread.
 */
class ScanCamera(
    context: Context,
    private val texture: SurfaceTexture,
    private val dir: File,
    initial: ScanSetup,
    /** Shots from earlier in this scan, if the app was left and reopened. */
    earlier: List<Pair<Double, Double>>,
    /** Off, the scan is lit by the room alone. */
    flash: Boolean,
    private val listener: Listener,
) : SensorEventListener {

    /** Called on background threads. */
    interface Listener {
        fun onStatus(message: String, distanceCm: Double?, x: Double, y: Double)
        /** roomy: the room's light is much stronger than the flash, which spoils the shine and relief measurements. */
        fun onShot(shots: List<Pair<Double, Double>>, detail: Bitmap, roomy: Boolean)
        /** A sweep frame was saved. frames counts all of this scan's. */
        fun onSweep(frames: Int, x: Double, y: Double)
        /** The sweep stopped by itself. */
        fun onSweepEnd()
        fun onProblem(message: String)
        fun onFatal(message: String)
    }

    companion object {
        private const val LIT = 6
        private const val DARK = 3
        private const val KEEP = 3
        /** Farther than this, in cm, the flash is turned up where the phone allows it. */
        private const val BOOST_FROM = 20
        /** A flash-off frame this bright next to a lit one means the room's light is in charge. */
        private const val ROOMY = 0.55
        /** Tilted more than this, in degrees, no shot is taken by itself: too much would be out of focus. */
        private const val TILT_LIMIT = 15f
        private const val EXPOSURE_NS = 4_000_000L
        /** Without the flash, the longest time a photo takes. Longer would blur in the hand. */
        private const val HANDHELD_NS = 10_500_000L
        /** A first photo with more of it burnt out than this has a glossy surface under it. */
        private const val SHINY = 0.003
        /** How often a first photo is taken again with less light. */
        private const val MOST_DIMMING = 3
        private const val SWEEP = "sweep"
        private const val STREAM_NS = 33_333_333L    // The sweep streams 30 frames a second.
        private const val MIN_FREE_BYTES = 1_000_000_000L
        fun previewSize(cc: CC) = pick(cc, SurfaceTexture::class.java, 1440)
        private fun pick(cc: CC, type: Class<*>, target: Int): Size {
            val sizes = cc.get(CC.SCALER_STREAM_CONFIGURATION_MAP)!!.getOutputSizes(type)
            return best(sizes, target)
        }
        private fun best(sizes: Array<Size>, target: Int): Size {
            val fourThree = sizes.filter { it.width * 3 == it.height * 4 }.ifEmpty { sizes.toList() }
            return fourThree.minByOrNull { kotlin.math.abs(it.width - target) }!!
        }
    }

    private enum class Phase { IDLE, FOCUSING, BURST, SAVING }

    private class Frame(val image: Image, val result: TotalCaptureResult) {
        val lit get() = result.request.tag == "lit"
    }

    private class Burst(val manual: Boolean, val x: Double, val y: Double, val distance: Double?, val off: Level.Off?, val frames: Int) {
        val images = HashMap<Long, Image>()
        val results = ArrayList<TotalCaptureResult>()
        var failed = 0
        var spin = 0f
    }

    /** Changes once, when the height of a normal scan is set. */
    @Volatile var setup = initial
        set(value) {
            val before = boost(field)
            field = value
            if (before == boost(value)) return
            // The light changes, and the preview has to meter for it before the first shot.
            handler.post {
                val s = session
                if (closed || sweeping || s == null) return@post
                pauseUntil = SystemClock.elapsedRealtime() + 700
                guard { s.setRepeatingRequest(previewRequest(null), previewCallback, handler) }
            }
        }
    /** How far the phone is from the way this scan is held, and whether that way has been chosen. */
    @Volatile var off: Level.Off? = null
    @Volatile var offCounts = false
    private val mode = initial.mode
    private val manager = context.getSystemService(CameraManager::class.java)
    private val sensors = context.getSystemService(SensorManager::class.java)
    private val id = if (mode == ScanMode.CLOSE) findCloseLens() else "0"
    private val cc = manager.getCameraCharacteristics(id)
    private val strongest = if (Build.VERSION.SDK_INT >= 35) cc.get(CC.FLASH_TORCH_STRENGTH_MAX_LEVEL) ?: 1 else 1
    /** The torch level the phone uses when none is asked for. */
    private val usual = if (Build.VERSION.SDK_INT >= 35) cc.get(CC.FLASH_TORCH_STRENGTH_DEFAULT_LEVEL) ?: 1 else 1
    /** A lower level chosen for a glossy surface. It stays for the whole scan. */
    private var dimmed: Int? = null
    private var dimming = 0             // How often the light was lowered.
    private var flash = flash
    private val mainLens: String? = if (mode == ScanMode.CLOSE) null else findMainLens()
    private val focalPx = cc.get(CC.LENS_INTRINSIC_CALIBRATION)?.get(0)?.toDouble()?.takeIf { it > 0 }
        ?: if (mode == ScanMode.CLOSE) 1633.0 else 2829.0
    private val rawSize = cc.get(CC.SCALER_STREAM_CONFIGURATION_MAP)!!
        .getOutputSizes(ImageFormat.RAW_SENSOR).maxByOrNull { it.width.toLong() * it.height }!!
    private val smallSize = best(cc.get(CC.SCALER_STREAM_CONFIGURATION_MAP)!!.getOutputSizes(ImageFormat.YUV_420_888), 640)

    private val thread = HandlerThread("scan-camera").apply { start() }
    private val handler = Handler(thread.looper)
    private val executor = Executor { r -> if (!handler.post(r)) r.run() } // Still runs after closing, so a late camera gets closed.
    private val saver = Executors.newSingleThreadExecutor()
    private val rawReader = ImageReader.newInstance(rawSize.width, rawSize.height, ImageFormat.RAW_SENSOR, LIT + DARK + 1)
    private val smallReader = ImageReader.newInstance(smallSize.width, smallSize.height, ImageFormat.YUV_420_888, 3)

    private var previewSurface: Surface? = null
    private var device: CameraDevice? = null
    private var session: CameraCaptureSession? = null
    private var closed = false
    private var phase = Phase.IDLE
    private var burst: Burst? = null
    private var focusManual = false
    private var focusDeadline = 0L
    private var openedAt = 0L
    private var pauseUntil = 0L

    private val tracker = Tracker()
    private val shots = ArrayList(earlier)
    private var originX = earlier.lastOrNull()?.first ?: 0.0
    private var originY = earlier.lastOrNull()?.second ?: 0.0
    private var lastTrackX = 0.0
    private var lastTrackY = 0.0
    private var lostSinceShot = false
    private var stirred = false
    private var stillAt = 0L
    private var shotHere = false
    private var shotX = 0.0
    private var shotY = 0.0

    private var spin = 0f
    private var steadySince = 0L
    private var anchorX = 0.0
    private var anchorY = 0.0
    private var exposure = 0L
    private var iso = 0
    private var firstLight = 0.0         // Exposure time x ISO as first locked.
    private val sharpness = ArrayList<Double>()

    init {
        try {
            val before = JSONObject(File(dir, "scan.json").readText())
            if (!before.isNull("torch_level")) dimmed = before.getInt("torch_level")
        } catch (_: Exception) { }  // A new scan has no file yet.
    }

    @Volatile var auto = true
    @Volatile private var tapped = false

    fun shootNow() { tapped = true }

    /** The flash level for a height, or null to leave it as the phone has it. */
    private fun boost(s: ScanSetup) = if (strongest > 1 && s.distance > BOOST_FROM) strongest else null

    /** Turns the light on. Higher up it has to compete with the room's, so it is turned up. */
    private fun CaptureRequest.Builder.lightUp() {
        if (!flash) {
            set(CaptureRequest.FLASH_MODE, CameraMetadata.FLASH_MODE_OFF)
            return
        }
        set(CaptureRequest.FLASH_MODE, CameraMetadata.FLASH_MODE_TORCH)
        if (Build.VERSION.SDK_INT >= 35) level()?.let { set(CaptureRequest.FLASH_STRENGTH_LEVEL, it) }
    }

    private fun level() = dimmed ?: boost(setup)

    /** Switches the flash. Only before the first shot, because a scan never mixes the two. */
    fun useFlash(on: Boolean) {
        handler.post {
            if (closed || on == flash || shots.isNotEmpty() || phase == Phase.BURST || phase == Phase.SAVING) return@post
            flash = on
            // The light is another one now, so everything chosen for it starts over.
            exposure = 0L
            firstLight = 0.0
            dimmed = null
            dimming = 0
            val s = session ?: return@post
            if (phase == Phase.FOCUSING) { guard { releaseFocus() }; phase = Phase.IDLE }
            pauseUntil = SystemClock.elapsedRealtime() + 700
            guard { s.setRepeatingRequest(previewRequest(null), previewCallback, handler) }
        }
    }

    /** Lowers the light for a glossy surface: the torch where it has lower levels, otherwise the exposure. */
    private fun dim() {
        dimming++
        val now = level() ?: usual
        if (Build.VERSION.SDK_INT >= 35 && now > 1) {
            dimmed = now / 2
            guard { session?.setRepeatingRequest(previewRequest(null), previewCallback, handler) }
            pauseUntil = SystemClock.elapsedRealtime() + 700
        } else darken(4)
    }

    // ---- Shine sweep ----

    private class SweepShot(val x: Double, val y: Double, val distance: Double?, val speed: Double, val tracked: Boolean)
    private class Wanted(val shot: SweepShot, val result: TotalCaptureResult, val asked: Long)

    private val sweepStore = Sweep(dir, rawSize.width, rawSize.height)
    private var sweeping = false
    private var sweepStarting = false   // Asked for, not streaming yet.
    private var sweepTime = 0L
    private var sweepIso = 0
    private var sweepShare = 0.25       // Light in a sweep frame next to a photo.
    private var sweepWaiting = 0        // Frames picked but not saved yet.
    private var sweepAsked = 0L
    private var sweepX = 0.0
    private var sweepY = 0.0
    private var sweepFrames = 0
    private var sweepSeen = 0L          // Timestamp of the newest stream frame already judged.
    private val sweepImages = HashMap<Long, Image>()     // Pictures that arrived and are not judged yet.
    private val sweepWanted = HashMap<Long, Wanted>()    // Picked frames whose picture is still on its way.
    private var speed = 0.0             // cm per second
    private var lastStep = 0L
    private val filter = when (cc.get(CC.SENSOR_INFO_COLOR_FILTER_ARRANGEMENT)) {
        1 -> intArrayOf(1, 0, 2, 1)
        2 -> intArrayOf(1, 2, 0, 1)
        3 -> intArrayOf(2, 1, 1, 0)
        else -> intArrayOf(0, 1, 1, 2)
    }

    /** Turns the sweep on or off. It needs at least one saved photo, which sets the exposure and creates the folder. */
    fun sweep(on: Boolean) {
        handler.post {
            if (closed || on == (sweeping || sweepStarting)) return@post
            if (on && (!flash || exposure == 0L || !dir.exists())) { listener.onSweepEnd(); return@post }
            if (on) {
                // Close up the frames are four times darker than the photos, so reflections are not blown out. Higher up
                // the flash's reflection is far weaker and the frames can take more light. Blur also shrinks with
                // height, so the time can grow.
                val times = setup.distance / mode.distance
                sweepShare = (0.25 * times * times).coerceIn(0.25, 1.0)
                val total = exposure.toDouble() * iso * sweepShare
                val isoRange = cc.get(CC.SENSOR_INFO_SENSITIVITY_RANGE)!!
                sweepTime = minOf((1_000_000 * times.coerceAtLeast(1.0)).toLong(), exposure)
                sweepIso = isoRange.clamp((total / sweepTime).toInt())
                if (total / sweepTime < isoRange.lower) sweepTime = cc.get(CC.SENSOR_INFO_EXPOSURE_TIME_RANGE)!!.clamp((total / isoRange.lower).toLong())
                sweepX = 1e9
                sweepSeen = 0L
                // A focus lock meant for a photo would otherwise last the whole sweep.
                if (phase == Phase.FOCUSING) { guard { releaseFocus() }; phase = Phase.IDLE }
                sweepStarting = true
                saver.execute {
                    val n = try { sweepStore.prepare() } catch (e: Exception) { -1 }
                    handler.post {
                        if (n >= 0) beginSweep(n)
                        else { sweepStarting = false; listener.onProblem("Could not save the sweep"); listener.onSweepEnd() }
                    }
                }
            } else if (sweepStarting) sweepStarting = false
            else endSweep()
        }
    }

    private fun beginSweep(frames: Int) {
        if (closed || !sweepStarting) return
        // A photo still being taken holds the camera's buffers, so the stream waits for it.
        if (phase == Phase.BURST || phase == Phase.SAVING) { handler.postDelayed({ beginSweep(frames) }, 100); return }
        sweepStarting = false
        sweepFrames = frames
        sweeping = true
        guard { stream() }
    }

    private fun endSweep() {
        sweeping = false
        // The sweep moved the phone, so the next photo does not have to wait for more movement.
        shotHere = false
        tapped = false
        // Lets frames that are still on their way pass before a photo asks for its own.
        pauseUntil = SystemClock.elapsedRealtime() + 500
        dropUnmatched()
        if (!closed) guard { session?.setRepeatingRequest(previewRequest(null), previewCallback, handler) }
    }

    private fun dropUnmatched() {
        sweepImages.values.forEach { it.close() }
        sweepImages.clear()
        sweepWanted.clear()
        sweepWaiting = 0
    }

    /**
     * The sweep runs like a video: the light stays on and every frame has the same settings, so nothing blinks or
     * stutters. RAW frames are then picked out of the stream as the phone moves.
     */
    private fun stream() {
        val request = device!!.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW).apply {
            addTarget(previewSurface!!)
            addTarget(smallReader.surface)
            addTarget(rawReader.surface)
            setTag(SWEEP)
            set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE)
            set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF)
            set(CaptureRequest.CONTROL_AWB_MODE, CameraMetadata.CONTROL_AWB_MODE_AUTO)
            set(CaptureRequest.CONTROL_ZOOM_RATIO, 1f)
            set(CaptureRequest.SENSOR_EXPOSURE_TIME, sweepTime)
            set(CaptureRequest.SENSOR_SENSITIVITY, sweepIso)
            set(CaptureRequest.SENSOR_FRAME_DURATION, STREAM_NS)
            lightUp()
            // The frames are darker than the photos. This brightens the picture on screen only, never the RAW data.
            val modes = cc.get(CC.TONEMAP_AVAILABLE_TONE_MAP_MODES)
            if (modes?.contains(CameraMetadata.TONEMAP_MODE_CONTRAST_CURVE) == true) {
                set(CaptureRequest.TONEMAP_MODE, CameraMetadata.TONEMAP_MODE_CONTRAST_CURVE)
                set(CaptureRequest.TONEMAP_CURVE, brighter())
            } else cc.get(CC.CONTROL_POST_RAW_SENSITIVITY_BOOST_RANGE)?.let {
                set(CaptureRequest.CONTROL_POST_RAW_SENSITIVITY_BOOST, it.clamp((100 / sweepShare).toInt()))
            }
        }.build()
        session!!.setRepeatingRequest(request, previewCallback, handler)
    }

    /** Brighter by as much as the frames are darker than a photo, easing into white, then the usual screen curve. */
    private fun brighter(): TonemapCurve {
        val n = minOf(64, cc.get(CC.TONEMAP_MAX_CURVE_POINTS) ?: 64)
        val points = FloatArray(2 * n)
        for (i in 0 until n) {
            val x = (i / (n - 1.0)).pow(2.0)    // Closer together in the shadows, where the curve bends most.
            val gain = 1 / sweepShare
            val y = gain * x / (1 + (gain - 1) * x)
            points[2 * i] = x.toFloat()
            points[2 * i + 1] = (if (y <= 0.0031308) 12.92 * y else 1.055 * y.pow(1 / 2.4) - 0.055).coerceIn(0.0, 1.0).toFloat()
        }
        return TonemapCurve(points, points, points)
    }

    /** Judges one frame of the stream: keep it if the phone has moved on far enough, and not too fast. */
    private fun sweepStep(r: TotalCaptureResult, now: Long, wrongLens: Boolean) {
        if (r.request.tag != SWEEP) return
        val t = r.get(CaptureResult.SENSOR_TIMESTAMP) ?: return
        val full = sweepFrames >= Sweep.MOST
        if (full || dirFreeBytes() < MIN_FREE_BYTES / 2) {
            endSweep()
            listener.onProblem(if (full) "That's plenty of sweep frames" else "Storage is almost full, sweep stopped")
            listener.onSweepEnd()
            return
        }
        // Faster than this, the frames themselves are blurred.
        val tooFast = speed > setup.distance * 1.2
        listener.onStatus(when {
            wrongLens -> "Phone switched lens. Back up a little"
            !tracker.locked -> "Lost track. Slow down"
            tooFast -> "Too fast, not recording. Slow down"
            speed > setup.distance * 0.7 -> "Slower"
            else -> "Sweeping"
        }, distance, originX, originY)
        // A picked frame whose picture never came.
        sweepWanted.filterValues { now - it.asked > 1500 }.keys.toList().forEach {
            sweepWanted.remove(it)
            sweepWaiting = max(0, sweepWaiting - 1)
        }
        sweepSeen = t
        val far = hypot(originX - sweepX, originY - sweepY) > setup.brush * 0.45
        if (!wrongLens && !tooFast && sweepWaiting < 3 && (far || (!tracker.locked && now - sweepAsked > 250))) {
            val wanted = Wanted(SweepShot(originX, originY, distance, speed, tracker.locked), r, now)
            sweepX = originX
            sweepY = originY
            sweepAsked = now
            sweepWaiting++
            val image = sweepImages.remove(t)
            if (image != null) keep(image, wanted) else sweepWanted[t] = wanted
        }
        // Frames up to this one are judged, so their pictures are no longer needed.
        sweepImages.keys.filter { it <= t }.forEach { sweepImages.remove(it)?.close() }
    }

    private fun onStreamImage(image: Image) {
        val t = image.timestamp
        val wanted = sweepWanted.remove(t)
        when {
            wanted != null -> keep(image, wanted)
            t <= sweepSeen -> image.close()
            else -> {
                // Its result is not in yet. Never hold more than a few, or the camera stalls without free buffers.
                while (sweepImages.size >= 4) sweepImages.remove(sweepImages.keys.minOf { it })?.close()
                sweepImages[t] = image
            }
        }
    }

    private fun keep(image: Image, wanted: Wanted) {
        val t = image.timestamp
        val r = wanted.result
        val shot = wanted.shot
        saver.execute {
            var blown = -1f
            var problem: String? = null
            try {
                val plane = image.planes[0]
                val out = ByteArray(sweepStore.bytes)
                blown = NativeShrink.sweep(plane.buffer, plane.rowStride, rawSize.width, rawSize.height, filter, blackLevels, white.toFloat(), out)
                check(blown >= 0) { "unexpected picture format" }
                sweepStore.add(out, JSONObject()
                    .put("timestamp_ns", t).put("x_cm", shot.x).put("y_cm", shot.y)
                    .put("distance_cm", shot.distance ?: JSONObject.NULL)
                    .put("speed_cm_s", shot.speed).put("tracked", shot.tracked)
                    .put("exposure_ns", r.get(CaptureResult.SENSOR_EXPOSURE_TIME))
                    .put("iso", r.get(CaptureResult.SENSOR_SENSITIVITY))
                    .put("focus_diopters", r.get(CaptureResult.LENS_FOCUS_DISTANCE)?.toDouble())
                    .put("flash_state", r.get(CaptureResult.FLASH_STATE))
                    .put("blown", blown.toDouble()))
            } catch (e: Exception) {
                problem = "Could not save the sweep: ${e.message ?: e}"
            } finally {
                image.close()
            }
            handler.post {
                if (closed) return@post
                sweepWaiting = max(0, sweepWaiting - 1)
                if (problem != null) {
                    if (sweeping) { endSweep(); listener.onProblem(problem); listener.onSweepEnd() }
                    return@post
                }
                sweepFrames++
                // Only once per setting: the frames still on their way were taken with the old one.
                if (sweeping && blown > 0.03f && r.get(CaptureResult.SENSOR_SENSITIVITY) == sweepIso &&
                    sweepIso > cc.get(CC.SENSOR_INFO_SENSITIVITY_RANGE)!!.lower * 2) {
                    sweepIso /= 2
                    guard { stream() }
                }
                listener.onSweep(sweepFrames, shot.x, shot.y)
            }
        }
    }

    /** The rear camera, other than the main one, that focuses closest and can shoot RAW. */
    private fun findCloseLens(): String = manager.cameraIdList.filter { it != "0" }.mapNotNull {
        val c = manager.getCameraCharacteristics(it)
        val near = c.get(CC.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f
        val raw = CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_RAW in (c.get(CC.REQUEST_AVAILABLE_CAPABILITIES) ?: intArrayOf())
        if (c.get(CC.LENS_FACING) == CameraMetadata.LENS_FACING_BACK && raw && near >= 14f) it to near else null
    }.maxByOrNull { it.second }?.first ?: throw IllegalStateException("this phone has no close-up lens that apps can use")

    private fun findMainLens(): String? {
        val focal = cc.get(CC.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.firstOrNull() ?: return null
        return cc.physicalCameraIds.firstOrNull {
            try {
                val p = manager.getCameraCharacteristics(it)
                p.get(CC.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.firstOrNull() == focal &&
                    p.get(CC.SENSOR_INFO_PHYSICAL_SIZE) == cc.get(CC.SENSOR_INFO_PHYSICAL_SIZE)
            } catch (e: Exception) { false }
        }
    }

    // ---- Opening and closing ----

    @SuppressLint("MissingPermission")
    fun open() {
        sensors.getDefaultSensor(Sensor.TYPE_GYROSCOPE)?.let {
            sensors.registerListener(this, it, SensorManager.SENSOR_DELAY_GAME, handler)
        }
        rawReader.setOnImageAvailableListener({ onRaw(it) }, handler)
        smallReader.setOnImageAvailableListener({ onSmall(it) }, handler)
        try {
            manager.openCamera(id, executor, object : CameraDevice.StateCallback() {
                override fun onOpened(camera: CameraDevice) {
                    if (closed) { camera.close(); return }
                    device = camera
                    guard { startSession(camera) }
                }
                override fun onDisconnected(camera: CameraDevice) {
                    camera.close()
                    if (!closed) listener.onFatal("Another app took the camera")
                }
                override fun onError(camera: CameraDevice, error: Int) {
                    camera.close()
                    if (!closed) listener.onFatal("Camera error $error")
                }
            })
        } catch (e: Exception) {
            listener.onFatal("Could not open the camera: ${e.message}")
        }
    }

    fun close() {
        sensors.unregisterListener(this)
        handler.post {
            closed = true
            try { device?.close() } catch (_: Exception) { }
            burst?.images?.values?.forEach { it.close() }
            burst = null
            dropUnmatched()
            smallReader.close()
            // Frames still being written must outlive the camera, so the RAW reader closes last.
            saver.execute { rawReader.close() }
            saver.shutdown()
            previewSurface?.release()
            thread.quitSafely()
        }
    }

    /** The camera can vanish between any two calls, so failures here must not crash the app. */
    private fun guard(block: () -> Unit) {
        try { block() } catch (e: Exception) { if (!closed) listener.onFatal("Camera stopped: ${e.message ?: e}") }
    }

    private fun startSession(camera: CameraDevice) {
        val size = previewSize(cc)
        texture.setDefaultBufferSize(size.width, size.height)
        val preview = Surface(texture)
        previewSurface = preview
        val outputs = listOf(preview, smallReader.surface, rawReader.surface).map { OutputConfiguration(it) }
        camera.createCaptureSession(SessionConfiguration(SessionConfiguration.SESSION_REGULAR, outputs, executor,
            object : CameraCaptureSession.StateCallback() {
                override fun onConfigured(s: CameraCaptureSession) {
                    if (closed) return
                    session = s
                    openedAt = SystemClock.elapsedRealtime()
                    guard { s.setRepeatingRequest(previewRequest(null), previewCallback, handler) }
                }
                override fun onConfigureFailed(s: CameraCaptureSession) =
                    listener.onFatal("The phone refused this camera setup")
            }))
    }

    private fun previewRequest(trigger: Int?): CaptureRequest =
        device!!.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW).apply {
            addTarget(previewSurface!!)
            addTarget(smallReader.surface)
            set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE)
            set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_ON)
            set(CaptureRequest.CONTROL_ZOOM_RATIO, 1f)
            lightUp()
            trigger?.let { set(CaptureRequest.CONTROL_AF_TRIGGER, it) }
        }.build()

    // ---- Watching for a good moment ----

    override fun onSensorChanged(e: SensorEvent) {
        val v = sqrt(e.values[0] * e.values[0] + e.values[1] * e.values[1] + e.values[2] * e.values[2])
        spin = max(v, spin * 0.9f)
        burst?.let { it.spin = max(it.spin, v) }
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    private fun onSmall(reader: ImageReader) {
        val image = try { reader.acquireLatestImage() } catch (e: Exception) { null } ?: return
        image.use {
            if (closed) return
            val plane = it.planes[0]
            val sx = it.width / Tracker.W
            val sy = it.height / Tracker.H
            val row = ByteArray(it.width)
            val luma = FloatArray(Tracker.W * Tracker.H)
            for (y in 0 until Tracker.H * sy) {
                plane.buffer.position(y * plane.rowStride)
                plane.buffer.get(row, 0, it.width)
                val o = y / sy * Tracker.W
                for (x in 0 until Tracker.W * sx) luma[o + x / sx] += (row[x].toInt() and 0xff).toFloat()
            }
            for (i in luma.indices) luma[i] /= (sx * sy).toFloat()
            tracker.update(luma)
            if (!tracker.locked) lostSinceShot = true
        }
    }

    private var distance: Double? = null

    private val previewCallback = object : CameraCaptureSession.CaptureCallback() {
        override fun onCaptureCompleted(s: CameraCaptureSession, q: CaptureRequest, r: TotalCaptureResult) {
            if (!closed) guard { step(r) }
        }
    }

    private fun step(r: TotalCaptureResult) {
        val now = SystemClock.elapsedRealtime()
        distance = r.get(CaptureResult.LENS_FOCUS_DISTANCE)?.takeIf { it > 0.05f }?.let { 100.0 / it }

        // Sensor axes to screen axes: the sensor sits a quarter turn from the upright screen.
        val cmPerPx = (distance ?: setup.distance) / (focalPx / rawSize.width * Tracker.W)
        originX += (tracker.y - lastTrackY) * cmPerPx
        originY += (tracker.x - lastTrackX) * cmPerPx
        val moving = hypot(tracker.x - lastTrackX, tracker.y - lastTrackY) * cmPerPx * 1000 / (now - lastStep).coerceIn(5L, 1000L)
        speed += (moving - speed) * 0.3
        lastStep = now
        lastTrackX = tracker.x
        lastTrackY = tracker.y

        // Judge drift from where the pause began, because frame to frame readings jitter on low contrast surfaces.
        val drifted = hypot(originX - anchorX, originY - anchorY) > 1.1 * cmPerPx
        val still = spin < 0.08f && !drifted
        if (!still) {
            steadySince = 0L
            anchorX = originX
            anchorY = originY
        } else if (steadySince == 0L) steadySince = now
        // A real move lasts longer than the buzz after a shot.
        if (still) stillAt = now else if (now - stillAt > 250) stirred = true
        val steady = steadySince != 0L && now - steadySince > 200
        val step = setup.step * (distance ?: setup.distance) / setup.distance
        val moved = !shotHere || (lostSinceShot && stirred) || hypot(originX - shotX, originY - shotY) > step

        val lens = r.get(CaptureResult.LOGICAL_MULTI_CAMERA_ACTIVE_PHYSICAL_ID)
        val wrongLens = mainLens != null && lens != null && lens != mainLens
        if (sweeping) { sweepStep(r, now, wrongLens); return }
        val crooked = offCounts && (off?.tilt ?: 0f) > TILT_LIMIT
        val message = when {
            phase == Phase.FOCUSING -> "Focusing, hold still"
            phase == Phase.BURST -> "Shooting, hold still"
            wrongLens -> "Phone switched lens. Back up a little"
            crooked && phase == Phase.IDLE -> "Tilted. Level the phone"
            !moved -> "Move a little"
            phase == Phase.SAVING -> "Saving"
            !steady -> "Hold still"
            else -> "Ready"
        }
        listener.onStatus(message, distance, originX, originY)

        when (phase) {
            Phase.IDLE -> {
                val manual = tapped
                val ae = r.get(CaptureResult.CONTROL_AE_STATE)
                val exposed = ae == CameraMetadata.CONTROL_AE_STATE_CONVERGED ||
                    ae == CameraMetadata.CONTROL_AE_STATE_FLASH_REQUIRED || now - openedAt > 3000
                if (wrongLens || !exposed || now < pauseUntil || sweepStarting) return
                if (!manual && !(auto && steady && moved && !crooked)) return
                tapped = false
                if (dirFreeBytes() < MIN_FREE_BYTES) {
                    pauseUntil = now + 3000
                    listener.onProblem("Less than 1 GB of storage left. Delete old scans first")
                    return
                }
                phase = Phase.FOCUSING
                focusManual = manual
                focusDeadline = now + 1500
                session!!.capture(previewRequest(CameraMetadata.CONTROL_AF_TRIGGER_START), null, handler)
            }
            Phase.FOCUSING -> {
                val af = r.get(CaptureResult.CONTROL_AF_STATE)
                val focused = af == CameraMetadata.CONTROL_AF_STATE_FOCUSED_LOCKED
                val late = now > focusDeadline
                when {
                    focused && ((still && now - steadySince > 100) || focusManual) -> shoot(r)
                    late && focusManual -> shoot(r)
                    late -> {
                        releaseFocus()
                        phase = Phase.IDLE
                        pauseUntil = now + 500
                        if (!focused) listener.onProblem("Could not focus. Try a bit farther away")
                    }
                }
            }
            else -> {}
        }
    }

    private fun dirFreeBytes(): Long = generateSequence(dir) { it.parentFile }.first { it.exists() }.usableSpace

    private fun releaseFocus() {
        session!!.capture(previewRequest(CameraMetadata.CONTROL_AF_TRIGGER_CANCEL), null, handler)
    }

    // ---- Shooting ----

    private fun lockExposure(r: TotalCaptureResult) {
        val total = (r.get(CaptureResult.SENSOR_EXPOSURE_TIME) ?: 10_000_000L).toDouble() *
            (r.get(CaptureResult.SENSOR_SENSITIVITY) ?: 100)
        val isoRange = cc.get(CC.SENSOR_INFO_SENSITIVITY_RANGE)!!
        val timeRange = cc.get(CC.SENSOR_INFO_EXPOSURE_TIME_RANGE)!!
        var time = EXPOSURE_NS.toDouble()
        // Prefer a short exposure. Lengthen it only when the ISO would get very noisy, shorten it in bright light.
        if (total / time > 1600) time = (total / 1600).coerceAtMost(10_000_000.0)
        if (total / time < isoRange.lower) time = total / isoRange.lower
        exposure = timeRange.clamp(time.toLong())
        iso = isoRange.clamp((total / exposure).toInt())
        // By the room's light alone, stay close to what the camera chose: its times don't flicker with the lamps.
        // Halving them keeps that, and keeps the hand from blurring the picture.
        if (!flash) {
            var t = (r.get(CaptureResult.SENSOR_EXPOSURE_TIME) ?: 10_000_000L).toDouble()
            while (t > HANDHELD_NS && total / (t / 2) <= isoRange.upper) t /= 2
            exposure = timeRange.clamp(t.toLong())
            iso = isoRange.clamp((total / exposure).toInt())
        }
        firstLight = exposure.toDouble() * iso
    }

    /** Darkens the shots that follow, by ISO while it can go lower, then by time. Never below a part of the first. */
    private fun darken(part: Int = 3) {
        val light = exposure.toDouble() * iso * 0.7
        if (firstLight == 0.0 || light < firstLight / part) return
        val least = cc.get(CC.SENSOR_INFO_SENSITIVITY_RANGE)!!.lower
        if (light / exposure >= least) iso = (light / exposure).toInt()
        else {
            iso = least
            exposure = cc.get(CC.SENSOR_INFO_EXPOSURE_TIME_RANGE)!!.clamp((light / least).toLong())
        }
    }

    private fun rawRequest(tag: Any, flash: Int, time: Long, sensitivity: Int): CaptureRequest =
        device!!.createCaptureRequest(CameraDevice.TEMPLATE_MANUAL).apply {
            addTarget(rawReader.surface)
            setTag(tag)
            set(CaptureRequest.CONTROL_MODE, CameraMetadata.CONTROL_MODE_AUTO)
            set(CaptureRequest.CONTROL_ENABLE_ZSL, false)
            // The manual template turns white balance off, which leaves the RAW files without a white point.
            set(CaptureRequest.CONTROL_AWB_MODE, CameraMetadata.CONTROL_AWB_MODE_AUTO)
            set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF)
            // Same focus mode as the preview, so the focus lock carries over.
            set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE)
            set(CaptureRequest.CONTROL_ZOOM_RATIO, 1f)
            set(CaptureRequest.SENSOR_EXPOSURE_TIME, time)
            set(CaptureRequest.SENSOR_SENSITIVITY, sensitivity)
            if (flash == CameraMetadata.FLASH_MODE_TORCH) lightUp() else set(CaptureRequest.FLASH_MODE, flash)
            set(CaptureRequest.STATISTICS_LENS_SHADING_MAP_MODE, CameraMetadata.STATISTICS_LENS_SHADING_MAP_MODE_ON)
        }.build()

    private fun shoot(r: TotalCaptureResult) {
        if (exposure == 0L) lockExposure(r)
        val lights = if (flash) DARK else 0
        val b = Burst(focusManual, originX, originY, distance, off, LIT + lights)
        burst = b
        phase = Phase.BURST

        fun raw(tag: String, flash: Int) = rawRequest(tag, flash, exposure, iso)

        val lit = raw("lit", CameraMetadata.FLASH_MODE_TORCH)
        val dark = raw("dark", CameraMetadata.FLASH_MODE_OFF)
        session!!.captureBurst(List(LIT) { lit } + List(lights) { dark }, object : CameraCaptureSession.CaptureCallback() {
            override fun onCaptureCompleted(s: CameraCaptureSession, q: CaptureRequest, res: TotalCaptureResult) {
                b.results += res
                finishIfComplete(b)
            }
            override fun onCaptureFailed(s: CameraCaptureSession, q: CaptureRequest, f: CaptureFailure) {
                b.failed++
                finishIfComplete(b)
            }
        }, handler)
        handler.postDelayed({ if (!closed && burst === b) finish(b) }, 3000)
    }

    private fun onRaw(reader: ImageReader) {
        val image = try { reader.acquireNextImage() } catch (e: Exception) { null } ?: return
        val b = burst
        if (!closed && b == null && sweeping) {
            onStreamImage(image)
            return
        }
        if (closed || b == null) { image.close(); return }
        b.images[image.timestamp] = image
        finishIfComplete(b)
    }

    private fun finishIfComplete(b: Burst) {
        if (burst === b && b.results.size + b.failed >= b.frames && b.images.size + b.failed >= b.frames) finish(b)
    }

    private fun finish(b: Burst) {
        burst = null
        phase = Phase.SAVING
        guard { releaseFocus() }
        val frames = b.results.mapNotNull { r ->
            r.get(CaptureResult.SENSOR_TIMESTAMP)?.let { b.images.remove(it) }?.let { Frame(it, r) }
        }
        b.images.values.forEach { it.close() }
        val number = shots.size + 1
        val typical = sharpness.sorted().let { if (it.size >= 3) it[it.size / 2] else null }
        val lens = JSONObject()
        if (number == 1) describeScan(lens)
        // Only the first photo can change the light, so that all of a scan is lit the same.
        val mayDim = flash && number == 1 && dimming < MOST_DIMMING &&
            ((level() ?: usual) > 1 || exposure.toDouble() * iso * 0.7 >= firstLight / 4)
        saver.execute {
            val outcome = try {
                save(b, frames, number, typical, if (number == 1) lens else null, mayDim)
            } catch (e: Exception) {
                // Leave no half-written position behind.
                dir.listFiles { f -> f.name.startsWith("p%03d_".format(number)) }?.forEach { it.delete() }
                Outcome(problem = "Could not save: ${e.message ?: e}")
            } finally {
                frames.forEach { it.image.close() }
            }
            handler.post { if (!closed) done(b, outcome) }
        }
    }

    private class Outcome(val problem: String? = null, val sharpness: Double = 0.0, val clipped: Double = 0.0,
                          val detail: Bitmap? = null, val roomy: Boolean = false, val shiny: Boolean = false)

    private fun done(b: Burst, o: Outcome) {
        phase = Phase.IDLE
        pauseUntil = SystemClock.elapsedRealtime() + 300
        if (o.problem != null) { listener.onProblem(o.problem); return }
        if (o.shiny) {
            dim()
            // A shot asked for by hand is taken again by itself.
            if (b.manual) tapped = true
            listener.onProblem("Glossy surface: less light, taking that again")
            return
        }
        sharpness += o.sharpness
        shots += b.x to b.y
        shotHere = true
        shotX = b.x
        shotY = b.y
        lostSinceShot = false
        stirred = false
        // Pure white loses detail and color. The flash's reflection on a shiny surface is small, so react early.
        if (o.clipped > SHINY) darken()
        listener.onShot(ArrayList(shots), o.detail!!, o.roomy)
    }

    // ---- Checking and saving (saver thread) ----

    private class Look(val brightness: Double, val clipped: Double, val sharpness: Double)

    private fun save(b: Burst, frames: List<Frame>, number: Int, typical: Double?, lens: JSONObject?, mayDim: Boolean): Outcome {
        val lit = frames.filter { it.lit }.map { it to look(it.image) }.sortedByDescending { it.second.sharpness }
        if (lit.isEmpty()) return Outcome(problem = "The camera dropped that shot. Try again")
        val best = lit.first().second
        val blur = b.spin * exposure / 1e9 * focalPx
        if (!b.manual && (blur > 2 || (typical != null && best.sharpness < typical * 0.3))) {
            return Outcome(problem = "Too blurry, skipped. Hold still, or tap to force a shot")
        }

        // The flash's reflection burns a hole into a glossy surface. Nothing is saved, the shot is taken again dimmer.
        if (mayDim && best.clipped > SHINY) return Outcome(shiny = true)

        if (!dir.exists() && !dir.mkdirs()) return Outcome(problem = "Could not create the scan folder")
        lens?.let { File(dir, "scan.json").writeText(it.toString(2)) }
        val files = JSONArray()
        lit.take(KEEP).forEachIndexed { i, (f, look) -> files.put(write(f, look, "p%03d_lit%d.dng".format(number, i + 1))) }
        // The last flash-off frame shows the room light alone, which the normals step can subtract.
        var roomy = false
        frames.lastOrNull { !it.lit && it.result.get(CaptureResult.FLASH_STATE) != CameraMetadata.FLASH_STATE_FIRED }?.let {
            val look = look(it.image)
            roomy = look.brightness > best.brightness * ROOMY
            if (look.brightness > best.brightness * 0.02) files.put(write(it, look, "p%03d_dark.dng".format(number)))
        }
        File(dir, "shots.jsonl").appendText(JSONObject()
            .put("position", number).put("x_cm", b.x).put("y_cm", b.y)
            .put("distance_cm", b.distance ?: JSONObject.NULL)
            .put("blur_px", blur).put("manual", b.manual)
            .put("tilt_deg", b.off?.tilt?.toDouble() ?: JSONObject.NULL).put("twist_deg", b.off?.twist?.toDouble() ?: JSONObject.NULL).put("frames", files).toString() + "\n")
        return Outcome(sharpness = best.sharpness, clipped = best.clipped, detail = detail(lit.first().first.image), roomy = roomy)
    }

    private fun write(f: Frame, look: Look, name: String): JSONObject {
        DngCreator(cc, f.result).use { dng ->
            dng.setOrientation(ExifInterface.ORIENTATION_ROTATE_90)
            File(dir, name).outputStream().buffered(1 shl 20).use { dng.writeImage(it, f.image) }
        }
        val r = f.result
        return JSONObject().put("file", name)
            .put("timestamp_ns", r.get(CaptureResult.SENSOR_TIMESTAMP))
            .put("exposure_ns", r.get(CaptureResult.SENSOR_EXPOSURE_TIME))
            .put("iso", r.get(CaptureResult.SENSOR_SENSITIVITY))
            .put("focus_diopters", r.get(CaptureResult.LENS_FOCUS_DISTANCE)?.toDouble())
            .put("flash_state", r.get(CaptureResult.FLASH_STATE))
            .put("brightness", look.brightness).put("clipped", look.clipped).put("sharpness", look.sharpness)
    }

    private fun describeScan(o: JSONObject) {
        fun floats(v: FloatArray?) = JSONArray().also { a -> v?.forEach { a.put(it.toDouble()) } }
        o.put("flash", flash).put("torch_level", level().takeIf { flash } ?: JSONObject.NULL).put("torch_max", strongest)
            .put("torch_usual", usual)
        o.put("mode", mode.name).put("height_cm", setup.distance).put("camera", id).put("lens", mainLens ?: JSONObject.NULL)
            .put("width", rawSize.width).put("height", rawSize.height)
            .put("intrinsics", floats(cc.get(CC.LENS_INTRINSIC_CALIBRATION)))
            .put("distortion", floats(cc.get(CC.LENS_DISTORTION)))
            .put("white_level", cc.get(CC.SENSOR_INFO_WHITE_LEVEL))
            .put("color_filter", cc.get(CC.SENSOR_INFO_COLOR_FILTER_ARRANGEMENT))
            .put("sensor_orientation", cc.get(CC.SENSOR_ORIENTATION))
    }

    private val white = (cc.get(CC.SENSOR_INFO_WHITE_LEVEL) ?: 1023).toDouble()
    private val blackLevels = FloatArray(4) { (cc.get(CC.SENSOR_BLACK_LEVEL_PATTERN)?.getOffsetForIndex(it and 1, it shr 1) ?: 0).toFloat() }
    private val black = cc.get(CC.SENSOR_BLACK_LEVEL_PATTERN)?.let {
        (it.getOffsetForIndex(0, 0) + it.getOffsetForIndex(1, 0) + it.getOffsetForIndex(0, 1) + it.getOffsetForIndex(1, 1)) / 4.0
    } ?: 0.0

    /** Copies a centered square out of a RAW image. */
    private fun crop(image: Image, size: Int): ShortArray {
        val plane = image.planes[0]
        val data = plane.buffer.duplicate().order(ByteOrder.LITTLE_ENDIAN).asShortBuffer()
        val x0 = (image.width - size) / 4 * 2
        val y0 = (image.height - size) / 4 * 2
        val out = ShortArray(size * size)
        for (y in 0 until size) {
            data.position((y0 + y) * (plane.rowStride / 2) + x0)
            data.get(out, y * size, size)
        }
        return out
    }

    private fun look(image: Image): Look {
        val n = 1024
        val c = crop(image, n)
        var sum = 0.0
        var edges = 0.0
        var clipped = 0
        val limit = white * 0.98
        for (y in 0 until n - 2) for (x in 0 until n - 2) {
            val i = y * n + x
            val v = c[i].toInt() and 0xffff
            // Pixels two apart share the same color filter.
            val dx = (c[i + 2].toInt() and 0xffff) - v
            val dy = (c[i + 2 * n].toInt() and 0xffff) - v
            sum += v
            edges += (dx * dx + dy * dy).toDouble()
            if (v >= limit) clipped++
        }
        val count = (n - 2).toDouble() * (n - 2)
        val mean = max(sum / count - black, 1.0)
        return Look(mean / (white - black), clipped / count, edges / count / (mean * mean))
    }

    /** A gray, contrast-stretched close-up of the middle, so the user can judge sharpness. */
    private fun detail(image: Image): Bitmap {
        val n = 480
        val half = n / 2
        val c = crop(image, n)
        val gray = IntArray(half * half) { k ->
            val i = k / half * 2 * n + k % half * 2
            (c[i].toInt() and 0xffff) + (c[i + 1].toInt() and 0xffff) + (c[i + n].toInt() and 0xffff) + (c[i + n + 1].toInt() and 0xffff)
        }
        val sorted = gray.sortedArray()
        val lo = sorted[sorted.size / 100]
        val hi = max(sorted[sorted.size * 99 / 100], lo + 1)
        val pixels = IntArray(half * half)
        for (y in 0 until half) for (x in 0 until half) {
            val v = ((gray[y * half + x] - lo) * 255 / (hi - lo)).coerceIn(0, 255)
            // Turn it upright: sensor (x, y) lands at screen (half - 1 - y, x).
            pixels[x * half + half - 1 - y] = (0xff shl 24) or (v shl 16) or (v shl 8) or v
        }
        return Bitmap.createBitmap(pixels, half, half, Bitmap.Config.ARGB_8888)
    }
}
