# SPDX-License-Identifier: AGPL-3.0-only
"""
Clean-room Blender 5.3 Voxel-Remesh quadruped predator sculptor and Cycles PBR
baker for the Step-16 `VOLT-PACK` chain-electro hound mob
(`assets/models/mobs/volt_pack.glb`).

Pass-2 production sculpt: lean, ferocious, bio-electric cyber-mutated hound
with dark charred-slate scarred hide, subcutaneous lightning veins, industrial
copper-gunmetal capacitor harness, snarling canine skull with recessed slit
eyes and properly seated fangs, cyber-shackle limb cuffs, and 4 independently
articulated digitigrade legs:
  - `mob_body`       : Seamless voxel-remeshed muscular hound torso (deep
                       predatory chest, tucked ribbed waist, powerful haunches,
                       low stalking neck, wedge canine skull with sharp stop,
                       brow ridges, pointed swept ears, snarling open jaws,
                       sinuous whip tail), recessed fangs + claws, glowing cyan
                       slit eyes + electric maw + tail spark, and detailed
                       gunmetal-copper capacitor spine harness + chest strap +
                       spiked discharge collar + ceramic insulator collars
  - `limb_l`         : Front-left shoulder-pivoted canine leg + forearm cuff
  - `limb_r`         : Front-right shoulder-pivoted canine leg + forearm cuff
  - `leg_rl`         : Rear-left hip-pivoted digitigrade leg + hock cuff
  - `leg_rr`         : Rear-right hip-pivoted digitigrade leg + hock cuff
  - `weakpoint_glow` : 4 graduated backward-swept dorsal Tesla fin-spires +
                       resonant plasma rings + jagged high-voltage arc filament

Coordinate convention:
  - Blender Z-up (+Y forward, +Z up, paws planted flat at Z = 0, height ~0.99 m
    to top Tesla spire, nose-to-tail length ~1.72 m) -> glTF Y-up (-Z forward,
    +Y up), matching `Mob3DRenderer` exactly.
"""

import math
import os
import sys
import bmesh
import bpy
from mathutils import Euler, Matrix, Vector, noise


def parse_output_path():
    argv = sys.argv
    if "--" in argv:
        idx = argv.index("--")
        if idx + 1 < len(argv):
            return os.path.abspath(argv[idx + 1])
    return os.path.abspath("assets/models/mobs/volt_pack.glb")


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
# Reusable BMesh sculpting helpers
# ---------------------------------------------------------------------------

def _append_sub(bm, sub):
    bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
    tmp = bpy.data.meshes.new("_tmp_vp")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def add_ellipsoid(bm, center, radii, rot=(0.0, 0.0, 0.0), subdivs=3, taper_y=0.0):
    sub = bmesh.new()
    bmesh.ops.create_icosphere(sub, subdivisions=subdivs, radius=1.0)
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    rx, ry, rz = radii
    for v in sub.verts:
        ty = 1.0 + taper_y * v.co.y
        local = Vector((v.co.x * rx * ty, v.co.y * ry, v.co.z * rz * ty))
        v.co = (rm @ local) + c
    _append_sub(bm, sub)


def add_curved_tube(bm, pts, radii, segs=10, cap_start=True, cap_end=True,
                    ridge_amp=0.0, ridge_freq=3.0, aspect_x=1.0, aspect_y=1.0):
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
            mod = 1.0 + ridge_amp * math.cos(ang * ridge_freq)
            pos = pt + (x_dir * (math.cos(ang) * aspect_x) + y_dir * (math.sin(ang) * aspect_y)) * (r * mod)
            ring.append(sub.verts.new(pos))
        rings.append(ring)

    for i in range(n_pts - 1):
        ra = rings[i]
        rb = rings[i + 1]
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))

    if cap_start:
        v0 = sub.verts.new(vecs[0] - (vecs[1] - vecs[0]).normalized() * (radii[0] * 0.40))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((v0, rings[0][jn], rings[0][j]))
    if cap_end:
        v1 = sub.verts.new(vecs[-1] + (vecs[-1] - vecs[-2]).normalized() * (radii[-1] * 0.65))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((rings[-1][j], rings[-1][jn], v1))
    _append_sub(bm, sub)


def add_bevel_box(bm, center, size, rot=(0.0, 0.0, 0.0), bevel=0.010,
                  taper_top=(1.0, 1.0), taper_bot=(1.0, 1.0)):
    sub = bmesh.new()
    bmesh.ops.create_cube(sub, size=1.0)
    sx, sy, sz = size
    for v in sub.verts:
        tx, ty = taper_top if v.co.z > 0.0 else taper_bot
        v.co = Vector((v.co.x * sx * tx, v.co.y * sy * ty, v.co.z * sz))
    if bevel > 1e-4:
        bmesh.ops.bevel(
            sub,
            geom=list(sub.edges),
            offset=min(bevel, min(sx, sy, sz) * 0.34),
            offset_type="OFFSET",
            segments=2,
            profile=0.55,
            affect="EDGES",
            clamp_overlap=True,
        )
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    for v in sub.verts:
        v.co = (rm @ v.co) + c
    _append_sub(bm, sub)


def add_torus_ring(bm, center, major_r, minor_r, rot=(0.0, 0.0, 0.0),
                   major_segs=20, minor_segs=6, scale_xyz=(1.0, 1.0, 1.0)):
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


def add_cylinder(bm, p0, p1, r0, r1=None, segs=12):
    if r1 is None:
        r1 = r0
    add_curved_tube(bm, [p0, p1], [r0, r1], segs=segs, cap_start=True, cap_end=True)


