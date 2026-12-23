package com.gentlegiant2.textureextractor

import java.io.File
import java.io.OutputStream
import java.math.BigDecimal
import java.math.RoundingMode
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID
import java.util.zip.Deflater
import java.util.zip.GZIPOutputStream
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

/**
 * One texture ready to be written for other programs. The pictures are files that are already cut to the area, sized and
 * colored. The normal map is the OpenGL kind (green up), and the height map is 16 bit, with mid gray as the middle.
 */
class MaterialSet(
    /** Names the material and the files: letters, digits, - and _. */
    val name: String,
    /** The real size of the surface and the height from its lowest to its highest point, in meters. */
    val width: Double, val height: Double, val depth: Double,
    val color: File, val normal: File, val rough: File, val heightMap: File,
)

/** The material formats. Nothing here needs Android, so it can all be tested on a computer. */
object MaterialFiles {
    // Blender ------------------------------------------------------------------------------------------------------

    // The stand-ins in assets/export/template.blend. They must match tools/make_blend.py.
    private const val HALF_W = 1234.5625f
    private const val HALF_H = 2345.4375f
    private const val VIEW = 3456.5625f
    private const val DEPTH = 4567.4375f
    private const val NAME = "ScanName_______________________"

    /** A .blend with the pictures packed inside: the template with its pictures, size and names swapped for the scan's. */
    fun blend(set: MaterialSet, template: ByteArray, out: OutputStream) {
        val bad = "the Blender template is damaged"
        check(template.size > 12 && String(template, 0, 9, Charsets.US_ASCII) == "BLENDER-v") { bad }
        val all = ByteBuffer.wrap(template).order(ByteOrder.LITTLE_ENDIAN)
        class Block(val at: Int, val code: String, val length: Int, val old: Long)

        val blocks = ArrayList<Block>()
        var at = 12
        while (at + 24 <= template.size) {
            val block = Block(at, String(template, at, 4, Charsets.US_ASCII), all.getInt(at + 4), all.getLong(at + 8))
            check(block.length >= 0 && at + 24 + block.length <= template.size) { bad }
            blocks += block
            if (block.code == "ENDB") break
            at += 24 + block.length
        }

        val pictures = listOf("color" to set.color, "roughness" to set.rough, "normal" to set.normal, "height" to set.heightMap)
        val swap = HashMap<Int, File>()
        val sizes = HashMap<Long, Int>()     // By the address Blender's records know each picture by.
        for (block in blocks) {
            val start = String(template, block.at + 24, minOf(block.length, 80), Charsets.ISO_8859_1)
            if (!start.startsWith("\u0089PNG")) continue
            val file = pictures.firstOrNull { "placeholder-${it.first}" in start }?.second ?: continue
            swap[block.at] = file
            sizes[block.old] = file.length().toInt()
        }
        check(swap.size == pictures.size) { bad }

        val numbers = HashMap<Int, Float>()
        for ((mark, value) in listOf(HALF_W to set.width / 2, HALF_H to set.height / 2)) {
            numbers[mark.toRawBits()] = value.toFloat()
            numbers[(-mark).toRawBits()] = -value.toFloat()
        }
        numbers[VIEW.toRawBits()] = (maxOf(set.width, set.height) * 1.7).toFloat()
        numbers[DEPTH.toRawBits()] = set.depth.toFloat()
        val mark = NAME.toByteArray(Charsets.US_ASCII)
        val name = set.name.toByteArray(Charsets.US_ASCII).copyOf(mark.size)

        out.write(template, 0, 12)
        for (block in blocks) {
            val head = template.copyOfRange(block.at, block.at + 24)
            val file = swap[block.at]
            if (file != null) {
                val size = file.length()
                val padded = (size + 3) / 4 * 4
                ByteBuffer.wrap(head).order(ByteOrder.LITTLE_ENDIAN).putInt(4, padded.toInt())
                out.write(head)
                copy(file, size, out)
                out.write(ByteArray((padded - size).toInt()))
                continue
            }
            out.write(head)
            val body = template.copyOfRange(block.at + 24, block.at + 24 + block.length)
            if (block.code != "DNA1") {     // DNA1 describes the records themselves.
                val b = ByteBuffer.wrap(body).order(ByteOrder.LITTLE_ENDIAN)
                for (i in 0..body.size - 4 step 4) numbers[b.getInt(i)]?.let { b.putFloat(i, it) }
                var i = 0
                while (i <= body.size - mark.size) {
                    if (body[i] == mark[0] && mark.indices.all { body[i + it] == mark[it] }) {
                        name.copyInto(body, i)
                        i += mark.size
                    } else i++
                }
                // A packed picture's record: its size, a position and the address of the bytes.
                if (block.code == "DATA" && body.size == 16) sizes[b.getLong(8)]?.let { b.putInt(0, it) }
            }
            out.write(body)
        }
    }

