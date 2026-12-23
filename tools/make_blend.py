"""Makes app/src/main/assets/export/template.blend, the file the app fills in for the Blender export.

Run with Blender 4.2 LTS (or its bpy module): python tools/make_blend.py
The app (MaterialFiles.kt) swaps the four placeholder images for the scan's maps and the sentinel numbers and name for
the scan's own, so those must match what is written here.
"""
import os
import struct
import zlib

import bpy

# Sentinels, all exact in 32 bit floats and unlikely to turn up by chance.
HALF_W, HALF_H = 1234.5625, 2345.4375
VIEW = 3456.5625
DEPTH = 4567.4375
NAME = "ScanName_______________________"

out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "app", "src", "main", "assets", "export")
os.makedirs(out, exist_ok=True)
tmp = os.path.join(out, "tmp")
os.makedirs(tmp, exist_ok=True)


def png(path, tag, bits=8):
    """A 2 x 2 gray picture whose bytes are different for every tag."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    row = b"\0" + bytes([128, 128] * (bits // 8))
    body = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, bits, 0, 0, 0, 0))
    body += chunk(b"tEXt", b"tag\0placeholder-" + tag.encode()) + chunk(b"IDAT", zlib.compress(row * 2)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(body)


bpy.ops.wm.read_factory_settings(use_empty=False)
for thing in list(bpy.data.objects):
    bpy.data.objects.remove(thing)
for data in (bpy.data.meshes, bpy.data.lights, bpy.data.cameras, bpy.data.materials):
    for block in list(data):
        data.remove(block)

mesh = bpy.data.meshes.new(NAME)
mesh.from_pydata([(-HALF_W, -HALF_H, 0), (HALF_W, -HALF_H, 0), (HALF_W, HALF_H, 0), (-HALF_W, HALF_H, 0)], [], [(0, 1, 2, 3)])
uv = mesh.uv_layers.new(name="UVMap")
for loop, value in zip(uv.data, [(0, 0), (1, 0), (1, 1), (0, 1)]):
    loop.uv = value
plane = bpy.data.objects.new(NAME, mesh)
bpy.context.scene.collection.objects.link(plane)
bpy.context.view_layer.objects.active = plane
plane.select_set(True)

material = bpy.data.materials.new(NAME)
material.use_nodes = True
material.use_fake_user = True
mesh.materials.append(material)
tree = material.node_tree
tree.nodes.clear()


def node(kind, x, y):
    n = tree.nodes.new(kind)
    n.location = (x, y)
    return n


shader = node("ShaderNodeBsdfPrincipled", 0, 300)
output = node("ShaderNodeOutputMaterial", 320, 300)
coords = node("ShaderNodeTexCoord", -1000, 100)
mapping = node("ShaderNodeMapping", -800, 100)
tree.links.new(coords.outputs["UV"], mapping.inputs["Vector"])


def picture(name, file, y, data):
    path = os.path.join(tmp, file)
    png(path, name)
    image = bpy.data.images.load(path)
    image.name = name
    image.colorspace_settings.name = "Non-Color" if data else "sRGB"
    image.pack()
    image.filepath_raw = "//textures/" + file
    for packed in image.packed_files:
        packed.filepath = "//textures/" + file
    n = node("ShaderNodeTexImage", -500, y)
    n.image = image
    n.label = name.capitalize()
    tree.links.new(mapping.outputs["Vector"], n.inputs["Vector"])
    return n


color = picture("color", "color.jpg", 600, False)
rough = picture("roughness", "roughness.png", 300, True)
normal = picture("normal", "normal.png", 0, True)
height = picture("height", "height.png", -300, True)

tree.links.new(color.outputs["Color"], shader.inputs["Base Color"])
tree.links.new(rough.outputs["Color"], shader.inputs["Roughness"])
bend = node("ShaderNodeNormalMap", -180, 0)
tree.links.new(normal.outputs["Color"], bend.inputs["Color"])
tree.links.new(bend.outputs["Normal"], shader.inputs["Normal"])
push = node("ShaderNodeDisplacement", 0, -300)
push.inputs["Midlevel"].default_value = 0.5
push.inputs["Scale"].default_value = DEPTH
tree.links.new(height.outputs["Color"], push.inputs["Height"])
tree.links.new(shader.outputs["BSDF"], output.inputs["Surface"])
tree.links.new(push.outputs["Displacement"], output.inputs["Displacement"])

# Open with the surface already textured, seen from above.
for screen in bpy.data.screens:
    for area in screen.areas:
        if area.type != "VIEW_3D":
            continue
        for space in area.spaces:
            if space.type != "VIEW_3D":
                continue
            space.shading.type = "MATERIAL"
            space.clip_start = 0.001
            view = space.region_3d
            view.view_perspective = "PERSP"
            view.view_location = (0, 0, 0)
            view.view_rotation = (1, 0, 0, 0)
            view.view_distance = VIEW

bpy.ops.wm.save_as_mainfile(filepath=os.path.join(out, "template.blend"), compress=False, relative_remap=False)
for f in os.listdir(tmp):
    os.remove(os.path.join(tmp, f))
os.rmdir(tmp)

# Blender keeps whatever was in a path field before, after the end of the new path. Blank it.
saved = os.path.join(out, "template.blend")
with open(saved, "rb") as f:
    data = bytearray(f.read())
for file in ("color.jpg", "roughness.png", "normal.png", "height.png"):
    path = b"//textures/" + file.encode() + b"\0"
    at = data.find(path)
    while at >= 0:
        data[at + len(path):at + 1024] = bytes(1024 - len(path))
        at = data.find(path, at + 1)
with open(saved, "wb") as f:
    f.write(data)
backup = os.path.join(out, "template.blend1")
if os.path.exists(backup):
    os.remove(backup)
print("written")