def voxel_remesh_organic(name, bm, voxel_size=0.013, smooth_iters=3,
                         noise_amp=0.007, decimate_ratio=0.22):
    """Fuses overlapping anatomical volumes cleanly like ZBrush DynaMesh."""
    mesh = bpy.data.meshes.new(name + "_raw")
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.collection.objects.link(obj)

    bpy.ops.object.select_all(action="DESELECT")
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)

    rem = obj.modifiers.new("VoxelRemesh", "REMESH")
    rem.mode = "VOXEL"
    rem.voxel_size = voxel_size
    rem.adaptivity = 0.0
    rem.use_smooth_shade = True
    bpy.ops.object.modifier_apply(modifier="VoxelRemesh")

    sm = obj.modifiers.new("Smooth", "SMOOTH")
    sm.factor = 0.48
    sm.iterations = smooth_iters
    bpy.ops.object.modifier_apply(modifier="Smooth")

    if noise_amp > 0.0:
        for v in obj.data.vertices:
            co = v.co
            n1 = noise.noise(co * 8.5 + Vector((1.2, -2.1, 0.7)))
            n2 = noise.noise(co * 22.0 + Vector((-1.9, 3.4, -1.1)))
            v.co = co + v.normal * (noise_amp * (0.64 * n1 + 0.36 * n2))

    dec = obj.modifiers.new("Decimate", "DECIMATE")
    dec.ratio = decimate_ratio
    bpy.ops.object.modifier_apply(modifier="Decimate")

    for poly in obj.data.polygons:
        poly.use_smooth = True

    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.mesh.quads_convert_to_tris()
    bpy.ops.uv.smart_project(angle_limit=math.radians(66.0), island_margin=0.015)
    bpy.ops.object.mode_set(mode="OBJECT")
    obj.select_set(False)
    return obj


def finalize_mesh_obj(name, bm, smooth=False, uv_island_margin=0.018):
    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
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
# 1. Voxel-Remeshed Muscular Stalker-Hound Body, Angular Wolf Head & Tail
# ---------------------------------------------------------------------------

def build_volt_pack_body():
    bm = bmesh.new()

    # Deep keeled predator chest / ribcage (predatory stalking posture: deep sternum)
    add_ellipsoid(bm, (0.0, 0.21, 0.54), (0.160, 0.245, 0.178), rot=(-0.14, 0.0, 0.0), subdivs=3)
    # Forward sternum keel (prow of chest like a Doberman/wolfhound)
    add_ellipsoid(bm, (0.0, 0.36, 0.49), (0.105, 0.125, 0.125), rot=(0.24, 0.0, 0.0), subdivs=2)
    # Prominent muscular shoulder blades (scapula ridge tapering neatly into spine)
    for s in (-1.0, 1.0):
        add_ellipsoid(bm, (0.118 * s, 0.27, 0.60), (0.088, 0.145, 0.132),
                      rot=(0.18, -0.22 * s, 0.0), subdivs=3)

    # Sharp greyhound-predator tucked waist / abdomen (high flank cut!)
    add_ellipsoid(bm, (0.0, -0.07, 0.585), (0.112, 0.215, 0.102), rot=(0.14, 0.0, 0.0), subdivs=3)
    # Sculpted dorsal spine ridge connecting withers to pelvis
    add_curved_tube(
        bm,
        [(0.0, 0.34, 0.675), (0.0, 0.12, 0.685), (0.0, -0.10, 0.668), (0.0, -0.32, 0.660)],
        [0.062, 0.058, 0.052, 0.060],
        segs=8,
    )
    # Gaunt visible ribcage ridges along the flanks
    for ir in range(5):
        ry = 0.18 - ir * 0.058
        for s in (-1.0, 1.0):
            add_curved_tube(
                bm,
                [(0.055 * s, ry, 0.66), (0.148 * s, ry + 0.015, 0.56), (0.075 * s, ry + 0.04, 0.44 + ir * 0.016)],
                [0.020, 0.018, 0.014],
                segs=7,
            )

    # Powerful muscular haunches / pelvis (slightly higher croup for coiled pounce!)
    add_ellipsoid(bm, (0.0, -0.29, 0.595), (0.142, 0.175, 0.132), rot=(-0.15, 0.0, 0.0), subdivs=3)
    for s in (-1.0, 1.0):
        add_ellipsoid(bm, (0.115 * s, -0.30, 0.565), (0.082, 0.138, 0.125),
                      rot=(-0.18, 0.14 * s, 0.0), subdivs=3)

    # Low, muscular arched predator neck thrust forward in a menacing snarl
    neck_pts = [
        (0.0, 0.29, 0.595),
        (0.0, 0.42, 0.625),
        (0.0, 0.53, 0.635),
    ]
    add_curved_tube(bm, neck_pts, [0.126, 0.108, 0.092], segs=12)
    # Muscular nape crest along top of neck
    add_curved_tube(bm, [(0.0, 0.28, 0.675), (0.0, 0.44, 0.688), (0.0, 0.54, 0.695)],
                    [0.055, 0.050, 0.042], segs=8)

    # ------------------------------------------------------------------
    # Angular Predator Wolf / Doberman Cranium & Snarling Open-Jaw Muzzle
    # ------------------------------------------------------------------
    # Narrow angular cranium (wedge-shaped, tapering forward to brow stop)
    add_bevel_box(bm, (0.0, 0.565, 0.655), (0.162, 0.175, 0.132),
                  rot=(0.12, 0.0, 0.0), bevel=0.036,
                  taper_top=(0.76, 0.86), taper_bot=(0.88, 0.96))
    # Occipital crest at back of skull
    add_ellipsoid(bm, (0.0, 0.505, 0.705), (0.055, 0.075, 0.042), rot=(-0.22, 0.0, 0.0), subdivs=2)

    # Heavy frowning bony brow ridges + sharp zygomatic cheek blades
    for s in (-1.0, 1.0):
        # Frowning brow ridge blending cleanly into skull (predatory wolf, not boxy overhang)
        add_ellipsoid(bm, (0.044 * s, 0.620, 0.702), (0.042, 0.068, 0.028),
                      rot=(0.18, -0.26 * s, -0.22 * s), subdivs=2)
        # Sharp bony cheek ridge framing lower eye socket
        add_bevel_box(bm, (0.076 * s, 0.592, 0.626), (0.040, 0.102, 0.042),
                      rot=(0.06, 0.18 * s, 0.18 * s), bevel=0.012)
        # Solid, unbroken swept-back pointed jackal/Doberman ears (thick enough for VoxelRemesh!)
        ear_pts = [
            (0.068 * s, 0.525, 0.705),
            (0.092 * s, 0.468, 0.768),
            (0.112 * s, 0.405, 0.822),
            (0.122 * s, 0.360, 0.852),
        ]
        add_curved_tube(bm, ear_pts, [0.038, 0.029, 0.020, 0.014], segs=8,
                        aspect_x=0.68, aspect_y=1.22)

    # Chiseled wedge upper muzzle (sharp nose bridge + retracted snarling lip ridge!)
    add_bevel_box(bm, (0.0, 0.705, 0.648), (0.116, 0.195, 0.072),
                  rot=(0.06, 0.0, 0.0), bevel=0.020,
                  taper_top=(0.58, 0.88), taper_bot=(0.82, 0.95))
    # Narrower front nose bridge & pointed canine rhinarium (no sausage-snout!)
    add_bevel_box(bm, (0.0, 0.810, 0.640), (0.078, 0.095, 0.056),
                  rot=(0.12, 0.0, 0.0), bevel=0.016,
                  taper_top=(0.55, 0.76), taper_bot=(0.74, 0.86))
    # Snarling flared upper lip/gum ridge wrapping cleanly around upper fangs
    for s in (-1.0, 1.0):
        add_curved_tube(
            bm,
            [(0.052 * s, 0.635, 0.622), (0.045 * s, 0.725, 0.620), (0.030 * s, 0.815, 0.618)],
            [0.020, 0.017, 0.013],
            segs=7,
        )

    # Lean angular snarling open lower jaw (angled down 28 deg; narrow chin!)
    add_bevel_box(bm, (0.0, 0.680, 0.548), (0.088, 0.185, 0.044),
                  rot=(-0.44, 0.0, 0.0), bevel=0.014,
                  taper_top=(0.76, 0.92), taper_bot=(0.56, 0.82))
    add_bevel_box(bm, (0.0, 0.775, 0.506), (0.062, 0.088, 0.036),
                  rot=(-0.40, 0.0, 0.0), bevel=0.012,
                  taper_top=(0.68, 0.82), taper_bot=(0.48, 0.72))

    # Dynamic S-curved predator whip tail arching high behind the haunches
    tail_pts = [
        (0.0, -0.39, 0.625),
        (0.0, -0.53, 0.615),
        (0.025, -0.68, 0.665),
        (0.045, -0.81, 0.760),
        (0.025, -0.90, 0.845),
    ]
    add_curved_tube(bm, tail_pts, [0.058, 0.040, 0.028, 0.020, 0.011], segs=9)

    return voxel_remesh_organic(
        "volt_pack_body", bm, voxel_size=0.0135, smooth_iters=3, noise_amp=0.0075, decimate_ratio=0.20
    )