    // Maya ---------------------------------------------------------------------------------------------------------

    /** A zip that is a small Maya project: a scene with a plane at real size and a standardSurface material. */
    fun maya(set: MaterialSet, out: OutputStream) {
        val n = set.name.replace('-', '_')
        val color = "${set.name}_color.jpg"
        val normal = "${set.name}_normal.png"
        val rough = "${set.name}_roughness.png"
        val height = "${set.name}_height.png"
        val depth = num(set.depth * 100)     // Maya counts in centimeters.
        val half = num(-set.depth * 50)

        val scene = StringBuilder()
        fun line(s: String) { scene.append(s).append('\n') }
        line("//Maya ASCII 2022 scene")
        line("requires maya \"2022\";")
        line("currentUnit -l centimeter -a degree -t film;")
        line("createNode transform -n \"$n\";")
        line("createNode mesh -n \"${n}Shape\" -p \"$n\";")
        line("createNode polyPlane -n \"${n}_plane\";")
        line("\tsetAttr \".width\" ${num(set.width * 100)};")
        line("\tsetAttr \".height\" ${num(set.height * 100)};")
        line("\tsetAttr \".subdivisionsWidth\" 64;")
        line("\tsetAttr \".subdivisionsHeight\" 64;")
        line("createNode standardSurface -n \"${n}_material\";")
        line("\tsetAttr \".base\" 1;")
        line("createNode shadingEngine -n \"${n}_materialSG\";")
        line("\tsetAttr \".isHistoricallyInteresting\" 0;")
        line("\tsetAttr \".renderableOnlySet\" yes;")
        line("createNode materialInfo -n \"${n}_materialInfo\";")
        line("createNode place2dTexture -n \"${n}_place\";")
        fun picture(node: String, file: String, space: String, extra: List<String> = emptyList()) {
            line("createNode file -n \"${n}_$node\";")
            line("\tsetAttr \".fileTextureName\" -type \"string\" \"sourceimages/$file\";")
            line("\tsetAttr \".ignoreColorSpaceFileRules\" yes;")
            line("\tsetAttr \".colorSpace\" -type \"string\" \"$space\";")
            for (e in extra) line("\t$e")
        }
        picture("color", color, "sRGB")
        picture("roughness", rough, "Raw")
        picture("normal", normal, "Raw")
        // Black to white becomes down to up by the real depth.
        picture("height", height, "Raw", listOf(
            "setAttr \".colorGain\" -type \"float3\" $depth $depth $depth;",
            "setAttr \".colorOffset\" -type \"float3\" $half $half $half;"))
        line("createNode bump2d -n \"${n}_bump\";")
        line("\tsetAttr \".bumpInterp\" 1;")     // Tangent space normals.
        line("createNode displacementShader -n \"${n}_displacement\";")

        line("connectAttr \"${n}_plane.output\" \"${n}Shape.inMesh\";")
        for (node in listOf("color", "roughness", "normal", "height")) {
            line("connectAttr \"${n}_place.outUV\" \"${n}_$node.uvCoord\";")
            line("connectAttr \"${n}_place.outUvFilterSize\" \"${n}_$node.uvFilterSize\";")
        }
        line("connectAttr \"${n}_color.outColor\" \"${n}_material.baseColor\";")
        line("connectAttr \"${n}_roughness.outColorR\" \"${n}_material.specularRoughness\";")
        line("connectAttr \"${n}_normal.outAlpha\" \"${n}_bump.bumpValue\";")
        line("connectAttr \"${n}_bump.outNormal\" \"${n}_material.normalCamera\";")
        line("connectAttr \"${n}_height.outColorR\" \"${n}_displacement.displacement\";")
        line("connectAttr \"${n}_material.outColor\" \"${n}_materialSG.surfaceShader\";")
        line("connectAttr \"${n}_displacement.displacement\" \"${n}_materialSG.displacementShader\";")
        line("connectAttr \"${n}Shape.instObjGroups\" \"${n}_materialSG.dagSetMembers\" -nextAvailable;")
        line("connectAttr \"${n}_materialSG.message\" \"${n}_materialInfo.shadingGroup\";")
        line("connectAttr \"${n}_material.message\" \"${n}_materialInfo.material\";")
        line("connectAttr \"${n}_materialSG.partition\" \":renderPartition.sets\" -nextAvailable;")
        line("connectAttr \"${n}_material.message\" \":defaultShaderList1.shaders\" -nextAvailable;")
        for (node in listOf("place", "bump")) line("connectAttr \"${n}_$node.message\" \":defaultRenderUtilityList1.utilities\" -nextAvailable;")
        for (node in listOf("color", "roughness", "normal", "height"))
            line("connectAttr \"${n}_$node.message\" \":defaultTextureList1.textures\" -nextAvailable;")
        line("// End of ${set.name}.ma")

        zip(out) {
            val root = set.name
            text("$root/workspace.mel", "workspace -fr \"scene\" \"scenes\";\nworkspace -fr \"sourceImages\" \"sourceimages\";\n")
            text("$root/scenes/${set.name}.ma", scene.toString())
            file("$root/sourceimages/$color", set.color)
            file("$root/sourceimages/$rough", set.rough)
            file("$root/sourceimages/$normal", set.normal)
            file("$root/sourceimages/$height", set.heightMap)
            text("$root/Read me.txt", "1. Unzip.\n2. In Maya: File > Set Project, and pick this folder.\n" +
                "3. Open scenes/${set.name}.ma. Maya 2022 or newer.\n\n" +
                "The plane is ${num(set.width * 100)} x ${num(set.height * 100)} cm, its real size. Relief is ${num(set.depth * 1000)} mm deep.\n")
        }
    }

