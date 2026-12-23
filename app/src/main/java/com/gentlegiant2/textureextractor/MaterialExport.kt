package com.gentlegiant2.textureextractor

import android.content.ContentValues
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BitmapRegionDecoder
import android.graphics.Rect
import android.net.Uri
import android.provider.MediaStore
import android.webkit.MimeTypeMap
import java.io.File
import kotlin.math.max
import kotlin.math.roundToInt

/** Gets the shown texture ready and writes it for other programs to Download/Texture Extractor. See MaterialFiles. */
object MaterialExport {
    enum class Target(val title: String, val kind: String, val suffix: String, val hint: String) {
        BLENDER("Blender", ".blend", ".blend",
            "Open it in Blender 4.2 or newer. The textures are packed inside and the plane is at its real size."),
        MAYA("Maya", ".zip", "-maya.zip",
            "Unzip it, set the folder as your Maya project, then open the scene. For Maya 2022 or newer."),
        UNITY("Unity", ".unitypackage", ".unitypackage",
            "Drag it into your project, then use the URP or the Built-in material."),
        GLTF("Unreal, Godot and others", ".glb", ".glb",
            "Import the .glb. This format has no height map. Use Save if you need that one too."),
        MATERIALX("MaterialX", ".zip", "-materialx.zip",
            "Unzip it and load the .mtlx file, in Houdini for example. Distances are in meters."),
    }

    /** The long sides to choose from. 0 keeps every pixel. */
    val SIZES = listOf("Full" to 0, "8K" to 8192, "4K" to 4096, "2K" to 2048)

    class Saved(val uri: Uri, val name: String, val type: String)