# ---------------------------------------------------------------------------
# 2. 4 Articulated Digitigrade Predator Legs + Cyber-Cuffs (`limb_l/r`, `leg_rl/rr`)
# ---------------------------------------------------------------------------

def build_volt_pack_leg(name, side_sign, is_front):
    """Builds a muscular, anatomically bent canine leg around `(0, 0, 0)` pivot down to Z = -pivot_z."""
    bm = bmesh.new()
    s = side_sign

    if is_front:
        # Pivot at (+-0.145, +0.28, 0.54) -> paw planted flat at local Z = -0.54!
        # Real canine foreleg S-curve: shoulder -> tucked-back elbow -> muscular forearm -> bent carpus -> paw
        leg_pts = [
            (0.0, 0.0, 0.01),               # tucked deep into shoulder blade
            (0.018 * s, -0.075, -0.175),    # sharp backward canine elbow (olecranon!)
            (0.024 * s, -0.035, -0.340),    # muscular forearm
            (0.024 * s, -0.005, -0.435),    # distinct wrist / carpus joint!
            (0.024 * s, 0.068, -0.505),     # forward-sloping digitigrade pastern
            (0.024 * s, 0.095, -0.525),     # broad paw pad
        ]
        leg_rads = [0.068, 0.052, 0.042, 0.032, 0.028, 0.034]
        paw_c = Vector((0.024 * s, 0.110, -0.516))
        # Pronounced tricep / deltoid muscle bellies blending smoothly into shoulder
        add_ellipsoid(bm, (0.010 * s, -0.020, -0.065), (0.062, 0.085, 0.105),
                      rot=(0.30, 0.0, 0.0), subdivs=2)
        # Bony olecranon elbow point protruding slightly backward
        add_ellipsoid(bm, (0.018 * s, -0.095, -0.170), (0.032, 0.042, 0.038), subdivs=2)
        # Muscular upper forearm flexor swell
        add_ellipsoid(bm, (0.022 * s, -0.055, -0.255), (0.038, 0.048, 0.072),
                      rot=(-0.18, 0.0, 0.0), subdivs=2)
    else:
        # Pivot at (+-0.145, -0.30, 0.56) -> paw planted flat at local Z = -0.56!
        # Classic coiled digitigrade canine hindleg: powerful thigh -> forward stifle -> sharp hock -> tendon
        leg_pts = [
            (0.0, 0.0, 0.01),               # hip joint tucked into pelvis
            (0.020 * s, 0.078, -0.190),     # forward stifle / knee
            (0.028 * s, -0.095, -0.355),    # sharp backward canine hock!
            (0.028 * s, -0.055, -0.505),    # vertical metatarsal
            (0.028 * s, 0.008, -0.545),     # broad rear paw pad
        ]
        leg_rads = [0.074, 0.056, 0.038, 0.028, 0.034]
        paw_c = Vector((0.028 * s, 0.022, -0.536))
        # Heavy quad/hamstring upper thigh mass
        add_ellipsoid(bm, (0.012 * s, 0.022, -0.085), (0.068, 0.095, 0.115),
                      rot=(-0.28, 0.0, 0.0), subdivs=2)
        # Taut Achilles tendon chord connecting calf to hock point
        add_curved_tube(bm, [(0.024 * s, -0.020, -0.200), (0.028 * s, -0.112, -0.352)],
                        [0.022, 0.015], segs=6)

    add_curved_tube(bm, leg_pts, leg_rads, segs=10)

    # Broad predatory 3-toe paw with aggressive extended claws gripping the floor
    add_ellipsoid(bm, (paw_c.x, paw_c.y, paw_c.z + 0.005), (0.048, 0.052, 0.024), subdivs=2)
    for t in (-1, 0, 1):
        tx = paw_c.x + t * 0.028
        t_pts = [
            (tx, paw_c.y + 0.005, paw_c.z + 0.012),
            (tx + t * 0.008, paw_c.y + 0.056, paw_c.z - 0.002),
            (tx + t * 0.013, paw_c.y + 0.098, paw_c.z - 0.022),
        ]
        add_curved_tube(bm, t_pts, [0.017, 0.012, 0.003], segs=6)

    obj = voxel_remesh_organic(
        name, bm, voxel_size=0.0125, smooth_iters=3, noise_amp=0.004, decimate_ratio=0.24
    )
    floor_z = -0.54 if is_front else -0.56
    for v in obj.data.vertices:
        if v.co.z < floor_z:
            v.co.z = floor_z
    return obj