    // MaterialX ----------------------------------------------------------------------------------------------------

    /** A zip with a MaterialX document (standard surface) and its pictures. Distances are in meters. */
    fun materialx(set: MaterialSet, out: OutputStream) {
        val n = set.name.replace('-', '_')
        fun picture(node: String, type: String, file: String, space: String = "") =
            "    <image name=\"$node\" type=\"$type\">\n" +
            "      <input name=\"file\" type=\"filename\" value=\"textures/$file\"$space />\n" +
            "      <input name=\"texcoord\" type=\"vector2\" nodename=\"uv\" />\n" +
            "    </image>\n"
        val document = "<?xml version=\"1.0\"?>\n" +
            "<materialx version=\"1.38\" colorspace=\"lin_rec709\">\n" +
            "  <nodegraph name=\"NG_$n\">\n" +
            "    <texcoord name=\"uv\" type=\"vector2\" />\n" +
            picture("color", "color3", "${set.name}_color.jpg", " colorspace=\"srgb_texture\"") +
            picture("roughness", "float", "${set.name}_roughness.png") +
            picture("normal", "vector3", "${set.name}_normal.png") +
            picture("height", "float", "${set.name}_height.png") +
            "    <normalmap name=\"bend\" type=\"vector3\">\n" +
            "      <input name=\"in\" type=\"vector3\" nodename=\"normal\" />\n" +
            "    </normalmap>\n" +
            "    <subtract name=\"centred\" type=\"float\">\n" +
            "      <input name=\"in1\" type=\"float\" nodename=\"height\" />\n" +
            "      <input name=\"in2\" type=\"float\" value=\"0.5\" />\n" +
            "    </subtract>\n" +
            "    <output name=\"out_color\" type=\"color3\" nodename=\"color\" />\n" +
            "    <output name=\"out_roughness\" type=\"float\" nodename=\"roughness\" />\n" +
            "    <output name=\"out_normal\" type=\"vector3\" nodename=\"bend\" />\n" +
            "    <output name=\"out_height\" type=\"float\" nodename=\"centred\" />\n" +
            "  </nodegraph>\n" +
            "  <standard_surface name=\"SR_$n\" type=\"surfaceshader\">\n" +
            "    <input name=\"base\" type=\"float\" value=\"1\" />\n" +
            "    <input name=\"base_color\" type=\"color3\" nodegraph=\"NG_$n\" output=\"out_color\" />\n" +
            "    <input name=\"specular_roughness\" type=\"float\" nodegraph=\"NG_$n\" output=\"out_roughness\" />\n" +
            "    <input name=\"normal\" type=\"vector3\" nodegraph=\"NG_$n\" output=\"out_normal\" />\n" +
            "  </standard_surface>\n" +
            "  <displacement name=\"D_$n\" type=\"displacementshader\">\n" +
            "    <input name=\"displacement\" type=\"float\" nodegraph=\"NG_$n\" output=\"out_height\" />\n" +
            "    <input name=\"scale\" type=\"float\" value=\"${num(set.depth)}\" />\n" +
            "  </displacement>\n" +
            "  <surfacematerial name=\"M_$n\" type=\"material\">\n" +
            "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"SR_$n\" />\n" +
            "    <input name=\"displacementshader\" type=\"displacementshader\" nodename=\"D_$n\" />\n" +
            "  </surfacematerial>\n" +
            "</materialx>\n"
        zip(out) {
            text("${set.name}/${set.name}.mtlx", document)
            file("${set.name}/textures/${set.name}_color.jpg", set.color)
            file("${set.name}/textures/${set.name}_roughness.png", set.rough)
            file("${set.name}/textures/${set.name}_normal.png", set.normal)
            file("${set.name}/textures/${set.name}_height.png", set.heightMap)
        }
    }

