package com.gentlegiant2.textureextractor

import org.json.JSONObject
import java.io.File
import kotlin.math.pow

/**
 * Color settings picked by hand in the 3D view. Each runs from -100 to 100, where 0 leaves the scan as it is, and
 * sharpness only goes up. They change how the color picture is shown and saved. The scan's own files stay as they are.
 */
data class ColorLook(
    val brightness: Int = 0, val contrast: Int = 0, val saturation: Int = 0, val warmth: Int = 0, val sharpness: Int = 0,
) {
    val neutral get() = this == ColorLook()

    /** How strongly edges are lifted. assets/model.frag and color.h use it the same way. */
    val sharpen get() = sharpness / 100f * 1.5f

    /** Three rows of red, green, blue and an added amount, for colors from 0 to 1. */
    fun matrix(): FloatArray {
        val color = 1 + saturation / 100f
        val light = 2f.pow(brightness * 0.0075f)
        val spread = 2f.pow(contrast / 100f)
        val warm = floatArrayOf(1 + warmth * 0.002f, 1f, 1 - warmth * 0.002f)
        val gray = floatArrayOf(0.2126f, 0.7152f, 0.0722f)
        return FloatArray(12) {
            val row = it / 4
            val from = it % 4
            if (from == 3) 0.5f * (1 - spread)     // Contrast leaves middle gray where it is.
            else ((1 - color) * gray[from] + (if (row == from) color else 0f)) * warm[row] * light * spread
        }
    }

    fun save(dir: File) {
        val file = File(dir, FILE)
        try {
            if (neutral) file.delete()
            else file.writeText(JSONObject().put("brightness", brightness).put("contrast", contrast)
                .put("saturation", saturation).put("warmth", warmth).put("sharpness", sharpness).toString())
        } catch (_: Exception) { } // A full disk only loses the settings.
    }

    companion object {
        private const val FILE = "color.json"

        fun of(dir: File) = try {
            val o = JSONObject(File(dir, FILE).readText())
            ColorLook(o.optInt("brightness"), o.optInt("contrast"), o.optInt("saturation"), o.optInt("warmth"), o.optInt("sharpness"))
        } catch (e: Exception) { ColorLook() }
    }
}
