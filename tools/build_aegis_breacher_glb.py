# SPDX-License-Identifier: AGPL-3.0-only
"""
Clean-room Blender 5.3 hard-surface sculptor and Cycles PBR baker for the
Step-16 `AEGIS-BREACHER` heavy armored ballistic-shield breacher mob
(`assets/models/mobs/aegis_breacher.glb`).

Pass-2 studio production sculpt:
  - Imposing industrial-military EOD / foundry breacher silhouette (~1.92 m tall,
    0.96 m wide curved faceted ballistic shield spanning X = -0.48..+0.48 m).
  - Exact glTF Y-up node hierarchy for `Mob3DRenderer`:
      `mob_body`
        -> torso armor, ribbed ballistic undersuit, heavy EOD helmet + antenna,
           dual-tank rear capacitor backpack, wide ballistic breacher shield,
           `aegis_breacher_strobe_bar` (5-cell xenon/LED flash array mesh),
           `weakpoint_glow` -> recessed cyan visor slit + rangefinder glints,
           `limb_l` / `limb_r` (layered pauldrons, braced gauntlets, shield grip
           + compact breacher ram-carbine through right shield port notch),
           `leg_rl` / `leg_rr` (layered cuisses, knee guards, bolted greaves,
           outer hydraulic exo-pistons, heavy lugged combat boots flush at Z=0).
"""

import math
import os
import sys
import bmesh
import bpy
from mathutils import Euler, Matrix, Vector


def parse_output_path():
    argv = sys.argv
    if "--" in argv:
        idx = argv.index("--")
        if idx + 1 < len(argv):
            return os.path.abspath(argv[idx + 1])
    return os.path.abspath("assets/models/mobs/aegis_breacher.glb")


def reset_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = 16
    scene.cycles.use_adaptive_sampling = True
    scene.cycles.use_denoising = False
    scene.cycles.max_bounces = 2
    scene.cycles.diffuse_bounces = 1
    scene.cycles.glossy_bounces = 1


# ---------------------------------------------------------------------------
# Hard-Surface BMesh Sculpting Helpers
# ---------------------------------------------------------------------------

def _append_sub(bm, sub):
    bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
    tmp = bpy.data.meshes.new("_tmp_ab")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def add_bevel_box(bm, center, size, rot=(0.0, 0.0, 0.0), bevel=0.009,
                  taper_top=(1.0, 1.0), taper_bot=(1.0, 1.0), segs=1):
    """Creates a chamfered composite armor block with optional top/bottom taper."""
    sub = bmesh.new()
    bmesh.ops.create_cube(sub, size=1.0)
    sx, sy, sz = size
    for v in sub.verts:
        tx, ty = taper_top if v.co.z > 0.0 else taper_bot
        v.co = Vector((v.co.x * sx * tx, v.co.y * sy * ty, v.co.z * sz))
    if bevel > 1e-4 and segs > 0:
        bmesh.ops.bevel(
            sub,
            geom=list(sub.edges),
            offset=min(bevel, min(sx, sy, sz) * 0.34),
            offset_type="OFFSET",
            segments=segs,
            profile=0.55,
            affect="EDGES",
            clamp_overlap=True,
        )
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    for v in sub.verts:
        v.co = (rm @ v.co) + c
    _append_sub(bm, sub)


def add_prism_xz(bm, pts_xz, y_back, y_front, bevel=0.008, segs=1,
                 taper_front=1.0, taper_back=1.0, center_pivot=(0.0, 0.0)):
    """Extrudes a 2D XZ polygon along Y from y_back to y_front with chamfer."""
    sub = bmesh.new()
    cx, cz = center_pivot
    v_back = []
    v_front = []
    for x, z in pts_xz:
        v_back.append(sub.verts.new((cx + (x - cx) * taper_back, y_back, cz + (z - cz) * taper_back)))
        v_front.append(sub.verts.new((cx + (x - cx) * taper_front, y_front, cz + (z - cz) * taper_front)))
    n = len(pts_xz)
    sub.faces.new(list(reversed(v_back)))
    sub.faces.new(v_front)
    for i in range(n):
        inext = (i + 1) % n
        sub.faces.new((v_back[i], v_back[inext], v_front[inext], v_front[i]))
    bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
    if bevel > 1e-4 and segs > 0:
        bmesh.ops.bevel(
            sub,
            geom=list(sub.edges),
            offset=bevel,
            offset_type="OFFSET",
            segments=segs,
            profile=0.55,
            affect="EDGES",
            clamp_overlap=True,
        )
    _append_sub(bm, sub)


def add_cylinder(bm, p0, p1, r0, r1=None, segs=8, bevel=0.0):
    if r1 is None:
        r1 = r0
    a = Vector(p0)
    b = Vector(p1)
    axis = b - a
    if axis.length < 1e-6:
        return
    z_dir = axis.normalized()
    ref = Vector((0.0, 0.0, 1.0)) if abs(z_dir.z) < 0.88 else Vector((1.0, 0.0, 0.0))
    x_dir = ref.cross(z_dir).normalized()
    y_dir = z_dir.cross(x_dir).normalized()

    sub = bmesh.new()
    ring0 = []
    ring1 = []
    for j in range(segs):
        ang = (2.0 * math.pi * j) / segs
        d = x_dir * math.cos(ang) + y_dir * math.sin(ang)
        ring0.append(sub.verts.new(a + d * r0))
        ring1.append(sub.verts.new(b + d * r1))
    for j in range(segs):
        jn = (j + 1) % segs
        sub.faces.new((ring0[j], ring0[jn], ring1[jn], ring1[j]))
    sub.faces.new(list(reversed(ring0)))
    sub.faces.new(ring1)
    bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
    if bevel > 1e-4:
        bmesh.ops.bevel(
            sub,
            geom=list(sub.edges),
            offset=min(bevel, min(r0, r1) * 0.30),
            offset_type="OFFSET",
            segments=1,
            profile=0.6,
            affect="EDGES",
            clamp_overlap=True,
        )
    _append_sub(bm, sub)


def add_curved_tube(bm, pts, radii, segs=7, cap_start=True, cap_end=True,
                    aspect_x=1.0, aspect_y=1.0):
    n_pts = len(pts)
    if n_pts < 2:
        return
    vecs = [Vector(p) for p in pts]
    sub = bmesh.new()
    rings = []
    for i, pt in enumerate(vecs):
        if i == 0:
            tang = (vecs[1] - vecs[0]).normalized()
        elif i == n_pts - 1:
            tang = (vecs[-1] - vecs[-2]).normalized()
        else:
            tang = (vecs[i + 1] - vecs[i - 1]).normalized()
        if tang.length < 1e-6:
            tang = Vector((0.0, 0.0, 1.0))
        ref = Vector((1.0, 0.0, 0.0)) if abs(tang.x) < 0.85 else Vector((0.0, 1.0, 0.0))
        x_dir = ref.cross(tang).normalized()
        y_dir = tang.cross(x_dir).normalized()
        r = max(0.0025, radii[i])
        ring = []
        for j in range(segs):
            ang = (2.0 * math.pi * j) / segs
            pos = pt + (x_dir * (math.cos(ang) * aspect_x) + y_dir * (math.sin(ang) * aspect_y)) * r
            ring.append(sub.verts.new(pos))
        rings.append(ring)
    for i in range(n_pts - 1):
        ra = rings[i]
        rb = rings[i + 1]
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))
    if cap_start:
        v0 = sub.verts.new(vecs[0] - (vecs[1] - vecs[0]).normalized() * (radii[0] * 0.30))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((v0, rings[0][jn], rings[0][j]))
    if cap_end:
        v1 = sub.verts.new(vecs[-1] + (vecs[-1] - vecs[-2]).normalized() * (radii[-1] * 0.35))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((rings[-1][j], rings[-1][jn], v1))
    _append_sub(bm, sub)


def add_torus_ring(bm, center, major_r, minor_r, rot=(0.0, 0.0, 0.0),
                   major_segs=12, minor_segs=4, scale_xyz=(1.0, 1.0, 1.0)):
    sub = bmesh.new()
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    sx, sy, sz = scale_xyz
    rings = []
    for i in range(major_segs):
        ang = (2.0 * math.pi * i) / major_segs
        ca, sa = math.cos(ang), math.sin(ang)
        rc = Vector((ca * major_r, sa * major_r, 0.0))
        rad = Vector((ca, sa, 0.0))
        up = Vector((0.0, 0.0, 1.0))
        ring = []
        for j in range(minor_segs):
            phi = (2.0 * math.pi * j) / minor_segs
            local = rc + rad * (math.cos(phi) * minor_r) + up * (math.sin(phi) * minor_r)
            local = Vector((local.x * sx, local.y * sy, local.z * sz))
            ring.append(sub.verts.new((rm @ local) + c))
        rings.append(ring)
    for i in range(major_segs):
        ra = rings[i]
        rb = rings[(i + 1) % major_segs]
        for j in range(minor_segs):
            jn = (j + 1) % minor_segs
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))
    _append_sub(bm, sub)


def add_bolt(bm, pos, normal="Y", radius=0.010, height=0.008, segs=5):
    """Fast 5-sided hex fastener bolt protruding along axis (+/- X/Y/Z)."""
    p = Vector(pos)
    if normal == "Y":
        d = Vector((0.0, 1.0, 0.0))
    elif normal == "-Y":
        d = Vector((0.0, -1.0, 0.0))
    elif normal == "X":
        d = Vector((1.0, 0.0, 0.0))
    elif normal == "-X":
        d = Vector((-1.0, 0.0, 0.0))
    elif normal == "Z":
        d = Vector((0.0, 0.0, 1.0))
    else:
        d = Vector((0.0, 0.0, -1.0))
    add_cylinder(bm, p - d * 0.003, p + d * height, radius, radius * 0.84, segs=segs)


def finalize_mesh_obj(name, bm, smooth=False, uv_island_margin=0.018, offset=(0.0, 0.0, 0.0)):
    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    if offset != (0.0, 0.0, 0.0):
        ox, oy, oz = offset
        for v in bm.verts:
            v.co.x -= ox
            v.co.y -= oy
            v.co.z -= oz
    mesh = bpy.data.meshes.new(name + "_mesh")
    bm.to_mesh(mesh)
    bm.free()

    obj = bpy.data.objects.new(name, mesh)
    bpy.context.collection.objects.link(obj)
    for poly in mesh.polygons:
        poly.use_smooth = smooth

    bpy.ops.object.select_all(action="DESELECT")
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.smart_project(angle_limit=math.radians(66.0), island_margin=uv_island_margin)
    bpy.ops.object.mode_set(mode="OBJECT")
    obj.select_set(False)
    return obj


# ---------------------------------------------------------------------------
# 1. Legs: Heavy Ballistic Cuisses, Knee Guards, Greaves, Pistons & Boots
# ---------------------------------------------------------------------------