    // glTF ---------------------------------------------------------------------------------------------------------

    /** A .glb: a flat plane at real size with the material. The format has no place for a height map. */
    fun glb(set: MaterialSet, out: OutputStream) {
        val x = (set.width / 2).toFloat()
        val z = (set.height / 2).toFloat()
        // Four corners, far left first: positions, normals, tangents, texture coordinates, then two triangles.
        val corners = arrayOf(floatArrayOf(-x, -z, 0f, 0f), floatArrayOf(x, -z, 1f, 0f), floatArrayOf(x, z, 1f, 1f), floatArrayOf(-x, z, 0f, 1f))
        val mesh = ByteBuffer.allocate(4 * (12 + 12 + 16 + 8) + 12).order(ByteOrder.LITTLE_ENDIAN)
        for (c in corners) mesh.putFloat(c[0]).putFloat(0f).putFloat(c[1])
        for (c in corners) mesh.putFloat(0f).putFloat(1f).putFloat(0f)
        for (c in corners) mesh.putFloat(1f).putFloat(0f).putFloat(0f).putFloat(1f)
        for (c in corners) mesh.putFloat(c[2]).putFloat(c[3])
        for (i in intArrayOf(0, 3, 2, 0, 2, 1)) mesh.putShort(i.toShort())

        val pictures = listOf(Triple(set.color, "color", "image/jpeg"), Triple(set.rough, "roughness", "image/png"),
            Triple(set.normal, "normal", "image/png"))
        val views = StringBuilder(
            """{"buffer":0,"byteOffset":0,"byteLength":48,"target":34962},{"buffer":0,"byteOffset":48,"byteLength":48,"target":34962},""" +
            """{"buffer":0,"byteOffset":96,"byteLength":64,"target":34962},{"buffer":0,"byteOffset":160,"byteLength":32,"target":34962},""" +
            """{"buffer":0,"byteOffset":192,"byteLength":12,"target":34963}""")
        var length = mesh.capacity().toLong()
        for ((file, _, _) in pictures) {
            views.append(",{\"buffer\":0,\"byteOffset\":$length,\"byteLength\":${file.length()}}")
            length += (file.length() + 3) / 4 * 4
        }
        val images = pictures.withIndex().joinToString(",") { (i, p) -> """{"bufferView":${5 + i},"mimeType":"${p.third}","name":"${set.name}_${p.second}"}""" }
        val json = """{"asset":{"version":"2.0","generator":"Texture Extractor"},"scene":0,"scenes":[{"nodes":[0]}],""" +
            """"nodes":[{"mesh":0,"name":"${set.name}"}],""" +
            """"meshes":[{"name":"${set.name}","primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TANGENT":2,"TEXCOORD_0":3},"indices":4,"material":0}]}],""" +
            """"materials":[{"name":"${set.name}","pbrMetallicRoughness":{"baseColorTexture":{"index":0},""" +
            """"metallicRoughnessTexture":{"index":1},"metallicFactor":0,"roughnessFactor":1},"normalTexture":{"index":2}}],""" +
            """"textures":[{"sampler":0,"source":0},{"sampler":0,"source":1},{"sampler":0,"source":2}],""" +
            """"samplers":[{"magFilter":9729,"minFilter":9987,"wrapS":10497,"wrapT":10497}],""" +
            """"images":[$images],""" +
            """"accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[${-x},0,${-z}],"max":[$x,0,$z]},""" +
            """{"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},{"bufferView":2,"componentType":5126,"count":4,"type":"VEC4"},""" +
            """{"bufferView":3,"componentType":5126,"count":4,"type":"VEC2"},{"bufferView":4,"componentType":5123,"count":6,"type":"SCALAR"}],""" +
            """"bufferViews":[$views],"buffers":[{"byteLength":$length}]}"""
        var head = json.toByteArray(Charsets.UTF_8)
        while (head.size % 4 != 0) head += ' '.code.toByte()

        fun ints(vararg v: Int) = ByteBuffer.allocate(4 * v.size).order(ByteOrder.LITTLE_ENDIAN).also { b -> v.forEach { b.putInt(it) } }.array()
        out.write(ints(0x46546C67, 2, (12 + 8 + head.size + 8 + length).toInt()))
        out.write(ints(head.size, 0x4E4F534A))     // "JSON"
        out.write(head)
        out.write(ints(length.toInt(), 0x004E4942))     // "BIN"
        out.write(mesh.array())
        for ((file, _, _) in pictures) {
            val size = file.length()
            copy(file, size, out)
            out.write(ByteArray(((size + 3) / 4 * 4 - size).toInt()))
        }
    }

