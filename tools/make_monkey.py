"""Makes app/src/main/assets/monkey.mesh, the monkey head among the 3D view's shapes.

The shape is Suzanne, Blender's test model, from the Khronos glTF sample assets (Models/Suzanne/glTF), where it is
given to the public domain (CC0, by Norbert Nopper for UX3D). Its own texture layout is very uneven, so this unwraps it
again, with the same size of texture everywhere.

Needs the bpy module of Blender 5.0: python tools/make_monkey.py <folder with Suzanne.gltf>
Prints the sizes of the parts, which Models.kt has to match.

The file: the numbers of vertices, indices and parts, then where each part's indices end (all 32 bit integers), then
the vertices as 12 floats each (see Models.kt), then the indices. Little endian.
"""
import heapq
import json
import math
import os
import struct
import sys

import bpy
import bmesh      # only there once bpy is loaded
import numpy as np

WIDE = 2.3          # from ear tip to ear tip, in model units
DEEP = 0.3          # how far back the eye sockets go
EDGE = 0.03         # relief settles down this close to a cut, so that the pieces stay joined
PARTS = ["Face", "Head", "Ears", "Eyes"]
FACE, HEAD, EARS, EYES = range(4)

folder = sys.argv[1]
gltf = json.load(open(os.path.join(folder, "Suzanne.gltf")))
raw = open(os.path.join(folder, gltf["buffers"][0]["uri"]), "rb").read()


def accessor(i):
    a = gltf["accessors"][i]
    view = gltf["bufferViews"][a["bufferView"]]
    n = {"SCALAR": 1, "VEC3": 3}[a["type"]]
    kind = {5123: np.uint16, 5126: np.float32}[a["componentType"]]
    at = view.get("byteOffset", 0) + a.get("byteOffset", 0)
    return np.frombuffer(raw, kind, a["count"] * n, at).reshape(a["count"], n)


primitive = gltf["meshes"][0]["primitives"][0]
points = accessor(primitive["attributes"]["POSITION"]).astype(float)
triangles = accessor(primitive["indices"]).ravel().astype(int).reshape(-1, 3)
# One vertex per place.
points, weld = np.unique(points.round(5), axis=0, return_inverse=True)
triangles = weld.ravel()[triangles]

# The head is the biggest connected piece, the eyes are the two others.
parent = list(range(len(points)))


def root(x):
    while parent[x] != x:
        parent[x] = parent[parent[x]]
        x = parent[x]
    return x


for t in triangles:
    for k in t[1:]:
        parent[root(k)] = root(t[0])
pieces = np.array([root(t[0]) for t in triangles])
head = max(set(pieces), key=lambda p: (pieces == p).sum())


def chart(t):
    """Which part a triangle goes to. The head's back is cut down the middle, or it would not lie flat."""
    x, y, z = points[triangles[t]].mean(0)
    if pieces[t] != head:
        return (EYES, int(x > 0))
    if abs(x) > 0.86 and z < 0:
        return (EARS, int(x > 0))
    if z > 0.18:
        return (FACE, 0)
    return (HEAD, int(x > 0))


charts = sorted({chart(t) for t in range(len(triangles))})

# Smooth it with Blender, keeping track of which chart each face belongs to.
bpy.ops.wm.read_factory_settings(use_empty=True)
mesh = bpy.data.meshes.new("monkey")
mesh.from_pydata(points.tolist(), [], triangles.tolist())
for _ in charts:
    mesh.materials.append(bpy.data.materials.new("chart"))
for t, face in enumerate(mesh.polygons):
    face.material_index = charts.index(chart(t))
    face.use_smooth = True
thing = bpy.data.objects.new("monkey", mesh)
bpy.context.collection.objects.link(thing)
bpy.context.view_layer.objects.active = thing
thing.select_set(True)

bm = bmesh.new()
bm.from_mesh(mesh)
bmesh.ops.join_triangles(bm, faces=bm.faces, cmp_materials=True,
                         angle_face_threshold=math.radians(60), angle_shape_threshold=math.radians(60))
bm.to_mesh(mesh)
bm.free()
smooth = thing.modifiers.new("smooth", "SUBSURF")
smooth.levels = smooth.render_levels = 2
bpy.ops.object.modifier_apply(modifier=smooth.name)

bm = bmesh.new()
bm.from_mesh(mesh)
for edge in bm.edges:
    edge.seam = len(edge.link_faces) != 2 or edge.link_faces[0].material_index != edge.link_faces[1].material_index
bmesh.ops.triangulate(bm, faces=bm.faces)
if not bm.loops.layers.uv:
    bm.loops.layers.uv.new()
