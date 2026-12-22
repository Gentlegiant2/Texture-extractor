package com.gentlegiant2.textureextractor

import android.annotation.SuppressLint
import android.app.ActivityManager
import android.content.Context
import android.graphics.ImageFormat
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics as CC
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.CaptureFailure
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.hardware.camera2.params.OutputConfiguration
import android.hardware.camera2.params.SessionConfiguration
import android.media.Image
import android.media.ImageReader
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.util.Size
import java.nio.ByteOrder
import java.util.concurrent.CompletableFuture
import java.util.concurrent.TimeUnit
import kotlin.math.min

/** Lists what each rear camera claims to support, then takes real RAW shots to verify it. */
class CameraCheck(private val context: Context, private val log: (String) -> Unit) {
    private val manager = context.getSystemService(CameraManager::class.java)

    private class Target(val openId: String, val physicalId: String?, val cc: CC) {
        val name get() = if (physicalId == null) "Camera $openId" else "Camera $openId, lens $physicalId"
    }

    fun run() {
        val memory = ActivityManager.MemoryInfo()
        context.getSystemService(ActivityManager::class.java).getMemoryInfo(memory)
        log("${Build.MANUFACTURER} ${Build.MODEL}, Android ${Build.VERSION.RELEASE}")
        log("Memory ${memory.totalMem / 1_000_000} MB, chip ${Build.SOC_MODEL}")
        log("Camera ids: ${manager.cameraIdList.joinToString()}")

        val targets = findTargets()
        for (t in targets) {
            log("\n=== ${t.name} ===")
            try { describe(t.cc) } catch (e: Exception) { log("Could not read specs: $e") }
            rawSize(t.cc, false)?.let { attempt("RAW test") { shoot(t, it, false) } }
            rawSize(t.cc, true)?.let { attempt("Full resolution RAW test") { shoot(t, it, true) } }
        }
    }

    private fun attempt(title: String, block: () -> Unit) {
        log("-- $title --")
        try { block() } catch (e: Exception) { log("FAILED: ${e.cause ?: e}") }
    }

    private fun findTargets(): List<Target> {
        val listed = manager.cameraIdList.toList()
        // Some phones answer for lenses they leave out of the official list.
        val ids = (listed + (0..9).map { it.toString() }).distinct()
        val found = ArrayList<Target>()
        for (id in ids) {
            val cc = try { manager.getCameraCharacteristics(id) } catch (e: Exception) { continue }
            if (cc.get(CC.LENS_FACING) != CameraMetadata.LENS_FACING_BACK) continue
            found += Target(id, null, cc)
            for (p in cc.physicalCameraIds) {
                if (p in listed) continue
                try { found += Target(id, p, manager.getCameraCharacteristics(p)) } catch (_: Exception) { }
            }
        }
        return found
    }

    private fun rawSize(cc: CC, full: Boolean): Size? {
        val key = if (full) CC.SCALER_STREAM_CONFIGURATION_MAP_MAXIMUM_RESOLUTION else CC.SCALER_STREAM_CONFIGURATION_MAP
        val map = cc.get(key) ?: return null
        val sizes = (map.getOutputSizes(ImageFormat.RAW_SENSOR) ?: emptyArray()) +
            (map.getHighResolutionOutputSizes(ImageFormat.RAW_SENSOR) ?: emptyArray())
        return sizes.maxByOrNull { it.width.toLong() * it.height }
    }

    private fun mp(s: Size) = "$s (%.1f MP)".format(s.width.toLong() * s.height / 1e6)