    /** Takes a while. limit is the longest side the pictures may have, or 0 for no limit. */
    fun write(context: Context, r: ScanResult, target: Target, limit: Int): Saved {
        val temp = File(context.cacheDir, "material")
        temp.deleteRecursively()
        check(temp.mkdirs()) { "no room for temporary files" }
        try {
            val set = prepare(r, limit, temp)
            val smooth = if (target == Target.UNITY) smoothness(set.rough, File(temp, "smoothness.png")) else null
            val name = set.name + target.suffix
            val type = MimeTypeMap.getSingleton().getMimeTypeFromExtension(name.substringAfterLast('.')) ?: "application/octet-stream"
            val resolver = context.contentResolver
            val values = ContentValues().apply {
                put(MediaStore.Downloads.DISPLAY_NAME, name)
                put(MediaStore.Downloads.MIME_TYPE, type)
                put(MediaStore.Downloads.RELATIVE_PATH, "Download/Texture Extractor")
                put(MediaStore.Downloads.IS_PENDING, 1)
            }
            val uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values) ?: throw IllegalStateException("no access to Download")
            try {
                resolver.openOutputStream(uri)!!.buffered(1 shl 16).use { out ->
                    when (target) {
                        Target.BLENDER -> MaterialFiles.blend(set, context.assets.open("export/template.blend").use { it.readBytes() }, out)
                        Target.MAYA -> MaterialFiles.maya(set, out)
                        Target.UNITY -> MaterialFiles.unity(set, smooth!!, out)
                        Target.GLTF -> MaterialFiles.glb(set, out)
                        Target.MATERIALX -> MaterialFiles.materialx(set, out)
                    }
                }
                resolver.update(uri, ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 0) }, null, null)
            } catch (e: Throwable) {
                resolver.delete(uri, null, null)
                throw e
            }
            // A second export of the same scan gets a number added to its name.
            val kept = resolver.query(uri, arrayOf(MediaStore.Downloads.DISPLAY_NAME), null, null, null)
                ?.use { if (it.moveToFirst()) it.getString(0) else null }
            return Saved(uri, kept ?: name, type)
        } finally {
            temp.deleteRecursively()
        }
    }

    /** The color picture and maps cut to the chosen area, no larger than the limit. Untouched files are used as they are. */
    private fun prepare(r: ScanResult, limit: Int, temp: File): MaterialSet {
        val picture = r.area()
        val map = r.onMap(picture)
        fun fits(a: Rect) = limit == 0 || max(a.width(), a.height()) <= limit
        val look = ColorLook.of(r.dir)

        val color = if (look.neutral && picture == r.full && fits(picture)) r.colorFile else File(temp, "color.jpg").also { file ->
            var b = cut(r.colorFile, picture, picture == r.full, limit)
            try {
                if (!look.neutral) {
                    if (!b.isMutable || b.config != Bitmap.Config.ARGB_8888) {
                        val copy = b.copy(Bitmap.Config.ARGB_8888, true)
                        b.recycle()
                        b = copy
                    }
                    // About one pixel of the picture the 3D view shows, as when saving.
                    val radius = max(1, (max(b.width, b.height) / 4096f).roundToInt())
                    check(NativeShrink.adjust(b, look.matrix(), look.sharpen, radius, r.tiled)) { "changing the colors failed" }
                }
                save(b, Bitmap.CompressFormat.JPEG, 97, file)
            } finally {
                b.recycle()
            }
        }

        val wholeMap = map == Rect(0, 0, r.mapWidth, r.mapHeight)
        fun part(source: File, label: String) = if (wholeMap && fits(map)) source else File(temp, "$label.png").also { file ->
            val b = cut(source, map, wholeMap, limit)
            try { save(b, Bitmap.CompressFormat.PNG, 100, file) } finally { b.recycle() }
        }

        val name = "texture-${r.dir.name}" + (if (r.ai) "-ai" else "") + (if (r.tiled) "-tile" else "")
        return MaterialSet(name,
            map.width() * r.mmPerMapPixel / 1000, map.height() * r.mmPerMapPixel / 1000, r.heightRangeMm / 1000,
            color, part(r.normalFile, "normal"), part(r.roughFile, "roughness"), height(r, map, limit, File(temp, "height.png")))
    }

    private fun cut(file: File, area: Rect, whole: Boolean, limit: Int): Bitmap {
        var sample = 1
        if (limit > 0) while (max(area.width(), area.height()) / (sample * 2) >= limit) sample *= 2
        val options = BitmapFactory.Options().apply { inSampleSize = sample; inMutable = true }
        val b = if (whole) BitmapFactory.decodeFile(file.path, options)
        else BitmapRegionDecoder.newInstance(file.path).let { d -> try { d.decodeRegion(area, options) } finally { d.recycle() } }
        checkNotNull(b) { "${file.name} can't be read" }
        val long = max(b.width, b.height)
        if (limit == 0 || long <= limit) return b
        val s = limit / long.toFloat()
        val small = Bitmap.createScaledBitmap(b, (b.width * s).roundToInt(), (b.height * s).roundToInt(), true)
        b.recycle()
        return small
    }

    private fun save(b: Bitmap, format: Bitmap.CompressFormat, quality: Int, file: File) {
        check(file.outputStream().buffered(1 shl 16).use { b.compress(format, quality, it) }) { "writing failed" }
    }

    /** The height map as a 16 bit picture, averaged down if it is over the limit. */
    private fun height(r: ScanResult, area: Rect, limit: Int, file: File): File {
        val long = max(area.width(), area.height())
        val s = if (limit == 0 || long <= limit) 1.0 else limit / long.toDouble()
        val width = (area.width() * s).roundToInt()
        val height = (area.height() * s).roundToInt()
        val h = r.heights()
        file.outputStream().buffered(1 shl 16).use { out ->
            Png16.write(out, width, height) { y, row ->
                val top = area.top + y * area.height() / height
                val bottom = area.top + (y + 1) * area.height() / height
                for (x in 0 until width) {
                    val left = area.left + x * area.width() / width
                    val right = area.left + (x + 1) * area.width() / width
                    var sum = 0
                    for (v in top until bottom) for (u in left until right) sum += h.get(v * r.mapWidth + u).toInt() and 0xffff
                    val n = (bottom - top) * (right - left)
                    row[x] = ((sum + n / 2) / n).toShort()
                }
            }
        }
        return file
    }

    /** Unity wants smoothness, the opposite of roughness, in the alpha of a picture whose red (metal) is zero. */
    private fun smoothness(rough: File, file: File): File {
        val source = BitmapFactory.decodeFile(rough.path) ?: throw IllegalStateException("the roughness map can't be read")
        val b = Bitmap.createBitmap(source.width, source.height, Bitmap.Config.ARGB_8888)
        try {
            val row = IntArray(source.width)
            for (y in 0 until source.height) {
                source.getPixels(row, 0, row.size, 0, y, row.size, 1)
                for (x in row.indices) row[x] = (255 - (row[x] ushr 16 and 0xff)) shl 24
                b.setPixels(row, 0, row.size, 0, y, row.size, 1)
            }
            save(b, Bitmap.CompressFormat.PNG, 100, file)
        } finally {
            source.recycle()
            b.recycle()
        }
        return file
    }
}
