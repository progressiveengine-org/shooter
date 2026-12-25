# SPDX-License-Identifier: AGPL-3.0-only
"""
Clean-room Blender 5.3 ZBrush-style Voxel-Remesh sculptor and Cycles PBR baker
for the Step-16 `ACID-HUSK` volatile spore-carrier mob (`assets/models/mobs/acid_husk.glb`).

Sculpts seamless organic anatomy via overlapping anatomical volumes fused with
Blender Voxel Remesh (`voxel_size=0.018`), multi-octave anatomical displacement,
domain-warped organic vascular veins, and real Cycles Ambient Occlusion shading.

Articulated glTF 2.0 node hierarchy for `Mob3DRenderer`:
  - `mob_body`       : Hunched bloated torso, ribcage, spine ridge, thick legs,
                       crooked neck, scarred brow/jaw skull, recessed eyes, teeth,
                       and draped torn hazmat waist harness
  - `limb_l`         : Left shoulder-pivoted sinewy arm + elongated hooked claws
  - `limb_r`         : Right shoulder-pivoted swollen asymmetric acid-club arm
  - `weakpoint_glow` : Clustered teardrop dorsal/shoulder/chest bioluminescent
                       spore sacs with domain-warped dark organic veins

Coordinate convention:
  - Blender Z-up (+Y forward, +Z up, feet at Z = 0, height ~1.86 m) ->
    glTF Y-up (-Z forward, +Y up), matching `Mob3DRenderer` exactly.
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
    return os.path.abspath("assets/models/mobs/acid_husk.glb")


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


def add_ellipsoid(bm, center, radii, rot=(0.0, 0.0, 0.0), subdivs=3, taper_z=0.0):
    """Appends a deformed smooth ellipsoid directly into `bm`."""
    sub = bmesh.new()
    bmesh.ops.create_icosphere(sub, subdivisions=subdivs, radius=1.0)
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    rx, ry, rz = radii
    for v in sub.verts:
        tz = 1.0 + taper_z * v.co.z
        local = Vector((v.co.x * rx * tz, v.co.y * ry * tz, v.co.z * rz))
        v.co = (rm @ local) + c
    tmp = bpy.data.meshes.new("_tmp_ellip")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def add_tapered_limb_seg(bm, p0, p1, r0, r1, segs=12, rings=6, bulge=0.0):
    """Appends a smooth organic muscular tube between `p0` and `p1` with rounded caps."""
    a = Vector(p0)
    b = Vector(p1)
    axis = b - a
    length = axis.length
    if length < 1e-5:
        return
    z_dir = axis.normalized()
    ref = Vector((1.0, 0.0, 0.0)) if abs(z_dir.x) < 0.85 else Vector((0.0, 1.0, 0.0))
    x_dir = ref.cross(z_dir).normalized()
    y_dir = z_dir.cross(x_dir).normalized()

    sub = bmesh.new()
    ring_verts = []
    # Bottom cap pole
    v_bot = sub.verts.new(a - z_dir * (r0 * 0.65))
    for i in range(rings + 1):
        t = i / rings
        # Smooth organic muscle swell in the middle
        rad = r0 * (1.0 - t) + r1 * t + bulge * math.sin(math.pi * t)
        center = a.lerp(b, t)
        ring = []
        for j in range(segs):
            ang = (2.0 * math.pi * j) / segs
            pos = center + (x_dir * math.cos(ang) + y_dir * math.sin(ang)) * rad
            ring.append(sub.verts.new(pos))
        ring_verts.append(ring)
    v_top = sub.verts.new(b + z_dir * (r1 * 0.65))

    # Bottom cap
    for j in range(segs):
        sub.faces.new((v_bot, ring_verts[0][(j + 1) % segs], ring_verts[0][j]))
    # Sides
    for i in range(rings):
        r_a = ring_verts[i]
        r_b = ring_verts[i + 1]
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((r_a[j], r_a[jn], r_b[jn], r_b[j]))
    # Top cap
    for j in range(segs):
        sub.faces.new((ring_verts[-1][j], ring_verts[-1][(j + 1) % segs], v_top))

    bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
    tmp = bpy.data.meshes.new("_tmp_seg")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def finalize_sculpt_mesh(name, bm, voxel_size=0.018, smooth_iters=4, decimate_ratio=0.22,
                         disp_amp=0.012, disp_freq=6.0, ridge_amp=0.008,
                         clamp_ground=False, seed=(0.0, 0.0, 0.0), sac_mode=False):
    """Fuses overlapping bmesh volumes via Voxel Remesh, sculpts detail, decimates & UVs."""
    mesh = bpy.data.meshes.new(name + "_data")
    bm.normal_update()
    bm.to_mesh(mesh)
    bm.free()

    obj = bpy.data.objects.new(name, mesh)
    bpy.context.collection.objects.link(obj)
    bpy.ops.object.select_all(action="DESELECT")
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)

    if voxel_size > 0.0:
        rem = obj.modifiers.new("VoxelRemesh", "REMESH")
        rem.mode = "VOXEL"
        rem.voxel_size = voxel_size
        rem.use_smooth_shade = True
        bpy.ops.object.modifier_apply(modifier=rem.name)

    if smooth_iters > 0:
        sm = obj.modifiers.new("Smooth", "SMOOTH")
        sm.factor = 0.55
        sm.iterations = smooth_iters
        bpy.ops.object.modifier_apply(modifier=sm.name)

    # Organic surface displacement at high voxel resolution BEFORE decimation!
    sbm = bmesh.new()
    sbm.from_mesh(obj.data)
    sbm.normal_update()
    off = Vector(seed)
    for v in sbm.verts:
        p = v.co + off
        n = v.normal
        if sac_mode:
            warp = Vector((noise.noise(p * 3.5), noise.noise(p * 3.5 + Vector((4.1, 1.3, 2.7))),
                           noise.noise(p * 3.5 + Vector((-2.4, 6.1, 0.9))))) * 0.14
            broad = noise.noise((p + warp) * 4.2)
            vein = (1.0 - abs(noise.noise((p + warp) * 11.0))) ** 4
            v.co += n * (broad * disp_amp + vein * ridge_amp)
        else:
            ground_fade = min(1.0, max(0.0, (v.co.z - 0.02) / 0.12)) if clamp_ground else 1.0
            broad = noise.noise(p * disp_freq)
            fine = noise.noise(p * (disp_freq * 2.5) + Vector((5.1, -3.7, 2.2)))
            sinew = (1.0 - abs(noise.noise(p * (disp_freq * 1.4) + Vector((-1.9, 4.3, 1.1))))) ** 3
            v.co += n * (broad * disp_amp + fine * (disp_amp * 0.42) + sinew * ridge_amp) * ground_fade

    if clamp_ground:
        min_z = min(v.co.z for v in sbm.verts)
        for v in sbm.verts:
            v.co.z -= min_z
            if v.co.z < 0.015:
                v.co.z *= 0.25

    sbm.normal_update()
    sbm.to_mesh(obj.data)
    sbm.free()

    if decimate_ratio < 0.99:
        dec = obj.modifiers.new("Decimate", "DECIMATE")
        dec.ratio = decimate_ratio
        dec.use_collapse_triangulate = True
        bpy.ops.object.modifier_apply(modifier=dec.name)

    obj.data.validate(verbose=False)
    for poly in obj.data.polygons:
        poly.use_smooth = True

    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.smart_project(angle_limit=math.radians(66.0), island_margin=0.018)
    bpy.ops.object.mode_set(mode="OBJECT")
    obj.select_set(False)
    return obj


def build_acid_husk_body():
    """Sculpts a hunched, bloated, muscular-necrotic mutant torso, legs, spine, and skull."""
    bm = bmesh.new()

    # --- 1) Thick asymmetric mutant legs & planted clawed feet ---
    # Left leg (slightly forward)
    add_tapered_limb_seg(bm, (-0.23, 0.04, 0.07), (-0.25, 0.00, 0.42), 0.105, 0.115, bulge=0.025)
    add_tapered_limb_seg(bm, (-0.25, 0.00, 0.42), (-0.23, 0.04, 0.79), 0.125, 0.165, bulge=0.032)
    add_ellipsoid(bm, (-0.23, 0.11, 0.055), (0.125, 0.19, 0.062))
    # Left foot toes
    for tx in (-0.07, 0.0, 0.07):
        add_tapered_limb_seg(bm, (-0.23 + tx, 0.21, 0.05), (-0.23 + tx * 1.2, 0.32, 0.025), 0.036, 0.015)

    # Right leg (planted slightly back & heavier)
    add_tapered_limb_seg(bm, (0.25, -0.05, 0.07), (0.26, -0.08, 0.43), 0.11, 0.12, bulge=0.028)
    add_tapered_limb_seg(bm, (0.26, -0.08, 0.43), (0.24, -0.01, 0.80), 0.13, 0.175, bulge=0.034)
    add_ellipsoid(bm, (0.25, 0.02, 0.055), (0.135, 0.19, 0.062))
    for tx in (-0.07, 0.0, 0.07):
        add_tapered_limb_seg(bm, (0.25 + tx, 0.12, 0.05), (0.25 + tx * 1.2, 0.23, 0.025), 0.038, 0.015)

    # --- 2) Pelvis, bloated distended acid gut, hunched broad ribcage & trapezius hump ---
    add_ellipsoid(bm, (0.0, 0.00, 0.78), (0.31, 0.25, 0.20))                # pelvis
    add_ellipsoid(bm, (0.02, 0.13, 0.99), (0.32, 0.30, 0.26), taper_z=-0.12)  # bloated distended belly
    add_ellipsoid(bm, (0.00, 0.06, 1.26), (0.41, 0.32, 0.30), taper_z=0.10)   # wide barrel ribcage
    add_ellipsoid(bm, (-0.01, -0.14, 1.43), (0.37, 0.30, 0.27))               # hunched dorsal hump
    add_ellipsoid(bm, (0.00, -0.20, 1.24), (0.31, 0.24, 0.25))                # mid-back mass

    # Sculpted anatomical rib ridges wrapping the front-flank ribcage
    for rz, rw in [(1.12, 0.35), (1.20, 0.38), (1.28, 0.40), (1.35, 0.37)]:
        for side in (-1.0, 1.0):
            add_tapered_limb_seg(bm,
                                 (side * 0.12, 0.31, rz - 0.03),
                                 (side * rw, 0.08, rz + 0.02),
                                 0.035, 0.042, bulge=0.01)

    # Thick collarbones & shoulder deltoid anchors
    add_ellipsoid(bm, (-0.36, 0.05, 1.40), (0.18, 0.17, 0.17))   # left shoulder base
    add_ellipsoid(bm, (0.39, 0.04, 1.41), (0.22, 0.20, 0.21))    # swollen right shoulder base
    add_tapered_limb_seg(bm, (-0.32, 0.12, 1.43), (0.0, 0.25, 1.40), 0.06, 0.07)
    add_tapered_limb_seg(bm, (0.34, 0.11, 1.44), (0.0, 0.25, 1.40), 0.07, 0.07)

    # Protruding hunched spine vertebrae knots along the back ridge
    for vy, vz, vr in [(-0.26, 0.94, 0.07), (-0.31, 1.07, 0.08), (-0.35, 1.21, 0.09),
                       (-0.34, 1.36, 0.095), (-0.27, 1.51, 0.10), (-0.15, 1.62, 0.09)]:
        add_ellipsoid(bm, (0.0, vy, vz), (vr * 0.85, vr * 1.15, vr * 0.9))

    # Raised fleshy crater collars around the dorsal & chest spore sac eruption sites
    for cx, cy, cz, cr in [
        (-0.20, -0.25, 1.54, 0.145),
        (0.21,  -0.24, 1.56, 0.155),
        (0.00,  -0.33, 1.31, 0.140),
        (0.13,   0.28, 1.19, 0.115),
        (-0.14,  0.27, 1.04, 0.100),
    ]:
        add_ellipsoid(bm, (cx, cy, cz), (cr, cr * 0.85, cr))

    # --- 3) Forward-thrust hunched neck & menacing mutant skull (facing +Y) ---
    add_tapered_limb_seg(bm, (0.0, 0.12, 1.47), (0.0, 0.30, 1.54), 0.14, 0.115, bulge=0.015)
    # Cranium + protruding brow ridge + cheekbones + snarling open jaw
    add_ellipsoid(bm, (0.0, 0.34, 1.58), (0.145, 0.175, 0.155))               # skull cranium
    add_ellipsoid(bm, (0.0, 0.46, 1.62), (0.148, 0.085, 0.048))               # heavy overhanging brow
    add_ellipsoid(bm, (-0.105, 0.43, 1.525), (0.055, 0.072, 0.052))           # left cheekbone
    add_ellipsoid(bm, (0.105, 0.43, 1.525), (0.055, 0.072, 0.052))            # right cheekbone
    add_ellipsoid(bm, (0.0, 0.49, 1.515), (0.095, 0.085, 0.036))              # upper snout/maxilla
    # Lower jaw dropped slightly open so fangs frame a dark snarling maw!
    add_tapered_limb_seg(bm, (-0.09, 0.39, 1.46), (-0.05, 0.50, 1.385), 0.042, 0.034)
    add_tapered_limb_seg(bm, (0.09, 0.39, 1.46), (0.05, 0.50, 1.385), 0.042, 0.034)
    add_ellipsoid(bm, (0.0, 0.51, 1.38), (0.068, 0.055, 0.032))               # chin symphysis

    return finalize_sculpt_mesh(
        "acid_husk_body_mesh", bm,
        voxel_size=0.019, smooth_iters=4, decimate_ratio=0.16,
        disp_amp=0.011, disp_freq=6.2, ridge_amp=0.009,
        clamp_ground=True, seed=(1.7, 2.9, 0.8),
    )


def build_arm_mesh(name, side_sign, swollen=False):
    """Sculpts a continuous shoulder-pivoted mutant arm with muscular flow and 4 curved claws."""
    bm = bmesh.new()
    s = side_sign
    r = 1.28 if swollen else 0.96

    # Shoulder deltoid cap anchored around (0, 0, 0)
    add_ellipsoid(bm, (0.0, 0.0, 0.0), (0.14 * r, 0.14 * r, 0.15 * r))
    # Muscular upper arm descending slightly out & forward
    elbow = Vector((s * 0.09, 0.07, -0.38))
    add_tapered_limb_seg(bm, (0.0, 0.0, -0.02), elbow, 0.125 * r, 0.10 * r, bulge=0.025 * r)
    add_ellipsoid(bm, elbow, (0.105 * r, 0.105 * r, 0.11 * r))

    # Forearm bent forward & downward (massive asymmetric mutated club if swollen!)
    wrist = Vector((s * 0.05, 0.33, -0.77))
    add_tapered_limb_seg(bm, elbow, wrist,
                         0.105 * (1.38 if swollen else 0.95),
                         0.088 * (1.28 if swollen else 0.82),
                         bulge=0.045 if swollen else 0.018)
    if swollen:
        # Mutated calcified lumps & acid blisters along heavy right forearm
        add_ellipsoid(bm, (s * 0.14, 0.21, -0.56), (0.095, 0.105, 0.115))
        add_ellipsoid(bm, (s * 0.12, 0.30, -0.68), (0.085, 0.095, 0.095))

    # Palm
    palm = wrist + Vector((0.0, 0.07, -0.07))
    add_ellipsoid(bm, palm, (0.088 * (1.18 if swollen else 0.96),
                             0.095 * (1.15 if swollen else 0.98),
                             0.095))

    # 4 curved hooked claws organically fused to the palm!
    finger_offsets = [(-0.068, 0.01, -0.02), (-0.024, 0.04, -0.03),
                      (0.024, 0.04, -0.03), (0.068, 0.01, -0.02)]
    for idx, (fx, fy, fz) in enumerate(finger_offsets):
        base = palm + Vector((fx, fy + 0.04, fz - 0.03))
        mid = base + Vector((fx * 0.45, 0.075, -0.095))
        tip = mid + Vector((fx * 0.15, 0.025, -0.095))
        thick = 0.026 * (1.18 if swollen else 0.95)
        add_tapered_limb_seg(bm, base, mid, thick, thick * 0.72, segs=8, rings=3)
        add_tapered_limb_seg(bm, mid, tip, thick * 0.72, 0.008, segs=8, rings=3)

    return finalize_sculpt_mesh(
        name, bm,
        voxel_size=0.016, smooth_iters=3, decimate_ratio=0.18,
        disp_amp=0.008, disp_freq=7.5, ridge_amp=0.007,
        clamp_ground=False, seed=(4.2 * s, 1.5, 3.3),
    )


def build_spore_sacs_mesh(pivot_blender):
    """Builds 7 sculpted teardrop bioluminescent spore sacs nestled into the flesh craters."""
    p = Vector(pivot_blender)
    sacs_world = [
        # Two primary hunched dorsal spore sacs rising above shoulder blades
        ((-0.21, -0.32, 1.60), (0.165, 0.175, 0.195), (-0.34, -0.28, 0.15)),
        ((0.22,  -0.31, 1.63), (0.180, 0.185, 0.215), (-0.36,  0.30, -0.14)),
        # Mid-spine pressurized sac
        ((0.00,  -0.39, 1.33), (0.155, 0.160, 0.170), (-0.22,  0.04, 0.0)),
        # Smaller flank satellite pustules
        ((-0.34, -0.18, 1.46), (0.105, 0.105, 0.115), (0.10,  -0.55, 0.22)),
        ((0.36,  -0.17, 1.44), (0.115, 0.108, 0.120), (0.08,   0.52, -0.18)),
        # Chest & upper-gut glowing spore blisters clearly visible from the front!
        ((0.13,   0.33, 1.20), (0.115, 0.125, 0.125), (0.42,   0.20, 0.0)),
        ((-0.14,  0.31, 1.04), (0.095, 0.105, 0.098), (0.45,  -0.22, 0.0)),
    ]

    bm = bmesh.new()
    for wco, rads, rot in sacs_world:
        add_ellipsoid(bm, Vector(wco) - p, rads, rot=rot, subdivs=3, taper_z=0.18)

    return finalize_sculpt_mesh(
        "acid_husk_sacs", bm,
        voxel_size=0.0, smooth_iters=0, decimate_ratio=0.72,
        disp_amp=0.013, disp_freq=4.5, ridge_amp=0.012,
        clamp_ground=False, seed=(9.4, -3.2, 5.1), sac_mode=True,
    )


def build_eyes_teeth_and_harness():
    """Creates recessed glowing eyes, jagged jaw fangs, and draped torn industrial straps."""
    # Glowing predatory eyes tucked right under the heavy overhanging brow ridge
    bm_eyes = bmesh.new()
    for sx in (-0.062, 0.062):
        add_ellipsoid(bm_eyes, (sx, 0.502, 1.572), (0.024, 0.020, 0.016), subdivs=2)
    # Faintly glowing toxic acid saliva pool inside the snarling open mouth
    add_ellipsoid(bm_eyes, (0.0, 0.515, 1.448), (0.052, 0.022, 0.018), subdivs=2)
    eyes_mesh = bpy.data.meshes.new("acid_husk_eyes_mesh")
    bm_eyes.normal_update()
    bm_eyes.to_mesh(eyes_mesh)
    bm_eyes.free()
    eyes_obj = bpy.data.objects.new("acid_husk_eyes", eyes_mesh)
    bpy.context.collection.objects.link(eyes_obj)
    for p in eyes_obj.data.polygons:
        p.use_smooth = True

    # Jagged bone teeth along upper & lower jaw
    bm_teeth = bmesh.new()
    for tx, ty, tz, tilt in [
        (-0.070, 0.535, 1.495, 0.22),
        (-0.034, 0.556, 1.494, 0.12),
        (0.000,  0.562, 1.493, 0.08),
        (0.034,  0.556, 1.494, 0.12),
        (0.070,  0.535, 1.495, 0.22),
        (-0.054, 0.532, 1.410, -0.26),
        (-0.018, 0.546, 1.408, -0.22),
        (0.018,  0.546, 1.408, -0.22),
        (0.054,  0.532, 1.410, -0.26),
    ]:
        sub = bmesh.new()
        bmesh.ops.create_cone(sub, cap_ends=True, cap_tris=False, segments=6,
                              radius1=0.012, radius2=0.002, depth=0.048)
        rm = Euler((math.pi + tilt if tz > 1.45 else tilt, 0.0, 0.0), "XYZ").to_matrix().to_4x4()
        for v in sub.verts:
            v.co = (rm @ v.co) + Vector((tx, ty, tz))
        tmp = bpy.data.meshes.new("_tooth")
        sub.to_mesh(tmp)
        sub.free()
        bm_teeth.from_mesh(tmp)
        bpy.data.meshes.remove(tmp)

    teeth_mesh = bpy.data.meshes.new("acid_husk_teeth_mesh")
    bm_teeth.normal_update()
    bm_teeth.to_mesh(teeth_mesh)
    bm_teeth.free()
    teeth_obj = bpy.data.objects.new("acid_husk_teeth", teeth_mesh)
    bpy.context.collection.objects.link(teeth_obj)
    for p in teeth_obj.data.polygons:
        p.use_smooth = True

    # Flat worn industrial hazmat belt + metal clasp wrapping cleanly OUTSIDE waist/hips
    bm_strap = bmesh.new()
    n_pts = 40
    top_ring = []
    bot_ring = []
    for i in range(n_pts):
        ang = (2.0 * math.pi * i) / n_pts
        # Clear elliptical wrap well outside bloated belly & hips
        rx = 0.365 + 0.010 * math.sin(ang * 3.0)
        ry = 0.345 + 0.015 * math.cos(ang * 2.0)
        cx = math.cos(ang) * rx
        cy = math.sin(ang) * ry + 0.065
        cz = 0.775 - 0.045 * math.sin(ang)  # droops naturally under bloated belly!
        nx, ny = math.cos(ang), math.sin(ang)
        thick = 0.022
        h = 0.048
        # Build clean quad ribbon segment with thickness
        v_o_t = bm_strap.verts.new((cx + nx * thick, cy + ny * thick, cz + h))
        v_o_b = bm_strap.verts.new((cx + nx * thick, cy + ny * thick, cz - h))
        v_i_t = bm_strap.verts.new((cx - nx * 0.01, cy - ny * 0.01, cz + h))
        v_i_b = bm_strap.verts.new((cx - nx * 0.01, cy - ny * 0.01, cz - h))
        top_ring.append((v_o_t, v_o_b, v_i_t, v_i_b))
    for i in range(n_pts):
        a = top_ring[i]
        b = top_ring[(i + 1) % n_pts]
        bm_strap.faces.new((a[0], a[1], b[1], b[0]))
        bm_strap.faces.new((a[2], b[2], b[3], a[3]))
        bm_strap.faces.new((a[0], b[0], b[2], a[2]))
        bm_strap.faces.new((a[1], a[3], b[3], b[1]))
    # Heavy industrial belt buckle on the front-left hip
    add_ellipsoid(bm_strap, (-0.12, 0.415, 0.74), (0.062, 0.024, 0.062), subdivs=1)
    # Ragged tattered hazmat cloth flaps hanging down from waist
    for fx, fy, fz, yaw, fh in [
        (-0.22, 0.32, 0.62, 0.45, 0.24),
        (0.18,  0.34, 0.63, -0.35, 0.22),
        (0.02, -0.29, 0.65, 3.10, 0.26),
        (-0.34, 0.02, 0.65, 1.55, 0.22),
        (0.35, -0.02, 0.65, -1.55, 0.23),
    ]:
        sub = bmesh.new()
        bmesh.ops.create_cube(sub, size=1.0)
        rm = Euler((0.12, 0.0, yaw), "XYZ").to_matrix().to_4x4()
        for v in sub.verts:
            taper = 0.55 if v.co.z < 0 else 1.0
            local = Vector((v.co.x * 0.14 * taper, v.co.y * 0.018, v.co.z * fh))
            v.co = (rm @ local) + Vector((fx, fy, fz))
        tmp = bpy.data.meshes.new("_flap")
        sub.to_mesh(tmp)
        sub.free()
        bm_strap.from_mesh(tmp)
        bpy.data.meshes.remove(tmp)

    bmesh.ops.recalc_face_normals(bm_strap, faces=bm_strap.faces)
    strap_mesh = bpy.data.meshes.new("acid_husk_harness_mesh")
    bm_strap.normal_update()
    bm_strap.to_mesh(strap_mesh)
    bm_strap.free()
    strap_obj = bpy.data.objects.new("acid_husk_harness", strap_mesh)
    bpy.context.collection.objects.link(strap_obj)
    for p in strap_obj.data.polygons:
        p.use_smooth = True

    return eyes_obj, teeth_obj, strap_obj


def make_realistic_hide_shader(apply_ground_mud=True):
    """Necrotic olive-charcoal organic skin with self-only Cycles AO, bruised flesh & acid cracks."""
    mat = bpy.data.materials.new("acid_husk_hide_proc" + ("_body" if apply_ground_mud else "_arm"))
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(tc.outputs["Object"], sep.inputs["Vector"])

    # Multi-scale organic mottled necrotic flesh + bruised reddish-olive undertones
    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 3.4
    n_macro.inputs["Detail"].default_value = 10.0
    n_macro.inputs["Roughness"].default_value = 0.68
    n_macro.inputs["Distortion"].default_value = 0.85
    nt.links.new(tc.outputs["Object"], n_macro.inputs["Vector"])

    n_micro = nt.nodes.new("ShaderNodeTexNoise")
    n_micro.inputs["Scale"].default_value = 16.0
    n_micro.inputs["Detail"].default_value = 8.0
    n_micro.inputs["Roughness"].default_value = 0.72
    nt.links.new(tc.outputs["Object"], n_micro.inputs["Vector"])

    mix_n = nt.nodes.new("ShaderNodeMix")
    mix_n.data_type = "FLOAT"
    mix_n.inputs["Factor"].default_value = 0.38
    nt.links.new(n_macro.outputs["Fac"], mix_n.inputs["A"])
    nt.links.new(n_micro.outputs["Fac"], mix_n.inputs["B"])

    # Rich gritty horror palette: deep bruised rot -> necrotic olive -> pale scarred sinew
    ramp_skin = nt.nodes.new("ShaderNodeValToRGB")
    ramp_skin.color_ramp.elements[0].position = 0.24
    ramp_skin.color_ramp.elements[0].color = (0.068, 0.052, 0.048, 1.0)  # bruised necrotic brown-violet
    e1 = ramp_skin.color_ramp.elements.new(0.46)
    e1.color = (0.125, 0.148, 0.095, 1.0)                                # decayed moss-olive
    e2 = ramp_skin.color_ramp.elements.new(0.68)
    e2.color = (0.215, 0.220, 0.155, 1.0)                                # pale scarred flesh
    ramp_skin.color_ramp.elements[1].position = 0.86
    ramp_skin.color_ramp.elements[1].color = (0.310, 0.265, 0.185, 1.0)  # stretched pale ridge
    nt.links.new(mix_n.outputs["Result"], ramp_skin.inputs["Fac"])

    # Self-only Cycles Ambient Occlusion so shoulder overlaps NEVER stamp black stains onto arms!
    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.24

    mul_ao = nt.nodes.new("ShaderNodeMix")
    mul_ao.data_type = "RGBA"
    mul_ao.blend_type = "MULTIPLY"
    mul_ao.inputs["Factor"].default_value = 0.85
    nt.links.new(ramp_skin.outputs["Color"], mul_ao.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul_ao.inputs["B"])

    if apply_ground_mud:
        # Subtle dried mud/grime gradient ONLY near feet (Z = 0..0.38)
        map_z = nt.nodes.new("ShaderNodeMapRange")
        map_z.inputs["From Min"].default_value = 0.0
        map_z.inputs["From Max"].default_value = 0.38
        map_z.inputs["To Min"].default_value = 0.55
        map_z.inputs["To Max"].default_value = 1.0
        nt.links.new(sep.outputs["Z"], map_z.inputs["Value"])

        mul_z = nt.nodes.new("ShaderNodeMix")
        mul_z.data_type = "RGBA"
        mul_z.blend_type = "MULTIPLY"
        mul_z.inputs["Factor"].default_value = 1.0
        nt.links.new(mul_ao.outputs["Result"], mul_z.inputs["A"])
        nt.links.new(map_z.outputs["Result"], mul_z.inputs["B"])
        skin_base_out = mul_z.outputs["Result"]
    else:
        skin_base_out = mul_ao.outputs["Result"]

    # Localized glowing acid veins pulsing through organic cracks
    warp_noise = nt.nodes.new("ShaderNodeTexNoise")
    warp_noise.inputs["Scale"].default_value = 4.2
    warp_noise.inputs["Detail"].default_value = 5.0
    nt.links.new(tc.outputs["Object"], warp_noise.inputs["Vector"])

    vec_add = nt.nodes.new("ShaderNodeVectorMath")
    vec_add.operation = "ADD"
    nt.links.new(tc.outputs["Object"], vec_add.inputs[0])
    vec_scale = nt.nodes.new("ShaderNodeVectorMath")
    vec_scale.operation = "SCALE"
    vec_scale.inputs["Scale"].default_value = 0.24
    nt.links.new(warp_noise.outputs["Color"], vec_scale.inputs[0])
    nt.links.new(vec_scale.outputs["Vector"], vec_add.inputs[1])

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 8.5
    nt.links.new(vec_add.outputs["Vector"], vor.inputs["Vector"])

    vein_ramp = nt.nodes.new("ShaderNodeValToRGB")
    vein_ramp.color_ramp.elements[0].position = 0.0
    vein_ramp.color_ramp.elements[0].color = (0.34, 0.96, 0.22, 1.0)
    vein_ramp.color_ramp.elements[1].position = 0.044
    vein_ramp.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], vein_ramp.inputs["Fac"])

    vein_mask = nt.nodes.new("ShaderNodeValToRGB")
    vein_mask.color_ramp.elements[0].position = 0.54
    vein_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    vein_mask.color_ramp.elements[1].position = 0.78
    vein_mask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(n_macro.outputs["Fac"], vein_mask.inputs["Fac"])

    vein_mul = nt.nodes.new("ShaderNodeMix")
    vein_mul.data_type = "RGBA"
    vein_mul.blend_type = "MULTIPLY"
    vein_mul.inputs["Factor"].default_value = 1.0
    nt.links.new(vein_ramp.outputs["Color"], vein_mul.inputs["A"])
    nt.links.new(vein_mask.outputs["Color"], vein_mul.inputs["B"])

    add_vein = nt.nodes.new("ShaderNodeMix")
    add_vein.data_type = "RGBA"
    add_vein.blend_type = "ADD"
    add_vein.inputs["Factor"].default_value = 0.35
    nt.links.new(skin_base_out, add_vein.inputs["A"])
    nt.links.new(vein_mul.outputs["Result"], add_vein.inputs["B"])

    nt.links.new(add_vein.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(vein_mul.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 0.55
    bsdf.inputs["Roughness"].default_value = 0.62
    bsdf.inputs["Metallic"].default_value = 0.03
    return mat


def make_realistic_sacs_shader():
    """Pressurized toxic spore sacs with domain-warped organic veins and hot chartreuse cores."""
    mat = bpy.data.materials.new("acid_husk_sacs_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    # Domain-warp Voronoi with Noise so veins bend like real gnarled biological blood vessels!
    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 4.6
    warp.inputs["Detail"].default_value = 6.0
    nt.links.new(tc.outputs["Object"], warp.inputs["Vector"])

    w_scale = nt.nodes.new("ShaderNodeVectorMath")
    w_scale.operation = "SCALE"
    w_scale.inputs["Scale"].default_value = 0.28
    nt.links.new(warp.outputs["Color"], w_scale.inputs[0])

    w_add = nt.nodes.new("ShaderNodeVectorMath")
    w_add.operation = "ADD"
    nt.links.new(tc.outputs["Object"], w_add.inputs[0])
    nt.links.new(w_scale.outputs["Vector"], w_add.inputs[1])

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 7.2
    nt.links.new(w_add.outputs["Vector"], vor.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.025
    ramp.color_ramp.elements[0].color = (0.04, 0.11, 0.03, 1.0)    # dark bruised vein
    e1 = ramp.color_ramp.elements.new(0.11)
    e1.color = (0.14, 0.62, 0.13, 1.0)                              # deep toxic emerald
    e2 = ramp.color_ramp.elements.new(0.32)
    e2.color = (0.44, 0.94, 0.20, 1.0)                              # pressurized acid lime
    ramp.color_ramp.elements[1].position = 0.62
    ramp.color_ramp.elements[1].color = (0.82, 1.0, 0.36, 1.0)      # hot glowing core
    nt.links.new(vor.outputs["Distance"], ramp.inputs["Fac"])

    # AO darkens the base collar where each sac erupts out of the hide!
    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.22

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.72
    nt.links.new(ramp.outputs["Color"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    nt.links.new(mul.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(mul.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.25
    bsdf.inputs["Roughness"].default_value = 0.18
    bsdf.inputs["Metallic"].default_value = 0.0
    return mat


def bake_clean_maps(obj, proc_mat, final_mat_name, img_size=512,
                    roughness_val=0.64, metallic_val=0.04, emissive_strength=0.6):
    """Bakes compact Albedo(+AO) and Emissive maps into glTF Principled BSDF."""
    obj.data.materials.clear()
    obj.data.materials.append(proc_mat)

    img_albedo = bpy.data.images.new(final_mat_name + "_albedo", width=img_size, height=img_size, alpha=False)
    img_albedo.colorspace_settings.name = "sRGB"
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

    tex_node.image = img_emit
    bpy.ops.object.bake(type="EMIT")

    img_albedo.pack()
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

    t_em = fnt.nodes.new("ShaderNodeTexImage")
    t_em.image = img_emit
    fnt.links.new(t_em.outputs["Color"], fbsdf.inputs["Emission Color"])
    fbsdf.inputs["Emission Strength"].default_value = emissive_strength
    fbsdf.inputs["Roughness"].default_value = roughness_val
    fbsdf.inputs["Metallic"].default_value = metallic_val

    obj.data.materials.clear()
    obj.data.materials.append(final_mat)
    obj.select_set(False)
    return final_mat


def make_simple_mat(name, base_rgba, emit_rgb=None, emit_strength=0.0, roughness=0.55, metallic=0.15):
    mat = bpy.data.materials.new(name)
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    bsdf.inputs["Base Color"].default_value = base_rgba
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = metallic
    if emit_rgb and emit_strength > 0.0:
        bsdf.inputs["Emission Color"].default_value = (*emit_rgb, 1.0)
        bsdf.inputs["Emission Strength"].default_value = emit_strength
    return mat


def main():
    out_path = parse_output_path()
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    reset_scene()

    # Articulated glTF hierarchy matching Mob3DRenderer
    mob_body = bpy.data.objects.new("mob_body", None)
    bpy.context.collection.objects.link(mob_body)
    mob_body.location = (0.0, 0.0, 0.0)

    limb_l = bpy.data.objects.new("limb_l", None)
    bpy.context.collection.objects.link(limb_l)
    limb_l.location = (-0.42, 0.05, 1.40)
    limb_l.parent = mob_body

    limb_r = bpy.data.objects.new("limb_r", None)
    bpy.context.collection.objects.link(limb_r)
    limb_r.location = (0.45, 0.04, 1.40)
    limb_r.parent = mob_body

    sac_pivot = (0.0, -0.18, 1.38)
    weakpoint_glow = bpy.data.objects.new("weakpoint_glow", None)
    bpy.context.collection.objects.link(weakpoint_glow)
    weakpoint_glow.location = sac_pivot
    weakpoint_glow.parent = mob_body

    # Sculpt meshes
    body_obj = build_acid_husk_body()
    arm_l_obj = build_arm_mesh("acid_husk_arm_l", -1.0, swollen=False)
    arm_r_obj = build_arm_mesh("acid_husk_arm_r", +1.0, swollen=True)
    sacs_obj = build_spore_sacs_mesh(sac_pivot)
    eyes_obj, teeth_obj, harness_obj = build_eyes_teeth_and_harness()

    # Bake Cycles textures (self-only AO so arms/body match seamlessly without dark stains!)
    hide_body_proc = make_realistic_hide_shader(apply_ground_mud=True)
    hide_arm_proc = make_realistic_hide_shader(apply_ground_mud=False)
    sacs_proc = make_realistic_sacs_shader()

    bake_clean_maps(body_obj, hide_body_proc, "acid_husk_hide_body",
                    img_size=512, roughness_val=0.66, metallic_val=0.03, emissive_strength=0.55)
    bake_clean_maps(arm_l_obj, hide_arm_proc, "acid_husk_hide_arm_l",
                    img_size=256, roughness_val=0.66, metallic_val=0.03, emissive_strength=0.45)
    bake_clean_maps(arm_r_obj, hide_arm_proc, "acid_husk_hide_arm_r",
                    img_size=256, roughness_val=0.56, metallic_val=0.03, emissive_strength=0.75)
    bake_clean_maps(sacs_obj, sacs_proc, "acid_husk_spore_sacs",
                    img_size=512, roughness_val=0.18, metallic_val=0.0, emissive_strength=1.30)

    eyes_obj.data.materials.append(
        make_simple_mat("acid_husk_eyes_mat", (0.85, 1.0, 0.22, 1.0),
                        emit_rgb=(0.88, 1.0, 0.20), emit_strength=3.0, roughness=0.10, metallic=0.0))
    teeth_obj.data.materials.append(
        make_simple_mat("acid_husk_teeth_mat", (0.76, 0.70, 0.50, 1.0),
                        roughness=0.38, metallic=0.05))
    harness_obj.data.materials.append(
        make_simple_mat("acid_husk_harness_mat", (0.28, 0.23, 0.12, 1.0),
                        roughness=0.74, metallic=0.18))

    # Parent meshes to pivots
    body_obj.parent = mob_body
    eyes_obj.parent = mob_body
    teeth_obj.parent = mob_body
    harness_obj.parent = mob_body
    arm_l_obj.parent = limb_l
    arm_r_obj.parent = limb_r
    sacs_obj.parent = weakpoint_glow

    total_tris = 0
    for o in [body_obj, arm_l_obj, arm_r_obj, sacs_obj, eyes_obj, teeth_obj, harness_obj]:
        o.data.validate(verbose=False)
        tris = sum(max(0, len(p.vertices) - 2) for p in o.data.polygons)
        total_tris += tris
        print(f"[build_acid_husk_glb] {o.name}: {tris} tris")
    print(f"[build_acid_husk_glb] TOTAL TRIS = {total_tris}")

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
        export_image_quality=86,
        export_draco_mesh_compression_enable=False,
    )
    sz = os.path.getsize(out_path)
    print(f"[build_acid_husk_glb] Exported {out_path} ({sz / 1024.0:.1f} KiB)")


if __name__ == "__main__":
    main()
