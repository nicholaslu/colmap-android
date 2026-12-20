"""Synthetic room flight with exact ground truth (Blender, run headless).

blender -b --factory-startup -P render_room.py -- <tex_dir> <out_scene_dir> [frames] [first] [last]

Writes, in the layout prepare_eth3d.py reads:
  <out>/images/frame_NNNN.png                         1920x1080 pinhole renders
  <out>/dslr_calibration_undistorted/cameras.txt      PINHOLE, COLMAP pixel origin
  <out>/dslr_calibration_undistorted/images.txt       world-to-camera, OpenCV axes
The room is 7 x 5 x 3 m, walls and furniture covered with photos (textures),
camera flies 1.25 laps of an ellipse looking outwards, like a slow drone video
(300 frames = 2 min at 0.4 s). Fixed seed: the scene is identical every run.
"""
import glob
import math
import os
import random
import sys

import bpy
from mathutils import Matrix, Vector, Euler

argv = sys.argv[sys.argv.index("--") + 1:]
TEX, OUT = argv[0], argv[1]
N = int(argv[2]) if len(argv) > 2 else 300
FIRST = int(argv[3]) if len(argv) > 3 else 0
LAST = int(argv[4]) if len(argv) > 4 else N - 1
W, H = 1920, 1080
HFOV = math.radians(82.0)
SHIFT = (0.0035, -0.0021)  # principal point a few px off centre
RX, RY, RZ = 3.5, 2.5, 3.0  # room half sizes x, y and height

random.seed(7)
textures = sorted(glob.glob(os.path.join(TEX, "*.jpg")))
assert len(textures) >= 100, "run make_room_textures.py first"
random.shuffle(textures)
tex_iter = iter(textures * 3)

# ---------------------------------------------------------------- scene
bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
for eng in ("BLENDER_EEVEE", "BLENDER_EEVEE_NEXT"):
    try:
        scene.render.engine = eng
        break
    except TypeError:
        pass
scene.render.resolution_x, scene.render.resolution_y = W, H
scene.render.resolution_percentage = 100
scene.render.image_settings.file_format = "PNG"
scene.render.image_settings.color_depth = "8"
scene.render.film_transparent = False
scene.view_settings.view_transform = "Standard"
try:
    scene.eevee.taa_render_samples = 32
except AttributeError:
    pass

world = bpy.data.worlds.new("w")
scene.world = world
world.use_nodes = True
world.node_tree.nodes["Background"].inputs[1].default_value = 0.15


def image_material(path):
    m = bpy.data.materials.new(os.path.basename(path))
    m.use_nodes = True
    nt = m.node_tree
    bsdf = nt.nodes["Principled BSDF"]
    bsdf.inputs["Roughness"].default_value = 0.8
    tex = nt.nodes.new("ShaderNodeTexImage")
    tex.image = bpy.data.images.load(path)
    tex.interpolation = "Cubic"
    nt.links.new(tex.outputs["Color"], bsdf.inputs["Base Color"])
    return m


def noise_material(name, scale, c1, c2):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    bsdf = nt.nodes["Principled BSDF"]
    bsdf.inputs["Roughness"].default_value = 0.9
    coord = nt.nodes.new("ShaderNodeTexCoord")  # object space, metres
    noise = nt.nodes.new("ShaderNodeTexNoise")
    noise.inputs["Scale"].default_value = scale
    noise.inputs["Detail"].default_value = 15.0
    noise.inputs["Roughness"].default_value = 0.65
    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.inputs["Scale"].default_value = scale * 3.0
    nt.links.new(coord.outputs["Object"], noise.inputs["Vector"])
    nt.links.new(coord.outputs["Object"], vor.inputs["Vector"])
    mix = nt.nodes.new("ShaderNodeMix")
    mix.data_type = "FLOAT"
    mix.inputs["Factor"].default_value = 0.3
    nt.links.new(noise.outputs["Fac"], mix.inputs["A"])
    nt.links.new(vor.outputs["Distance"], mix.inputs["B"])
    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].color = (*c1, 1)
    ramp.color_ramp.elements[0].position = 0.3
    ramp.color_ramp.elements[1].color = (*c2, 1)
    ramp.color_ramp.elements[1].position = 0.7
    nt.links.new(mix.outputs[0], ramp.inputs["Fac"])
    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Base Color"])
    return m