bm.to_mesh(mesh)
bm.free()
bpy.ops.object.mode_set(mode="EDIT")
bpy.ops.mesh.select_all(action="SELECT")
bpy.ops.uv.unwrap(method="MINIMUM_STRETCH", margin=0.01, iterations=200)
bpy.ops.object.mode_set(mode="OBJECT")

P = np.array([v.co for v in mesh.vertices], float)
T = np.array([[mesh.loops[i].vertex_index for i in f.loop_indices] for f in mesh.polygons])
which = np.array([f.material_index for f in mesh.polygons])
layer = mesh.uv_layers.active.data
uv = np.array([[layer[i].uv for i in f.loop_indices] for f in mesh.polygons], float)

low, high = P.min(0), P.max(0)
P = (P - (low + high) / 2) * (WIDE / (high[0] - low[0]))

# Smooth normals, shared across the cuts.
cross = np.cross(P[T[:, 1]] - P[T[:, 0]], P[T[:, 2]] - P[T[:, 0]])
normal = np.zeros_like(P)
for k in range(3):
    np.add.at(normal, T[:, k], cross)
normal /= np.linalg.norm(normal, axis=1)[:, None]

# How far each vertex is from the nearest cut or hole, along the mesh.
near = [set() for _ in P]
sides = {}
for f, t in enumerate(T):
    for a, b in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0])):
        near[a].add(b)
        near[b].add(a)
        sides.setdefault((min(a, b), max(a, b)), []).append(which[f])
far = np.full(len(P), np.inf)
queue = []
for (a, b), of in sides.items():
    if len(of) != 2 or of[0] != of[1]:
        for v in (a, b):
            if far[v] > 0:
                far[v] = 0
                queue.append((0.0, v))
heapq.heapify(queue)
while queue:
    d, a = heapq.heappop(queue)
    if d > far[a]:
        continue
    for b in near[a]:
        step = d + np.linalg.norm(P[a] - P[b])
        if step < far[b] and step < EDGE:
            far[b] = step
            heapq.heappush(queue, (step, b))
lift = np.clip(far / EDGE, 0.001, 1.0)

# Each chart in model units, upright, then the charts of a part side by side from the part's corner.
laid = {}
for c, (part, side) in enumerate(charts):
    faces = np.where(which == c)[0]
    flat = uv[faces]
    solid = P[T[faces]]
    a = flat[:, 1] - flat[:, 0]
    b = flat[:, 2] - flat[:, 0]
    areas = (a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0]) / 2
    assert areas.sum() > 0, "mirrored chart"
    real = np.linalg.norm(np.cross(solid[:, 1] - solid[:, 0], solid[:, 2] - solid[:, 0]), axis=1) / 2
    flat = flat * math.sqrt(real.sum() / areas.sum())
    # Turn it so that the way up on the head is up on the chart.
    up = np.zeros(2)
    for tri, at, weight in zip(solid, flat, real):
        edges = np.array([at[1] - at[0], at[2] - at[0]])
        rise = np.array([tri[1, 1] - tri[0, 1], tri[2, 1] - tri[0, 1]])
        if abs(np.linalg.det(edges)) > 1e-12:
            up += np.linalg.solve(edges, rise) * weight
    angle = math.pi / 2 - math.atan2(up[1], up[0])
    turn = np.array([[math.cos(angle), -math.sin(angle)], [math.sin(angle), math.cos(angle)]])
    flat = flat @ turn.T
    flat -= flat.reshape(-1, 2).min(0)
    laid[c] = (faces, flat)

sizes = []
for part in range(len(PARTS)):
    at = 0.0
    tall = 0.0
    for c, (p, side) in enumerate(charts):
        if p != part:
            continue
        faces, flat = laid[c]
        flat = flat + [at, 0]
        laid[c] = (faces, flat)
        wide, high = flat.reshape(-1, 2).max(0)
        at = wide + 0.05
        tall = max(tall, high)
    sizes.append((at - 0.05, tall))

vertices = []
indices = []
ends = []
closing = []        # which of the indices close the eye sockets