    private fun describe(cc: CC) {
        val caps = cc.get(CC.REQUEST_AVAILABLE_CAPABILITIES) ?: intArrayOf()
        fun has(c: Int) = if (c in caps) "yes" else "no"
        log("Lens: ${cc.get(CC.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.joinToString()} mm, " +
            "f/${cc.get(CC.LENS_INFO_AVAILABLE_APERTURES)?.joinToString()}")
        log("Sensor: ${cc.get(CC.SENSOR_INFO_PHYSICAL_SIZE)} mm")
        log("RAW: ${rawSize(cc, false)?.let(::mp) ?: "no"}")
        log("Full resolution RAW: ${rawSize(cc, true)?.let(::mp) ?: "no"}")
        log("Manual exposure: ${has(CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR)}")
        log("Manual white balance: ${has(CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_POST_PROCESSING)}")
        val near = cc.get(CC.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f
        log("Closest focus: " + if (near > 0f) "%.1f cm".format(100 / near) else "fixed or unknown")
        log("Focus calibration: " + when (cc.get(CC.LENS_INFO_FOCUS_DISTANCE_CALIBRATION)) {
            CameraMetadata.LENS_INFO_FOCUS_DISTANCE_CALIBRATION_CALIBRATED -> "calibrated"
            CameraMetadata.LENS_INFO_FOCUS_DISTANCE_CALIBRATION_APPROXIMATE -> "approximate"
            else -> "uncalibrated"
        })
        log("ISO range: ${cc.get(CC.SENSOR_INFO_SENSITIVITY_RANGE)}")
        log("Exposure range (ns): ${cc.get(CC.SENSOR_INFO_EXPOSURE_TIME_RANGE)}")
        log("Flash: ${cc.get(CC.FLASH_INFO_AVAILABLE)}")
        log("Intrinsics: ${cc.get(CC.LENS_INTRINSIC_CALIBRATION)?.joinToString() ?: "not given"}")
        log("Distortion: ${cc.get(CC.LENS_DISTORTION)?.joinToString() ?: "not given"}")
    }

    private class Shot(val result: TotalCaptureResult, val brightness: Double)

    @SuppressLint("MissingPermission")
    private fun shoot(t: Target, size: Size, full: Boolean) {
        val worker = HandlerThread("camera").apply { start() }
        val handler = Handler(worker.looper)
        val executor = java.util.concurrent.Executor { handler.post(it) }
        val reader = ImageReader.newInstance(size.width, size.height, ImageFormat.RAW_SENSOR, 2)
        var device: CameraDevice? = null
        try {
            val opened = CompletableFuture<CameraDevice>()
            manager.openCamera(t.openId, executor, object : CameraDevice.StateCallback() {
                override fun onOpened(camera: CameraDevice) {
                    // If we already gave up waiting, do not leave the camera open.
                    if (!opened.complete(camera)) camera.close()
                }
                override fun onDisconnected(camera: CameraDevice) {
                    camera.close(); opened.completeExceptionally(Exception("camera disconnected"))
                }
                override fun onError(camera: CameraDevice, error: Int) {
                    camera.close(); opened.completeExceptionally(Exception("camera error $error"))
                }
            })
            device = try {
                opened.get(8, TimeUnit.SECONDS)
            } catch (e: Exception) {
                opened.cancel(false)
                throw e
            }
            val camera = device!!

            val out = OutputConfiguration(reader.surface)
            t.physicalId?.let { out.setPhysicalCameraId(it) }
            if (full) out.addSensorPixelModeUsed(CameraMetadata.SENSOR_PIXEL_MODE_MAXIMUM_RESOLUTION)
            val configured = CompletableFuture<CameraCaptureSession>()
            camera.createCaptureSession(SessionConfiguration(SessionConfiguration.SESSION_REGULAR, listOf(out), executor,
                object : CameraCaptureSession.StateCallback() {
                    override fun onConfigured(s: CameraCaptureSession) { configured.complete(s) }
                    override fun onConfigureFailed(s: CameraCaptureSession) {
                        configured.completeExceptionally(Exception("session refused"))
                    }
                }))
            val session = configured.get(8, TimeUnit.SECONDS)

            val near = t.cc.get(CC.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f
            val focus = min(near, 1 / 0.15f)
            val exposure = t.cc.get(CC.SENSOR_INFO_EXPOSURE_TIME_RANGE)?.clamp(10_000_000L) ?: 10_000_000L
            val iso = t.cc.get(CC.SENSOR_INFO_SENSITIVITY_RANGE)?.clamp(100) ?: 100

            fun request(flash: Int) = camera.createCaptureRequest(CameraDevice.TEMPLATE_MANUAL).apply {
                addTarget(reader.surface)
                set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF)
                set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_OFF)
                set(CaptureRequest.SENSOR_EXPOSURE_TIME, exposure)
                set(CaptureRequest.SENSOR_SENSITIVITY, iso)
                set(CaptureRequest.LENS_FOCUS_DISTANCE, focus)
                set(CaptureRequest.FLASH_MODE, flash)
                if (full) set(CaptureRequest.SENSOR_PIXEL_MODE, CameraMetadata.SENSOR_PIXEL_MODE_MAXIMUM_RESOLUTION)
            }.build()

            val off = request(CameraMetadata.FLASH_MODE_OFF)
            val torch = request(CameraMetadata.FLASH_MODE_TORCH)
            val dark = capture(session, reader, handler, t.cc, List(3) { off })
            log("Asked: ${exposure / 1000} us, ISO $iso, focus %.2f".format(focus))
            report("No flash", dark.last(), t)

            val lit = capture(session, reader, handler, t.cc, List(if (full) 4 else 8) { torch })
            report("Torch", lit.last(), t)
            val times = lit.mapNotNull { it.result.get(CaptureResult.SENSOR_TIMESTAMP) }
            if (times.size > 1) {
                log("Speed: %.0f ms per RAW".format((times.last() - times.first()) / 1e6 / (times.size - 1)))
            }

            val single = capture(session, reader, handler, t.cc, listOf(request(CameraMetadata.FLASH_MODE_SINGLE)))
            report("Flash pulse", single.last(), t)
        } finally {
            device?.close()
            reader.close()
            worker.quitSafely()
        }
    }