def box(center, size, rot_z=0.0, mat=None, uv_image=False):
    bpy.ops.mesh.primitive_cube_add(size=1, location=center)
    o = bpy.context.active_object
    o.scale = size
    o.rotation_euler = (0, 0, rot_z)
    bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
    if mat:
        o.data.materials.append(mat)
    return o


def panel(center, normal_yaw, w, h, mat, tilt=0.0):
    """Vertical photo panel; normal_yaw = direction its front faces."""
    bpy.ops.mesh.primitive_plane_add(size=1, location=center)
    o = bpy.context.active_object
    o.scale = (w, h, 1)
    o.rotation_euler = Euler((math.pi / 2 + tilt, 0, normal_yaw - math.pi / 2 + math.pi), "XYZ")
    bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
    o.data.materials.append(mat)
    return o


plaster = noise_material("plaster", 9.0, (0.40, 0.38, 0.35), (0.60, 0.58, 0.53))
floor_m = noise_material("floor", 5.0, (0.25, 0.17, 0.10), (0.62, 0.45, 0.30))
ceil_m = noise_material("ceil", 6.0, (0.6, 0.6, 0.62), (0.9, 0.9, 0.9))

# room shell (normals point inwards are irrelevant for Eevee with backface on)
box((0, 0, -0.05), (2 * RX, 2 * RY, 0.1), mat=floor_m)
box((0, 0, RZ + 0.05), (2 * RX, 2 * RY, 0.1), mat=ceil_m)
box((RX + 0.05, 0, RZ / 2), (0.1, 2 * RY, RZ), mat=plaster)
box((-RX - 0.05, 0, RZ / 2), (0.1, 2 * RY, RZ), mat=plaster)
box((0, RY + 0.05, RZ / 2), (2 * RX, 0.1, RZ), mat=plaster)
box((0, -RY - 0.05, RZ / 2), (2 * RX, 0.1, RZ), mat=plaster)

# photo panels on every wall, 2 rows, random sizes, small gaps
walls = [  # (fixed coordinate, axis along wall, half length, inward normal yaw)
    ("x", RX - 0.01, RY, math.pi),
    ("x", -RX + 0.01, RY, 0.0),
    ("y", RY - 0.01, RX, -math.pi / 2),
    ("y", -RY + 0.01, RX, math.pi / 2),
]
for axis, fixed, half, yaw in walls:
    for zc in (0.85, 2.05):
        s = -half + 0.1
        while s < half - 0.5:
            w = random.uniform(0.7, 1.3)
            w = min(w, half - 0.1 - s)
            h = w / 1.5
            if h > 1.1:
                h = 1.1
            c = s + w / 2
            loc = (fixed, c, zc + random.uniform(-0.1, 0.1)) if axis == "x" else (c, fixed, zc + random.uniform(-0.1, 0.1))
            panel(loc, yaw, w, h, image_material(next(tex_iter)))
            s += w + random.uniform(0.05, 0.25)
# floor rugs and ceiling posters (horizontal photos)
for _ in range(10):
    bpy.ops.mesh.primitive_plane_add(size=1, location=(random.uniform(-3, 3), random.uniform(-2, 2), 0.004 + random.random() * 0.002))
    o = bpy.context.active_object
    o.scale = (random.uniform(0.8, 1.5), random.uniform(0.6, 1.0), 1)
    o.rotation_euler = (0, 0, random.uniform(0, math.pi))
    o.data.materials.append(image_material(next(tex_iter)))
# furniture: textured boxes along the walls, away from the flight path
for _ in range(16):
    while True:
        x, y = random.uniform(-RX + 0.5, RX - 0.5), random.uniform(-RY + 0.5, RY - 0.5)
        if (x / 3.0) ** 2 + (y / 2.0) ** 2 > 1.0:
            break
    sx, sy, sz = random.uniform(0.3, 0.9), random.uniform(0.3, 0.7), random.uniform(0.3, 1.3)
    box((x, y, sz / 2), (sx, sy, sz), rot_z=random.uniform(0, math.pi), mat=image_material(next(tex_iter)))