def build_leg_meshes(name_prefix, side_sign, pivot_xyz):
    """
    Builds a heavy power-stance armored breacher leg from hip pivot down to
    massive planted combat boots seated flush on Z = 0.000.
    Returns (armor_obj, undersuit_obj) with vertices local to pivot_xyz.
    """
    s = side_sign
    px, py, pz = pivot_xyz
    cx = px
    cy = 0.0
    # Gentle outward power-stance flare toward the ankle/boot while keeping hip at px
    ax = cx + s * 0.042

    bm_arm = bmesh.new()
    bm_suit = bmesh.new()

    # --- A. Massive Planted Armored Combat Boot (Z = 0.000..0.255, flush on pedestal!) ---
    # Heavy armored outsole slab (Z = 0.018..0.056)
    add_bevel_box(bm_arm, (ax, 0.048, 0.038), (0.168, 0.328, 0.036), bevel=0.008)
    # 8 heavy tread lugs seated flush on Z = 0.000 (4 pairs left/right)
    for sign_x in (-1.0, 1.0):
        for ly, llen in ((-0.102, 0.062), (-0.022, 0.068), (0.058, 0.068), (0.142, 0.072)):
            add_bevel_box(bm_arm, (ax + sign_x * 0.048, ly, 0.011), (0.060, llen, 0.022),
                          bevel=0.003, segs=1)
    # Midsole welt & heavy boot upper
    add_bevel_box(bm_arm, (ax, 0.032, 0.072), (0.160, 0.295, 0.034), bevel=0.009,
                  taper_top=(0.90, 0.92))
    add_bevel_box(bm_arm, (ax, -0.004, 0.140), (0.146, 0.200, 0.124), bevel=0.014,
                  taper_top=(0.86, 0.84), taper_bot=(0.98, 0.96))
    # Heavy angular chamfered steel toe-cap + raised cleat bumper
    add_bevel_box(bm_arm, (ax, 0.148, 0.098), (0.148, 0.118, 0.078), bevel=0.014,
                  taper_top=(0.74, 0.70), taper_bot=(0.94, 0.94))
    add_bevel_box(bm_arm, (ax, 0.190, 0.068), (0.132, 0.042, 0.036), bevel=0.007,
                  taper_top=(0.76, 0.72))
    # Rear armored heel counter cup + heel hydraulic damper housing
    add_bevel_box(bm_arm, (ax, -0.105, 0.114), (0.128, 0.048, 0.104),
                  rot=(-0.14, 0.0, 0.0), bevel=0.011, taper_top=(0.82, 0.82))
    add_bevel_box(bm_arm, (ax, -0.118, 0.195), (0.068, 0.036, 0.068),
                  rot=(-0.10, 0.0, 0.0), bevel=0.007)
    # Overlapping layered metatarsal instep armor plates
    add_bevel_box(bm_arm, (ax, 0.096, 0.162), (0.132, 0.088, 0.034),
                  rot=(0.46, 0.0, 0.0), bevel=0.008, taper_top=(0.82, 0.85))
    add_bevel_box(bm_arm, (ax, 0.030, 0.194), (0.128, 0.072, 0.036),
                  rot=(0.26, 0.0, 0.0), bevel=0.008, taper_top=(0.84, 0.86))
    # Armored ankle locking cuff + outer stabilizer strut
    add_bevel_box(bm_arm, (ax, -0.005, 0.222), (0.150, 0.150, 0.040), bevel=0.008,
                  taper_top=(0.92, 0.92))
    add_bevel_box(bm_arm, (ax + s * 0.076, -0.005, 0.165), (0.030, 0.092, 0.125),
                  bevel=0.006, taper_top=(0.84, 0.86))
    add_bolt(bm_arm, (ax + s * 0.092, 0.002, 0.195), normal="X" if s > 0 else "-X",
             radius=0.013, height=0.010, segs=5)
    for bx in (-0.040, 0.040):
        add_bolt(bm_arm, (ax + bx, 0.206, 0.106), normal="Y", radius=0.0065, height=0.006, segs=5)

    # Boot inner ankle liner (undersuit)
    add_bevel_box(bm_suit, (ax, 0.0, 0.248), (0.114, 0.128, 0.080), bevel=0.018)

    # --- B. Ribbed Undersuit Lower Leg & Thigh Cores (flaring smoothly hip -> ankle) ---
    add_curved_tube(bm_suit, [(ax, 0.0, 0.23), (ax, 0.018, 0.38), (cx, 0.024, 0.54)],
                    [0.074, 0.082, 0.092], segs=9, aspect_x=0.94, aspect_y=1.04)
    add_curved_tube(bm_suit, [(cx, 0.024, 0.54), (cx, 0.014, 0.72), (cx, -0.004, 0.92)],
                    [0.092, 0.108, 0.122], segs=9, aspect_x=0.94, aspect_y=1.05)
    for rz in (0.31, 0.355, 0.70, 0.75):
        add_torus_ring(bm_suit, (ax if rz < 0.5 else cx, 0.012, rz), 0.084 if rz < 0.5 else 0.104,
                       0.0075, rot=(0.06, 0.0, 0.0), major_segs=10, minor_segs=4,
                       scale_xyz=(0.95, 1.04, 1.0))

    # --- C. Tall Angled Bolted Shin Greave (Z = 0.245..0.530) ---
    greave_pts = [
        (ax - 0.076, 0.252), (ax - 0.098, 0.365), (ax - 0.106, 0.495),
        (cx - 0.074, 0.538), (cx + 0.074, 0.538), (ax + 0.106, 0.495),
        (ax + 0.098, 0.365), (ax + 0.076, 0.252),
    ]
    add_prism_xz(bm_arm, greave_pts, y_back=0.026, y_front=0.130,
                 bevel=0.009, segs=1, taper_front=0.84, taper_back=1.0,
                 center_pivot=((ax + cx) * 0.5, 0.075))
    # Sharp central shin keel crest
    add_bevel_box(bm_arm, ((ax + cx) * 0.5, 0.134, 0.382), (0.046, 0.040, 0.238),
                  rot=(0.06, 0.0, -0.14 * s), bevel=0.008,
                  taper_top=(0.70, 0.78), taper_bot=(0.88, 0.84))
    # Flare calf side wing guards + fasteners
    for sx in (-1.0, 1.0):
        add_bevel_box(bm_arm, ((ax + cx) * 0.5 + sx * 0.082, 0.006, 0.375), (0.042, 0.118, 0.205),
                      rot=(0.08, 0.0, 0.0), bevel=0.008, taper_top=(0.84, 0.86))
        add_bolt(bm_arm, ((ax + cx) * 0.5 + sx * 0.106, 0.012, 0.455),
                 normal="X" if sx > 0 else "-X", radius=0.009, height=0.007, segs=5)
        add_bolt(bm_arm, ((ax + cx) * 0.5 + sx * 0.104, 0.018, 0.305),
                 normal="X" if sx > 0 else "-X", radius=0.009, height=0.007, segs=5)
    # Rear calf ballistic plate
    add_bevel_box(bm_arm, ((ax + cx) * 0.5, -0.084, 0.382), (0.112, 0.044, 0.165),
                  rot=(-0.08, 0.0, 0.0), bevel=0.009, taper_top=(0.84, 0.82), taper_bot=(0.90, 0.88))

    # --- D. Prominent External Hydraulic Exo-Piston Strut along Outer Calf ---
    ox = (ax + cx) * 0.5 + s * 0.124
    # Lower & upper clevis mounts
    add_bevel_box(bm_arm, (ox - s * 0.016, -0.032, 0.246), (0.038, 0.052, 0.046), bevel=0.005)
    add_bevel_box(bm_arm, (ox - s * 0.014, -0.034, 0.510), (0.038, 0.054, 0.048), bevel=0.005)
    # Lower dark hydraulic cylinder housing
    add_cylinder(bm_arm, (ox, -0.034, 0.262), (ox, -0.034, 0.394), 0.024, 0.024, segs=8, bevel=0.003)
    # Cylinder gland ring
    add_torus_ring(bm_arm, (ox, -0.034, 0.398), 0.025, 0.0065, rot=(math.pi * 0.5, 0.0, 0.0),
                   major_segs=10, minor_segs=4)
    # Bright machined steel hydraulic piston rod
    add_cylinder(bm_arm, (ox, -0.034, 0.394), (ox, -0.034, 0.506), 0.0135, 0.0135, segs=8)
    # Mounting clevis bolts
    add_bolt(bm_arm, (ox, -0.034, 0.246), normal="X" if s > 0 else "-X", radius=0.010, height=0.014, segs=5)
    add_bolt(bm_arm, (ox, -0.034, 0.510), normal="X" if s > 0 else "-X", radius=0.011, height=0.014, segs=5)
    # Hydraulic pressure hose looping from cylinder to lower boot heel
    add_curved_tube(bm_arm,
                    [(ox + s * 0.012, -0.052, 0.290), (ox + s * 0.006, -0.088, 0.250),
                     (ax + s * 0.060, -0.105, 0.215)],
                    [0.009, 0.009, 0.009], segs=5)

    # --- E. Articulated Mechanical Knee Guard (Z = 0.48..0.615) ---
    knee_pts = [
        (cx - 0.078, 0.488), (cx - 0.094, 0.545), (cx - 0.058, 0.608),
        (cx, 0.622), (cx + 0.058, 0.608), (cx + 0.094, 0.545), (cx + 0.078, 0.488),
    ]
    add_prism_xz(bm_arm, knee_pts, y_back=0.056, y_front=0.146,
                 bevel=0.010, segs=1, taper_front=0.72, taper_back=1.0,
                 center_pivot=(cx, 0.100))
    add_bevel_box(bm_arm, (cx, 0.146, 0.552), (0.038, 0.036, 0.100), bevel=0.007,
                  taper_top=(0.70, 0.70), taper_bot=(0.86, 0.80))
    # Side mechanical knee hinge drums with bolts
    for sx in (-1.0, 1.0):
        add_cylinder(bm_arm, (cx + sx * 0.084, 0.034, 0.542),
                     (cx + sx * 0.112, 0.034, 0.542), 0.040, 0.035, segs=10, bevel=0.004)
        add_bolt(bm_arm, (cx + sx * 0.112, 0.034, 0.542),
                 normal="X" if sx > 0 else "-X", radius=0.014, height=0.011, segs=5)

    # --- F. Layered Heavy Ballistic Thigh Armor / Cuisse (Z = 0.605..0.90) ---
    cuisse_pts = [
        (cx - s * 0.048, 0.612), (cx + s * 0.102, 0.625),
        (cx + s * 0.128, 0.745), (cx + s * 0.104, 0.878),
        (cx - s * 0.038, 0.892), (cx - s * 0.056, 0.752),
    ]
    if s < 0:
        cuisse_pts = list(reversed(cuisse_pts))
    add_prism_xz(bm_arm, cuisse_pts, y_back=-0.022, y_front=0.128,
                 bevel=0.010, segs=1, taper_front=0.86, taper_back=0.96,
                 center_pivot=(cx + s * 0.03, 0.055))
    # Upper overlapping thigh tasset armor slab
    add_bevel_box(bm_arm, (cx + s * 0.022, 0.054, 0.828), (0.158, 0.100, 0.104),
                  rot=(0.06, -0.10 * s, 0.0), bevel=0.011,
                  taper_top=(0.88, 0.84), taper_bot=(0.94, 0.96))
    # Outer thigh side-armor plate & tactical breacher charge canister
    add_bevel_box(bm_arm, (cx + s * 0.124, 0.004, 0.732), (0.046, 0.128, 0.175),
                  rot=(0.02, 0.08 * s, 0.0), bevel=0.009,
                  taper_top=(0.86, 0.86), taper_bot=(0.82, 0.84))
    add_bevel_box(bm_arm, (cx + s * 0.146, -0.008, 0.755), (0.038, 0.068, 0.105),
                  bevel=0.007)
    # Rear hamstring armor plate
    add_bevel_box(bm_arm, (cx, -0.094, 0.720), (0.136, 0.046, 0.202),
                  rot=(-0.05, 0.0, 0.0), bevel=0.010,
                  taper_top=(0.88, 0.84), taper_bot=(0.84, 0.82))
    # Fasteners on cuisse & outer guard
    add_bolt(bm_arm, (cx + s * 0.148, 0.006, 0.790), normal="X" if s > 0 else "-X",
             radius=0.010, height=0.008, segs=5)
    add_bolt(bm_arm, (cx + s * 0.146, 0.008, 0.672), normal="X" if s > 0 else "-X",
             radius=0.010, height=0.008, segs=5)
    add_bolt(bm_arm, (cx + s * 0.048, 0.108, 0.826), normal="Y",
             radius=0.0085, height=0.007, segs=5)
    add_bolt(bm_arm, (cx - s * 0.026, 0.108, 0.810), normal="Y",
             radius=0.0085, height=0.007, segs=5)

    armor_obj = finalize_mesh_obj(
        name_prefix + "_armor", bm_arm, smooth=False, uv_island_margin=0.018,
        offset=(px, py, pz)
    )
    suit_obj = finalize_mesh_obj(
        name_prefix + "_undersuit", bm_suit, smooth=True, uv_island_margin=0.022,
        offset=(px, py, pz)
    )
    return armor_obj, suit_obj


# ---------------------------------------------------------------------------
# 2. Torso Armor, Ribbed Ballistic Undersuit & Pelvis Rig (mob_body)
# ---------------------------------------------------------------------------

def build_torso_and_undersuit():
    bm_arm = bmesh.new()
    bm_suit = bmesh.new()

    # --- A. Ribbed Ballistic Weave Undersuit Core ---
    add_bevel_box(bm_suit, (0.0, 0.0, 0.95), (0.37, 0.22, 0.16), bevel=0.026)
    add_bevel_box(bm_suit, (0.0, -0.004, 1.14), (0.38, 0.21, 0.24), bevel=0.030,
                  taper_top=(1.10, 1.08), taper_bot=(0.94, 0.94))
    add_bevel_box(bm_suit, (0.0, 0.0, 1.38), (0.47, 0.24, 0.29), bevel=0.034,
                  taper_top=(1.04, 0.96), taper_bot=(0.88, 0.94))
    # Sculpted horizontal ribbed weave bands across midriff/abdomen
    for rz in (1.005, 1.048, 1.092, 1.136, 1.180, 1.224):
        w = 0.365 + (rz - 1.005) * 0.10
        add_torus_ring(bm_suit, (0.0, -0.002, rz), w * 0.50, 0.014,
                       rot=(math.pi * 0.5, 0.0, 0.0), major_segs=14, minor_segs=4,
                       scale_xyz=(1.0, 0.62, 1.0))
    # Armored neck column liner
    add_cylinder(bm_suit, (0.0, 0.02, 1.46), (0.0, 0.04, 1.60), 0.108, 0.094, segs=10)
    # Shoulder undersuit joint sockets
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm_suit, (sgn * 0.275, 0.01, 1.425), (0.11, 0.19, 0.16), bevel=0.028)

    # --- B. Layered EOD Cuirass, Abdominal Lames, Gorget & Pelvis Rig ---
    # Hero faceted central chest plate (segs=2 for crisp hero chamfer highlights)
    chest_pts = [
        (-0.182, 1.260), (-0.214, 1.415), (-0.160, 1.510),
        (0.160, 1.510), (0.214, 1.415), (0.182, 1.260),
        (0.108, 1.220), (-0.108, 1.220),
    ]
    add_prism_xz(bm_arm, chest_pts, y_back=0.045, y_front=0.164,
                 bevel=0.013, segs=2, taper_front=0.84, taper_back=0.96,
                 center_pivot=(0.0, 0.09))
    # Central vertical chest keel prow reinforcement rib
    add_bevel_box(bm_arm, (0.0, 0.168, 1.375), (0.068, 0.044, 0.215),
                  rot=(-0.06, 0.0, 0.0), bevel=0.008,
                  taper_top=(0.74, 0.78), taper_bot=(0.92, 0.82))
    for sgn in (-1.0, 1.0):
        # Angled pectoral armor slabs wrapping toward shoulders
        add_bevel_box(bm_arm, (sgn * 0.212, 0.082, 1.408), (0.130, 0.148, 0.180),
                      rot=(-0.08, 0.0, -0.34 * sgn), bevel=0.011,
                      taper_top=(0.84, 0.86), taper_bot=(0.90, 0.92))
        # Side ribcage armor plates
        add_bevel_box(bm_arm, (sgn * 0.222, -0.015, 1.265), (0.074, 0.198, 0.160),
                      rot=(0.0, 0.10 * sgn, 0.0), bevel=0.009,
                      taper_top=(0.86, 0.90), taper_bot=(0.88, 0.88))
        add_bolt(bm_arm, (sgn * 0.128, 0.150, 1.468), normal="Y", radius=0.0085, height=0.008, segs=5)
        add_bolt(bm_arm, (sgn * 0.138, 0.146, 1.285), normal="Y", radius=0.0085, height=0.008, segs=5)

    # Segmented Abdominal Lames (3 overlapping chevron bands across belly)
    for lz, lw, ly in ((1.214, 0.292, 0.130), (1.160, 0.272, 0.124), (1.106, 0.256, 0.118)):
        add_bevel_box(bm_arm, (0.0, ly, lz), (lw, 0.058, 0.056),
                      rot=(0.14, 0.0, 0.0), bevel=0.008,
                      taper_top=(0.94, 0.88), taper_bot=(0.86, 0.92))
        for sgn in (-1.0, 1.0):
            add_bolt(bm_arm, (sgn * lw * 0.39, ly + 0.028, lz + 0.002), normal="Y",
                     radius=0.0065, height=0.006, segs=5)

    # Heavy Dorsal Backplate chassis mounting power backpack
    add_bevel_box(bm_arm, (0.0, -0.132, 1.330), (0.365, 0.088, 0.345),
                  rot=(-0.03, 0.0, 0.0), bevel=0.014,
                  taper_top=(0.90, 0.90), taper_bot=(0.84, 0.88))

    # High Armored EOD Gorget / Flared Shrapnel Collar
    add_bevel_box(bm_arm, (0.0, 0.116, 1.515), (0.185, 0.060, 0.092),
                  rot=(-0.16, 0.0, 0.0), bevel=0.009, taper_top=(0.86, 0.84))
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm_arm, (sgn * 0.155, 0.024, 1.538), (0.076, 0.242, 0.135),
                      rot=(-0.08, 0.28 * sgn, 0.14 * sgn), bevel=0.010,
                      taper_top=(0.76, 0.84), taper_bot=(0.92, 0.92))
    add_bevel_box(bm_arm, (0.0, -0.108, 1.540), (0.265, 0.064, 0.115),
                  rot=(0.14, 0.0, 0.0), bevel=0.010, taper_top=(0.86, 0.82))

    # Heavy Industrial Utility Belt & Pelvis Tassets
    add_bevel_box(bm_arm, (0.0, 0.0, 1.005), (0.445, 0.270, 0.078), bevel=0.012)
    add_bevel_box(bm_arm, (0.0, 0.140, 1.005), (0.140, 0.048, 0.090), bevel=0.009)
    for sgn in (-1.0, 1.0):
        # Side belt flash/breaching canisters
        add_cylinder(bm_arm, (sgn * 0.180, 0.100, 0.945), (sgn * 0.180, 0.100, 1.048),
                     0.032, 0.032, segs=8, bevel=0.005)
        add_torus_ring(bm_arm, (sgn * 0.180, 0.100, 1.032), 0.034, 0.006, major_segs=10, minor_segs=4)
        add_torus_ring(bm_arm, (sgn * 0.180, 0.100, 0.962), 0.034, 0.006, major_segs=10, minor_segs=4)
    # Central armored groin / tasset codpiece
    add_prism_xz(bm_arm, [(-0.094, 0.770), (0.094, 0.770), (0.114, 0.948), (-0.114, 0.948)],
                 y_back=0.045, y_front=0.134, bevel=0.010, segs=1,
                 taper_front=0.84, taper_back=0.96, center_pivot=(0.0, 0.105))
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm_arm, (sgn * 0.204, 0.045, 0.892), (0.068, 0.192, 0.170),
                      rot=(0.04, 0.18 * sgn, 0.14 * sgn), bevel=0.010,
                      taper_top=(0.90, 0.94), taper_bot=(0.84, 0.86))
        add_bevel_box(bm_arm, (sgn * 0.246, 0.005, 0.914), (0.038, 0.140, 0.120),
                      rot=(0.0, 0.14 * sgn, 0.0), bevel=0.008, taper_top=(0.86, 0.86))
        add_bolt(bm_arm, (sgn * 0.260, 0.010, 0.924), normal="X" if sgn > 0 else "-X",
                 radius=0.009, height=0.007, segs=5)
    add_bevel_box(bm_arm, (0.0, -0.130, 0.892), (0.228, 0.056, 0.155),
                  rot=(-0.10, 0.0, 0.0), bevel=0.010, taper_top=(0.90, 0.88), taper_bot=(0.80, 0.84))

    armor_obj = finalize_mesh_obj("mob_body_torso_armor", bm_arm, smooth=False, uv_island_margin=0.018)
    suit_obj = finalize_mesh_obj("mob_body_undersuit", bm_suit, smooth=True, uv_island_margin=0.020)
    return armor_obj, suit_obj


