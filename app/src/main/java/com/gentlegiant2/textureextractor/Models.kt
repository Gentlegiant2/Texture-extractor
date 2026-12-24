package com.gentlegiant2.textureextractor

import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt

/**
 * Builds the preview shapes. Plain Kotlin, so it can be tested off the phone.
 * Each vertex is position (3), normal (3), tangent (4) and texture position (2).
 * The sign of the fourth tangent number gives the bitangent's direction, and its size how far relief may move the
 * vertex: near 0 on the cube's edges, so its faces stay joined. Texture positions are in model
 * units, so the mesh does not depend on how often the texture repeats.
 */
/** ends: where each part's indices stop, in the order of Models.parts. */
class Mesh(val vertices: FloatArray, val indices: IntArray, val ends: IntArray = intArrayOf(indices.size))

/** One piece of a shape's unwrap: a rectangle of texture positions from (0, 0) to (width, height). */
class Part(val name: String, val width: Double, val height: Double)

object Models {
    const val STRIDE = 12
    val NAMES = listOf("Cube", "Sphere", "Plane", "Vase", "Monkey")
    /** Texture position that marks a vertex as bare, without the scan on it. */
    private const val PLAIN = -10f

    /** At 100%, the scan spans this many model units: one side of the cube. */
    const val SPAN = 1.56

    /** aspect: the texture's width over its height. monkey: assets/monkey.mesh, needed for that shape only. */
    fun build(index: Int, aspect: Double, monkey: () -> ByteArray): Mesh = when (index) {
        0 -> cube()
        1 -> sphere()
        2 -> plane(aspect)
        3 -> vase()
        else -> finer(read(monkey()))
    }

    /** The pieces of the monkey's unwrap, as tools/make_monkey.py prints them. */
    private val MONKEY = listOf(Part("Face", 2.081, 2.363), Part("Head", 2.701, 2.064), Part("Ears", 1.513, 0.841), Part("Eyes", 1.133, 0.527))

    private const val BALL = 1.05
    private const val NECK = 0.62
    private const val WALL = 2.75
    /** The vase's inside: down the wall and in across the floor. */
    private const val LINING = 2.93
    private const val LINING_WALL = 2.51
    /** Where the inner floor is, as a part of the height. */
    private const val FLOOR = 0.14
    private const val FOOT = 0.4

    fun parts(index: Int, aspect: Double): List<Part> = when (index) {
        0 -> listOf("Front", "Right", "Back", "Left", "Top", "Bottom").map { Part(it, 2 * HALF, 2 * HALF) }
        1 -> listOf(Part("Sphere", 2 * PI * BALL, PI * BALL))
        2 -> listOf(Part("Plane", SPAN, SPAN / aspect))
        3 -> listOf(Part("Outside", 2 * PI * NECK, WALL), Part("Inside", 2 * PI * NECK, LINING), Part("Base", 2 * PI * NECK, FOOT))
        else -> MONKEY
    }

    /** The texture position on a shape that shows the middle of the texture: the front, halfway up. */
    fun center(index: Int, aspect: Double): Pair<Double, Double> = when (index) {
        0 -> HALF to HALF
        1 -> PI * BALL to PI * BALL / 2
        2 -> SPAN / 2 to SPAN / aspect / 2
        3 -> PI * NECK to WALL / 2
        else -> MONKEY[0].width / 2 to MONKEY[0].height / 2
    }

    /**
     * How often the texture repeats per model unit going around a shape, given what was asked for. Where a shape closes
     * on itself a whole number of repeats has to fit, and an even number when every second one is mirrored. A texture
     * too big to go round even once (or twice, mirrored) is left as it is, with the join at the back.
     */
    fun around(index: Int, asked: Double, tiled: Boolean): Double {
        val length = 2 * PI * when (index) { 1 -> BALL; 3 -> NECK; else -> return asked }
        val copies = length * asked
        if (copies < (if (tiled) 1 else 2)) return asked
        val count = if (tiled) max(1, copies.roundToInt()) else max(1, (copies / 2).roundToInt()) * 2
        return count / length
    }

    private fun read(bytes: ByteArray): Mesh {
        val data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val vertices = FloatArray(data.int * STRIDE)
        val indices = IntArray(data.int)
        val ends = IntArray(data.int) { data.int }
        data.asFloatBuffer().get(vertices)
        data.position(data.position() + vertices.size * 4)
        data.asIntBuffer().get(indices)
        return Mesh(vertices, indices, ends)
    }

    /** Cuts every triangle into four, so that relief has more points to move. Parts keep their order. */
    private fun finer(m: Mesh): Mesh {
        val middles = HashMap<Long, Int>()
        var count = m.vertices.size / STRIDE
        // A closed mesh has 1.5 edges for every triangle, cuts add a few.
        val v = m.vertices.copyOf((count + m.indices.size * 2 / 3) * STRIDE)
        fun middle(a: Int, b: Int): Int = middles.getOrPut(min(a, b).toLong() shl 32 or max(a, b).toLong()) {
            for (k in 0 until STRIDE) v[count * STRIDE + k] = (v[a * STRIDE + k] + v[b * STRIDE + k]) / 2
            count++
            count - 1
        }
        val out = IntArray(m.indices.size * 4)
        var n = 0
        for (i in m.indices.indices step 3) {
            val a = m.indices[i]
            val b = m.indices[i + 1]
            val c = m.indices[i + 2]
            val ab = middle(a, b)
            val bc = middle(b, c)
            val ca = middle(c, a)
            for (q in intArrayOf(a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca)) out[n++] = q
        }
        return Mesh(v.copyOf(count * STRIDE), out, IntArray(m.ends.size) { m.ends[it] * 4 })
    }