    // Unity --------------------------------------------------------------------------------------------------------

    /**
     * A .unitypackage with the pictures, their import settings and two materials: one for the Universal pipeline and
     * one for the built-in one. smoothness is a picture whose alpha is one minus the roughness, as Unity wants it.
     */
    fun unity(set: MaterialSet, smoothness: File, out: OutputStream) {
        val folder = "Assets/TextureExtractor/${set.name}"
        fun guid() = UUID.randomUUID().toString().replace("-", "")
        val color = guid()
        val normal = guid()
        val smooth = guid()
        val height = guid()
        // Parallax height is a share of the texture's width.
        val parallax = num((set.depth / set.width).coerceIn(0.005, 0.08))

        GZIPOutputStream(out, 1 shl 16).let { gz ->
            fun asset(id: String, file: String, meta: String, size: Long, content: () -> Unit) {
                tar(gz, "$id/asset", size, content)
                val m = meta.toByteArray()
                tar(gz, "$id/asset.meta", m.size.toLong()) { gz.write(m) }
                val path = "$folder/$file".toByteArray()
                tar(gz, "$id/pathname", path.size.toLong()) { gz.write(path) }
            }
            fun picture(id: String, label: String, file: File, srgb: Boolean, type: Int = 0) =
                asset(id, "${set.name}_$label", textureMeta(id, srgb, type), file.length()) { copy(file, file.length(), gz) }
            picture(color, "color.jpg", set.color, true)
            picture(normal, "normal.png", set.normal, false, 1)
            picture(smooth, "smoothness.png", smoothness, false)
            picture(height, "height.png", set.heightMap, false)
            for (universal in listOf(true, false)) {
                val id = guid()
                val title = set.name + if (universal) " URP" else " Built-in"
                val text = materialText(title, universal, color, normal, smooth, height, parallax).toByteArray()
                val meta = "fileFormatVersion: 2\nguid: $id\nNativeFormatImporter:\n  externalObjects: {}\n" +
                    "  mainObjectFileID: 2100000\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n"
                asset(id, "$title.mat", meta, text.size.toLong()) { gz.write(text) }
            }
            gz.write(ByteArray(1024))     // Two empty records end a tar file.
            gz.finish()
        }
    }

    private fun textureMeta(id: String, srgb: Boolean, type: Int) =
        "fileFormatVersion: 2\nguid: $id\nTextureImporter:\n  serializedVersion: 13\n" +
        "  mipmaps:\n    enableMipMap: 1\n    sRGBTexture: ${if (srgb) 1 else 0}\n" +
        "  maxTextureSize: 16384\n" +
        "  textureSettings:\n    serializedVersion: 2\n    filterMode: 1\n    aniso: 4\n    wrapU: 0\n    wrapV: 0\n    wrapW: 0\n" +
        "  npotScale: 1\n  compressionQuality: 50\n  textureType: $type\n  textureShape: 1\n" +
        "  platformSettings:\n  - serializedVersion: 3\n    buildTarget: DefaultTexturePlatform\n    maxTextureSize: 16384\n" +
        "    textureFormat: -1\n    textureCompression: 1\n    compressionQuality: 50\n" +
        "  userData: \n  assetBundleName: \n  assetBundleVariant: \n"