    private fun report(label: String, shot: Shot, t: Target) {
        val r: CaptureResult = t.physicalId?.let { shot.result.physicalCameraTotalResults[it] } ?: shot.result
        log("$label: brightness %.2f%%, ${r.get(CaptureResult.SENSOR_EXPOSURE_TIME)?.div(1000)} us, ".format(shot.brightness) +
            "ISO ${r.get(CaptureResult.SENSOR_SENSITIVITY)}, focus ${r.get(CaptureResult.LENS_FOCUS_DISTANCE)}, " +
            "flash state ${shot.result.get(CaptureResult.FLASH_STATE)}")
    }

    /** Takes the shots in order and returns each one's metadata and average brightness. */
    private fun capture(session: CameraCaptureSession, reader: ImageReader, handler: Handler, cc: CC,
                        requests: List<CaptureRequest>): List<Shot> {
        val images = ArrayList<Double>()
        val results = ArrayList<TotalCaptureResult>()
        val done = CompletableFuture<Unit>()
        // Every callback runs on the one handler thread, so these lists need no locking.
        fun check() { if (images.size >= requests.size && results.size >= requests.size) done.complete(Unit) }

        reader.setOnImageAvailableListener({ r ->
            try {
                r.acquireNextImage()?.use { images += brightness(it, cc) }
                check()
            } catch (e: Exception) { done.completeExceptionally(e) }
        }, handler)
        session.captureBurst(requests, object : CameraCaptureSession.CaptureCallback() {
            override fun onCaptureCompleted(s: CameraCaptureSession, q: CaptureRequest, r: TotalCaptureResult) {
                results += r
                check()
            }
            override fun onCaptureFailed(s: CameraCaptureSession, q: CaptureRequest, f: CaptureFailure) {
                done.completeExceptionally(Exception("shot failed, reason ${f.reason}"))
            }
        }, handler)
        done.get(20, TimeUnit.SECONDS)
        return results.zip(images) { r, b -> Shot(r, b) }
    }

    /** Average level above black, as a percentage of the sensor's full range. */
    private fun brightness(image: Image, cc: CC): Double {
        val plane = image.planes[0]
        val data = plane.buffer.order(ByteOrder.LITTLE_ENDIAN)
        var sum = 0L
        var count = 0
        for (y in 0 until image.height step 32) for (x in 0 until image.width step 31) {
            sum += data.getShort(y * plane.rowStride + x * plane.pixelStride).toInt() and 0xffff
            count++
        }
        val black = cc.get(CC.SENSOR_BLACK_LEVEL_PATTERN)?.let {
            (it.getOffsetForIndex(0, 0) + it.getOffsetForIndex(1, 0) + it.getOffsetForIndex(0, 1) + it.getOffsetForIndex(1, 1)) / 4.0
        } ?: 0.0
        val white = (cc.get(CC.SENSOR_INFO_WHITE_LEVEL) ?: 1023).toDouble()
        return (sum.toDouble() / count - black) / (white - black) * 100
    }
}