# ---------------------------------------------------------------------------
# 3. Heavy Armored EOD Helmet + Rangefinders + Rear Antenna Crest (mob_body)
# ---------------------------------------------------------------------------

def build_helmet():
    bm = bmesh.new()

    # Main angular EOD assault cranium shell (Z = 1.54..1.85)
    add_bevel_box(bm, (0.0, 0.105, 1.708), (0.242, 0.282, 0.248),
                  bevel=0.030, taper_top=(0.80, 0.78), taper_bot=(0.90, 0.94), segs=2)
    # Sloped upper helmet crown / dorsal ridge plate
    add_bevel_box(bm, (0.0, 0.088, 1.826), (0.172, 0.228, 0.070),
                  rot=(-0.08, 0.0, 0.0), bevel=0.012, taper_top=(0.66, 0.76))
    # Twin raised dorsal armor crest fins
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm, (sgn * 0.054, 0.092, 1.854), (0.032, 0.192, 0.034),
                      rot=(-0.10, 0.0, 0.06 * sgn), bevel=0.006, taper_top=(0.60, 0.78))

    # Rear occipital armor skirt / neck flap
    add_bevel_box(bm, (0.0, -0.040, 1.635), (0.216, 0.074, 0.140),
                  rot=(0.18, 0.0, 0.0), bevel=0.011, taper_top=(0.88, 0.86), taper_bot=(0.78, 0.82))
    for sgn in (-1.0, 1.0):
        add_cylinder(bm, (sgn * 0.075, -0.048, 1.655), (sgn * 0.075, -0.088, 1.650),
                     0.022, 0.018, segs=8, bevel=0.003)

    # Aggressive forward-raked armored visor brow hood (Z = 1.672..1.754, Y = 0.19..0.342)
    brow_pts = [
        (-0.124, 1.674), (-0.104, 1.750), (0.104, 1.750), (0.124, 1.674),
    ]
    add_prism_xz(bm, brow_pts, y_back=0.185, y_front=0.338,
                 bevel=0.010, segs=2, taper_front=0.86, taper_back=0.98,
                 center_pivot=(0.0, 0.265))
    # Brow center V-crest hood keel
    add_bevel_box(bm, (0.0, 0.332, 1.712), (0.060, 0.038, 0.054),
                  rot=(0.18, 0.0, 0.0), bevel=0.007, taper_top=(0.74, 0.78), taper_bot=(0.90, 0.84))

    # Armored jaw / mandible cheek guards framing the recessed visor slot
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm, (sgn * 0.100, 0.238, 1.588), (0.056, 0.124, 0.122),
                      rot=(0.06, 0.0, -0.16 * sgn), bevel=0.009,
                      taper_top=(0.86, 0.88), taper_bot=(0.78, 0.84))
    # Deep shadow visor recess backing cavity
    add_bevel_box(bm, (0.0, 0.266, 1.624), (0.172, 0.036, 0.076), bevel=0.005)

    # Lower chin / respirator snout helmet guard (Z = 1.505..1.584)
    snout_pts = [
        (-0.070, 1.506), (-0.084, 1.576), (0.084, 1.576), (0.070, 1.506),
    ]
    add_prism_xz(bm, snout_pts, y_back=0.195, y_front=0.334,
                 bevel=0.009, segs=1, taper_front=0.80, taper_back=0.96,
                 center_pivot=(0.0, 0.264))
    # Twin angled respirator filter vent housings
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm, (sgn * 0.054, 0.306, 1.534), (0.044, 0.042, 0.040),
                      rot=(0.0, 0.0, -0.22 * sgn), bevel=0.006)
        add_cylinder(bm, (sgn * 0.064, 0.316, 1.532), (sgn * 0.072, 0.362, 1.516),
                     0.017, 0.0135, segs=8, bevel=0.002)

    # Twin Temple Rangefinder / Tactical Comms Pods
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm, (sgn * 0.156, 0.126, 1.668), (0.058, 0.112, 0.078),
                      rot=(0.0, 0.0, -0.06 * sgn), bevel=0.008,
                      taper_top=(0.82, 0.86), taper_bot=(0.88, 0.92))
        add_cylinder(bm, (sgn * 0.156, 0.178, 1.668), (sgn * 0.156, 0.218, 1.668),
                     0.023, 0.020, segs=8, bevel=0.003)
        add_bolt(bm, (sgn * 0.184, 0.124, 1.668), normal="X" if sgn > 0 else "-X",
                 radius=0.009, height=0.007, segs=5)

    # Rear swept comms / sensor antenna masts (total height ~1.92 m)
    add_bevel_box(bm, (0.060, 0.035, 1.840), (0.040, 0.058, 0.038), bevel=0.005)
    add_curved_tube(bm, [(0.060, 0.035, 1.835), (0.082, -0.032, 1.878), (0.098, -0.112, 1.920)],
                    [0.016, 0.010, 0.005], segs=5, aspect_x=0.78, aspect_y=1.15)
    add_curved_tube(bm, [(-0.074, 0.025, 1.828), (-0.092, -0.028, 1.864), (-0.102, -0.072, 1.892)],
                    [0.012, 0.008, 0.0045], segs=5)

    return finalize_mesh_obj("mob_body_helmet", bm, smooth=False, uv_island_margin=0.018)


# ---------------------------------------------------------------------------
# 4. Industrial Rear Capacitor / Power Backpack + Spine Exo-Struts + Cables
# ---------------------------------------------------------------------------

def build_backpack():
    bm = bmesh.new()

    # Central power-conditioning core box
    add_bevel_box(bm, (0.0, -0.242, 1.425), (0.160, 0.150, 0.355),
                  bevel=0.012, taper_top=(0.88, 0.86), taper_bot=(0.90, 0.90))
    # Rear armored reactor casing cover
    add_bevel_box(bm, (0.0, -0.324, 1.430), (0.130, 0.050, 0.275),
                  bevel=0.009, taper_top=(0.86, 0.86), taper_bot=(0.90, 0.88))
    # Recessed rear glowing central power column (between cooling fin ribs!)
    # Horizontal cooling fins across central core with gaps exposing the charge column
    for lz in (1.318, 1.365, 1.412, 1.459, 1.506, 1.552):
        for sgn in (-1.0, 1.0):
            add_bevel_box(bm, (sgn * 0.038, -0.352, lz), (0.042, 0.022, 0.020),
                          rot=(0.30, 0.0, 0.0), bevel=0.003, segs=1)

    # Upper power manifold & twin exhaust vent stacks
    add_bevel_box(bm, (0.0, -0.236, 1.652), (0.255, 0.170, 0.090),
                  bevel=0.011, taper_top=(0.82, 0.84))
    for vx in (-0.075, 0.075):
        add_cylinder(bm, (vx, -0.250, 1.680), (vx, -0.272, 1.772), 0.026, 0.022, segs=8, bevel=0.003)
        add_torus_ring(bm, (vx, -0.265, 1.748), 0.026, 0.006, major_segs=8, minor_segs=4)
    # Rear comms relay blade antenna atop backpack frame
    add_bevel_box(bm, (-0.098, -0.240, 1.736), (0.038, 0.048, 0.054), bevel=0.005)
    add_curved_tube(bm, [(-0.098, -0.240, 1.754), (-0.106, -0.272, 1.840), (-0.114, -0.304, 1.912)],
                    [0.013, 0.008, 0.0045], segs=5)

    # Dual vertical battery-capacitor tanks (X = +-0.184, Y = -0.286, Z = 1.16..1.72)
    for sgn in (-1.0, 1.0):
        tx = sgn * 0.184
        ty = -0.286
        add_cylinder(bm, (tx, ty, 1.185), (tx, ty, 1.672), 0.068, 0.068, segs=10)
        # Heavy octagonal armored end-cap collars
        add_cylinder(bm, (tx, ty, 1.122), (tx, ty, 1.192), 0.078, 0.078, segs=8, bevel=0.005)
        add_cylinder(bm, (tx, ty, 1.664), (tx, ty, 1.734), 0.078, 0.076, segs=8, bevel=0.005)
        add_cylinder(bm, (tx, ty, 1.730), (tx, ty, 1.768), 0.033, 0.026, segs=8, bevel=0.003)
        # 6 ribbed cooling fin rings around each tank
        for fz in (1.242, 1.312, 1.382, 1.452, 1.522, 1.592):
            add_cylinder(bm, (tx, ty, fz - 0.011), (tx, ty, fz + 0.011), 0.076, 0.076, segs=8, bevel=0.002)
        # Inner mounting bracket tying tank into central core
        add_bevel_box(bm, (sgn * 0.108, ty - 0.012, 1.425), (0.048, 0.095, 0.280), bevel=0.006)
        # Curved armored protective guard hood framing the REAR-FACING charge strip!
        # Rear charge strip sits at Y = -0.354..-0.364, X = tx, Z = 1.26..1.59 (unobstructed from back34!)
        for gz in (1.235, 1.615):
            add_bevel_box(bm, (tx, ty - 0.072, gz), (0.086, 0.030, 0.026), bevel=0.005)
        for gx_off in (-0.044, 0.044):
            add_bevel_box(bm, (tx + gx_off, ty - 0.072, 1.425), (0.014, 0.024, 0.365),
                          bevel=0.004, segs=1)

    # Twin vertical hydraulic exo-spine piston struts flanking the center column
    for sgn in (-1.0, 1.0):
        sx = sgn * 0.078
        sy = -0.180
        add_cylinder(bm, (sx, sy, 1.04), (sx, sy, 1.26), 0.023, 0.023, segs=8, bevel=0.003)
        add_cylinder(bm, (sx, sy, 1.255), (sx, sy, 1.545), 0.0135, 0.0135, segs=8)
        add_bevel_box(bm, (sx, -0.165, 1.048), (0.048, 0.060, 0.048), bevel=0.006)
        add_bevel_box(bm, (sx, -0.165, 1.545), (0.048, 0.060, 0.048), bevel=0.006)
        add_bolt(bm, (sx, -0.194, 1.048), normal="-Y", radius=0.011, height=0.010, segs=5)
        add_bolt(bm, (sx, -0.194, 1.545), normal="-Y", radius=0.011, height=0.010, segs=5)

    # Braided armored conduit cables:
    # 1) Twin upper cables from tank valves into rear helmet ports
    for sgn in (-1.0, 1.0):
        add_curved_tube(bm,
                        [(sgn * 0.184, -0.286, 1.755), (sgn * 0.176, -0.225, 1.784),
                         (sgn * 0.132, -0.128, 1.748), (sgn * 0.082, -0.080, 1.668)],
                        [0.017, 0.016, 0.015, 0.015], segs=6)
    # 2) Central arched conduit bridge connecting tank tops
    add_curved_tube(bm,
                    [(-0.184, -0.286, 1.752), (-0.110, -0.295, 1.805), (0.0, -0.300, 1.822),
                     (0.110, -0.295, 1.805), (0.184, -0.286, 1.752)],
                    [0.016, 0.015, 0.015, 0.015, 0.016], segs=6)
    # 3) Heavy lower-to-shield armored power conduit looping under right arm to shield rear rail
    add_curved_tube(bm,
                    [(0.134, -0.282, 1.160), (0.250, -0.145, 1.155), (0.270, 0.080, 1.175),
                     (0.240, 0.320, 1.260), (0.220, 0.428, 1.450)],
                    [0.017, 0.016, 0.016, 0.016, 0.015], segs=6)

    return finalize_mesh_obj("mob_body_backpack", bm, smooth=False, uv_island_margin=0.018)