def close_sockets(number):
    """The eyeballs don't fill their sockets, so one could see through the head past them. Each socket gets walls going
    straight back and a bottom, painted with what is at its rim. number: the face's vertex for each (place, texture)."""
    at_rim = {v: i for (v, a, b), i in number.items()}
    rim = []
    for f, t in enumerate(T):
        if charts[which[f]][0] == EYES:
            continue
        for a, b in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0])):
            if len(sides[(min(a, b), max(a, b))]) == 1:
                rim.append((a, b))
    group = {}

    def top(v):
        while group.setdefault(v, v) != v:
            v = group[v]
        return v

    for a, b in rim:
        group[top(a)] = top(b)
    loops = {}
    for a, b in rim:
        loops.setdefault(top(a), []).append((a, b))
    back = np.array([0, 0, DEEP])
    for loop in loops.values():
        middle = np.mean([P[a] for a, b in loop], axis=0) - back
        under = np.mean([vertices[at_rim[a]][10:] for a, b in loop], axis=0)
        for a, b in loop:
            ua = vertices[at_rim[a]][10:]
            ub = vertices[at_rim[b]][10:]
            front_a, front_b, rear_a, rear_b = (P[a], ua), (P[b], ub), (P[a] - back, ua), (P[b] - back, ub)
            for tri in ((front_b, front_a, rear_a), (front_b, rear_a, rear_b), (rear_b, rear_a, (middle, under))):
                n = np.cross(tri[1][0] - tri[0][0], tri[2][0] - tri[0][0])
                n /= max(np.linalg.norm(n), 1e-9)
                t = tri[1][0] - tri[0][0]
                t /= max(np.linalg.norm(t), 1e-9)
                for point, texture in tri:
                    closing.append(len(indices))
                    indices.append(len(vertices))
                    vertices.append([*point, *n, *t, 0.001, *texture])
    print("closed", len(loops), "sockets")


for part in range(len(PARTS)):
    for c, (p, side) in enumerate(charts):
        if p != part:
            continue
        faces, flat = laid[c]
        # The tangent is the direction in which the texture runs right.
        tangent = {}
        bitangent = {}
        for f, at in zip(faces, flat):
            tri = P[T[f]]
            edges = np.array([at[1] - at[0], at[2] - at[0]])
            if abs(np.linalg.det(edges)) < 1e-12:
                continue
            along = np.linalg.solve(edges, np.array([tri[1] - tri[0], tri[2] - tri[0]]))
            weight = np.linalg.norm(np.cross(tri[1] - tri[0], tri[2] - tri[0]))
            for v in T[f]:
                tangent[v] = tangent.get(v, 0) + along[0] / np.linalg.norm(along[0]) * weight
                bitangent[v] = bitangent.get(v, 0) + along[1] / np.linalg.norm(along[1]) * weight
        number = {}
        for f, at in zip(faces, flat):
            for v, (a, b) in zip(T[f], at):
                key = (v, round(a, 5), round(b, 5))
                if key not in number:
                    n = normal[v]
                    t = tangent.get(v, np.array([1.0, 0, 0]))
                    t = t - n * n.dot(t)
                    t = t / max(np.linalg.norm(t), 1e-9)
                    side = -1.0 if np.cross(n, t).dot(bitangent.get(v, np.array([0, 1.0, 0]))) < 0 else 1.0
                    number[key] = len(vertices)
                    vertices.append([*P[v], *n, *t, side * lift[v], a, b])
                indices.append(number[key])
        if part == FACE:
            close_sockets(number)
    ends.append(len(indices))

out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "app", "src", "main", "assets", "monkey.mesh")
with open(out, "wb") as f:
    f.write(struct.pack("<3i", len(vertices), len(indices), len(ends)))
    f.write(struct.pack(f"<{len(ends)}i", *ends))
    f.write(np.array(vertices, "<f4").tobytes())
    f.write(np.array(indices, "<i4").tobytes())
print("vertices", len(vertices), "triangles", len(indices) // 3, "bytes", os.path.getsize(out))
for name, (w, h) in zip(PARTS, sizes):
    print(f"{name}: {w:.3f} x {h:.3f}")

# How even the texture is: model units per texture unit, per triangle, where 1 is perfect.
V = np.array(vertices)
I = np.delete(np.array(indices), closing).reshape(-1, 3)
scale = []
area = []
for t in I:
    a3 = np.linalg.norm(np.cross(V[t[1], :3] - V[t[0], :3], V[t[2], :3] - V[t[0], :3]))
    e = np.array([V[t[1], 10:] - V[t[0], 10:], V[t[2], 10:] - V[t[0], 10:]])
    J = np.linalg.pinv(e) @ np.array([V[t[1], :3] - V[t[0], :3], V[t[2], :3] - V[t[0], :3]])
    s = np.linalg.svd(J, compute_uv=False)
    scale.append(s[:2])
    area.append(a3)
scale = np.array(scale)
area = np.array(area)
for name, v in (("size", np.sqrt(scale[:, 0] * scale[:, 1])), ("stretch", scale[:, 0] / np.maximum(scale[:, 1], 1e-9))):
    order = np.argsort(v)
    share = np.cumsum(area[order]) / area.sum()
    print(name, [round(float(v[order][np.searchsorted(share, p)]), 2) for p in (0.02, 0.1, 0.5, 0.9, 0.98)])