def build_leg_cyber_cuff(name, side_sign, is_front):
    """Builds weathered gunmetal-copper grounding cuff + discharge spur strapped to each limb."""
    bm = bmesh.new()
    s = side_sign
    if is_front:
        c = (0.024 * s, -0.020, -0.390)
        rot = (-0.25, 0.0, 0.0)
        rad = 0.040
        spur_p0 = (0.024 * s, -0.058, -0.382)
        spur_p1 = (0.032 * s, -0.105, -0.360)
    else:
        c = (0.028 * s, -0.078, -0.420)
        rot = (0.24, 0.0, 0.0)
        rad = 0.036
        spur_p0 = (0.028 * s, -0.112, -0.410)
        spur_p1 = (0.034 * s, -0.155, -0.390)

    add_torus_ring(bm, c, rad, 0.012, rot=rot, major_segs=14, minor_segs=6)
    add_torus_ring(bm, (c[0], c[1], c[2] + 0.030), rad * 1.04, 0.009, rot=rot, major_segs=14, minor_segs=6)
    # Rear metallic spark-arrester spur
    add_curved_tube(bm, [spur_p0, spur_p1], [0.012, 0.003], segs=6)
    return finalize_mesh_obj(name, bm, smooth=False, uv_island_margin=0.025)


# ---------------------------------------------------------------------------
# 3. Detailed Industrial Capacitor Harness, Spiked Collar, Fangs, Eyes & Maw
# ---------------------------------------------------------------------------