# ---------------------------------------------------------------------------
# 5. Wide Front Ballistic Breacher Shield + Strobe Hood + Rear Grips
# ---------------------------------------------------------------------------

def build_shield_and_strobe():
    bm_shield = bmesh.new()
    bm_strobe = bmesh.new()

    # --- A. Main Ballistic Shield Armor Plates (Tapered Faceted Arrowhead Profile) ---
    # Lower central prow plate (Z = 0.25..1.515, X = -0.160..+0.160)
    add_prism_xz(bm_shield, [(-0.160, 0.250), (0.160, 0.250), (0.160, 1.515), (-0.160, 1.515)],
                 y_back=0.440, y_front=0.512, bevel=0.010, segs=2,
                 taper_front=0.985, taper_back=0.985, center_pivot=(0.0, 0.88))

    # Left & Right flanking main slabs (lower Z = 0.25..1.515, canted back slightly)
    for sgn in (-1.0, 1.0):
        x0, x1 = sgn * 0.160, sgn * 0.312
        pts = [(x0, 0.250), (x1, 0.250), (x1, 1.515), (x0, 1.515)]
        if sgn < 0:
            pts = list(reversed(pts))
        sub = bmesh.new()
        v_b = [sub.verts.new((px, (0.506 if abs(px) < 0.23 else 0.468) - 0.032, pz)) for px, pz in pts]
        v_f = [sub.verts.new((px, (0.506 if abs(px) < 0.23 else 0.468) + 0.030, pz)) for px, pz in pts]
        n = len(pts)
        sub.faces.new(list(reversed(v_b)))
        sub.faces.new(v_f)
        for i in range(n):
            inext = (i + 1) % n
            sub.faces.new((v_b[i], v_b[inext], v_f[inext], v_f[i]))
        bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
        bmesh.ops.bevel(sub, geom=list(sub.edges), offset=0.010, offset_type="OFFSET",
                        segments=1, profile=0.55, affect="EDGES", clamp_overlap=True)
        _append_sub(bm_shield, sub)

        # Upper viewport side pillar (Z = 1.500..1.720, X = +-0.160..+-0.312)
        pillar_pts = [
            (sgn * 0.160, 1.500), (sgn * 0.312, 1.500),
            (sgn * 0.312, 1.720), (sgn * 0.160, 1.720),
        ]
        add_prism_xz(bm_shield, pillar_pts, y_back=0.438, y_front=0.500,
                     bevel=0.009, segs=1, taper_front=0.98, taper_back=0.98,
                     center_pivot=(sgn * 0.235, 1.61))

    # Central V-prow reinforcement spinal ridge + cross-bulkhead armor ribs
    add_bevel_box(bm_shield, (0.0, 0.518, 0.910), (0.068, 0.038, 1.150),
                  bevel=0.008, taper_top=(0.84, 0.82), taper_bot=(0.94, 0.80))
    for hz in (0.58, 0.92, 1.26):
        add_bevel_box(bm_shield, (0.0, 0.512, hz), (0.300, 0.028, 0.048), bevel=0.006)
        for bx in (-0.130, 0.130):
            add_bolt(bm_shield, (bx, 0.526, hz), normal="Y", radius=0.009, height=0.008, segs=5)

    # Upper forehead armor slab above viewport (Z = 1.715..1.785)
    add_prism_xz(bm_shield, [(-0.312, 1.715), (0.312, 1.715), (0.312, 1.785), (-0.312, 1.785)],
                 y_back=0.440, y_front=0.516, bevel=0.009, segs=1,
                 taper_front=0.94, taper_back=0.96, center_pivot=(0.0, 1.75))

    # --- B. Recessed Armored Viewport Frame (Open Window X = -0.158..+0.158, Z = 1.525..1.662) ---
    add_bevel_box(bm_shield, (0.0, 0.502, 1.502), (0.365, 0.094, 0.046), bevel=0.009)
    add_bevel_box(bm_shield, (0.0, 0.506, 1.694), (0.372, 0.104, 0.046),
                  rot=(0.14, 0.0, 0.0), bevel=0.009)
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm_shield, (sgn * 0.176, 0.500, 1.598), (0.046, 0.098, 0.172),
                      bevel=0.009, taper_top=(0.90, 0.94), taper_bot=(0.90, 0.94))
        add_bolt(bm_shield, (sgn * 0.174, 0.548, 1.504), normal="Y", radius=0.0085, height=0.008, segs=5)
        add_bolt(bm_shield, (sgn * 0.174, 0.556, 1.690), normal="Y", radius=0.0085, height=0.008, segs=5)
        add_bolt(bm_shield, (sgn * 0.170, 0.542, 1.598), normal="Y", radius=0.007, height=0.006, segs=5)
    # Armored sight apex tab above viewport
    add_bevel_box(bm_shield, (0.0, 0.556, 1.696), (0.054, 0.034, 0.034),
                  rot=(0.14, 0.0, 0.0), bevel=0.005)

    # --- C. Aggressive Tapered Side Ballistic Wings (X = +-0.312..+-0.480, total 0.96 m!) ---
    def add_wing_poly(pts_xz, y_in=0.458, y_out=0.382, thickness=0.056):
        sub = bmesh.new()
        vb, vf = [], []
        x_in_abs, x_out_abs = 0.312, 0.480
        span = x_out_abs - x_in_abs
        for x, z in pts_xz:
            t = max(0.0, min(1.0, (abs(x) - x_in_abs) / span))
            yc = y_in + (y_out - y_in) * t
            vb.append(sub.verts.new((x, yc - thickness * 0.5, z)))
            vf.append(sub.verts.new((x, yc + thickness * 0.5, z)))
        n = len(pts_xz)
        sub.faces.new(list(reversed(vb)))
        sub.faces.new(vf)
        for i in range(n):
            inext = (i + 1) % n
            sub.faces.new((vb[i], vb[inext], vf[inext], vf[i]))
        bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
        bmesh.ops.bevel(sub, geom=list(sub.edges), offset=0.009, offset_type="OFFSET",
                        segments=1, profile=0.55, affect="EDGES", clamp_overlap=True)
        _append_sub(bm_shield, sub)

    # Left full angled sweeping ballistic wing (strong tapered shoulder chamfer!)
    wing_l_pts = [
        (-0.312, 0.250), (-0.432, 0.275), (-0.480, 0.375),
        (-0.480, 1.410), (-0.418, 1.540), (-0.312, 1.585),
    ]
    add_wing_poly(wing_l_pts)
    # Bolted diagonal reinforcement plate & bolt rivets on left wing
    add_bevel_box(bm_shield, (-0.392, 0.420, 1.220), (0.148, 0.030, 0.056),
                  rot=(0.0, 0.0, 0.38), bevel=0.005)
    add_bevel_box(bm_shield, (-0.392, 0.424, 0.620), (0.148, 0.030, 0.056),
                  rot=(0.0, 0.0, 0.38), bevel=0.005)

    # Right wing in two split sections leaving crisp ram-carbine guide port notch (Z = 1.02..1.30)
    wing_r_lo = [
        (0.312, 0.250), (0.432, 0.275), (0.480, 0.375),
        (0.480, 0.985), (0.312, 1.020),
    ]
    add_wing_poly(wing_r_lo)
    wing_r_hi = [
        (0.312, 1.305), (0.480, 1.285),
        (0.480, 1.405), (0.418, 1.535), (0.312, 1.580),
    ]
    add_wing_poly(wing_r_hi)
    # Heavy armored collar brackets framing right breacher-ram port notch!
    add_bevel_box(bm_shield, (0.385, 0.436, 1.025), (0.165, 0.046, 0.042),
                  rot=(0.0, 0.0, 0.42), bevel=0.006)
    add_bevel_box(bm_shield, (0.385, 0.436, 1.300), (0.165, 0.046, 0.042),
                  rot=(0.0, 0.0, 0.42), bevel=0.006)
    add_bevel_box(bm_shield, (0.478, 0.390, 1.162), (0.036, 0.110, 0.300), bevel=0.007)

    # Heavy bolted hinge knuckles along both wing fold seams (X = +-0.312)
    for sgn in (-1.0, 1.0):
        for hz in (0.42, 0.86, 1.28, 1.58):
            add_bevel_box(bm_shield, (sgn * 0.315, 0.472, hz), (0.044, 0.076, 0.082), bevel=0.006)
            add_bolt(bm_shield, (sgn * 0.315, 0.512, hz), normal="Y", radius=0.0095, height=0.008, segs=5)
            add_bolt(bm_shield, (sgn * 0.315, 0.434, hz), normal="-Y", radius=0.0095, height=0.008, segs=5)

    # --- D. Lower Breaching Bumper, Amber Caution Band (Z = 0.27..0.46) & 5 Steel Ram Teeth ---
    # Reinforced lower breaching bumper beam
    add_bevel_box(bm_shield, (0.0, 0.494, 0.228), (0.680, 0.098, 0.092),
                  bevel=0.012, taper_top=(0.98, 0.90), taper_bot=(0.94, 0.96))
    # Wide beveled caution-stripe chamfer band (Z = 0.275..0.465) — bold amber hazard chevrons!
    add_bevel_box(bm_shield, (0.0, 0.510, 0.368), (0.580, 0.050, 0.175),
                  rot=(0.14, 0.0, 0.0), bevel=0.010,
                  taper_top=(0.96, 0.84), taper_bot=(0.96, 0.92))
    # 5 aggressive steel breaching ram teeth along bottom edge!
    for tx in (-0.264, -0.132, 0.0, 0.132, 0.264):
        tooth_pts = [
            (tx - 0.046, 0.095), (tx + 0.046, 0.095),
            (tx + 0.060, 0.195), (tx - 0.060, 0.195),
        ]
        add_prism_xz(bm_shield, tooth_pts, y_back=0.450, y_front=0.566,
                     bevel=0.007, segs=1, taper_front=0.76, taper_back=0.95,
                     center_pivot=(tx, 0.155))
        add_bevel_box(bm_shield, (tx, 0.544, 0.144), (0.074, 0.048, 0.092),
                      bevel=0.006, taper_top=(0.80, 0.70), taper_bot=(0.88, 0.84))
        add_bolt(bm_shield, (tx, 0.496, 0.235), normal="Y", radius=0.009, height=0.008, segs=5)
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm_shield, (sgn * 0.392, 0.414, 0.228), (0.128, 0.074, 0.084),
                      rot=(0.0, 0.0, 0.38), bevel=0.008)

    # --- E. Armored Strobe-Bar Top Hood & 5 Recessed Guard Cavities (Z = 1.74..1.865) ---
    add_bevel_box(bm_shield, (0.0, 0.484, 1.828), (0.505, 0.125, 0.046),
                  rot=(0.10, 0.0, 0.0), bevel=0.009, taper_top=(0.94, 0.88))
    add_bevel_box(bm_shield, (0.0, 0.488, 1.742), (0.482, 0.104, 0.040), bevel=0.007)
    add_bevel_box(bm_shield, (0.0, 0.456, 1.784), (0.470, 0.038, 0.094), bevel=0.005)
    # 6 dark armored divider ribs forming 5 crisp strobe cavities
    for rx in (-0.236, -0.140, -0.047, 0.047, 0.140, 0.236):
        add_bevel_box(bm_shield, (rx, 0.514, 1.784), (0.019, 0.088, 0.082),
                      rot=(0.08, 0.0, 0.0), bevel=0.004, segs=1)
    for sgn in (-1.0, 1.0):
        add_bevel_box(bm_shield, (sgn * 0.268, 0.496, 1.786), (0.038, 0.104, 0.100),
                      bevel=0.007, taper_top=(0.86, 0.90), taper_bot=(0.92, 0.94))
        add_bolt(bm_shield, (sgn * 0.246, 0.548, 1.826), normal="Y", radius=0.008, height=0.007, segs=5)

    # --- F. 5 Glowing Parabolic Xenon/LED Flash Cells (`aegis_breacher_strobe_bar`) ---
    for cx in (-0.186, -0.093, 0.0, 0.093, 0.186):
        # Sleek faceted parabolic xenon reflector + convex lens dome (fast low-poly!)
        sub = bmesh.new()
        bmesh.ops.create_icosphere(sub, subdivisions=1, radius=1.0)
        for v in sub.verts:
            if v.co.y < 0.0:
                v.co.y *= 0.22
            v.co.x = v.co.x * 0.032 + cx
            v.co.y = v.co.y * 0.028 + 0.510
            v.co.z = v.co.z * 0.020 + 1.784
        _append_sub(bm_strobe, sub)

    # --- G. Rear Shield Hardware: Grip Bars, Brace Sleeves & Conduit Cable ---
    # Left rear D-handle / vertical grip bar (world X = -0.21, Y = 0.392, Z = 1.12..1.35)
    add_cylinder(bm_shield, (-0.21, 0.392, 1.125), (-0.21, 0.392, 1.355), 0.017, 0.017, segs=8, bevel=0.002)
    for gz in (1.148, 1.332):
        add_bevel_box(bm_shield, (-0.21, 0.428, gz), (0.058, 0.084, 0.034), bevel=0.005)
    # Right rear support handle
    add_cylinder(bm_shield, (0.21, 0.410, 1.100), (0.21, 0.410, 1.255), 0.016, 0.016, segs=8)
    add_bevel_box(bm_shield, (0.21, 0.442, 1.185), (0.056, 0.062, 0.052), bevel=0.005)
    # Rear central shock-absorber harness mounts
    add_bevel_box(bm_shield, (0.0, 0.415, 0.960), (0.175, 0.068, 0.200), bevel=0.011)
    add_bevel_box(bm_shield, (0.0, 0.400, 1.280), (0.165, 0.060, 0.160), bevel=0.010)
    # Rear armored conduit cable feeding up right-rear shield face to strobe hood
    add_curved_tube(bm_shield,
                    [(0.220, 0.426, 1.455), (0.215, 0.412, 1.645), (0.168, 0.435, 1.772), (0.132, 0.462, 1.792)],
                    [0.015, 0.014, 0.014, 0.013], segs=6)
    add_bevel_box(bm_shield, (0.217, 0.418, 1.580), (0.044, 0.044, 0.028), bevel=0.004)

    shield_obj = finalize_mesh_obj("mob_body_shield", bm_shield, smooth=False, uv_island_margin=0.015)
    strobe_obj = finalize_mesh_obj("aegis_breacher_strobe_bar", bm_strobe, smooth=True, uv_island_margin=0.025)
    return shield_obj, strobe_obj


