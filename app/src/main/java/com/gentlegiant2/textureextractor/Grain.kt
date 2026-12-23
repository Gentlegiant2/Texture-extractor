package com.gentlegiant2.textureextractor

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.io.File

/**
 * Grain detail: a switch that adds fine variation to the roughness map, taken from the color picture. It is a guess
 * from color, not a measurement. The measured map stays as it is, and this one sits beside it.
 */
object Grain {
    const val FILE = "roughness_grain.png"
    /** A file of this name in a scan means the switch is on for it. */
    private const val ON = "grain_on"

    fun on(dir: File) = File(dir, ON).exists()
    fun set(dir: File, on: Boolean) { if (on) File(dir, ON).createNewFile() else File(dir, ON).delete() }
    fun ready(dir: File) = File(dir, FILE).exists()

    /** For when the maps or the color picture it was made from change. */
    fun forget(dir: File) { File(dir, FILE).delete() }

    /** Makes the map if it is not there yet. Takes a few seconds. */
    @Synchronized fun make(dir: File) {
        if (ready(dir)) return
        val asIs = BitmapFactory.Options().apply { inMutable = true; inPreferredConfig = Bitmap.Config.ARGB_8888 }
        val rough = BitmapFactory.decodeFile(File(dir, MergeJob.ROUGH).path, asIs) ?: error("No roughness map")
        try {
            val merged = File(dir, MergeJob.MERGED).path
            val size = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeFile(merged, size)
            var sample = 1
            while (size.outWidth / (sample * 2) >= rough.width) sample *= 2
            val whole = BitmapFactory.decodeFile(merged, BitmapFactory.Options().apply { inSampleSize = sample; inPreferredConfig = Bitmap.Config.ARGB_8888 })
                ?: error("No color picture")
            val color = Bitmap.createScaledBitmap(whole, rough.width, rough.height, true)
            if (color !== whole) whole.recycle()
            val ok = NativeShrink.grain(color, rough)
            color.recycle()
            check(ok) { "Could not add the grain" }
            val part = File(dir, "$FILE.tmp")
            val saved = part.outputStream().buffered().use { rough.compress(Bitmap.CompressFormat.PNG, 100, it) }
            check(saved && part.renameTo(File(dir, FILE))) { "Could not save the roughness map" }
        } finally {
            rough.recycle()
        }
    }
}