def build_harness_eyes_and_fangs():
    bm_harness = bmesh.new()
    bm_fangs = bmesh.new()
    bm_eyes = bmesh.new()

    # 1) Segmented Dorsal Capacitor Spine Chassis + Cooling Fins
    add_bevel_box(bm_harness, (0.0, 0.02, 0.708), (0.148, 0.56, 0.058),
                  rot=(-0.03, 0.0, 0.0), bevel=0.014,
                  taper_top=(0.78, 0.90), taper_bot=(1.10, 1.0))
    # Armoured dorsal side plates wrapping cleanly down over shoulders & spine
    for s in (-1.0, 1.0):
        add_bevel_box(bm_harness, (0.095 * s, 0.06, 0.678), (0.034, 0.44, 0.068),
                      rot=(-0.04, 0.45 * s, 0.0), bevel=0.008)
        # Shoulder-guard harness buckle plates bridging into chest strap
        add_bevel_box(bm_harness, (0.145 * s, 0.25, 0.615), (0.030, 0.115, 0.095),
                      rot=(0.15, 0.32 * s, -0.12 * s), bevel=0.008)

    # 2) Heavy Chest Breastplate Strap + Belly Cinches (anchors saddle realistically!)
    for s in (-1.0, 1.0):
        strap_pts = [
            (0.08 * s, 0.28, 0.69),
            (0.155 * s, 0.31, 0.58),
            (0.125 * s, 0.37, 0.46),
            (0.0, 0.40, 0.415),
        ]
        add_curved_tube(bm_harness, strap_pts, [0.018, 0.017, 0.017, 0.020], segs=7)
        # Mid-ribcage cinch strap wrapping down under the barrel chest
        cinch_pts = [
            (0.09 * s, 0.04, 0.69),
            (0.165 * s, 0.05, 0.57),
            (0.120 * s, 0.06, 0.46),
            (0.0, 0.06, 0.435),
        ]
        add_curved_tube(bm_harness, cinch_pts, [0.014, 0.014, 0.013, 0.015], segs=6)
    # Front sternum shock-plate medallion
    add_bevel_box(bm_harness, (0.0, 0.415, 0.435), (0.095, 0.036, 0.085),
                  rot=(0.38, 0.0, 0.0), bevel=0.009)

    # 3) Heavy Spiked High-Voltage Discharge Collar + Skull Conduit Cables!
    add_torus_ring(bm_harness, (0.0, 0.405, 0.618), 0.126, 0.026,
                   rot=(math.pi * 0.5 - 0.22, 0.0, 0.0), major_segs=18, minor_segs=7,
                   scale_xyz=(0.94, 1.08, 1.0))
    # 5 industrial copper-steel discharge studs around collar
    for ang_deg in (-110, -55, 0, 55, 110):
        a = math.radians(ang_deg)
        sx = math.sin(a) * 0.128
        sz = 0.625 + math.cos(a) * 0.125
        add_curved_tube(
            bm_harness,
            [(sx * 0.96, 0.41, sz), (sx * 1.24, 0.425, sz + math.cos(a) * 0.036)],
            [0.016, 0.005],
            segs=6,
        )

    # 4) 4 Multi-Tiered Ceramic-Metal Tesla Insulator Sockets along Spine
    for sy, sr in ((0.22, 0.056), (0.06, 0.050), (-0.10, 0.044), (-0.25, 0.038)):
        add_torus_ring(bm_harness, (0.0, sy, 0.735), sr, 0.016,
                       rot=(-0.18, 0.0, 0.0), major_segs=14, minor_segs=6)
        add_torus_ring(bm_harness, (0.0, sy - 0.008, 0.762), sr * 0.78, 0.012,
                       rot=(-0.18, 0.0, 0.0), major_segs=14, minor_segs=6)

    # 5) Twin Flanked Cylindrical Capacitor Cells + End-Cap Rings + Braided Power Hoses
    for s in (-1.0, 1.0):
        add_cylinder(bm_harness, (0.155 * s, 0.20, 0.605), (0.140 * s, -0.09, 0.620), 0.036, 0.032, segs=12)
        for cy in (0.19, 0.05, -0.08):
            add_torus_ring(bm_harness, (0.148 * s, cy, 0.612), 0.040, 0.008,
                           rot=(math.pi * 0.5, 0.0, 0.0), major_segs=12, minor_segs=5)
        # Power conduit hose looping from rear of capacitor into dorsal spine block
        hose_pts = [
            (0.140 * s, -0.09, 0.620),
            (0.148 * s, -0.19, 0.640),
            (0.095 * s, -0.24, 0.695),
            (0.045 * s, -0.22, 0.720),
        ]
        add_curved_tube(bm_harness, hose_pts, [0.012, 0.011, 0.011, 0.010], segs=7)

    # 6) Tail Crimp Rings + Forked Metallic Conductor Prongs at Whip-Tail Tip!
    for tp, tr in (((0.015, -0.60, 0.635), 0.034), ((0.038, -0.76, 0.725), 0.025)):
        add_torus_ring(bm_harness, tp, tr, 0.007, rot=(math.pi * 0.5 - 0.55, 0.0, 0.0),
                       major_segs=12, minor_segs=5)
    for s in (-1.0, 1.0):
        add_curved_tube(
            bm_harness,
            [(0.025, -0.89, 0.840), (0.025 + 0.042 * s, -0.96, 0.885)],
            [0.013, 0.003],
            segs=6,
        )

    # ------------------------------------------------------------------
    # Properly Seated Canine Fangs (Strictly INSIDE the Jaw Arch!)
    # ------------------------------------------------------------------
    for s in (-1.0, 1.0):
        # Upper long curved sabre canine (rooted inside upper jaw at x=+-0.028, y=0.805)
        add_curved_tube(
            bm_fangs,
            [(0.028 * s, 0.805, 0.625), (0.029 * s, 0.810, 0.598), (0.026 * s, 0.802, 0.576)],
            [0.0095, 0.0065, 0.0018],
            segs=6,
        )
        # Upper premolars (seated inside cheek line x=+-0.034..0.039)
        for fx, fy, fz, fl in ((0.033, 0.762, 0.626, 0.024),
                               (0.038, 0.722, 0.628, 0.022),
                               (0.041, 0.684, 0.630, 0.019)):
            add_curved_tube(
                bm_fangs,
                [(fx * s, fy, fz), (fx * s, fy - 0.002, fz - fl)],
                [0.0075, 0.0018],
                segs=5,
            )
        # Upper incisors between canines
        add_curved_tube(
            bm_fangs,
            [(0.010 * s, 0.822, 0.620), (0.010 * s, 0.824, 0.602)],
            [0.0055, 0.0018],
            segs=5,
        )

        # Lower curved canine pointing UP (rooted deep inside narrow lower jaw arch)
        add_curved_tube(
            bm_fangs,
            [(0.018 * s, 0.778, 0.508), (0.019 * s, 0.783, 0.534), (0.017 * s, 0.777, 0.554)],
            [0.0075, 0.0052, 0.0018],
            segs=6,
        )
        # Lower premolars (seated cleanly along inner jaw crest)
        for fx, fy, fz, fl in ((0.022, 0.740, 0.524, 0.020),
                               (0.026, 0.702, 0.540, 0.018)):
            add_curved_tube(
                bm_fangs,
                [(fx * s, fy, fz), (fx * s, fy - 0.002, fz + fl)],
                [0.0062, 0.0016],
                segs=5,
            )

    # ------------------------------------------------------------------
    # Narrow Predatory Glowing Cyan Slit Eyes + Deep Throat Glow + Capacitor LEDs
    # ------------------------------------------------------------------
    for s in (-1.0, 1.0):
        # Sharp, angry slanted predator eye wedges recessed cleanly under brow ridges
        add_bevel_box(bm_eyes, (0.054 * s, 0.638, 0.676), (0.016, 0.044, 0.013),
                      rot=(0.24, -0.30 * s, -0.42 * s), bevel=0.004)
        # Small glowing cyan charge strip along each flank capacitor cell!
        add_bevel_box(bm_eyes, (0.175 * s, 0.06, 0.614), (0.008, 0.14, 0.010),
                      rot=(-0.05, 0.0, 0.0), bevel=0.002)
    # Recessed bio-electric throat glow deep inside the open maw (not protruding!)
    add_ellipsoid(bm_eyes, (0.0, 0.625, 0.592), (0.022, 0.036, 0.014), rot=(-0.22, 0.0, 0.0), subdivs=2)
    # Tail-tip high-voltage spark orb suspended between conductor prongs
    add_ellipsoid(bm_eyes, (0.025, -0.945, 0.875), (0.022, 0.022, 0.022), subdivs=2)

    obj_harness = finalize_mesh_obj("volt_pack_harness", bm_harness, smooth=False, uv_island_margin=0.02)
    obj_fangs = finalize_mesh_obj("volt_pack_fangs", bm_fangs, smooth=True, uv_island_margin=0.02)
    obj_eyes = finalize_mesh_obj("volt_pack_eyes_maw", bm_eyes, smooth=False, uv_island_margin=0.02)
    return obj_harness, obj_fangs, obj_eyes