# ---------------------------------------------------------------------------
# 6. Glowing Cyan Visor Slit + Twin Optical Rangefinder Glints (`weakpoint_glow`)
# ---------------------------------------------------------------------------

def build_visor_glow(pivot):
    bm = bmesh.new()

    # Main bold recessed cyan visor slit clearly visible through shield viewport!
    add_bevel_box(bm, (0.0, 0.324, 1.618), (0.156, 0.018, 0.028), bevel=0.003)
    for sgn in (-1.0, 1.0):
        # Upturned aggressive outer wraparound visor corner slits
        add_bevel_box(bm, (sgn * 0.088, 0.312, 1.626), (0.048, 0.018, 0.024),
                      rot=(0.0, 0.0, 0.28 * sgn), bevel=0.003)
        # Twin micro rangefinder optical glints
        add_bevel_box(bm, (sgn * 0.060, 0.310, 1.652), (0.022, 0.014, 0.012), bevel=0.002)
        add_bevel_box(bm, (sgn * 0.156, 0.218, 1.668), (0.018, 0.014, 0.018), bevel=0.003)

    return finalize_mesh_obj("mob_body_visor_glow", bm, smooth=False, uv_island_margin=0.025,
                             offset=pivot)


# ---------------------------------------------------------------------------
# 7. Arms (`limb_l`, `limb_r`) + Compact Heavy Breacher Ram-Carbine
# ---------------------------------------------------------------------------

def build_left_arm(pivot_xyz):
    """
    Left arm (`limb_l`, s = -1) braced forward gripping the left rear handle of the
    ballistic shield at world (-0.21, 0.392, 1.24).
    """
    px, py, pz = pivot_xyz
    bm_arm = bmesh.new()
    bm_suit = bmesh.new()

    def wp(local):
        return (px + local[0], py + local[1], pz + local[2])

    # Shoulder joint undersuit ball
    add_bevel_box(bm_suit, wp((0.0, 0.0, 0.0)), (0.15, 0.16, 0.16), bevel=0.040)

    # Heroic 3-tier layered chamfered left shoulder pauldron
    add_bevel_box(bm_arm, wp((-0.052, 0.0, 0.044)), (0.205, 0.245, 0.148),
                  rot=(0.04, -0.24, -0.06), bevel=0.018,
                  taper_top=(0.74, 0.80), taper_bot=(0.92, 0.94))
    # Upper pauldron angular crest ridge
    add_bevel_box(bm_arm, wp((-0.064, 0.005, 0.106)), (0.125, 0.190, 0.054),
                  rot=(0.04, -0.28, -0.06), bevel=0.009, taper_top=(0.70, 0.78))
    # Secondary overlapping deltoid lamellar plate
    add_bevel_box(bm_arm, wp((-0.098, 0.015, -0.044)), (0.112, 0.190, 0.096),
                  rot=(0.12, -0.18, -0.04), bevel=0.012,
                  taper_top=(0.88, 0.92), taper_bot=(0.80, 0.84))
    # Pauldron bolts
    add_bolt(bm_arm, wp((-0.118, 0.010, 0.046)), normal="-X", radius=0.0095, height=0.008, segs=5)
    add_bolt(bm_arm, wp((-0.085, 0.086, 0.060)), normal="Y", radius=0.0085, height=0.007, segs=5)

    p_sh = Vector((px, py, pz))
    p_el = Vector((-0.365, 0.158, 1.212))
    p_wr = Vector((-0.214, 0.366, 1.240))
    p_gr = Vector((-0.210, 0.394, 1.240))

    # Undersuit upper arm & forearm tubes
    add_curved_tube(bm_suit, [p_sh, p_sh.lerp(p_el, 0.55), p_el], [0.070, 0.066, 0.062], segs=8)
    add_curved_tube(bm_suit, [p_el, p_el.lerp(p_wr, 0.5), p_wr], [0.060, 0.056, 0.050], segs=8)
    for t in (0.38, 0.68):
        c = p_sh.lerp(p_el, t)
        add_torus_ring(bm_suit, c, 0.068, 0.007, rot=(0.55, 0.0, 0.08), major_segs=8, minor_segs=4)

    # Armored upper arm bicep cuisse plate
    up_dir = (p_el - p_sh).normalized()
    up_mid = p_sh.lerp(p_el, 0.50)
    up_pitch = math.atan2(up_dir.y, -up_dir.z)
    add_bevel_box(bm_arm, (up_mid.x - 0.026, up_mid.y + 0.015, up_mid.z),
                  (0.100, 0.122, 0.190), rot=(up_pitch, 0.0, 0.0), bevel=0.011,
                  taper_top=(0.88, 0.90), taper_bot=(0.84, 0.86))

    # Armored elbow joint + pointed couter guard
    add_bevel_box(bm_suit, (p_el.x, p_el.y, p_el.z), (0.105, 0.110, 0.105), bevel=0.028)
    add_bevel_box(bm_arm, (p_el.x - 0.026, p_el.y - 0.010, p_el.z - 0.008),
                  (0.092, 0.112, 0.108), rot=(0.35, 0.0, 0.0), bevel=0.011,
                  taper_top=(0.80, 0.84), taper_bot=(0.80, 0.84))
    add_bolt(bm_arm, (p_el.x - 0.072, p_el.y, p_el.z), normal="-X", radius=0.012, height=0.010, segs=5)

    # Heavy braced forearm gauntlet
    fore_dir = p_wr - p_el
    fore_len = fore_dir.length
    fore_mid = p_el.lerp(p_wr, 0.50)
    z_axis = fore_dir.normalized()
    x_axis = Vector((1.0, 0.0, 0.0))
    x_axis = (x_axis - z_axis * x_axis.dot(z_axis)).normalized()
    y_axis = z_axis.cross(x_axis).normalized()
    rot_m = Matrix((x_axis, y_axis, z_axis)).transposed().to_4x4()
    sub = bmesh.new()
    bmesh.ops.create_cube(sub, size=1.0)
    for v in sub.verts:
        t_w = 0.88 if v.co.z < 0.0 else 1.02
        v.co = Vector((v.co.x * 0.110 * t_w, v.co.y * 0.110 * t_w, v.co.z * (fore_len + 0.060)))
    bmesh.ops.bevel(sub, geom=list(sub.edges), offset=0.012, offset_type="OFFSET",
                    segments=1, profile=0.55, affect="EDGES", clamp_overlap=True)
    c_w = fore_mid + Vector((-0.012, 0.0, -0.008))
    for v in sub.verts:
        v.co = (rot_m @ v.co) + c_w
    _append_sub(bm_arm, sub)

    # Outer reinforced forearm armor splint rib + wrist cuff
    add_bevel_box(bm_arm, (c_w.x - 0.054, c_w.y, c_w.z - 0.006), (0.040, 0.080, 0.190),
                  rot=(0.95, 0.0, 0.0), bevel=0.008)
    add_bevel_box(bm_arm, (p_wr.x, p_wr.y, p_wr.z), (0.108, 0.100, 0.092),
                  rot=(0.95, 0.0, 0.0), bevel=0.009)

    # Heavy armored glove gripping left rear shield handle at (-0.210, 0.394, 1.240)
    add_bevel_box(bm_arm, (p_gr.x, p_gr.y - 0.012, p_gr.z), (0.092, 0.088, 0.100), bevel=0.011)
    for fz in (1.284, 1.258, 1.230, 1.203):
        add_bevel_box(bm_arm, (p_gr.x, p_gr.y + 0.026, fz), (0.082, 0.048, 0.022),
                      rot=(0.20, 0.0, 0.0), bevel=0.004, segs=1)
        add_bevel_box(bm_arm, (p_gr.x, p_gr.y + 0.038, fz - 0.015), (0.076, 0.024, 0.019),
                      rot=(-0.75, 0.0, 0.0), bevel=0.003, segs=1)
    add_bevel_box(bm_arm, (p_gr.x + 0.044, p_gr.y + 0.016, p_gr.z + 0.028),
                  (0.034, 0.072, 0.032), rot=(0.25, 0.0, -0.35), bevel=0.006)
    add_bevel_box(bm_arm, (p_gr.x - 0.030, p_gr.y - 0.026, p_gr.z), (0.050, 0.078, 0.092), bevel=0.008)

    arm_obj = finalize_mesh_obj("limb_l_armor", bm_arm, smooth=False, uv_island_margin=0.018,
                                offset=pivot_xyz)
    suit_obj = finalize_mesh_obj("limb_l_undersuit", bm_suit, smooth=True, uv_island_margin=0.022,
                                 offset=pivot_xyz)
    return arm_obj, suit_obj


def build_right_arm_and_ram(pivot_xyz):
    """
    Right arm (`limb_r`, s = +1) braced forward holding the compact heavy
    armored breacher ram / baton-carbine tucked cleanly through the right side
    notch of the shield at X = +0.348, Z = 1.20..1.26.
    """
    px, py, pz = pivot_xyz
    bm_arm = bmesh.new()
    bm_suit = bmesh.new()

    def wp(local):
        return (px + local[0], py + local[1], pz + local[2])

    # Shoulder joint undersuit ball
    add_bevel_box(bm_suit, wp((0.0, 0.0, 0.0)), (0.15, 0.16, 0.16), bevel=0.040)

    # Heavy layered right shoulder pauldron (massive asymmetric breacher mantle!)
    add_bevel_box(bm_arm, wp((0.056, 0.0, 0.046)), (0.212, 0.252, 0.156),
                  rot=(0.04, 0.24, 0.06), bevel=0.018,
                  taper_top=(0.74, 0.80), taper_bot=(0.92, 0.94))
    add_bevel_box(bm_arm, wp((0.070, 0.005, 0.110)), (0.130, 0.196, 0.056),
                  rot=(0.04, 0.28, 0.06), bevel=0.009, taper_top=(0.70, 0.78))
    add_bevel_box(bm_arm, wp((0.104, 0.015, -0.044)), (0.116, 0.194, 0.098),
                  rot=(0.12, 0.18, 0.04), bevel=0.012,
                  taper_top=(0.88, 0.92), taper_bot=(0.80, 0.84))
    add_bolt(bm_arm, wp((0.124, 0.010, 0.048)), normal="X", radius=0.0095, height=0.008, segs=5)
    add_bolt(bm_arm, wp((0.090, 0.088, 0.062)), normal="Y", radius=0.0085, height=0.007, segs=5)

    p_sh = Vector((px, py, pz))
    p_el = Vector((0.392, 0.158, 1.212))
    p_wr = Vector((0.356, 0.342, 1.198))
    p_gr = Vector((0.348, 0.372, 1.192))

    # Undersuit upper arm & forearm
    add_curved_tube(bm_suit, [p_sh, p_sh.lerp(p_el, 0.55), p_el], [0.070, 0.066, 0.062], segs=8)
    add_curved_tube(bm_suit, [p_el, p_el.lerp(p_wr, 0.5), p_wr], [0.060, 0.056, 0.050], segs=8)

    # Armored upper arm bicep cuisse plate
    up_dir = (p_el - p_sh).normalized()
    up_mid = p_sh.lerp(p_el, 0.50)
    up_pitch = math.atan2(up_dir.y, -up_dir.z)
    add_bevel_box(bm_arm, (up_mid.x + 0.028, up_mid.y + 0.015, up_mid.z),
                  (0.100, 0.122, 0.190), rot=(up_pitch, 0.0, 0.0), bevel=0.011,
                  taper_top=(0.88, 0.90), taper_bot=(0.84, 0.86))

    # Armored elbow guard
    add_bevel_box(bm_suit, (p_el.x, p_el.y, p_el.z), (0.105, 0.110, 0.105), bevel=0.028)
    add_bevel_box(bm_arm, (p_el.x + 0.030, p_el.y - 0.010, p_el.z - 0.006),
                  (0.094, 0.114, 0.110), rot=(0.32, 0.0, 0.0), bevel=0.011,
                  taper_top=(0.80, 0.84), taper_bot=(0.80, 0.84))
    add_bolt(bm_arm, (p_el.x + 0.076, p_el.y, p_el.z), normal="X", radius=0.012, height=0.010, segs=5)

    # Heavy braced forearm gauntlet
    fore_dir = p_wr - p_el
    fore_len = fore_dir.length
    fore_mid = p_el.lerp(p_wr, 0.50)
    z_axis = fore_dir.normalized()
    x_axis = Vector((1.0, 0.0, 0.0))
    x_axis = (x_axis - z_axis * x_axis.dot(z_axis)).normalized()
    y_axis = z_axis.cross(x_axis).normalized()
    rot_m = Matrix((x_axis, y_axis, z_axis)).transposed().to_4x4()
    sub = bmesh.new()
    bmesh.ops.create_cube(sub, size=1.0)
    for v in sub.verts:
        t_w = 0.90 if v.co.z < 0.0 else 1.02
        v.co = Vector((v.co.x * 0.110 * t_w, v.co.y * 0.110 * t_w, v.co.z * (fore_len + 0.055)))
    bmesh.ops.bevel(sub, geom=list(sub.edges), offset=0.012, offset_type="OFFSET",
                    segments=1, profile=0.55, affect="EDGES", clamp_overlap=True)
    c_w = fore_mid + Vector((0.012, 0.0, -0.008))
    for v in sub.verts:
        v.co = (rot_m @ v.co) + c_w
    _append_sub(bm_arm, sub)
    add_bevel_box(bm_arm, (c_w.x + 0.052, c_w.y, c_w.z - 0.005), (0.040, 0.080, 0.180),
                  rot=(1.12, 0.0, 0.0), bevel=0.008)
    add_bevel_box(bm_arm, (p_wr.x, p_wr.y, p_wr.z), (0.106, 0.096, 0.092),
                  rot=(1.10, 0.0, 0.0), bevel=0.009)

    # Right armored glove gripping the breacher ram brace
    add_bevel_box(bm_arm, (p_gr.x, p_gr.y - 0.010, p_gr.z), (0.094, 0.092, 0.100), bevel=0.011)
    for fx in (0.316, 0.338, 0.360, 0.382):
        add_bevel_box(bm_arm, (fx, p_gr.y + 0.030, p_gr.z + 0.008), (0.020, 0.048, 0.076),
                      rot=(0.15, 0.0, 0.0), bevel=0.004, segs=1)
        add_bevel_box(bm_arm, (fx, p_gr.y + 0.050, p_gr.z + 0.006), (0.019, 0.024, 0.072),
                      rot=(-0.20, 0.0, 0.0), bevel=0.003, segs=1)
    add_bevel_box(bm_arm, (p_gr.x + 0.050, p_gr.y + 0.024, p_gr.z + 0.030),
                  (0.034, 0.066, 0.030), rot=(0.15, 0.0, 0.28), bevel=0.005)
    add_bevel_box(bm_arm, (p_gr.x + 0.034, p_gr.y - 0.024, p_gr.z + 0.006),
                  (0.050, 0.080, 0.092), bevel=0.008)

    # --- Compact Heavy Armored Breacher Ram / Baton-Carbine Brace ---
    rx = 0.348
    rz = 1.205
    # Heavy armored rectangular receiver housing
    add_bevel_box(bm_arm, (rx, 0.302, rz), (0.102, 0.305, 0.116),
                  bevel=0.011, taper_top=(0.88, 0.94), taper_bot=(0.88, 0.92))
    # Upper reinforced top rail / hydraulic recoil spine
    add_bevel_box(bm_arm, (rx, 0.320, rz + 0.064), (0.068, 0.235, 0.030), bevel=0.005)
    # Rear armored recoil buffer pad & angled stock
    add_bevel_box(bm_arm, (rx, 0.136, rz - 0.008), (0.092, 0.072, 0.136),
                  rot=(-0.18, 0.0, 0.0), bevel=0.009)
    # Underslung brace grip seated inside gloved palm
    add_bevel_box(bm_arm, (rx, 0.372, rz - 0.060), (0.044, 0.052, 0.092),
                  rot=(0.14, 0.0, 0.0), bevel=0.006)
    # Twin recoil spring guide rods along receiver sides
    for sgn in (-1.0, 1.0):
        add_cylinder(bm_arm, (rx + sgn * 0.056, 0.220, rz - 0.012),
                     (rx + sgn * 0.056, 0.425, rz - 0.012), 0.0115, 0.0115, segs=7)
    # Armored top heat shroud over barrel
    add_bevel_box(bm_arm, (rx, 0.470, rz + 0.032), (0.068, 0.140, 0.042), bevel=0.006)
    # Heavy steel hydraulic ram barrel protruding forward through right shield port notch!
    add_cylinder(bm_arm, (rx, 0.440, rz + 0.006), (rx, 0.568, rz + 0.006), 0.030, 0.028, segs=10, bevel=0.003)
    add_cylinder(bm_arm, (rx, 0.502, rz + 0.006), (rx, 0.544, rz + 0.006), 0.037, 0.037, segs=8, bevel=0.004)
    # Blunt armored chisel wedge ram-head tip (breacher door-smashing tooth!)
    add_bevel_box(bm_arm, (rx, 0.582, rz + 0.006), (0.078, 0.048, 0.062),
                  bevel=0.007, taper_top=(0.74, 0.70), taper_bot=(0.84, 0.74))
    add_bolt(bm_arm, (rx + 0.052, 0.250, rz + 0.018), normal="X", radius=0.009, height=0.007, segs=5)
    add_bolt(bm_arm, (rx + 0.052, 0.365, rz + 0.018), normal="X", radius=0.009, height=0.007, segs=5)

    arm_obj = finalize_mesh_obj("limb_r_armor", bm_arm, smooth=False, uv_island_margin=0.018,
                                offset=pivot_xyz)
    suit_obj = finalize_mesh_obj("limb_r_undersuit", bm_suit, smooth=True, uv_island_margin=0.022,
                                 offset=pivot_xyz)
    return arm_obj, suit_obj