    private class V(val x: Double, val y: Double, val z: Double) {
        operator fun plus(o: V) = V(x + o.x, y + o.y, z + o.z)
        operator fun minus(o: V) = V(x - o.x, y - o.y, z - o.z)
        operator fun times(s: Double) = V(x * s, y * s, z * s)
        infix fun dot(o: V) = x * o.x + y * o.y + z * o.z
        infix fun cross(o: V) = V(y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x)
        fun unit(): V { val l = sqrt(this dot this); return if (l < 1e-12) V(0.0, 1.0, 0.0) else this * (1 / l) }
    }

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

    /** One mesh out of several, each of which stays a part of its own. */
    private fun join(parts: List<Mesh>): Mesh {
        val v = FloatArray(parts.sumOf { it.vertices.size })
        val i = IntArray(parts.sumOf { it.indices.size })
        var a = 0
        var b = 0
        val ends = IntArray(parts.size)
        for ((n, p) in parts.withIndex()) {
            val base = a / STRIDE
            p.vertices.copyInto(v, a)
            for (q in p.indices) i[b++] = q + base
            a += p.vertices.size
            ends[n] = b
        }
        return Mesh(v, i, ends)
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

    private fun sphere(): Mesh {
        val r = BALL
        return sheet(320, 200, 2 * PI * r, PI * r) { a, b ->
            val t = 2 * PI * (a - 0.5)    // From the back round to the back.
            val p = PI * (b - 0.5)
            V(r * cos(p) * sin(t), r * sin(p), r * cos(p) * cos(t))
        }
    }

    private fun vase(): Mesh {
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
            val t = 2 * PI * (a - 0.5)    // From the back round to the back.
            val body = sin(PI * b.coerceIn(0.0, 1.0)).pow(2)
            val r = curve(w, b) * (1 + 0.035 * body * cos(9 * (t + 1.4 * b))) - inset
            return V(r * sin(t), curve(h, b), r * cos(t))
        }
        val around = 2 * PI * NECK
        // Relief settles down where two sheets meet, so that they stay joined.
        fun joined(b: Double, within: Double) = (minOf(b, 1 - b) * within).coerceAtMost(1.0)
        val outside = sheet(360, 240, around, WALL, { _, b -> joined(b, 25.0) }) { a, b -> wall(a, b, 0.0) }
        // The inside runs from the lip down, which keeps it facing the viewer, and then in across the floor.
        val lining = sheet(360, 150, around, LINING_WALL, { _, b -> joined(b, 25.0) }) { a, b ->
            wall(a, 1 - (1 - FLOOR) * b, 0.05 * minOf(1.0, b * 23))
        }
        val floor = sheet(360, 16, around, LINING - LINING_WALL, { _, b -> joined(b, 8.0) }) { a, b ->
            val edge = wall(a, FLOOR, 0.05)
            V(edge.x * (1 - b), edge.y, edge.z * (1 - b))
        }
        // The floor's texture carries on where the wall's ends.
        for (k in 0 until floor.vertices.size / STRIDE) floor.vertices[k * STRIDE + 11] += LINING_WALL.toFloat()
        val inside = join(listOf(lining, floor))
        val base = sheet(120, 12, around, FOOT, { _, b -> joined(b, 8.0) }) { a, b ->
            val t = 2 * PI * (a - 0.5)
            V(0.40 * b * sin(t), -1.15, 0.40 * b * cos(t))
        }
        return join(listOf(outside, inside, base))
    }

    /** The scan as a flat panel in its own proportions, with a plain back. */
    private fun plane(aspect: Double): Mesh {
        val long = 2.1
        val x = long / 2 * min(1.0, aspect)
        val y = long / 2 * min(1.0, 1 / aspect)
        // The panel does not grow with more repeats, so its relief shrinks along with the picture on it.
        val size = 2 * x / SPAN
        val nu = (420 * x / (long / 2)).roundToInt().coerceAtLeast(40)
        val nv = (420 * y / (long / 2)).roundToInt().coerceAtLeast(40)
        // Relief settles down at the very edge, so the front stays joined to the sides.
        // Exactly as many copies across the panel as the repeat setting says.
        val front = sheet(nu, nv, SPAN, SPAN / aspect, { a, b -> size * (minOf(a, 1 - a, b, 1 - b) * 40).coerceAtMost(1.0) }) { a, b ->
            V((2 * a - 1) * x, (2 * b - 1) * y, 0.0)
        }
        val z = 0.05
        fun plain(m: Mesh): Mesh {
            for (k in 0 until m.vertices.size / STRIDE) { m.vertices[k * STRIDE + 10] = PLAIN; m.vertices[k * STRIDE + 11] = PLAIN }
            return m
        }
        fun side(at: (Double, Double) -> V) = plain(sheet(1, 1, 1.0, 1.0, { _, _ -> 0.0 }, at))
        val whole = join(listOf(front,
            side { a, b -> V((1 - 2 * a) * x, (2 * b - 1) * y, -z) },
            side { a, b -> V(x, (2 * b - 1) * y, -z * a) },
            side { a, b -> V(-x, (2 * b - 1) * y, -z * (1 - a)) },
            side { a, b -> V((2 * a - 1) * x, y, -z * b) },
            side { a, b -> V((2 * a - 1) * x, -y, -z * (1 - b)) },
        ))
        // The bare sides are no part of the unwrap, and go along with the front.
        return Mesh(whole.vertices, whole.indices)
    }
}