    private fun materialText(title: String, universal: Boolean, color: String, normal: String, smooth: String,
                             height: String, parallax: String): String {
        val shader = if (universal) "{fileID: 4800000, guid: 933532a4fcc9baf4fa0491de14d08ed7, type: 3}"
            else "{fileID: 46, guid: 0000000000000000f000000000000000, type: 0}"
        val keywords = listOf(if (universal) "_METALLICSPECGLOSSMAP" else "_METALLICGLOSSMAP", "_NORMALMAP", "_PARALLAXMAP")
        val textures = listOf((if (universal) "_BaseMap" else "_MainTex") to color, "_BumpMap" to normal,
            "_MetallicGlossMap" to smooth, "_ParallaxMap" to height)
        return "%YAML 1.1\n%TAG !u! tag:unity3d.com,2011:\n--- !u!21 &2100000\nMaterial:\n" +
            "  serializedVersion: 8\n  m_ObjectHideFlags: 0\n  m_Name: $title\n  m_Shader: $shader\n" +
            "  m_ValidKeywords:\n" + keywords.joinToString("") { "  - $it\n" } +
            "  m_InvalidKeywords: []\n  m_LightmapFlags: 4\n  m_CustomRenderQueue: -1\n" +
            "  m_SavedProperties:\n    serializedVersion: 3\n    m_TexEnvs:\n" +
            textures.joinToString("") { (slot, id) ->
                "    - $slot:\n        m_Texture: {fileID: 2800000, guid: $id, type: 3}\n" +
                "        m_Scale: {x: 1, y: 1}\n        m_Offset: {x: 0, y: 0}\n"
            } +
            "    m_Ints: []\n    m_Floats:\n    - _BumpScale: 1\n    - _Metallic: 0\n    - _Parallax: $parallax\n" +
            "    - _Smoothness: 1\n    - _GlossMapScale: 1\n    - _Glossiness: 0.5\n    - _WorkflowMode: 1\n" +
            "    m_Colors:\n    - _BaseColor: {r: 1, g: 1, b: 1, a: 1}\n    - _Color: {r: 1, g: 1, b: 1, a: 1}\n"
    }

    /** One file in a tar archive: a 512 byte header, the content, and zeros up to the next multiple of 512. */
    private fun tar(out: OutputStream, name: String, size: Long, content: () -> Unit) {
        val head = ByteArray(512)
        fun put(at: Int, text: String) { text.toByteArray(Charsets.US_ASCII).copyInto(head, at) }
        fun octal(at: Int, digits: Int, value: Long) = put(at, value.toString(8).padStart(digits, '0'))
        put(0, name)
        octal(100, 7, 420)     // rw-r--r--
        octal(108, 7, 0)
        octal(116, 7, 0)
        octal(124, 11, size)
        octal(136, 11, System.currentTimeMillis() / 1000)
        put(148, "        ")     // The checksum counts itself as spaces.
        put(156, "0")
        put(257, "ustar")
        put(263, "00")
        octal(148, 6, head.sumOf { (it.toInt() and 0xff).toLong() })
        head[154] = 0
        out.write(head)
        content()
        out.write(ByteArray(((512 - size % 512) % 512).toInt()))
    }

    // Shared -------------------------------------------------------------------------------------------------------

    private class Zip(private val out: ZipOutputStream) {
        fun text(name: String, content: String) {
            out.putNextEntry(ZipEntry(name))
            out.write(content.toByteArray())
            out.closeEntry()
        }

        fun file(name: String, content: File) {
            out.putNextEntry(ZipEntry(name))
            content.inputStream().use { it.copyTo(out) }
            out.closeEntry()
        }
    }

    private fun zip(out: OutputStream, fill: Zip.() -> Unit) {
        val z = ZipOutputStream(out)
        z.setLevel(Deflater.BEST_SPEED)     // The pictures are packed already.
        Zip(z).fill()
        z.finish()
    }

    private fun copy(file: File, size: Long, out: OutputStream) {
        check(file.inputStream().use { it.copyTo(out) } == size) { "a picture changed while it was read" }
    }

    /** A number written with a point and no exponent, whatever the phone's language. */
    private fun num(v: Double) = BigDecimal(v).setScale(6, RoundingMode.HALF_UP).stripTrailingZeros().toPlainString()
}