# ---------------------------------------------------------------------------
# 4. 4 Graduated Swept-Back Dorsal Tesla Fin-Spires & Jagged Arc (`weakpoint_glow`)
# ---------------------------------------------------------------------------

def build_tesla_dorsal_spires(pivot):
    bm = bmesh.new()
    px, py, pz = pivot

    # 4 predatory razor-finned Tesla pylons sweeping cleanly backward from sockets
    spire_specs = [
        (0.22, 0.28, 0.036),   # tallest front shoulder Tesla pylon (Z ~ 1.01 m)
        (0.06, 0.23, 0.031),
        (-0.10, 0.185, 0.026),
        (-0.25, 0.14, 0.022),
    ]
    tip_pts = []
    for idx, (sy, h, r0) in enumerate(spire_specs):
        p0 = (0.0 - px, sy - py, 0.74 - pz)
        p1 = (0.0 - px, sy - 0.042 - py, 0.74 + h * 0.56 - pz)
        p2 = (0.0 - px, sy - 0.095 - py, 0.74 + h - pz)
        # Flattened blade-like fin spire (narrower in X, sharper ridge fore-aft!)
        add_curved_tube(bm, [p0, p1, p2], [r0, r0 * 0.50, 0.004], segs=6,
                        ridge_amp=0.28, ridge_freq=2.0, aspect_x=0.72, aspect_y=1.18)
        # Twin sleek floating plasma resonator rings encircling each pylon
        add_torus_ring(bm, (0.0 - px, sy - 0.024 - py, 0.74 + h * 0.34 - pz),
                       r0 * 1.38, 0.0055, rot=(-0.30, 0.0, 0.0), major_segs=16, minor_segs=5)
        add_torus_ring(bm, (0.0 - px, sy - 0.056 - py, 0.74 + h * 0.66 - pz),
                       r0 * 1.04, 0.0045, rot=(-0.30, 0.0, 0.0), major_segs=16, minor_segs=5)
        tip_pts.append(Vector(p1).lerp(Vector(p2), 0.62))

    # Crisp thin multi-kink lightning arc dancing across all 4 dorsal spires!
    arc_pts = []
    for i in range(len(tip_pts) - 1):
        a = tip_pts[i]
        b = tip_pts[i + 1]
        sgn = 1.0 if i % 2 == 0 else -1.0
        q1 = a.lerp(b, 0.33) + Vector((0.022 * sgn, 0.0, 0.018))
        q2 = a.lerp(b, 0.67) + Vector((-0.018 * sgn, 0.0, 0.008))
        arc_pts.extend([a, q1, q2])
    arc_pts.append(tip_pts[-1])
    add_curved_tube(bm, arc_pts, [0.0052] * len(arc_pts), segs=5)

    return finalize_mesh_obj("volt_pack_tesla_spires", bm, smooth=False, uv_island_margin=0.02)


# ---------------------------------------------------------------------------
# Procedural Cycles PBR Shaders (Deep Charred-Storm Hide + Saturated Cyan!)
# ---------------------------------------------------------------------------

