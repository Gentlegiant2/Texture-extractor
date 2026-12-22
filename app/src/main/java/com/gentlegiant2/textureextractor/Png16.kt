package com.gentlegiant2.textureextractor

import java.io.OutputStream
import java.util.zip.CRC32
import java.util.zip.Deflater

/** Writes 16 bit gray PNG files, which Android cannot do by itself. Eight bits would turn smooth slopes into steps. */
object Png16 {
    /** row fills its array with the samples of line y. */
    fun write(out: OutputStream, width: Int, height: Int, row: (Int, ShortArray) -> Unit) {
        out.write(byteArrayOf(0x89.toByte(), 'P'.code.toByte(), 'N'.code.toByte(), 'G'.code.toByte(), 13, 10, 26, 10))
        val head = ByteArray(13)
        for (i in 0..3) { head[i] = (width ushr (24 - 8 * i)).toByte(); head[4 + i] = (height ushr (24 - 8 * i)).toByte() }
        head[8] = 16
        chunk(out, "IHDR", head, 13)
        val deflater = Deflater(4)
        try {
            val samples = ShortArray(width)
            var line = ByteArray(width * 2)
            var above = ByteArray(width * 2)
            val filtered = ByteArray(width * 2 + 1)
            val packed = ByteArray(1 shl 16)
            fun drain() {
                while (true) {
                    val n = deflater.deflate(packed)
                    if (n == 0) return
                    chunk(out, "IDAT", packed, n)
                }
            }
            for (y in 0 until height) {
                row(y, samples)
                for (x in 0 until width) {
                    line[2 * x] = (samples[x].toInt() shr 8).toByte()
                    line[2 * x + 1] = samples[x].toByte()
                }
                filtered[0] = 2   // Each byte is stored as its difference from the one above.
                for (i in line.indices) filtered[i + 1] = (line[i] - above[i]).toByte()
                deflater.setInput(filtered)
                drain()
                val t = above; above = line; line = t
            }
            deflater.finish()
            drain()
        } finally {
            deflater.end()
        }
        chunk(out, "IEND", ByteArray(0), 0)
    }

    private fun chunk(out: OutputStream, type: String, data: ByteArray, size: Int) {
        fun int(v: Int) { for (s in intArrayOf(24, 16, 8, 0)) out.write(v ushr s) }
        val name = type.toByteArray(Charsets.US_ASCII)
        int(size)
        out.write(name)
        out.write(data, 0, size)
        val crc = CRC32()
        crc.update(name)
        crc.update(data, 0, size)
        int(crc.value.toInt())
    }
}
