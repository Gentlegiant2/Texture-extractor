package com.gentlegiant2.textureextractor

import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt

/**
 * Builds the preview shapes. Plain Kotlin, so it can be tested off the phone.
 * Each vertex is position (3), normal (3), tangent (4) and texture position (2).
 * The sign of the fourth tangent number gives the bitangent's direction, and its size how far relief may move the
 * vertex: near 0 on the cube's edges, so its faces stay joined. Texture positions are in model
 * units, rounded where a shape closes on itself so that a whole number of mirrored repeats fits around it.
 */
class Mesh(val vertices: FloatArray, val indices: IntArray)

object Models {
    const val STRIDE = 12
    val NAMES = listOf("Cube", "Sphere", "Vase", "Knot")

    /** repeatU and repeatV: how often the texture repeats per model unit. */
    fun build(index: Int, repeatU: Double, repeatV: Double): Mesh = when (index) {
        0 -> cube()
        1 -> sphere(repeatU, repeatV)
        2 -> vase(repeatU, repeatV)
        else -> knot(repeatU, repeatV)
    }

    private class V(val x: Double, val y: Double, val z: Double) {
        operator fun plus(o: V) = V(x + o.x, y + o.y, z + o.z)
        operator fun minus(o: V) = V(x - o.x, y - o.y, z - o.z)
        operator fun times(s: Double) = V(x * s, y * s, z * s)
        infix fun dot(o: V) = x * o.x + y * o.y + z * o.z
        infix fun cross(o: V) = V(y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x)
        fun unit(): V { val l = sqrt(this dot this); return if (l < 1e-12) V(0.0, 1.0, 0.0) else this * (1 / l) }
    }

    /** Stretches a closed length slightly so an even number of repeats fits, because repeats alternate mirrored. */
    private fun close(length: Double, repeat: Double): Double =
        max(1, (length * repeat / 2).roundToInt()) * 2 / repeat

    /** Turns a surface function into a mesh. u runs right and v runs up, seen from outside. */
    private fun sheet(nu: Int, nv: Int, lengthU: Double, lengthV: Double, lift: (Double, Double) -> Double = { _, _ -> 1.0 },
                      at: (Double, Double) -> V): Mesh {
        val out = FloatArray((nu + 1) * (nv + 1) * STRIDE)
        val e = 1e-4
        var k = 0
        for (j in 0..nv) for (i in 0..nu) {
            val u = i / nu.toDouble()
            val v = j / nv.toDouble()
            val p = at(u, v)
            // Step slightly inwards at the ends, where shapes like the sphere shrink to a point.
            val w = v.coerceIn(2 * e, 1 - 2 * e)
            val tu = at(u + e, w) - at(u - e, w)
            val tv = at(u, w + e) - at(u, w - e)
            val n = (tu cross tv).unit()
            val t = tu.unit()
            val side = if (((n cross t) dot tv) < 0) -1.0 else 1.0
            for (f in doubleArrayOf(p.x, p.y, p.z, n.x, n.y, n.z, t.x, t.y, t.z, side * max(0.001, lift(u, v)), u * lengthU, v * lengthV)) out[k++] = f.toFloat()
        }
        val idx = IntArray(nu * nv * 6)
        k = 0
        for (j in 0 until nv) for (i in 0 until nu) {
            val a = j * (nu + 1) + i
            for (q in intArrayOf(a, a + 1, a + nu + 2, a, a + nu + 2, a + nu + 1)) idx[k++] = q
        }
        return Mesh(out, idx)
    }

    private fun join(parts: List<Mesh>): Mesh {
        val v = FloatArray(parts.sumOf { it.vertices.size })
        val i = IntArray(parts.sumOf { it.indices.size })
        var a = 0
        var b = 0
        for (p in parts) {
            val base = a / STRIDE
            p.vertices.copyInto(v, a)
            for (q in p.indices) i[b++] = q + base
            a += p.vertices.size
        }
        return Mesh(v, i)
    }

    private const val HALF = 0.78