# ---------------------------------------------------------------------------
# Procedural Cycles PBR Shaders (Crisp Edge Wear + Bold Amber Hazard Chevrons)
# ---------------------------------------------------------------------------

def make_armor_metal_shader(mat_name="ab_armor_proc", copper_accent=0.0):
    """Weathered dark gunmetal slate armor (#1e2530..#3d4b60) with crisp worn steel edges."""
    mat = bpy.data.materials.new(mat_name)
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 7.5
    n_macro.inputs["Detail"].default_value = 8.0
    n_macro.inputs["Roughness"].default_value = 0.68
    nt.links.new(tc.outputs["Object"], n_macro.inputs["Vector"])

    n_fine = nt.nodes.new("ShaderNodeTexNoise")
    n_fine.inputs["Scale"].default_value = 36.0
    n_fine.inputs["Detail"].default_value = 5.0
    n_fine.inputs["Roughness"].default_value = 0.65
    nt.links.new(tc.outputs["Object"], n_fine.inputs["Vector"])

    mix_n = nt.nodes.new("ShaderNodeMix")
    mix_n.data_type = "FLOAT"
    mix_n.inputs["Factor"].default_value = 0.34
    nt.links.new(n_macro.outputs["Fac"], mix_n.inputs["A"])
    nt.links.new(n_fine.outputs["Fac"], mix_n.inputs["B"])

    base = nt.nodes.new("ShaderNodeValToRGB")
    base.color_ramp.elements[0].position = 0.22
    base.color_ramp.elements[0].color = (0.016, 0.022, 0.033, 1.0)    # deep dark slate #1e2530
    e1 = base.color_ramp.elements.new(0.54)
    e1.color = (0.034, 0.048, 0.070, 1.0)                             # gunmetal slate #36455b
    base.color_ramp.elements[1].position = 0.86
    if copper_accent > 0.01:
        base.color_ramp.elements[1].color = (0.078, 0.058, 0.042, 1.0)  # forged bronze-steel
    else:
        base.color_ramp.elements[1].color = (0.062, 0.082, 0.112, 1.0)  # cool blue-steel highlight
    nt.links.new(mix_n.outputs["Result"], base.inputs["Fac"])

    # Crisp chipped steel edge wear driven by Pointiness
    pt_mask = nt.nodes.new("ShaderNodeValToRGB")
    pt_mask.color_ramp.elements[0].position = 0.520
    pt_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    pt_mask.color_ramp.elements[1].position = 0.585
    pt_mask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(geom.outputs["Pointiness"], pt_mask.inputs["Fac"])

    edge_f = nt.nodes.new("ShaderNodeMix")
    edge_f.data_type = "FLOAT"
    edge_f.blend_type = "MULTIPLY"
    edge_f.inputs["Factor"].default_value = 0.88
    nt.links.new(pt_mask.outputs["Color"], edge_f.inputs["A"])
    nt.links.new(n_fine.outputs["Fac"], edge_f.inputs["B"])

    edge_col = nt.nodes.new("ShaderNodeValToRGB")
    edge_col.color_ramp.elements[0].position = 0.14
    edge_col.color_ramp.elements[0].color = (0.22, 0.28, 0.36, 1.0)
    edge_col.color_ramp.elements[1].position = 0.52
    edge_col.color_ramp.elements[1].color = (0.62, 0.72, 0.86, 1.0)   # bright worn steel chamfer
    nt.links.new(n_fine.outputs["Fac"], edge_col.inputs["Fac"])

    add_edge = nt.nodes.new("ShaderNodeMix")
    add_edge.data_type = "RGBA"
    add_edge.blend_type = "MIX"
    nt.links.new(edge_f.outputs["Result"], add_edge.inputs["Factor"])
    nt.links.new(base.outputs["Color"], add_edge.inputs["A"])
    nt.links.new(edge_col.outputs["Color"], add_edge.inputs["B"])

    # Fine diagonal battle scratches
    sc_map = nt.nodes.new("ShaderNodeMapping")
    sc_map.inputs["Scale"].default_value = (14.0, 42.0, 8.0)
    sc_map.inputs["Rotation"].default_value = (0.35, 0.22, 0.55)
    nt.links.new(tc.outputs["Object"], sc_map.inputs["Vector"])
    sc_noise = nt.nodes.new("ShaderNodeTexNoise")
    sc_noise.inputs["Scale"].default_value = 3.6
    sc_noise.inputs["Detail"].default_value = 4.0
    nt.links.new(sc_map.outputs["Vector"], sc_noise.inputs["Vector"])
    sc_ramp = nt.nodes.new("ShaderNodeValToRGB")
    sc_ramp.color_ramp.elements[0].position = 0.65
    sc_ramp.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    sc_ramp.color_ramp.elements[1].position = 0.75
    sc_ramp.color_ramp.elements[1].color = (0.24, 0.30, 0.38, 1.0)
    nt.links.new(sc_noise.outputs["Fac"], sc_ramp.inputs["Fac"])

    mix_sc = nt.nodes.new("ShaderNodeMix")
    mix_sc.data_type = "RGBA"
    mix_sc.blend_type = "ADD"
    mix_sc.inputs["Factor"].default_value = 0.55
    nt.links.new(add_edge.outputs["Result"], mix_sc.inputs["A"])
    nt.links.new(sc_ramp.outputs["Color"], mix_sc.inputs["B"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.14

    mul_ao = nt.nodes.new("ShaderNodeMix")
    mul_ao.data_type = "RGBA"
    mul_ao.blend_type = "MULTIPLY"
    mul_ao.inputs["Factor"].default_value = 0.78
    nt.links.new(mix_sc.outputs["Result"], mul_ao.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul_ao.inputs["B"])

    nt.links.new(mul_ao.outputs["Result"], bsdf.inputs["Base Color"])
    bsdf.inputs["Roughness"].default_value = 0.34
    bsdf.inputs["Metallic"].default_value = 0.82
    return mat


def make_shield_metal_shader():
    """
    Hero shield Cycles shader: chipped gunmetal slate (#1e2530..#36455b), bold
    weathered industrial amber caution chevrons on the lower bevel (Z = 0.27..0.46),
    impact scuffs, and bright worn steel edge chamfers.
    """
    mat = bpy.data.materials.new("ab_shield_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 6.5
    n_macro.inputs["Detail"].default_value = 9.0
    n_macro.inputs["Roughness"].default_value = 0.70
    nt.links.new(tc.outputs["Object"], n_macro.inputs["Vector"])

    n_fine = nt.nodes.new("ShaderNodeTexNoise")
    n_fine.inputs["Scale"].default_value = 34.0
    n_fine.inputs["Detail"].default_value = 6.0
    n_fine.inputs["Roughness"].default_value = 0.68
    nt.links.new(tc.outputs["Object"], n_fine.inputs["Vector"])

    mix_n = nt.nodes.new("ShaderNodeMix")
    mix_n.data_type = "FLOAT"
    mix_n.inputs["Factor"].default_value = 0.32
    nt.links.new(n_macro.outputs["Fac"], mix_n.inputs["A"])
    nt.links.new(n_fine.outputs["Fac"], mix_n.inputs["B"])

    base = nt.nodes.new("ShaderNodeValToRGB")
    base.color_ramp.elements[0].position = 0.22
    base.color_ramp.elements[0].color = (0.015, 0.021, 0.032, 1.0)     # #1e2530 deep slate
    e1 = base.color_ramp.elements.new(0.55)
    e1.color = (0.036, 0.050, 0.072, 1.0)                              # #36455b gunmetal slate
    base.color_ramp.elements[1].position = 0.86
    base.color_ramp.elements[1].color = (0.068, 0.090, 0.122, 1.0)     # worn slate highlight
    nt.links.new(mix_n.outputs["Result"], base.inputs["Fac"])

    # --- Bold Industrial Amber Caution Chevron Band (Z = 0.275..0.460) ---
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(tc.outputs["Object"], sep.inputs["Vector"])

    z_rng = nt.nodes.new("ShaderNodeMapRange")
    z_rng.inputs["From Min"].default_value = 0.24
    z_rng.inputs["From Max"].default_value = 0.50
    nt.links.new(sep.outputs["Z"], z_rng.inputs["Value"])

    z_band = nt.nodes.new("ShaderNodeValToRGB")
    z_band.color_ramp.elements[0].position = 0.13
    z_band.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    e_z1 = z_band.color_ramp.elements.new(0.155)
    e_z1.color = (1.0, 1.0, 1.0, 1.0)
    e_z2 = z_band.color_ramp.elements.new(0.845)
    e_z2.color = (1.0, 1.0, 1.0, 1.0)
    z_band.color_ramp.elements[1].position = 0.870
    z_band.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(z_rng.outputs["Result"], z_band.inputs["Fac"])

    # Chevron V-pattern: use |X| * 1.15 + Z so stripes form bold industrial chevrons!
    abs_x = nt.nodes.new("ShaderNodeMath")
    abs_x.operation = "ABSOLUTE"
    nt.links.new(sep.outputs["X"], abs_x.inputs[0])

    mul_x = nt.nodes.new("ShaderNodeMath")
    mul_x.operation = "MULTIPLY"
    mul_x.inputs[1].default_value = 1.10
    nt.links.new(abs_x.outputs["Value"], mul_x.inputs[0])

    mul_z = nt.nodes.new("ShaderNodeMath")
    mul_z.operation = "MULTIPLY"
    mul_z.inputs[1].default_value = -1.05
    nt.links.new(sep.outputs["Z"], mul_z.inputs[0])

    add_xz = nt.nodes.new("ShaderNodeMath")
    add_xz.operation = "ADD"
    nt.links.new(mul_x.outputs["Value"], add_xz.inputs[0])
    nt.links.new(mul_z.outputs["Value"], add_xz.inputs[1])

    mul_freq = nt.nodes.new("ShaderNodeMath")
    mul_freq.operation = "MULTIPLY"
    mul_freq.inputs[1].default_value = 22.0
    nt.links.new(add_xz.outputs["Value"], mul_freq.inputs[0])

    sin_node = nt.nodes.new("ShaderNodeMath")
    sin_node.operation = "SINE"
    nt.links.new(mul_freq.outputs["Value"], sin_node.inputs[0])

    stripe = nt.nodes.new("ShaderNodeValToRGB")
    stripe.color_ramp.interpolation = "CONSTANT"
    stripe.color_ramp.elements[0].position = 0.0
    stripe.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    stripe.color_ramp.elements[1].position = 0.5
    stripe.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(sin_node.outputs["Value"], stripe.inputs["Fac"])

    amber_col = nt.nodes.new("ShaderNodeMix")
    amber_col.data_type = "RGBA"
    amber_col.inputs["A"].default_value = (0.018, 0.016, 0.018, 1.0)     # dark hazard charcoal
    amber_col.inputs["B"].default_value = (0.92, 0.34, 0.012, 1.0)       # bold foundry amber #f08c14
    nt.links.new(stripe.outputs["Color"], amber_col.inputs["Factor"])

    # Subtle grime wear breaking up paint slightly
    chip = nt.nodes.new("ShaderNodeValToRGB")
    chip.color_ramp.elements[0].position = 0.34
    chip.color_ramp.elements[0].color = (0.45, 0.45, 0.45, 1.0)
    chip.color_ramp.elements[1].position = 0.68
    chip.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(n_fine.outputs["Fac"], chip.inputs["Fac"])

    band_mask = nt.nodes.new("ShaderNodeMath")
    band_mask.operation = "MULTIPLY"
    nt.links.new(z_band.outputs["Color"], band_mask.inputs[0])
    nt.links.new(chip.outputs["Color"], band_mask.inputs[1])

    mix_band = nt.nodes.new("ShaderNodeMix")
    mix_band.data_type = "RGBA"
    nt.links.new(band_mask.outputs["Value"], mix_band.inputs["Factor"])
    nt.links.new(base.outputs["Color"], mix_band.inputs["A"])
    nt.links.new(amber_col.outputs["Result"], mix_band.inputs["B"])

    # --- Bullet Impact Scuff Specks + Pointiness Chipped Steel Edge Wear ---
    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 11.0
    nt.links.new(tc.outputs["Object"], vor.inputs["Vector"])
    scuff = nt.nodes.new("ShaderNodeValToRGB")
    scuff.color_ramp.elements[0].position = 0.0
    scuff.color_ramp.elements[0].color = (0.36, 0.42, 0.50, 1.0)
    e_sc = scuff.color_ramp.elements.new(0.032)
    e_sc.color = (0.04, 0.05, 0.07, 1.0)
    scuff.color_ramp.elements[1].position = 0.065
    scuff.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], scuff.inputs["Fac"])

    add_scuff = nt.nodes.new("ShaderNodeMix")
    add_scuff.data_type = "RGBA"
    add_scuff.blend_type = "ADD"
    add_scuff.inputs["Factor"].default_value = 0.50
    nt.links.new(mix_band.outputs["Result"], add_scuff.inputs["A"])
    nt.links.new(scuff.outputs["Color"], add_scuff.inputs["B"])

    pt_mask = nt.nodes.new("ShaderNodeValToRGB")
    pt_mask.color_ramp.elements[0].position = 0.518
    pt_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    pt_mask.color_ramp.elements[1].position = 0.582
    pt_mask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(geom.outputs["Pointiness"], pt_mask.inputs["Fac"])

    edge_f = nt.nodes.new("ShaderNodeMix")
    edge_f.data_type = "FLOAT"
    edge_f.blend_type = "MULTIPLY"
    edge_f.inputs["Factor"].default_value = 0.88
    nt.links.new(pt_mask.outputs["Color"], edge_f.inputs["A"])
    nt.links.new(n_fine.outputs["Fac"], edge_f.inputs["B"])

    edge_mix = nt.nodes.new("ShaderNodeMix")
    edge_mix.data_type = "RGBA"
    nt.links.new(edge_f.outputs["Result"], edge_mix.inputs["Factor"])
    nt.links.new(add_scuff.outputs["Result"], edge_mix.inputs["A"])
    edge_mix.inputs["B"].default_value = (0.58, 0.68, 0.82, 1.0)         # bright worn steel chamfer

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.16

    mul_ao = nt.nodes.new("ShaderNodeMix")
    mul_ao.data_type = "RGBA"
    mul_ao.blend_type = "MULTIPLY"
    mul_ao.inputs["Factor"].default_value = 0.80
    nt.links.new(edge_mix.outputs["Result"], mul_ao.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul_ao.inputs["B"])

    nt.links.new(mul_ao.outputs["Result"], bsdf.inputs["Base Color"])
    bsdf.inputs["Roughness"].default_value = 0.34
    bsdf.inputs["Metallic"].default_value = 0.74
    return mat


def make_undersuit_shader():
    """Ribbed dark charcoal ballistic-weave tactical undersuit."""
    mat = bpy.data.materials.new("ab_undersuit_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    wave = nt.nodes.new("ShaderNodeTexWave")
    wave.wave_type = "BANDS"
    wave.bands_direction = "Z"
    wave.inputs["Scale"].default_value = 24.0
    wave.inputs["Distortion"].default_value = 1.4
    nt.links.new(tc.outputs["Object"], wave.inputs["Vector"])

    n_fine = nt.nodes.new("ShaderNodeTexNoise")
    n_fine.inputs["Scale"].default_value = 60.0
    n_fine.inputs["Detail"].default_value = 5.0
    nt.links.new(tc.outputs["Object"], n_fine.inputs["Vector"])

    mix_n = nt.nodes.new("ShaderNodeMix")
    mix_n.data_type = "FLOAT"
    mix_n.inputs["Factor"].default_value = 0.42
    nt.links.new(wave.outputs["Fac"], mix_n.inputs["A"])
    nt.links.new(n_fine.outputs["Fac"], mix_n.inputs["B"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.22
    ramp.color_ramp.elements[0].color = (0.012, 0.016, 0.023, 1.0)
    e1 = ramp.color_ramp.elements.new(0.56)
    e1.color = (0.026, 0.034, 0.048, 1.0)
    ramp.color_ramp.elements[1].position = 0.86
    ramp.color_ramp.elements[1].color = (0.048, 0.062, 0.082, 1.0)
    nt.links.new(mix_n.outputs["Result"], ramp.inputs["Fac"])

    pt_mask = nt.nodes.new("ShaderNodeValToRGB")
    pt_mask.color_ramp.elements[0].position = 0.52
    pt_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    pt_mask.color_ramp.elements[1].position = 0.60
    pt_mask.color_ramp.elements[1].color = (0.10, 0.13, 0.17, 1.0)
    nt.links.new(geom.outputs["Pointiness"], pt_mask.inputs["Fac"])

    add_w = nt.nodes.new("ShaderNodeMix")
    add_w.data_type = "RGBA"
    add_w.blend_type = "ADD"
    add_w.inputs["Factor"].default_value = 0.45
    nt.links.new(ramp.outputs["Color"], add_w.inputs["A"])
    nt.links.new(pt_mask.outputs["Color"], add_w.inputs["B"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.12

    mul_ao = nt.nodes.new("ShaderNodeMix")
    mul_ao.data_type = "RGBA"
    mul_ao.blend_type = "MULTIPLY"
    mul_ao.inputs["Factor"].default_value = 0.80
    nt.links.new(add_w.outputs["Result"], mul_ao.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul_ao.inputs["B"])

    nt.links.new(mul_ao.outputs["Result"], bsdf.inputs["Base Color"])
    bsdf.inputs["Roughness"].default_value = 0.84
    bsdf.inputs["Metallic"].default_value = 0.04
    return mat


def make_backpack_shader():
    """
    Industrial capacitor backpack + spine exo-struts shader with weathered gunmetal,
    bright steel edge wear, and crisp glowing rear-facing charge strips + central
    reactor core emission.
    """
    mat = bpy.data.materials.new("ab_backpack_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 9.0
    n_macro.inputs["Detail"].default_value = 8.0
    nt.links.new(tc.outputs["Object"], n_macro.inputs["Vector"])

    base = nt.nodes.new("ShaderNodeValToRGB")
    base.color_ramp.elements[0].position = 0.24
    base.color_ramp.elements[0].color = (0.016, 0.022, 0.033, 1.0)
    e1 = base.color_ramp.elements.new(0.55)
    e1.color = (0.038, 0.052, 0.074, 1.0)
    base.color_ramp.elements[1].position = 0.86
    base.color_ramp.elements[1].color = (0.102, 0.076, 0.050, 1.0)       # forged bronze/steel sheen
    nt.links.new(n_macro.outputs["Fac"], base.inputs["Fac"])

    pt_mask = nt.nodes.new("ShaderNodeValToRGB")
    pt_mask.color_ramp.elements[0].position = 0.522
    pt_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    pt_mask.color_ramp.elements[1].position = 0.585
    pt_mask.color_ramp.elements[1].color = (0.56, 0.66, 0.80, 1.0)
    nt.links.new(geom.outputs["Pointiness"], pt_mask.inputs["Fac"])

    add_e = nt.nodes.new("ShaderNodeMix")
    add_e.data_type = "RGBA"
    add_e.blend_type = "ADD"
    add_e.inputs["Factor"].default_value = 0.68
    nt.links.new(base.outputs["Color"], add_e.inputs["A"])
    nt.links.new(pt_mask.outputs["Color"], add_e.inputs["B"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.14

    mul_ao = nt.nodes.new("ShaderNodeMix")
    mul_ao.data_type = "RGBA"
    mul_ao.blend_type = "MULTIPLY"
    mul_ao.inputs["Factor"].default_value = 0.78
    nt.links.new(add_e.outputs["Result"], mul_ao.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul_ao.inputs["B"])

    # --- Rear-Facing Glowing Charge Strips on BOTH Dual Tanks + Central Reactor Core ---
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(tc.outputs["Object"], sep.inputs["Vector"])

    # Mask 1: Tank rear faces (Y < -0.344, 1.255 < Z < 1.595, |X| in 0.12..0.25)
    y_mask = nt.nodes.new("ShaderNodeValToRGB")
    y_mask.color_ramp.elements[0].position = 0.0
    y_mask.color_ramp.elements[0].color = (1.0, 1.0, 1.0, 1.0)
    y_mask.color_ramp.elements[1].position = 1.0
    y_mask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    ey1 = y_mask.color_ramp.elements.new(0.05)
    ey1.color = (1.0, 1.0, 1.0, 1.0)
    y_mask.color_ramp.elements[1].position = 0.12
    y_mask.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    y_rng = nt.nodes.new("ShaderNodeMapRange")
    y_rng.inputs["From Min"].default_value = -0.39
    y_rng.inputs["From Max"].default_value = -0.28
    nt.links.new(sep.outputs["Y"], y_rng.inputs["Value"])
    nt.links.new(y_rng.outputs["Result"], y_mask.inputs["Fac"])

    abs_x = nt.nodes.new("ShaderNodeMath")
    abs_x.operation = "ABSOLUTE"
    nt.links.new(sep.outputs["X"], abs_x.inputs[0])

    x_mask = nt.nodes.new("ShaderNodeValToRGB")
    x_mask.color_ramp.elements[0].position = 0.0
    x_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    ex1 = x_mask.color_ramp.elements.new(0.15)
    ex1.color = (1.0, 1.0, 1.0, 1.0)
    ex2 = x_mask.color_ramp.elements.new(0.215)
    ex2.color = (1.0, 1.0, 1.0, 1.0)
    x_mask.color_ramp.elements[1].position = 0.225
    x_mask.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    x_rng = nt.nodes.new("ShaderNodeMapRange")
    x_rng.inputs["From Min"].default_value = 0.10
    x_rng.inputs["From Max"].default_value = 0.26
    nt.links.new(abs_x.outputs["Value"], x_rng.inputs["Value"])
    nt.links.new(x_rng.outputs["Result"], x_mask.inputs["Fac"])

    z_mask = nt.nodes.new("ShaderNodeValToRGB")
    z_mask.color_ramp.elements[0].position = 0.0
    z_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    ez1 = z_mask.color_ramp.elements.new(0.08)
    ez1.color = (1.0, 1.0, 1.0, 1.0)
    ez2 = z_mask.color_ramp.elements.new(0.86)
    ez2.color = (1.0, 1.0, 1.0, 1.0)
    z_mask.color_ramp.elements[1].position = 0.92
    z_mask.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    z_rng = nt.nodes.new("ShaderNodeMapRange")
    z_rng.inputs["From Min"].default_value = 1.23
    z_rng.inputs["From Max"].default_value = 1.62
    nt.links.new(sep.outputs["Z"], z_rng.inputs["Value"])
    nt.links.new(z_rng.outputs["Result"], z_mask.inputs["Fac"])

    # Segmented charge ticks along Z (4 crisp bars per tank!)
    z_seg_mul = nt.nodes.new("ShaderNodeMath")
    z_seg_mul.operation = "MULTIPLY"
    z_seg_mul.inputs[1].default_value = 74.0
    nt.links.new(sep.outputs["Z"], z_seg_mul.inputs[0])
    z_sin = nt.nodes.new("ShaderNodeMath")
    z_sin.operation = "SINE"
    nt.links.new(z_seg_mul.outputs["Value"], z_sin.inputs[0])
    seg_ramp = nt.nodes.new("ShaderNodeValToRGB")
    seg_ramp.color_ramp.elements[0].position = 0.15
    seg_ramp.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    seg_ramp.color_ramp.elements[1].position = 0.42
    seg_ramp.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(z_sin.outputs["Value"], seg_ramp.inputs["Fac"])

    m1 = nt.nodes.new("ShaderNodeMath")
    m1.operation = "MULTIPLY"
    nt.links.new(y_mask.outputs["Color"], m1.inputs[0])
    nt.links.new(x_mask.outputs["Color"], m1.inputs[1])
    m2 = nt.nodes.new("ShaderNodeMath")
    m2.operation = "MULTIPLY"
    nt.links.new(m1.outputs["Value"], m2.inputs[0])
    nt.links.new(z_mask.outputs["Color"], m2.inputs[1])
    tank_glow = nt.nodes.new("ShaderNodeMath")
    tank_glow.operation = "MULTIPLY"
    nt.links.new(m2.outputs["Value"], tank_glow.inputs[0])
    nt.links.new(seg_ramp.outputs["Color"], tank_glow.inputs[1])

    # Mask 2: Central rear core vertical charge bar (|X| < 0.022, Y < -0.344, 1.315 < Z < 1.555)
    cx_mask = nt.nodes.new("ShaderNodeValToRGB")
    cx_mask.color_ramp.elements[0].position = 0.0
    cx_mask.color_ramp.elements[0].color = (1.0, 1.0, 1.0, 1.0)
    cx_mask.color_ramp.elements[1].position = 1.0
    cx_mask.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    ecx = cx_mask.color_ramp.elements.new(0.22)
    ecx.color = (1.0, 1.0, 1.0, 1.0)
    cx_rng = nt.nodes.new("ShaderNodeMapRange")
    cx_rng.inputs["From Min"].default_value = 0.0
    cx_rng.inputs["From Max"].default_value = 0.06
    nt.links.new(abs_x.outputs["Value"], cx_rng.inputs["Value"])
    nt.links.new(cx_rng.outputs["Result"], cx_mask.inputs["Fac"])

    cz_mask = nt.nodes.new("ShaderNodeValToRGB")
    cz_mask.color_ramp.elements[0].position = 0.0
    cz_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    ecz1 = cz_mask.color_ramp.elements.new(0.12)
    ecz1.color = (1.0, 1.0, 1.0, 1.0)
    ecz2 = cz_mask.color_ramp.elements.new(0.84)
    ecz2.color = (1.0, 1.0, 1.0, 1.0)
    cz_mask.color_ramp.elements[1].position = 0.92
    cz_mask.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    cz_rng = nt.nodes.new("ShaderNodeMapRange")
    cz_rng.inputs["From Min"].default_value = 1.29
    cz_rng.inputs["From Max"].default_value = 1.57
    nt.links.new(sep.outputs["Z"], cz_rng.inputs["Value"])
    nt.links.new(cz_rng.outputs["Result"], cz_mask.inputs["Fac"])

    core_m1 = nt.nodes.new("ShaderNodeMath")
    core_m1.operation = "MULTIPLY"
    nt.links.new(y_mask.outputs["Color"], core_m1.inputs[0])
    nt.links.new(cx_mask.outputs["Color"], core_m1.inputs[1])
    core_glow = nt.nodes.new("ShaderNodeMath")
    core_glow.operation = "MULTIPLY"
    nt.links.new(core_m1.outputs["Value"], core_glow.inputs[0])
    nt.links.new(cz_mask.outputs["Color"], core_glow.inputs[1])

    # Combine glow masks
    all_glow = nt.nodes.new("ShaderNodeMath")
    all_glow.operation = "MAXIMUM"
    nt.links.new(tank_glow.outputs["Value"], all_glow.inputs[0])
    nt.links.new(core_glow.outputs["Value"], all_glow.inputs[1])

    # Dark housing color where strips reside, vivid cyan glow where active (and subtle warm amber tint on core!)
    strip_col = nt.nodes.new("ShaderNodeMix")
    strip_col.data_type = "RGBA"
    strip_col.inputs["A"].default_value = (0.012, 0.028, 0.042, 1.0)
    strip_col.inputs["B"].default_value = (0.12, 0.88, 1.0, 1.0)         # crisp cyan charge segments
    nt.links.new(all_glow.outputs["Value"], strip_col.inputs["Factor"])

    # Darken base albedo slightly on the recessed strip channel so dark gaps look sleek
    mask_any = nt.nodes.new("ShaderNodeMath")
    mask_any.operation = "MAXIMUM"
    nt.links.new(m2.outputs["Value"], mask_any.inputs[0])
    nt.links.new(core_m1.outputs["Value"], mask_any.inputs[1])

    # Mask any by core z_mask too
    core_masked = nt.nodes.new("ShaderNodeMath")
    core_masked.operation = "MULTIPLY"
    nt.links.new(core_m1.outputs["Value"], core_masked.inputs[0])
    nt.links.new(cz_mask.outputs["Color"], core_masked.inputs[1])

    mask_any2 = nt.nodes.new("ShaderNodeMath")
    mask_any2.operation = "MAXIMUM"
    nt.links.new(m2.outputs["Value"], mask_any2.inputs[0])
    nt.links.new(core_masked.outputs["Value"], mask_any2.inputs[1])

    final_alb = nt.nodes.new("ShaderNodeMix")
    final_alb.data_type = "RGBA"
    final_alb.inputs["B"].default_value = (0.014, 0.030, 0.044, 1.0)
    nt.links.new(mask_any2.outputs["Value"], final_alb.inputs["Factor"])
    nt.links.new(mul_ao.outputs["Result"], final_alb.inputs["A"])

    nt.links.new(final_alb.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(strip_col.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.75
    bsdf.inputs["Roughness"].default_value = 0.36
    bsdf.inputs["Metallic"].default_value = 0.78
    return mat


def bake_clean_maps(obj, proc_mat, final_mat_name, img_size=512,
                    roughness_val=0.34, metallic_val=0.80, emissive_strength=0.0,
                    bake_emit=False):
    obj.data.materials.clear()
    obj.data.materials.append(proc_mat)

    img_albedo = bpy.data.images.new(final_mat_name + "_albedo", width=img_size, height=img_size, alpha=False)
    img_albedo.colorspace_settings.name = "sRGB"
    img_emit = None
    if bake_emit:
        img_emit = bpy.data.images.new(final_mat_name + "_emit", width=img_size, height=img_size, alpha=False)
        img_emit.colorspace_settings.name = "sRGB"

    nt = proc_mat.node_tree
    tex_node = nt.nodes.new("ShaderNodeTexImage")
    for n in nt.nodes:
        n.select = False
    tex_node.select = True
    nt.nodes.active = tex_node

    bpy.ops.object.select_all(action="DESELECT")
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)

    bpy.context.scene.render.bake.use_pass_direct = False
    bpy.context.scene.render.bake.use_pass_indirect = False
    bpy.context.scene.render.bake.use_pass_color = True
    bpy.context.scene.render.bake.margin = 4

    tex_node.image = img_albedo
    bpy.ops.object.bake(type="DIFFUSE")
    img_albedo.pack()

    if bake_emit and img_emit is not None:
        tex_node.image = img_emit
        bpy.ops.object.bake(type="EMIT")
        img_emit.pack()

    final_mat = bpy.data.materials.new(final_mat_name)
    fnt = final_mat.node_tree
    fnt.nodes.clear()
    fout = fnt.nodes.new("ShaderNodeOutputMaterial")
    fbsdf = fnt.nodes.new("ShaderNodeBsdfPrincipled")
    fnt.links.new(fbsdf.outputs["BSDF"], fout.inputs["Surface"])

    t_alb = fnt.nodes.new("ShaderNodeTexImage")
    t_alb.image = img_albedo
    fnt.links.new(t_alb.outputs["Color"], fbsdf.inputs["Base Color"])

    if bake_emit and img_emit is not None:
        t_em = fnt.nodes.new("ShaderNodeTexImage")
        t_em.image = img_emit
        fnt.links.new(t_em.outputs["Color"], fbsdf.inputs["Emission Color"])
        fbsdf.inputs["Emission Strength"].default_value = emissive_strength
    else:
        fbsdf.inputs["Emission Strength"].default_value = 0.0

    fbsdf.inputs["Roughness"].default_value = roughness_val
    fbsdf.inputs["Metallic"].default_value = metallic_val

    obj.data.materials.clear()
    obj.data.materials.append(final_mat)
    obj.select_set(False)
    return final_mat


def make_simple_mat(name, base_rgba, emit_rgb=None, emit_strength=0.0, roughness=0.25, metallic=0.10):
    mat = bpy.data.materials.new(name)
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    bsdf.inputs["Base Color"].default_value = base_rgba
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = metallic
    if emit_rgb is not None and emit_strength > 0.0:
        bsdf.inputs["Emission Color"].default_value = (*emit_rgb, 1.0)
        bsdf.inputs["Emission Strength"].default_value = emit_strength
    return mat


def main():
    out_path = parse_output_path()
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    reset_scene()

    # --- Exact Required glTF Node Hierarchy ---
    mob_body = bpy.data.objects.new("mob_body", None)
    bpy.context.collection.objects.link(mob_body)
    mob_body.location = (0.0, 0.0, 0.0)

    visor_pivot = (0.0, 0.16, 1.62)
    weakpoint_glow = bpy.data.objects.new("weakpoint_glow", None)
    bpy.context.collection.objects.link(weakpoint_glow)
    weakpoint_glow.location = visor_pivot
    weakpoint_glow.parent = mob_body

    limb_l = bpy.data.objects.new("limb_l", None)
    bpy.context.collection.objects.link(limb_l)
    limb_l.location = (-0.33, 0.02, 1.44)
    limb_l.parent = mob_body

    limb_r = bpy.data.objects.new("limb_r", None)
    bpy.context.collection.objects.link(limb_r)
    limb_r.location = (+0.33, 0.02, 1.44)
    limb_r.parent = mob_body

    leg_rl = bpy.data.objects.new("leg_rl", None)
    bpy.context.collection.objects.link(leg_rl)
    leg_rl.location = (-0.17, 0.0, 0.90)
    leg_rl.parent = mob_body

    leg_rr = bpy.data.objects.new("leg_rr", None)
    bpy.context.collection.objects.link(leg_rr)
    leg_rr.location = (+0.17, 0.0, 0.90)
    leg_rr.parent = mob_body

    # --- Build Meshes ---
    torso_armor_obj, torso_suit_obj = build_torso_and_undersuit()
    helmet_obj = build_helmet()
    backpack_obj = build_backpack()
    shield_obj, strobe_obj = build_shield_and_strobe()
    visor_obj = build_visor_glow(visor_pivot)

    limb_l_arm_obj, limb_l_suit_obj = build_left_arm((-0.33, 0.02, 1.44))
    limb_r_arm_obj, limb_r_suit_obj = build_right_arm_and_ram((+0.33, 0.02, 1.44))
    leg_rl_arm_obj, leg_rl_suit_obj = build_leg_meshes("leg_rl", -1.0, (-0.17, 0.0, 0.90))
    leg_rr_arm_obj, leg_rr_suit_obj = build_leg_meshes("leg_rr", +1.0, (+0.17, 0.0, 0.90))

    # --- Cycles PBR Baking (Compact Maps) ---
    armor_proc = make_armor_metal_shader("ab_armor_proc")
    helmet_proc = make_armor_metal_shader("ab_helmet_proc", copper_accent=0.15)
    shield_proc = make_shield_metal_shader()
    pack_proc = make_backpack_shader()
    suit_proc = make_undersuit_shader()

    bake_clean_maps(shield_obj, shield_proc, "aegis_shield_mat",
                    img_size=512, roughness_val=0.34, metallic_val=0.74, bake_emit=False)
    bake_clean_maps(torso_armor_obj, armor_proc, "aegis_torso_mat",
                    img_size=512, roughness_val=0.34, metallic_val=0.82, bake_emit=False)
    bake_clean_maps(backpack_obj, pack_proc, "aegis_backpack_mat",
                    img_size=256, roughness_val=0.36, metallic_val=0.78,
                    emissive_strength=1.75, bake_emit=True)
    bake_clean_maps(helmet_obj, helmet_proc, "aegis_helmet_mat",
                    img_size=256, roughness_val=0.34, metallic_val=0.82, bake_emit=False)
    bake_clean_maps(torso_suit_obj, suit_proc, "aegis_undersuit_mat",
                    img_size=256, roughness_val=0.84, metallic_val=0.04, bake_emit=False)

    bake_clean_maps(limb_l_arm_obj, armor_proc, "aegis_limb_l_mat",
                    img_size=256, roughness_val=0.34, metallic_val=0.82, bake_emit=False)
    bake_clean_maps(limb_r_arm_obj, armor_proc, "aegis_limb_r_mat",
                    img_size=256, roughness_val=0.34, metallic_val=0.82, bake_emit=False)
    bake_clean_maps(leg_rl_arm_obj, armor_proc, "aegis_leg_rl_mat",
                    img_size=256, roughness_val=0.34, metallic_val=0.82, bake_emit=False)
    bake_clean_maps(leg_rr_arm_obj, armor_proc, "aegis_leg_rr_mat",
                    img_size=256, roughness_val=0.34, metallic_val=0.82, bake_emit=False)

    for obj_ref, mat_name in (
        (limb_l_suit_obj, "aegis_limb_l_suit_mat"),
        (limb_r_suit_obj, "aegis_limb_r_suit_mat"),
        (leg_rl_suit_obj, "aegis_leg_rl_suit_mat"),
        (leg_rr_suit_obj, "aegis_leg_rr_suit_mat"),
    ):
        bake_clean_maps(obj_ref, make_undersuit_shader(), mat_name,
                        img_size=128, roughness_val=0.84, metallic_val=0.04, bake_emit=False)

    # Dedicated emissive materials
    visor_mat = make_simple_mat(
        "aegis_visor_glow_mat",
        base_rgba=(0.06, 0.80, 1.0, 1.0),
        emit_rgb=(0.06, 0.84, 1.0),
        emit_strength=3.20,
        roughness=0.12,
        metallic=0.0,
    )
    visor_obj.data.materials.append(visor_mat)

    strobe_mat = make_simple_mat(
        "aegis_strobe_glow_mat",
        base_rgba=(0.86, 0.97, 1.0, 1.0),
        emit_rgb=(0.82, 0.96, 1.0),
        emit_strength=3.20,
        roughness=0.14,
        metallic=0.0,
    )
    strobe_obj.data.materials.append(strobe_mat)

    # --- Parent Meshes to Exact Rig Hierarchy ---
    torso_armor_obj.parent = mob_body
    torso_suit_obj.parent = mob_body
    helmet_obj.parent = mob_body
    backpack_obj.parent = mob_body
    shield_obj.parent = mob_body
    strobe_obj.parent = mob_body

    visor_obj.parent = weakpoint_glow

    limb_l_arm_obj.parent = limb_l
    limb_l_suit_obj.parent = limb_l
    limb_r_arm_obj.parent = limb_r
    limb_r_suit_obj.parent = limb_r

    leg_rl_arm_obj.parent = leg_rl
    leg_rl_suit_obj.parent = leg_rl
    leg_rr_arm_obj.parent = leg_rr
    leg_rr_suit_obj.parent = leg_rr

    all_meshes = [
        torso_armor_obj, torso_suit_obj, helmet_obj, backpack_obj, shield_obj,
        strobe_obj, visor_obj,
        limb_l_arm_obj, limb_l_suit_obj, limb_r_arm_obj, limb_r_suit_obj,
        leg_rl_arm_obj, leg_rl_suit_obj, leg_rr_arm_obj, leg_rr_suit_obj,
    ]
    total_tris = 0
    for o in all_meshes:
        o.data.validate(verbose=False)
        tris = sum(max(0, len(p.vertices) - 2) for p in o.data.polygons)
        total_tris += tris
        print(f"[build_aegis_breacher_glb] {o.name}: {tris} tris")
    print(f"[build_aegis_breacher_glb] TOTAL TRIS = {total_tris}")

    bpy.ops.object.select_all(action="SELECT")
    bpy.ops.export_scene.gltf(
        filepath=out_path,
        export_format="GLB",
        use_selection=True,
        export_yup=True,
        export_apply=False,
        export_texcoords=True,
        export_normals=True,
        export_materials="EXPORT",
        export_image_format="JPEG",
        export_image_quality=82,
        export_draco_mesh_compression_enable=False,
    )
    sz = os.path.getsize(out_path)
    print(f"[build_aegis_breacher_glb] Exported {out_path} ({sz / 1024.0:.1f} KiB)")


if __name__ == "__main__":
    main()