# a few columns
for _ in range(4):
    while True:
        x, y = random.uniform(-RX + 0.6, RX - 0.6), random.uniform(-RY + 0.6, RY - 0.6)
        if (x / 3.1) ** 2 + (y / 2.1) ** 2 > 1.0:
            break
    bpy.ops.mesh.primitive_cylinder_add(radius=random.uniform(0.12, 0.25), depth=RZ, location=(x, y, RZ / 2))
    o = bpy.context.active_object
    bpy.ops.object.shade_smooth()
    o.data.materials.append(noise_material("col", 20.0, (0.2, 0.25, 0.3), (0.7, 0.6, 0.5)))

# lights
for x in (-2.0, 0.0, 2.0):
    for y in (-1.2, 1.2):
        bpy.ops.object.light_add(type="AREA", location=(x, y, RZ - 0.05))
        L = bpy.context.active_object
        L.data.energy = 45
        L.data.size = 0.8

# camera
cam_data = bpy.data.cameras.new("cam")
cam_data.sensor_fit = "HORIZONTAL"
cam_data.sensor_width = 36.0
cam_data.lens = 18.0 / math.tan(HFOV / 2)
cam_data.shift_x, cam_data.shift_y = SHIFT
cam_data.clip_start = 0.05
cam = bpy.data.objects.new("cam", cam_data)
scene.collection.objects.link(cam)
scene.camera = cam


def pose(i):
    t = i / N
    th = 2 * math.pi * 1.25 * t
    a, b = 2.3, 1.45
    x, y = a * math.cos(th), b * math.sin(th)
    z = 1.45 + 0.3 * math.sin(2 * math.pi * 3 * t)
    # outward normal of the ellipse, plus slow yaw wobble
    yaw = math.atan2(math.sin(th) / b, math.cos(th) / a) + 0.35 * math.sin(2 * math.pi * 2 * t)
    pitch = math.radians(6 + 8 * math.sin(2 * math.pi * 5 * t))  # + = down
    roll = math.radians(3 * math.sin(2 * math.pi * 7 * t))
    # Blender camera looks along -Z; yaw 0 should look along +X
    R = (Matrix.Rotation(yaw, 4, "Z") @ Matrix.Rotation(pitch, 4, "Y") @
         Matrix.Rotation(roll, 4, "X") @ Euler((math.pi / 2, 0, -math.pi / 2), "XYZ").to_matrix().to_4x4())
    return Matrix.Translation((x, y, z)) @ R


fx = W * cam_data.lens / cam_data.sensor_width
fy = fx
cx = W / 2 - SHIFT[0] * W  # COLMAP origin: first pixel centre = 0.5
cy = H / 2 + SHIFT[1] * W
os.makedirs(os.path.join(OUT, "images"), exist_ok=True)
cal = os.path.join(OUT, "dslr_calibration_undistorted")
os.makedirs(cal, exist_ok=True)
with open(os.path.join(cal, "cameras.txt"), "w") as f:
    f.write(f"1 PINHOLE {W} {H} {fx:.9f} {fy:.9f} {cx:.9f} {cy:.9f}\n")
flip = Matrix(((1, 0, 0), (0, -1, 0), (0, 0, -1)))  # Blender cam -> OpenCV cam
lines = []
for i in range(N):
    M = pose(i)
    Rwc = M.to_3x3()
    C = M.to_translation()
    Rcw = flip @ Rwc.transposed()
    t = -(Rcw @ C)
    q = Rcw.to_quaternion()
    if q.w < 0:
        q = -q
    lines.append(f"{i + 1} {q.w:.12f} {q.x:.12f} {q.y:.12f} {q.z:.12f} "
                 f"{t.x:.12f} {t.y:.12f} {t.z:.12f} 1 frame_{i:04d}.png\n\n")
with open(os.path.join(cal, "images.txt"), "w") as f:
    f.writelines(lines)

for i in range(FIRST, LAST + 1):
    path = os.path.join(OUT, "images", f"frame_{i:04d}.png")
    if os.path.exists(path):
        continue
    cam.matrix_world = pose(i)
    scene.render.filepath = path
    bpy.ops.render.render(write_still=True)
    print(f"rendered {i}", flush=True)