    private fun cube(): Mesh {
        // Right, up and outward directions of each face.
        val r = V(1.0, 0.0, 0.0); val u = V(0.0, 1.0, 0.0); val f = V(0.0, 0.0, 1.0)
        val o = V(0.0, 0.0, 0.0)
        val faces = listOf(r to u, (o - f) to u, (o - r) to u, f to u, r to (o - f), r to f)
        return join(faces.map { (right, up) ->
            val out = right cross up
            sheet(160, 160, 2 * HALF, 2 * HALF, { a, b -> (minOf(a, 1 - a, b, 1 - b) * 14).coerceAtMost(1.0) }) { a, b ->
                // Slightly rounded edges catch the light the way real objects do.
                val x = (2 * a - 1) * HALF
                val y = (2 * b - 1) * HALF
                val p = right * x + up * y + out * HALF
                val soft = 0.07
                fun inner(c: Double) = c.coerceIn(-(HALF - soft), HALF - soft)
                val core = V(inner(p.x), inner(p.y), inner(p.z))
                core + (p - core).unit() * soft
            }
        })
    }

    private fun sphere(ru: Double, rv: Double): Mesh {
        val r = 1.05
        return sheet(320, 200, close(2 * PI * r, ru), PI * r) { a, b ->
            val t = 2 * PI * a
            val p = PI * (b - 0.5)
            V(r * cos(p) * sin(t), r * sin(p), r * cos(p) * cos(t))
        }
    }

    private fun vase(ru: Double, rv: Double): Mesh {
        // Outline from the bottom to the lip, as height and radius.
        val h = doubleArrayOf(-1.15, -1.12, -0.85, -0.35, 0.15, 0.55, 0.85, 1.05, 1.15)
        val w = doubleArrayOf(0.40, 0.46, 0.62, 0.80, 0.72, 0.46, 0.33, 0.38, 0.50)
        fun curve(a: DoubleArray, t: Double): Double {
            val x = t.coerceIn(0.0, 1.0) * (a.size - 1)
            val i = x.toInt().coerceAtMost(a.size - 2)
            val s = x - i
            fun p(k: Int) = when { k < 0 -> 2 * a[0] - a[1]; k >= a.size -> 2 * a.last() - a[a.size - 2]; else -> a[k] }
            return 0.5 * (2 * p(i) + (p(i + 1) - p(i - 1)) * s + (2 * p(i - 1) - 5 * p(i) + 4 * p(i + 1) - p(i + 2)) * s * s +
                (3 * p(i) - p(i - 1) - 3 * p(i + 1) + p(i + 2)) * s * s * s)
        }
        // Gentle twisted ribs, so light moves across it in an interesting way.
        fun wall(a: Double, b: Double, inset: Double): V {
            val t = 2 * PI * a
            val body = sin(PI * b.coerceIn(0.0, 1.0)).pow(2)
            val r = curve(w, b) * (1 + 0.035 * body * cos(9 * (t + 1.4 * b))) - inset
            return V(r * sin(t), curve(h, b), r * cos(t))
        }
        val around = close(2 * PI * 0.62, ru)
        val outside = sheet(360, 240, around, 2.75) { a, b -> wall(a, b, 0.0) }
        // The inside runs from the lip down, which keeps it facing the viewer.
        val inside = sheet(360, 60, around, 0.9) { a, b -> wall(a, 1 - 0.45 * b, 0.05 * minOf(1.0, b * 12)) }
        val base = sheet(120, 12, around, 0.4) { a, b ->
            val t = 2 * PI * a
            V(0.40 * b * sin(t), -1.15, 0.40 * b * cos(t))
        }
        return join(listOf(outside, inside, base))
    }

    private fun knot(ru: Double, rv: Double): Mesh {
        val tube = 0.27
        fun path(t: Double): V {
            val r = 0.72 + 0.27 * cos(3 * t)
            return V(r * cos(2 * t), r * sin(2 * t), 0.36 * sin(3 * t))
        }
        var length = 0.0
        val steps = 2000
        for (i in 0 until steps) {
            val d = path(2 * PI * (i + 1) / steps) - path(2 * PI * i / steps)
            length += sqrt(d dot d)
        }
        return sheet(900, 72, close(length, ru), close(2 * PI * tube, rv)) { a, b ->
            val t = 2 * PI * a
            val c = path(t)
            val along = (path(t + 1e-3) - path(t - 1e-3)).unit()
            // The direction away from the middle never lines up with the path, so the tube does not twist or flip.
            val away = V(c.x, c.y, 0.0)
            val n1 = (away - along * (away dot along)).unit()
            val n2 = along cross n1
            val s = 2 * PI * b
            c + (n1 * cos(s) - n2 * sin(s)) * tube
        }
    }
}