def make_electro_hide_shader():
    """Deep charred-slate scarred predator hide with crisp electric-blue subcutaneous veins."""
    mat = bpy.data.materials.new("volt_hide_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    # Macro mottled charred-storm skin + fine leathery grain
    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 6.5
    n_macro.inputs["Detail"].default_value = 9.0
    n_macro.inputs["Roughness"].default_value = 0.72
    nt.links.new(tc.outputs["Object"], n_macro.inputs["Vector"])

    n_fine = nt.nodes.new("ShaderNodeTexNoise")
    n_fine.inputs["Scale"].default_value = 28.0
    n_fine.inputs["Detail"].default_value = 6.0
    n_fine.inputs["Roughness"].default_value = 0.65
    nt.links.new(tc.outputs["Object"], n_fine.inputs["Vector"])

    mix_n = nt.nodes.new("ShaderNodeMix")
    mix_n.data_type = "FLOAT"
    mix_n.inputs["Factor"].default_value = 0.32
    nt.links.new(n_macro.outputs["Fac"], mix_n.inputs["A"])
    nt.links.new(n_fine.outputs["Fac"], mix_n.inputs["B"])

    # Deep dark predator charcoal-navy hide (high contrast against glowing cyan veins!)
    hide = nt.nodes.new("ShaderNodeValToRGB")
    hide.color_ramp.elements[0].position = 0.24
    hide.color_ramp.elements[0].color = (0.007, 0.010, 0.018, 1.0)    # scorched black-navy recess
    e1 = hide.color_ramp.elements.new(0.56)
    e1.color = (0.022, 0.032, 0.048, 1.0)                             # storm-charcoal hide
    hide.color_ramp.elements[1].position = 0.86
    hide.color_ramp.elements[1].color = (0.056, 0.072, 0.098, 1.0)    # scarred lean muscle highlight
    nt.links.new(mix_n.outputs["Result"], hide.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.16

    mul_ao = nt.nodes.new("ShaderNodeMix")
    mul_ao.data_type = "RGBA"
    mul_ao.blend_type = "MULTIPLY"
    mul_ao.inputs["Factor"].default_value = 0.88
    nt.links.new(hide.outputs["Color"], mul_ao.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul_ao.inputs["B"])

    # Domain-warped electric-sapphire subcutaneous lightning veins!
    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 7.5
    warp.inputs["Detail"].default_value = 6.0
    nt.links.new(tc.outputs["Object"], warp.inputs["Vector"])

    w_sc = nt.nodes.new("ShaderNodeVectorMath")
    w_sc.operation = "SCALE"
    w_sc.inputs["Scale"].default_value = 0.20
    nt.links.new(warp.outputs["Color"], w_sc.inputs[0])

    w_ad = nt.nodes.new("ShaderNodeVectorMath")
    w_ad.operation = "ADD"
    nt.links.new(tc.outputs["Object"], w_ad.inputs[0])
    nt.links.new(w_sc.outputs["Vector"], w_ad.inputs[1])

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 10.5
    nt.links.new(w_ad.outputs["Vector"], vor.inputs["Vector"])

    vein = nt.nodes.new("ShaderNodeValToRGB")
    vein.color_ramp.elements[0].position = 0.0
    vein.color_ramp.elements[0].color = (0.04, 0.62, 1.0, 1.0)        # rich saturated electric cyan
    vein.color_ramp.elements[1].position = 0.022
    vein.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], vein.inputs["Fac"])

    vmask = nt.nodes.new("ShaderNodeValToRGB")
    vmask.color_ramp.elements[0].position = 0.46
    vmask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    vmask.color_ramp.elements[1].position = 0.72
    vmask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(n_macro.outputs["Fac"], vmask.inputs["Fac"])

    vein_m = nt.nodes.new("ShaderNodeMix")
    vein_m.data_type = "RGBA"
    vein_m.blend_type = "MULTIPLY"
    vein_m.inputs["Factor"].default_value = 1.0
    nt.links.new(vein.outputs["Color"], vein_m.inputs["A"])
    nt.links.new(vmask.outputs["Color"], vein_m.inputs["B"])

    add_v = nt.nodes.new("ShaderNodeMix")
    add_v.data_type = "RGBA"
    add_v.blend_type = "ADD"
    add_v.inputs["Factor"].default_value = 0.55
    nt.links.new(mul_ao.outputs["Result"], add_v.inputs["A"])
    nt.links.new(vein_m.outputs["Result"], add_v.inputs["B"])

    nt.links.new(add_v.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(vein_m.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.10
    bsdf.inputs["Roughness"].default_value = 0.72
    bsdf.inputs["Metallic"].default_value = 0.02
    return mat


def make_tesla_plasma_shader():
    """Saturated high-voltage electric-blue/cyan Tesla spire shader (rich color, no white blowout)."""
    mat = bpy.data.materials.new("volt_tesla_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 14.0
    nt.links.new(tc.outputs["Object"], vor.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.04
    ramp.color_ramp.elements[0].color = (0.01, 0.14, 0.42, 1.0)       # deep cobalt plasma crevice
    e1 = ramp.color_ramp.elements.new(0.28)
    e1.color = (0.02, 0.50, 0.96, 1.0)                                # vivid electric azure
    ramp.color_ramp.elements[1].position = 0.76
    ramp.color_ramp.elements[1].color = (0.34, 0.88, 1.0, 1.0)        # bright electric cyan core
    nt.links.new(vor.outputs["Distance"], ramp.inputs["Fac"])

    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Base Color"])
    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.55
    bsdf.inputs["Roughness"].default_value = 0.16
    bsdf.inputs["Metallic"].default_value = 0.10
    return mat


def make_harness_metal_shader():
    """Dark weathered gunmetal steel + oxidized copper industrial capacitor hardware."""
    mat = bpy.data.materials.new("volt_harness_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    n = nt.nodes.new("ShaderNodeTexNoise")
    n.inputs["Scale"].default_value = 15.0
    n.inputs["Detail"].default_value = 7.0
    nt.links.new(tc.outputs["Object"], n.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.25
    ramp.color_ramp.elements[0].color = (0.032, 0.038, 0.048, 1.0)    # dark oiled gunmetal
    e1 = ramp.color_ramp.elements.new(0.60)
    e1.color = (0.14, 0.10, 0.08, 1.0)                                # heat-blued steel/bronze
    ramp.color_ramp.elements[1].position = 0.84
    ramp.color_ramp.elements[1].color = (0.38, 0.20, 0.09, 1.0)       # brushed copper coil accents
    nt.links.new(n.outputs["Fac"], ramp.inputs["Fac"])

    edge = nt.nodes.new("ShaderNodeValToRGB")
    edge.color_ramp.elements[0].position = 0.515
    edge.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    edge.color_ramp.elements[1].position = 0.585
    edge.color_ramp.elements[1].color = (0.34, 0.42, 0.48, 1.0)
    nt.links.new(geom.outputs["Pointiness"], edge.inputs["Fac"])

    add_e = nt.nodes.new("ShaderNodeMix")
    add_e.data_type = "RGBA"
    add_e.blend_type = "ADD"
    add_e.inputs["Factor"].default_value = 0.48
    nt.links.new(ramp.outputs["Color"], add_e.inputs["A"])
    nt.links.new(edge.outputs["Color"], add_e.inputs["B"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.14

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.82
    nt.links.new(add_e.outputs["Result"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    nt.links.new(mul.outputs["Result"], bsdf.inputs["Base Color"])
    bsdf.inputs["Roughness"].default_value = 0.36
    bsdf.inputs["Metallic"].default_value = 0.78
    return mat


def bake_clean_maps(obj, proc_mat, final_mat_name, img_size=512,
                    roughness_val=0.72, metallic_val=0.02, emissive_strength=1.0,
                    bake_emit=True):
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


def make_simple_mat(name, base_rgba, emit_rgb=None, emit_strength=0.0, roughness=0.40, metallic=0.10):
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

    # Articulated glTF hierarchy with 4 independent quadruped leg pivots
    mob_body = bpy.data.objects.new("mob_body", None)
    bpy.context.collection.objects.link(mob_body)
    mob_body.location = (0.0, 0.0, 0.0)

    limb_l = bpy.data.objects.new("limb_l", None)       # front-left shoulder
    bpy.context.collection.objects.link(limb_l)
    limb_l.location = (-0.145, 0.28, 0.54)
    limb_l.parent = mob_body

    limb_r = bpy.data.objects.new("limb_r", None)       # front-right shoulder
    bpy.context.collection.objects.link(limb_r)
    limb_r.location = (0.145, 0.28, 0.54)
    limb_r.parent = mob_body

    leg_rl = bpy.data.objects.new("leg_rl", None)       # rear-left hip
    bpy.context.collection.objects.link(leg_rl)
    leg_rl.location = (-0.145, -0.30, 0.56)
    leg_rl.parent = mob_body

    leg_rr = bpy.data.objects.new("leg_rr", None)       # rear-right hip
    bpy.context.collection.objects.link(leg_rr)
    leg_rr.location = (0.145, -0.30, 0.56)
    leg_rr.parent = mob_body

    spire_pivot = (0.0, 0.02, 0.74)
    weakpoint_glow = bpy.data.objects.new("weakpoint_glow", None)
    bpy.context.collection.objects.link(weakpoint_glow)
    weakpoint_glow.location = spire_pivot
    weakpoint_glow.parent = mob_body

    # Sculpt meshes
    body_obj = build_volt_pack_body()
    leg_fl_obj = build_volt_pack_leg("volt_pack_leg_fl", -1.0, True)
    leg_fr_obj = build_volt_pack_leg("volt_pack_leg_fr", +1.0, True)
    leg_rl_obj = build_volt_pack_leg("volt_pack_leg_rl", -1.0, False)
    leg_rr_obj = build_volt_pack_leg("volt_pack_leg_rr", +1.0, False)

    cuff_fl_obj = build_leg_cyber_cuff("volt_pack_cuff_fl", -1.0, True)
    cuff_fr_obj = build_leg_cyber_cuff("volt_pack_cuff_fr", +1.0, True)
    cuff_rl_obj = build_leg_cyber_cuff("volt_pack_cuff_rl", -1.0, False)
    cuff_rr_obj = build_leg_cyber_cuff("volt_pack_cuff_rr", +1.0, False)

    harness_obj, fangs_obj, eyes_obj = build_harness_eyes_and_fangs()
    spires_obj = build_tesla_dorsal_spires(spire_pivot)

    # Bake Cycles textures (compact maps, self-only AO, deep dark matte hide!)
    hide_proc = make_electro_hide_shader()
    bake_clean_maps(body_obj, hide_proc, "volt_pack_body_mat",
                    img_size=512, roughness_val=0.72, metallic_val=0.02, emissive_strength=1.10, bake_emit=True)
    bake_clean_maps(leg_fl_obj, hide_proc, "volt_pack_leg_fl_mat",
                    img_size=128, roughness_val=0.72, metallic_val=0.02, emissive_strength=0.90, bake_emit=True)
    bake_clean_maps(leg_fr_obj, hide_proc, "volt_pack_leg_fr_mat",
                    img_size=128, roughness_val=0.72, metallic_val=0.02, emissive_strength=0.90, bake_emit=True)
    bake_clean_maps(leg_rl_obj, hide_proc, "volt_pack_leg_rl_mat",
                    img_size=128, roughness_val=0.72, metallic_val=0.02, emissive_strength=0.90, bake_emit=True)
    bake_clean_maps(leg_rr_obj, hide_proc, "volt_pack_leg_rr_mat",
                    img_size=128, roughness_val=0.72, metallic_val=0.02, emissive_strength=0.90, bake_emit=True)
    bake_clean_maps(harness_obj, make_harness_metal_shader(), "volt_pack_harness_mat",
                    img_size=256, roughness_val=0.36, metallic_val=0.78, emissive_strength=0.0, bake_emit=False)
    bake_clean_maps(spires_obj, make_tesla_plasma_shader(), "volt_pack_tesla_mat",
                    img_size=256, roughness_val=0.16, metallic_val=0.10, emissive_strength=1.55, bake_emit=True)

    cuff_mat = make_simple_mat("volt_pack_cuff_mat", (0.14, 0.11, 0.09, 1.0), roughness=0.34, metallic=0.82)
    for cuff in (cuff_fl_obj, cuff_fr_obj, cuff_rl_obj, cuff_rr_obj):
        cuff.data.materials.append(cuff_mat)

    fangs_obj.data.materials.append(
        make_simple_mat("volt_pack_fangs_mat", (0.76, 0.72, 0.60, 1.0), roughness=0.32, metallic=0.05))
    eyes_obj.data.materials.append(
        make_simple_mat("volt_pack_eyes_mat", (0.08, 0.72, 1.0, 1.0),
                        emit_rgb=(0.06, 0.70, 1.0), emit_strength=1.85, roughness=0.12, metallic=0.0))

    # Parent meshes to their articulated pivots
    body_obj.parent = mob_body
    harness_obj.parent = mob_body
    fangs_obj.parent = mob_body
    eyes_obj.parent = mob_body

    leg_fl_obj.parent = limb_l
    cuff_fl_obj.parent = limb_l
    leg_fr_obj.parent = limb_r
    cuff_fr_obj.parent = limb_r
    leg_rl_obj.parent = leg_rl
    cuff_rl_obj.parent = leg_rl
    leg_rr_obj.parent = leg_rr
    cuff_rr_obj.parent = leg_rr
    spires_obj.parent = weakpoint_glow

    all_objs = [
        body_obj, leg_fl_obj, leg_fr_obj, leg_rl_obj, leg_rr_obj,
        cuff_fl_obj, cuff_fr_obj, cuff_rl_obj, cuff_rr_obj,
        harness_obj, fangs_obj, eyes_obj, spires_obj,
    ]
    total_tris = 0
    for o in all_objs:
        o.data.validate(verbose=False)
        tris = sum(max(0, len(p.vertices) - 2) for p in o.data.polygons)
        total_tris += tris
        print(f"[build_volt_pack_glb] {o.name}: {tris} tris")
    print(f"[build_volt_pack_glb] TOTAL TRIS = {total_tris}")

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
    print(f"[build_volt_pack_glb] Exported {out_path} ({sz / 1024.0:.1f} KiB)")


if __name__ == "__main__":
    main()
