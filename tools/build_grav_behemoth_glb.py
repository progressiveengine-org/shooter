# SPDX-License-Identifier: AGPL-3.0-only
"""
Clean-room Blender 5.3 Pass-2 hard-surface + anomalous-basalt sculptor and
Cycles PBR baker for the Step-16 `GRAV-BEHEMOTH` 3-phase apex boss
(`assets/models/mobs/grav_behemoth.glb`).

Sculpts a menacing 2.85 m hunched industrial dreadnought colossus corrupted by
shattered gravitational basalt:
  - Wide, planted heavy hydraulic legs with angled shin armor, rear damper
    pistons, knee spikes, and armored stabilizer claws
  - Deep V-tapered monolithic chest hull with dark weathered gunmetal plating,
    chipped steel bevels, weathered hazard stripes, bolted seams, curved power
    conduit hoses, and a recessed hexagonal chest singularity reactor
  - Sunken sloped dreadnought faceplate helmet with angled breather vents and
    razor-sharp glowing cyan optics slit
  - Towering multi-layered armored pauldrons with containment claws gripping
    twin boiling amber-gold plasma weakpoint cores (`weakpoint_glow`)
  - Bent, outward-angled hydraulic siege arms (`limb_l`, `limb_r`) with wrist
    gravity coils, basalt-encrusted gauntlets, and spiked seismic ram-fists
  - Levitating segmented anomalous basalt halo + 4 orbiting rune-fissured
    crystal monoliths (`grav_halo`)

Articulated glTF 2.0 node hierarchy for `Mob3DRenderer`:
  - `mob_body`       : Grounded torso, legs, head, dorsal reactor, basalt crust
  - `limb_l`         : Left shoulder-pivoted siege arm
  - `limb_r`         : Right shoulder-pivoted siege arm
  - `weakpoint_glow` : Twin shoulder plasma cores + chest/dorsal reactor vents
  - `grav_halo`      : Levitating segmented ring + 4 orbiting monoliths

Coordinate convention:
  - Blender Z-up (+Y forward, +Z up, feet at Z = 0, body height ~2.85 m,
    floating halo at Z = 3.08..3.32 m) -> glTF Y-up (-Z forward, +Y up),
    matching `Mob3DRenderer` exactly.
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
    return os.path.abspath("assets/models/mobs/grav_behemoth.glb")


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
# Reusable BMesh primitives (heavy bevels, hydraulic tubes, cables, basalt)
# ---------------------------------------------------------------------------

def _append_sub(bm, sub):
    bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
    tmp = bpy.data.meshes.new("_tmp_gb")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def add_bevel_box(bm, center, size, rot=(0.0, 0.0, 0.0), bevel=0.025,
                  taper_top=(1.0, 1.0), taper_bot=(1.0, 1.0), bevel_segs=2):
    """Appends a chamfered, optionally tapered heavy armor slab into `bm`."""
    sub = bmesh.new()
    bmesh.ops.create_cube(sub, size=1.0)
    sx, sy, sz = size
    for v in sub.verts:
        tx, ty = taper_top if v.co.z > 0.0 else taper_bot
        v.co = Vector((v.co.x * sx * tx, v.co.y * sy * ty, v.co.z * sz))
    if bevel > 1e-4:
        max_b = min(sx, sy, sz) * 0.38
        b_amt = min(bevel, max_b)
        bmesh.ops.bevel(
            sub,
            geom=list(sub.edges),
            offset=b_amt,
            offset_type="OFFSET",
            segments=bevel_segs,
            profile=0.52,
            affect="EDGES",
            clamp_overlap=True,
        )
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    for v in sub.verts:
        v.co = (rm @ v.co) + c
    _append_sub(bm, sub)


def add_cylinder_seg(bm, p0, p1, r0, r1, segs=12, cap_bevel=0.0):
    """Appends a capped industrial cylinder / piston / rivet between `p0` and `p1`."""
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
    rings = []
    if cap_bevel > 1e-4 and length > cap_bevel * 3.0:
        t_list = [
            (0.0, r0 * 0.85),
            (cap_bevel / length, r0),
            (1.0 - cap_bevel / length, r1),
            (1.0, r1 * 0.85),
        ]
    else:
        t_list = [(0.0, r0), (1.0, r1)]

    for t, r in t_list:
        center = a.lerp(b, t)
        ring = []
        for j in range(segs):
            ang = (2.0 * math.pi * j) / segs
            pos = center + (x_dir * math.cos(ang) + y_dir * math.sin(ang)) * r
            ring.append(sub.verts.new(pos))
        rings.append(ring)

    for i in range(len(rings) - 1):
        ra = rings[i]
        rb = rings[i + 1]
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))

    sub.faces.new(list(reversed(rings[0])))
    sub.faces.new(rings[-1])
    _append_sub(bm, sub)


def add_curved_hose(bm, p0, p1, p2, radius=0.032, steps=10, segs=8):
    """Appends a heavy quadratic-Bezier hydraulic cable/hose between p0 -> p1 -> p2."""
    a, b, c = Vector(p0), Vector(p1), Vector(p2)
    pts = []
    for i in range(steps + 1):
        t = i / steps
        u = 1.0 - t
        pts.append(a * (u * u) + b * (2.0 * u * t) + c * (t * t))

    sub = bmesh.new()
    rings = []
    for i, pt in enumerate(pts):
        if i == 0:
            tang = (pts[1] - pts[0]).normalized()
        elif i == steps:
            tang = (pts[-1] - pts[-2]).normalized()
        else:
            tang = (pts[i + 1] - pts[i - 1]).normalized()
        ref = Vector((1.0, 0.0, 0.0)) if abs(tang.x) < 0.85 else Vector((0.0, 1.0, 0.0))
        x_dir = ref.cross(tang).normalized()
        y_dir = tang.cross(x_dir).normalized()
        # Subtle ribbed corrugation along the hydraulic hose
        r = radius * (1.0 + 0.14 * math.sin(i * math.pi))
        ring = []
        for j in range(segs):
            ang = (2.0 * math.pi * j) / segs
            pos = pt + (x_dir * math.cos(ang) + y_dir * math.sin(ang)) * r
            ring.append(sub.verts.new(pos))
        rings.append(ring)

    for i in range(steps):
        ra = rings[i]
        rb = rings[i + 1]
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))
    sub.faces.new(list(reversed(rings[0])))
    sub.faces.new(rings[-1])
    _append_sub(bm, sub)


def add_sphere(bm, center, radii, rot=(0.0, 0.0, 0.0), subdivs=3):
    sub = bmesh.new()
    bmesh.ops.create_icosphere(sub, subdivisions=subdivs, radius=1.0)
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    rx, ry, rz = radii
    for v in sub.verts:
        local = Vector((v.co.x * rx, v.co.y * ry, v.co.z * rz))
        v.co = (rm @ local) + c
    _append_sub(bm, sub)


def add_torus_arc(bm, center, major_r, minor_r, start_ang, end_ang,
                  rot=(0.0, 0.0, 0.0), major_segs=16, minor_segs=8, closed=False):
    sub = bmesh.new()
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    rings = []
    steps = major_segs if closed else major_segs + 1
    for i in range(steps):
        t = i / major_segs
        ang = start_ang + (end_ang - start_ang) * t
        ca, sa = math.cos(ang), math.sin(ang)
        ring_c = Vector((ca * major_r, sa * major_r, 0.0))
        radial = Vector((ca, sa, 0.0))
        up = Vector((0.0, 0.0, 1.0))
        ring = []
        for j in range(minor_segs):
            phi = (2.0 * math.pi * j) / minor_segs
            local = ring_c + radial * (math.cos(phi) * minor_r) + up * (math.sin(phi) * minor_r)
            ring.append(sub.verts.new((rm @ local) + c))
        rings.append(ring)

    n_rings = len(rings)
    loop_count = n_rings if closed else (n_rings - 1)
    for i in range(loop_count):
        ra = rings[i]
        rb = rings[(i + 1) % n_rings]
        for j in range(minor_segs):
            jn = (j + 1) % minor_segs
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))

    if not closed:
        sub.faces.new(list(reversed(rings[0])))
        sub.faces.new(rings[-1])
    _append_sub(bm, sub)


def add_basalt_shard(bm, center, radii, rot=(0.0, 0.0, 0.0), seed=0.0,
                     subdivs=2, jaggedness=0.28):
    """Appends a craggy, sharp-ridged anomalous obsidian-basalt crystal/rock."""
    sub = bmesh.new()
    bmesh.ops.create_icosphere(sub, subdivisions=subdivs, radius=1.0)
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    rx, ry, rz = radii
    for v in sub.verts:
        p = v.co
        n1 = noise.noise(p * 2.1 + Vector((seed, seed * 1.7, -seed * 0.8)))
        n2 = noise.noise(p * 4.8 + Vector((-seed * 1.3, seed * 0.5, seed * 2.1)))
        disp = 1.0 + jaggedness * (0.60 * n1 + 0.40 * (1.0 - abs(n2)))
        tip_taper = max(0.32, 1.0 - 0.52 * max(0.0, p.z))
        local = Vector((p.x * rx * disp * tip_taper,
                        p.y * ry * disp * tip_taper,
                        p.z * rz * disp))
        v.co = (rm @ local) + c
    _append_sub(bm, sub)


def finalize_mesh_obj(name, bm, smooth=False, uv_island_margin=0.015):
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
# 1. Main Armored Chassis Hull (Wide Predator Stance, Dreadnought Silhouette)
# ---------------------------------------------------------------------------

def build_behemoth_armor_hull():
    bm = bmesh.new()

    # --- Wide Planted Heavy Legs (X = +-0.45 m, angled outward 10 deg!) ---
    for s in (-1.0, 1.0):
        fx = 0.44 * s
        yaw = -0.17 * s  # slight outward predatory toe-out stance

        # Massive flanged hydraulic foot pad resting cleanly on Z = 0.0
        add_bevel_box(bm, (fx, 0.04, 0.085), (0.36, 0.50, 0.17),
                      rot=(0.0, 0.0, yaw), bevel=0.028,
                      taper_top=(0.82, 0.84), taper_bot=(1.06, 1.05))
        # Twin aggressive outer/inner stabilizer toe-claws + center hydraulic ram
        for tx_off, ty_off, tw in ((-0.12, 0.28, 0.09), (0.0, 0.32, 0.11), (0.12, 0.28, 0.09)):
            c_y, s_y = math.cos(yaw), math.sin(yaw)
            rx = fx + tx_off * c_y - ty_off * s_y
            ry = 0.04 + tx_off * s_y + ty_off * c_y
            add_bevel_box(bm, (rx, ry, 0.060), (tw, 0.17, 0.12),
                          rot=(-0.20, 0.0, yaw), bevel=0.014,
                          taper_top=(0.72, 0.62), taper_bot=(1.02, 1.0))
        # Heavy rear heel hydraulic anchor spur
        add_bevel_box(bm, (fx - 0.04 * s, -0.23, 0.085), (0.20, 0.20, 0.17),
                      rot=(0.28, 0.0, yaw), bevel=0.022, taper_top=(0.78, 0.72))

        # Angled armored shin / greave housing (forward-canted stance!)
        add_bevel_box(bm, (fx * 0.96, 0.05, 0.50), (0.34, 0.36, 0.52),
                      rot=(0.14, 0.10 * s, yaw * 0.6), bevel=0.036,
                      taper_top=(1.14, 1.16), taper_bot=(0.82, 0.84))
        # Layered sloped front shin blast shield
        add_bevel_box(bm, (fx * 0.95, 0.23, 0.54), (0.24, 0.12, 0.44),
                      rot=(0.22, 0.06 * s, yaw * 0.5), bevel=0.022,
                      taper_top=(1.18, 0.85), taper_bot=(0.74, 0.88))
        # Outer shin heavy side-skirt plate
        add_bevel_box(bm, (fx + 0.16 * s, 0.03, 0.48), (0.09, 0.30, 0.40),
                      rot=(0.12, -0.10 * s, yaw * 0.5), bevel=0.018)

        # Jagged armored knee ram / battering guard (projected forward!)
        add_bevel_box(bm, (fx * 0.92, 0.25, 0.82), (0.30, 0.22, 0.28),
                      rot=(-0.18, 0.0, yaw * 0.4), bevel=0.034,
                      taper_top=(0.78, 0.76), taper_bot=(0.94, 0.90))
        add_bevel_box(bm, (fx * 0.92, 0.35, 0.86), (0.14, 0.12, 0.16),
                      rot=(-0.38, 0.0, yaw * 0.4), bevel=0.018,
                      taper_top=(0.55, 0.55))

        # Thick muscular angled thigh armor block connecting inward to pelvis
        add_bevel_box(bm, (fx * 0.84, 0.05, 1.07), (0.36, 0.38, 0.42),
                      rot=(-0.18, -0.14 * s, yaw * 0.3), bevel=0.038,
                      taper_top=(1.08, 1.08), taper_bot=(0.90, 0.92))
        # Flared hip tasset armor plate
        add_bevel_box(bm, (fx * 0.96 + 0.10 * s, 0.02, 1.22), (0.11, 0.38, 0.30),
                      rot=(-0.08, -0.26 * s, 0.0), bevel=0.022)

    # --- Compact Armored Pelvis & Hunched Waist (strong V-taper!) ---
    add_bevel_box(bm, (0.0, -0.02, 1.32), (0.68, 0.48, 0.30),
                  rot=(0.06, 0.0, 0.0), bevel=0.038,
                  taper_top=(1.02, 1.0), taper_bot=(0.82, 0.86))
    # Angular armored groin blast-plate
    add_bevel_box(bm, (0.0, 0.22, 1.24), (0.32, 0.18, 0.32),
                  rot=(-0.18, 0.0, 0.0), bevel=0.03,
                  taper_top=(1.10, 0.92), taper_bot=(0.62, 0.82))
    # Narrowed heavily ribbed waist column (makes upper torso look gigantic!)
    add_bevel_box(bm, (0.0, -0.02, 1.54), (0.56, 0.44, 0.24),
                  rot=(0.10, 0.0, 0.0), bevel=0.03,
                  taper_top=(1.12, 1.08), taper_bot=(0.90, 0.94))

    # --- Towering Hunched V-Tapered Dreadnought Chest (Z = 1.64..2.50 m) ---
    # Main hunched forward-leaning core hull (broad shoulders!)
    add_bevel_box(bm, (0.0, 0.04, 2.04), (1.16, 0.72, 0.72),
                  rot=(0.12, 0.0, 0.0), bevel=0.052,
                  taper_top=(1.16, 1.04), taper_bot=(0.76, 0.84))

    # Heavy angled double chest blast-plates flanking the recessed reactor!
    for s in (-1.0, 1.0):
        add_bevel_box(bm, (0.35 * s, 0.38, 2.04), (0.38, 0.20, 0.56),
                      rot=(0.14, 0.06 * s, -0.28 * s), bevel=0.03,
                      taper_top=(1.12, 0.88), taper_bot=(0.84, 0.96))
        # Raised angled shoulder-chest brow ridge
        add_bevel_box(bm, (0.34 * s, 0.33, 2.34), (0.36, 0.22, 0.16),
                      rot=(0.30, -0.14 * s, -0.22 * s), bevel=0.022)

    # Massive curved dreadnought collar fortress cowling framing the sunken head!
    add_bevel_box(bm, (0.0, 0.28, 2.39), (0.62, 0.24, 0.18),
                  rot=(0.32, 0.0, 0.0), bevel=0.026,
                  taper_top=(0.86, 0.84), taper_bot=(1.08, 1.06))
    # Rear high armored cowl behind the head (protects neck from behind!)
    add_bevel_box(bm, (0.0, -0.14, 2.54), (0.64, 0.26, 0.34),
                  rot=(-0.18, 0.0, 0.0), bevel=0.036,
                  taper_top=(0.84, 0.82), taper_bot=(1.06, 1.04))
    # Lower armored sternum chin plate under the chest reactor
    add_bevel_box(bm, (0.0, 0.36, 1.73), (0.50, 0.18, 0.18),
                  rot=(-0.24, 0.0, 0.0), bevel=0.024)

    # Heavy octagonal recessed reactor bezel on front chest
    add_torus_arc(bm, (0.0, 0.39, 2.02), 0.195, 0.048, 0.0, 2.0 * math.pi,
                  rot=(math.pi * 0.5 + 0.10, 0.0, 0.0), major_segs=8, minor_segs=6, closed=True)

    # Dorsal reactor block + aggressive twin splayed turbine exhaust towers
    add_bevel_box(bm, (0.0, -0.32, 2.04), (0.76, 0.36, 0.68),
                  rot=(-0.12, 0.0, 0.0), bevel=0.04,
                  taper_top=(0.94, 0.86), taper_bot=(0.80, 0.95))
    for s in (-1.0, 1.0):
        add_bevel_box(bm, (0.32 * s, -0.40, 2.34), (0.22, 0.24, 0.48),
                      rot=(-0.22, 0.20 * s, 0.0), bevel=0.026,
                      taper_top=(0.80, 0.80), taper_bot=(1.06, 1.06))
        add_bevel_box(bm, (0.24 * s, -0.36, 1.66), (0.18, 0.20, 0.30),
                      rot=(0.24, 0.08 * s, 0.0), bevel=0.02)

    # --- Towering Multi-Layered Armored Pauldrons + Core Containment Claws ---
    for s in (-1.0, 1.0):
        px = 0.68 * s
        # Main sloped upper pauldron hull cradling the shoulder plasma core
        add_bevel_box(bm, (px, 0.02, 2.36), (0.48, 0.56, 0.34),
                      rot=(0.10, -0.22 * s, 0.0), bevel=0.04,
                      taper_top=(0.88, 0.84), taper_bot=(1.10, 1.06))
        # Sweeping flared outer shoulder shield wing (massive silhouette!)
        add_bevel_box(bm, (px + 0.22 * s, 0.03, 2.26), (0.16, 0.58, 0.40),
                      rot=(0.08, 0.34 * s, 0.0), bevel=0.028,
                      taper_top=(0.82, 0.86), taper_bot=(1.0, 1.10))
        # Front/back beveled shoulder collar bumpers
        add_bevel_box(bm, (px - 0.04 * s, 0.29, 2.34), (0.34, 0.12, 0.26),
                      rot=(0.28, -0.16 * s, -0.14 * s), bevel=0.02)
        # 4 arched heavy armored claw struts gripping the glowing shoulder core
        cx, cy, cz = 0.60 * s, 0.04, 2.60
        for k in range(4):
            ang = math.radians(45.0 + 90.0 * k)
            dx = math.cos(ang) * 0.20
            dy = math.sin(ang) * 0.20
            add_cylinder_seg(
                bm,
                (cx + dx * 1.16, cy + dy * 1.16, cz - 0.18),
                (cx + dx * 0.86, cy + dy * 0.86, cz + 0.13),
                0.038,
                0.020,
                segs=8,
                cap_bevel=0.008,
            )

    # --- Menacing Sunken Sloped Dreadnought Helmet (Z = 2.46..2.85 m) ---
    # Deep-set forward-hunched armored helm (NOT a square box!)
    add_bevel_box(bm, (0.0, 0.10, 2.63), (0.36, 0.40, 0.32),
                  rot=(0.18, 0.0, 0.0), bevel=0.044,
                  taper_top=(0.74, 0.80), taper_bot=(1.04, 0.94))
    # Sloped V-angled predatory visor brow cowl
    for s in (-1.0, 1.0):
        add_bevel_box(bm, (0.095 * s, 0.24, 2.74), (0.21, 0.24, 0.11),
                      rot=(0.24, -0.22 * s, -0.20 * s), bevel=0.020,
                      taper_top=(0.82, 0.78))
        # Sloped armored cheek / respirator flange
        add_bevel_box(bm, (0.145 * s, 0.20, 2.55), (0.12, 0.22, 0.16),
                      rot=(-0.10, 0.14 * s, -0.26 * s), bevel=0.018)
        # Short aggressive swept-back horn-antenna fin on temple
        add_bevel_box(bm, (0.18 * s, 0.04, 2.78), (0.055, 0.22, 0.14),
                      rot=(-0.42, 0.24 * s, 0.0), bevel=0.012,
                      taper_top=(0.55, 0.60))
    # Armored chin grille wedge
    add_bevel_box(bm, (0.0, 0.26, 2.53), (0.22, 0.16, 0.13),
                  rot=(-0.18, 0.0, 0.0), bevel=0.020,
                  taper_top=(1.06, 0.94), taper_bot=(0.72, 0.80))
    # Central dorsal ridge crest (tops out at Z = 2.85 m)
    add_bevel_box(bm, (0.0, 0.06, 2.80), (0.08, 0.34, 0.10),
                  rot=(-0.10, 0.0, 0.0), bevel=0.016,
                  taper_top=(0.55, 0.72))

    return finalize_mesh_obj("grav_behemoth_armor_hull", bm, smooth=False, uv_island_margin=0.018)


# ---------------------------------------------------------------------------
# 2. Hydraulic Pistons, Corrugated Power Hoses, Bolts & Steel Skeleton
# ---------------------------------------------------------------------------

def build_behemoth_steel_frame():
    bm = bmesh.new()

    for s in (-1.0, 1.0):
        fx = 0.44 * s
        # Rear calf twin heavy hydraulic damper pistons
        add_cylinder_seg(bm, (fx - 0.06 * s, -0.14, 0.16), (fx * 0.92 - 0.05 * s, -0.10, 0.78),
                         0.056, 0.046, segs=10, cap_bevel=0.012)
        add_cylinder_seg(bm, (fx + 0.07 * s, -0.12, 0.18), (fx * 0.92 + 0.06 * s, -0.09, 0.74),
                         0.040, 0.035, segs=10, cap_bevel=0.010)
        # Heavy knee joint drum axle
        add_cylinder_seg(bm, (fx * 0.92 - 0.19, 0.05, 0.81), (fx * 0.92 + 0.19, 0.05, 0.81),
                         0.090, 0.090, segs=12, cap_bevel=0.016)
        # Hip gimbal sphere
        add_sphere(bm, (fx * 0.80, 0.0, 1.26), (0.15, 0.15, 0.15), subdivs=2)
        # Waist heavy hydraulic torso pistons (front & rear)
        add_cylinder_seg(bm, (0.26 * s, 0.16, 1.38), (0.38 * s, 0.22, 1.74),
                         0.046, 0.040, segs=10, cap_bevel=0.010)
        add_cylinder_seg(bm, (0.26 * s, -0.18, 1.38), (0.36 * s, -0.22, 1.76),
                         0.048, 0.042, segs=10, cap_bevel=0.010)
        # Curved corrugated hydraulic power hoses looping from waist to torso flanks!
        add_curved_hose(bm,
                        (0.28 * s, -0.10, 1.40),
                        (0.48 * s, -0.06, 1.56),
                        (0.46 * s, 0.06, 1.76),
                        radius=0.036, steps=9, segs=8)
        # Thick reactor power conduit hoses looping from dorsal exhausts to shoulder core bases!
        add_curved_hose(bm,
                        (0.30 * s, -0.36, 2.26),
                        (0.62 * s, -0.34, 2.52),
                        (0.60 * s, -0.12, 2.50),
                        radius=0.038, steps=10, segs=8)
        # Heavy shoulder gimbal drum connecting torso to limb pivot
        add_sphere(bm, (0.76 * s, 0.04, 2.22), (0.17, 0.17, 0.17), subdivs=2)
        # Neck piston struts
        add_cylinder_seg(bm, (0.14 * s, 0.08, 2.38), (0.12 * s, 0.10, 2.56),
                         0.034, 0.028, segs=8, cap_bevel=0.006)
        # Dorsal twin exhaust nozzle pipes
        add_cylinder_seg(bm, (0.32 * s, -0.44, 2.50), (0.38 * s, -0.50, 2.70),
                         0.074, 0.060, segs=10, cap_bevel=0.012)
        # Industrial bolt-head rivets along front chest blast plates (sells 3 m scale!)
        for bz in (1.84, 2.04, 2.24):
            add_cylinder_seg(bm, (0.49 * s, 0.42, bz), (0.51 * s, 0.45, bz),
                             0.022, 0.020, segs=6)

    # Central heavy waist spine drum & chest flank radiator vents
    add_cylinder_seg(bm, (0.0, 0.0, 1.38), (0.0, 0.02, 1.68), 0.19, 0.19, segs=14, cap_bevel=0.02)
    for z_rib in (1.84, 1.94, 2.04, 2.14):
        for s in (-1.0, 1.0):
            add_bevel_box(bm, (0.54 * s, 0.18, z_rib), (0.16, 0.22, 0.034),
                          rot=(0.08, 0.0, -0.30 * s), bevel=0.007)

    return finalize_mesh_obj("grav_behemoth_steel_frame", bm, smooth=False, uv_island_margin=0.02)


# ---------------------------------------------------------------------------
# 3. Fused Anomalous Basalt Rock Growths (Sharp Jagged Spires)
# ---------------------------------------------------------------------------

def build_behemoth_basalt_crust():
    bm = bmesh.new()

    shards = [
        # Jagged spinal basalt ridge erupting out of the dorsal reactor
        ((0.0, -0.44, 2.46), (0.16, 0.18, 0.40), (-0.48, 0.04, 0.10), 1.1),
        ((-0.16, -0.48, 2.20), (0.14, 0.16, 0.32), (-0.58, -0.26, 0.25), 2.3),
        ((0.18, -0.47, 2.12), (0.15, 0.15, 0.30), (-0.52, 0.30, -0.18), 3.7),
        ((0.02, -0.44, 1.84), (0.18, 0.16, 0.26), (-0.38, -0.08, 0.05), 4.9),
        # Shoulder edge basalt horns jutting violently out of pauldrons
        ((-0.90, -0.04, 2.50), (0.15, 0.20, 0.28), (-0.20, -0.56, 0.15), 5.4),
        ((0.88, -0.06, 2.48), (0.14, 0.18, 0.24), (-0.18, 0.50, -0.12), 6.8),
        # Asymmetric flank & leg mineral corruption
        ((-0.60, 0.14, 1.88), (0.13, 0.15, 0.22), (0.16, -0.38, 0.20), 7.5),
        ((0.58, -0.12, 1.76), (0.12, 0.14, 0.20), (-0.18, 0.32, -0.22), 8.2),
        ((-0.56, 0.14, 0.90), (0.11, 0.13, 0.20), (0.22, -0.44, 0.12), 9.6),
        ((0.54, -0.06, 0.62), (0.10, 0.12, 0.18), (-0.18, 0.38, -0.10), 10.4),
    ]
    for pos, rad, rot, sd in shards:
        add_basalt_shard(bm, pos, rad, rot=rot, seed=sd, subdivs=2, jaggedness=0.30)

    return finalize_mesh_obj("grav_behemoth_basalt_crust", bm, smooth=False, uv_island_margin=0.02)


# ---------------------------------------------------------------------------
# 4. Menacing Forward-Bent Hydraulic Siege Arms (`limb_l`, `limb_r`)
# ---------------------------------------------------------------------------

def build_behemoth_arm(name, side_sign):
    """Builds an outward-angled, elbow-bent siege arm around `(0, 0, 0)` shoulder pivot."""
    bm_armor = bmesh.new()
    bm_steel = bmesh.new()
    bm_glow = bmesh.new()
    s = side_sign

    # Upper arm flares slightly outward (+0.12*s) and drops to elbow at (0.16*s, -0.02, -0.50)
    add_bevel_box(bm_armor, (0.09 * s, 0.0, -0.24), (0.30, 0.30, 0.40),
                  rot=(-0.05, -0.18 * s, 0.0), bevel=0.032,
                  taper_top=(1.10, 1.06), taper_bot=(0.86, 0.88))
    add_bevel_box(bm_armor, (0.23 * s, 0.0, -0.22), (0.10, 0.26, 0.34),
                  rot=(-0.05, -0.16 * s, 0.0), bevel=0.018)

    # Twin steel hydraulic upper-arm pistons + elbow drum
    add_cylinder_seg(bm_steel, (0.04 * s, 0.10, -0.04), (0.15 * s, 0.08, -0.50),
                     0.046, 0.042, segs=10, cap_bevel=0.010)
    add_cylinder_seg(bm_steel, (0.04 * s, -0.10, -0.04), (0.15 * s, -0.10, -0.50),
                     0.050, 0.044, segs=10, cap_bevel=0.010)
    # Curved forearm hydraulic feed hose looping past the elbow
    add_curved_hose(bm_steel,
                    (0.16 * s, -0.12, -0.26),
                    (0.28 * s, -0.22, -0.50),
                    (0.24 * s, -0.04, -0.74),
                    radius=0.032, steps=8, segs=8)
    # Elbow axle + joint ball
    add_sphere(bm_steel, (0.16 * s, -0.01, -0.50), (0.14, 0.14, 0.14), subdivs=2)
    add_cylinder_seg(bm_steel, (0.16 * s - 0.16, -0.01, -0.50), (0.16 * s + 0.16, -0.01, -0.50),
                     0.072, 0.072, segs=10, cap_bevel=0.012)

    # Forearm bent menacingly FORWARD (+Y) by ~24 deg for combat-ready silhouette!
    add_bevel_box(bm_armor, (0.18 * s, 0.12, -0.77), (0.36, 0.38, 0.48),
                  rot=(0.38, 0.04 * s, 0.0), bevel=0.038,
                  taper_top=(0.88, 0.90), taper_bot=(1.14, 1.14))
    # Heavy outer armored forearm buckler shield + twin impact fins
    add_bevel_box(bm_armor, (0.35 * s, 0.14, -0.78), (0.11, 0.34, 0.44),
                  rot=(0.38, -0.12 * s, 0.0), bevel=0.022)
    # Asymmetric basalt growth bursting from outer forearm buckler
    add_basalt_shard(bm_armor, (0.39 * s, 0.08, -0.72), (0.10, 0.14, 0.20),
                     rot=(0.15, 0.52 * s, 0.0), seed=12.0 + s * 3.1, subdivs=2, jaggedness=0.28)

    # Wrist hydraulic drive collar + recessed glowing gravity-coil ring
    add_cylinder_seg(bm_steel, (0.18 * s, 0.21, -0.95), (0.18 * s, 0.25, -1.03),
                     0.145, 0.155, segs=12, cap_bevel=0.012)
    add_torus_arc(bm_glow, (0.18 * s, 0.22, -0.98), 0.175, 0.024, 0.0, 2.0 * math.pi,
                  rot=(0.38, 0.0, 0.0), major_segs=14, minor_segs=6, closed=True)

    # Massive Siege Power-Fist pitched forward for ground-slamming!
    add_bevel_box(bm_armor, (0.18 * s, 0.28, -1.14), (0.34, 0.34, 0.30),
                  rot=(0.34, 0.0, 0.0), bevel=0.036,
                  taper_top=(0.94, 0.94), taper_bot=(1.06, 1.04))
    # Heavy inward piston thumb
    add_bevel_box(bm_armor, (0.01 * s, 0.38, -1.14), (0.12, 0.18, 0.16),
                  rot=(0.24, 0.0, 0.25 * s), bevel=0.02)
    # 4 heavy steel knuckle-ram spikes along front/bottom of fist
    for k in range(4):
        kx = (k - 1.5) * 0.080
        add_bevel_box(bm_steel, (0.18 * s + kx, 0.39, -1.23), (0.058, 0.15, 0.13),
                      rot=(0.30, 0.0, 0.0), bevel=0.012,
                      taper_top=(0.92, 0.88), taper_bot=(0.62, 0.68))
    # Glowing gravity-slam palm emitter core
    add_sphere(bm_glow, (0.18 * s, 0.34, -1.25), (0.10, 0.08, 0.055), subdivs=2)

    obj_armor = finalize_mesh_obj(name + "_armor", bm_armor, smooth=False, uv_island_margin=0.02)
    obj_steel = finalize_mesh_obj(name + "_steel", bm_steel, smooth=False, uv_island_margin=0.02)
    obj_glow = finalize_mesh_obj(name + "_coil_glow", bm_glow, smooth=True, uv_island_margin=0.02)
    return obj_armor, obj_steel, obj_glow


# ---------------------------------------------------------------------------
# 5. Twin Exposed Shoulder Plasma Cores + Chest Singularity (`weakpoint_glow`)
# ---------------------------------------------------------------------------

def build_weakpoint_cores(pivot):
    bm = bmesh.new()
    px, py, pz = pivot

    # Twin boiling solar-amber shoulder energy cores at world (+-0.60, +0.04, 2.60)
    for s in (-1.0, 1.0):
        cx = 0.60 * s - px
        cy = 0.04 - py
        cz = 2.60 - pz
        sub = bmesh.new()
        bmesh.ops.create_icosphere(sub, subdivisions=3, radius=0.175)
        for v in sub.verts:
            n = noise.noise(v.co * 8.5 + Vector((s * 4.0, 1.3, 2.7)))
            v.co = v.co * (1.0 + 0.08 * n) + Vector((cx, cy, cz))
        _append_sub(bm, sub)

        # Twin crossed plasma containment rings
        add_torus_arc(bm, (cx, cy, cz), 0.228, 0.019, 0.0, 2.0 * math.pi,
                      rot=(0.48, -0.35 * s, 0.0), major_segs=18, minor_segs=6, closed=True)
        add_torus_arc(bm, (cx, cy, cz), 0.215, 0.014, 0.0, 2.0 * math.pi,
                      rot=(-0.56, 0.42 * s, 0.0), major_segs=18, minor_segs=6, closed=True)

    # Central Chest Singularity Core at world (0.0, +0.40, 2.02)
    rx = 0.0 - px
    ry = 0.40 - py
    rz = 2.02 - pz
    add_sphere(bm, (rx, ry, rz), (0.145, 0.075, 0.145), subdivs=3)
    add_torus_arc(bm, (rx, ry + 0.026, rz), 0.165, 0.018, 0.0, 2.0 * math.pi,
                  rot=(math.pi * 0.5 + 0.10, 0.0, 0.0), major_segs=16, minor_segs=6, closed=True)

    # Dorsal thermal core vents visible from rear
    for vz in (1.92, 2.08, 2.24):
        add_bevel_box(bm, (0.0 - px, -0.50 - py, vz - pz), (0.24, 0.05, 0.052),
                      bevel=0.012)

    return finalize_mesh_obj("grav_behemoth_weakpoint_cores", bm, smooth=True, uv_island_margin=0.02)


# ---------------------------------------------------------------------------
# 6. Recessed Dreadnought Optics Visor Slit (`mob_body` child)
# ---------------------------------------------------------------------------

def build_head_visor():
    bm = bmesh.new()
    # Razor-sharp menacing recessed cyan optics slit tucked under V-brow!
    add_bevel_box(bm, (0.0, 0.275, 2.665), (0.24, 0.045, 0.036),
                  rot=(0.14, 0.0, 0.0), bevel=0.008)
    # Central bright cyclops focus lens + twin flanking sensor dots
    add_sphere(bm, (0.0, 0.292, 2.665), (0.034, 0.024, 0.026), subdivs=2)
    for s in (-1.0, 1.0):
        add_sphere(bm, (0.088 * s, 0.280, 2.668), (0.022, 0.020, 0.018), subdivs=2)
    return finalize_mesh_obj("grav_behemoth_head_visor", bm, smooth=True, uv_island_margin=0.02)


# ---------------------------------------------------------------------------
# 7. Levitating Segmented Gravitational Halo (`grav_halo`)
# ---------------------------------------------------------------------------

def build_grav_halo():
    bm_ring_rock = bmesh.new()
    bm_ring_glow = bmesh.new()

    # Primary cyan gravitational plasma conduit ring + upper harmonic loop
    add_torus_arc(bm_ring_glow, (0.0, 0.0, 0.0), 0.92, 0.026, 0.0, 2.0 * math.pi,
                  major_segs=36, minor_segs=8, closed=True)
    add_torus_arc(bm_ring_glow, (0.0, 0.0, 0.11), 0.70, 0.016, 0.0, 2.0 * math.pi,
                  major_segs=32, minor_segs=6, closed=True)

    # 8 segmented fractured basalt-alloy halo blocks
    for i in range(8):
        a0 = (2.0 * math.pi * i) / 8.0 + 0.09
        a1 = (2.0 * math.pi * (i + 1)) / 8.0 - 0.09
        add_torus_arc(bm_ring_rock, (0.0, 0.0, 0.0), 0.92, 0.052, a0, a1,
                      major_segs=5, minor_segs=6, closed=False)

    # 4 hovering jagged basalt grav-monoliths at cardinal diagonals
    for i in range(4):
        ang = (2.0 * math.pi * i) / 4.0 + math.pi * 0.25
        mx = math.cos(ang) * 1.06
        my = math.sin(ang) * 1.06
        mz = 0.05 * (1.0 if (i % 2 == 0) else -1.0)
        add_basalt_shard(bm_ring_rock, (mx, my, mz), (0.10, 0.10, 0.24),
                         rot=(0.20 * math.sin(ang), -0.20 * math.cos(ang), ang),
                         seed=21.0 + i * 3.7, subdivs=2, jaggedness=0.26)
        add_sphere(bm_ring_glow, (mx, my, mz), (0.062, 0.062, 0.062), subdivs=2)

    obj_rock = finalize_mesh_obj("grav_behemoth_halo_shards", bm_ring_rock, smooth=False, uv_island_margin=0.02)
    obj_glow = finalize_mesh_obj("grav_behemoth_halo_energy", bm_ring_glow, smooth=True, uv_island_margin=0.02)
    return obj_rock, obj_glow


# ---------------------------------------------------------------------------
# Procedural Cycles PBR Shaders (Dark Gunmetal + Hazard Trim + Domain-Warped Basalt)
# ---------------------------------------------------------------------------

def make_weathered_armor_shader(apply_ground_grime=True, apply_hazard_stripes=False):
    """Dark burnt gunmetal armor with chipped bright steel edge-wear, rust, grime, and hazard trim."""
    mat = bpy.data.materials.new("grav_behemoth_armor_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    # Macro painted metal mottling
    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 3.5
    n_macro.inputs["Detail"].default_value = 7.0
    n_macro.inputs["Roughness"].default_value = 0.65
    nt.links.new(tc.outputs["Object"], n_macro.inputs["Vector"])

    # Fine surface corrosion & pitting
    n_micro = nt.nodes.new("ShaderNodeTexNoise")
    n_micro.inputs["Scale"].default_value = 26.0
    n_micro.inputs["Detail"].default_value = 8.0
    nt.links.new(tc.outputs["Object"], n_micro.inputs["Vector"])

    # Deep military charcoal-navy steel (rich dark contrast against glowing cores!)
    base_ramp = nt.nodes.new("ShaderNodeValToRGB")
    base_ramp.color_ramp.elements[0].position = 0.25
    base_ramp.color_ramp.elements[0].color = (0.045, 0.058, 0.082, 1.0)  # burnt charcoal navy
    e_mid = base_ramp.color_ramp.elements.new(0.56)
    e_mid.color = (0.095, 0.118, 0.152, 1.0)                              # dark industrial gunmetal
    base_ramp.color_ramp.elements[1].position = 0.86
    base_ramp.color_ramp.elements[1].color = (0.165, 0.190, 0.228, 1.0)  # worn slate steel
    nt.links.new(n_macro.outputs["Fac"], base_ramp.inputs["Fac"])

    color_curr = base_ramp.outputs["Color"]

    # Optional weathered amber-yellow industrial hazard band across upper chest / pauldron trim
    if apply_hazard_stripes:
        sep = nt.nodes.new("ShaderNodeSeparateXYZ")
        nt.links.new(tc.outputs["Object"], sep.inputs["Vector"])
        # Band around Z = 2.24..2.38 (pauldron & chest collar trim)
        z_band = nt.nodes.new("ShaderNodeValToRGB")
        z_band.color_ramp.elements[0].position = 0.0
        z_band.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
        zb1 = z_band.color_ramp.elements.new(0.76)
        zb1.color = (0.0, 0.0, 0.0, 1.0)
        zb2 = z_band.color_ramp.elements.new(0.775)
        zb2.color = (1.0, 1.0, 1.0, 1.0)
        zb3 = z_band.color_ramp.elements.new(0.835)
        zb3.color = (1.0, 1.0, 1.0, 1.0)
        z_band.color_ramp.elements[1].position = 0.85
        z_band.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)

        # Normalize Z by dividing by 2.9
        z_div = nt.nodes.new("ShaderNodeMath")
        z_div.operation = "DIVIDE"
        z_div.inputs[1].default_value = 2.90
        nt.links.new(sep.outputs["Z"], z_div.inputs[0])
        nt.links.new(z_div.outputs["Value"], z_band.inputs["Fac"])

        # Diagonal caution wave stripes
        wave = nt.nodes.new("ShaderNodeTexWave")
        wave.wave_type = "BANDS"
        wave.bands_direction = "DIAGONAL"
        wave.inputs["Scale"].default_value = 7.5
        wave.inputs["Distortion"].default_value = 0.35
        nt.links.new(tc.outputs["Object"], wave.inputs["Vector"])

        stripe_ramp = nt.nodes.new("ShaderNodeValToRGB")
        stripe_ramp.color_ramp.elements[0].position = 0.44
        stripe_ramp.color_ramp.elements[0].color = (0.03, 0.03, 0.035, 1.0)   # dark caution black
        stripe_ramp.color_ramp.elements[1].position = 0.56
        stripe_ramp.color_ramp.elements[1].color = (0.58, 0.36, 0.05, 1.0)    # weathered ochre yellow
        nt.links.new(wave.outputs["Fac"], stripe_ramp.inputs["Fac"])

        # Chip away paint with noise so stripes look old and battle-worn!
        chip_mask = nt.nodes.new("ShaderNodeValToRGB")
        chip_mask.color_ramp.elements[0].position = 0.38
        chip_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
        chip_mask.color_ramp.elements[1].position = 0.58
        chip_mask.color_ramp.elements[1].color = (0.85, 0.85, 0.85, 1.0)
        nt.links.new(n_micro.outputs["Fac"], chip_mask.inputs["Fac"])

        hz_fac = nt.nodes.new("ShaderNodeMix")
        hz_fac.data_type = "RGBA"
        hz_fac.blend_type = "MULTIPLY"
        hz_fac.inputs["Factor"].default_value = 1.0
        nt.links.new(z_band.outputs["Color"], hz_fac.inputs["A"])
        nt.links.new(chip_mask.outputs["Color"], hz_fac.inputs["B"])

        mix_hz = nt.nodes.new("ShaderNodeMix")
        mix_hz.data_type = "RGBA"
        mix_hz.blend_type = "MIX"
        nt.links.new(hz_fac.outputs["Result"], mix_hz.inputs["Factor"])
        nt.links.new(color_curr, mix_hz.inputs["A"])
        nt.links.new(stripe_ramp.outputs["Color"], mix_hz.inputs["B"])
        color_curr = mix_hz.outputs["Result"]

    # Oxidized rust streaks in pitted spots
    rust_ramp = nt.nodes.new("ShaderNodeValToRGB")
    rust_ramp.color_ramp.elements[0].position = 0.60
    rust_ramp.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    rust_ramp.color_ramp.elements[1].position = 0.82
    rust_ramp.color_ramp.elements[1].color = (0.28, 0.13, 0.05, 1.0)
    nt.links.new(n_micro.outputs["Fac"], rust_ramp.inputs["Fac"])

    mix_rust = nt.nodes.new("ShaderNodeMix")
    mix_rust.data_type = "RGBA"
    mix_rust.blend_type = "MIX"
    mix_rust.inputs["Factor"].default_value = 0.28
    nt.links.new(color_curr, mix_rust.inputs["A"])
    nt.links.new(rust_ramp.outputs["Color"], mix_rust.inputs["B"])

    # Scratched bare-steel bevel highlights via Pointiness
    edge_ramp = nt.nodes.new("ShaderNodeValToRGB")
    edge_ramp.color_ramp.elements[0].position = 0.515
    edge_ramp.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    edge_ramp.color_ramp.elements[1].position = 0.580
    edge_ramp.color_ramp.elements[1].color = (0.50, 0.56, 0.64, 1.0)
    nt.links.new(geom.outputs["Pointiness"], edge_ramp.inputs["Fac"])

    mix_edge = nt.nodes.new("ShaderNodeMix")
    mix_edge.data_type = "RGBA"
    mix_edge.blend_type = "ADD"
    mix_edge.inputs["Factor"].default_value = 0.45
    nt.links.new(mix_rust.outputs["Result"], mix_edge.inputs["A"])
    nt.links.new(edge_ramp.outputs["Color"], mix_edge.inputs["B"])

    # Self-only Cycles AO grounding panel seams & recesses
    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.28

    ao_ramp = nt.nodes.new("ShaderNodeValToRGB")
    ao_ramp.color_ramp.elements[0].position = 0.10
    ao_ramp.color_ramp.elements[0].color = (0.22, 0.24, 0.28, 1.0)
    ao_ramp.color_ramp.elements[1].position = 0.88
    ao_ramp.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(ao.outputs["AO"], ao_ramp.inputs["Fac"])

    mul_ao = nt.nodes.new("ShaderNodeMix")
    mul_ao.data_type = "RGBA"
    mul_ao.blend_type = "MULTIPLY"
    mul_ao.inputs["Factor"].default_value = 0.86
    nt.links.new(mix_edge.outputs["Result"], mul_ao.inputs["A"])
    nt.links.new(ao_ramp.outputs["Color"], mul_ao.inputs["B"])

    albedo_out = mul_ao.outputs["Result"]

    if apply_ground_grime:
        sep2 = nt.nodes.new("ShaderNodeSeparateXYZ")
        nt.links.new(tc.outputs["Object"], sep2.inputs["Vector"])
        z_ramp = nt.nodes.new("ShaderNodeValToRGB")
        z_ramp.color_ramp.elements[0].position = 0.0
        z_ramp.color_ramp.elements[0].color = (0.38, 0.35, 0.31, 1.0)
        z_ramp.color_ramp.elements[1].position = 0.38
        z_ramp.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
        nt.links.new(sep2.outputs["Z"], z_ramp.inputs["Fac"])

        mul_mud = nt.nodes.new("ShaderNodeMix")
        mul_mud.data_type = "RGBA"
        mul_mud.blend_type = "MULTIPLY"
        mul_mud.inputs["Factor"].default_value = 0.55
        nt.links.new(albedo_out, mul_mud.inputs["A"])
        nt.links.new(z_ramp.outputs["Color"], mul_mud.inputs["B"])
        albedo_out = mul_mud.outputs["Result"]

    # Subtle glowing gravitational hairline seams leaking through armor cracks
    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 5.0
    warp.inputs["Detail"].default_value = 5.0
    nt.links.new(tc.outputs["Object"], warp.inputs["Vector"])

    w_sc = nt.nodes.new("ShaderNodeVectorMath")
    w_sc.operation = "SCALE"
    w_sc.inputs["Scale"].default_value = 0.22
    nt.links.new(warp.outputs["Color"], w_sc.inputs[0])

    w_ad = nt.nodes.new("ShaderNodeVectorMath")
    w_ad.operation = "ADD"
    nt.links.new(tc.outputs["Object"], w_ad.inputs[0])
    nt.links.new(w_sc.outputs["Vector"], w_ad.inputs[1])

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 4.8
    nt.links.new(w_ad.outputs["Vector"], vor.inputs["Vector"])

    crack_ramp = nt.nodes.new("ShaderNodeValToRGB")
    crack_ramp.color_ramp.elements[0].position = 0.0
    crack_ramp.color_ramp.elements[0].color = (0.18, 0.72, 1.0, 1.0)
    crack_ramp.color_ramp.elements[1].position = 0.018
    crack_ramp.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], crack_ramp.inputs["Fac"])

    crack_mask = nt.nodes.new("ShaderNodeValToRGB")
    crack_mask.color_ramp.elements[0].position = 0.62
    crack_mask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    crack_mask.color_ramp.elements[1].position = 0.80
    crack_mask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(n_macro.outputs["Fac"], crack_mask.inputs["Fac"])

    crack_mul = nt.nodes.new("ShaderNodeMix")
    crack_mul.data_type = "RGBA"
    crack_mul.blend_type = "MULTIPLY"
    crack_mul.inputs["Factor"].default_value = 1.0
    nt.links.new(crack_ramp.outputs["Color"], crack_mul.inputs["A"])
    nt.links.new(crack_mask.outputs["Color"], crack_mul.inputs["B"])

    nt.links.new(albedo_out, bsdf.inputs["Base Color"])
    nt.links.new(crack_mul.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 0.55
    bsdf.inputs["Roughness"].default_value = 0.44
    bsdf.inputs["Metallic"].default_value = 0.48
    return mat


def make_piston_steel_shader():
    """Oiled machined steel for hydraulics, axles, hoses, and knuckle rams."""
    mat = bpy.data.materials.new("grav_behemoth_steel_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    n = nt.nodes.new("ShaderNodeTexNoise")
    n.inputs["Scale"].default_value = 18.0
    n.inputs["Detail"].default_value = 6.0
    nt.links.new(tc.outputs["Object"], n.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.25
    ramp.color_ramp.elements[0].color = (0.18, 0.20, 0.24, 1.0)
    ramp.color_ramp.elements[1].position = 0.80
    ramp.color_ramp.elements[1].color = (0.44, 0.48, 0.54, 1.0)
    nt.links.new(n.outputs["Fac"], ramp.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.20

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.78
    nt.links.new(ramp.outputs["Color"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    nt.links.new(mul.outputs["Result"], bsdf.inputs["Base Color"])
    bsdf.inputs["Emission Color"].default_value = (0.0, 0.0, 0.0, 1.0)
    bsdf.inputs["Emission Strength"].default_value = 0.0
    bsdf.inputs["Roughness"].default_value = 0.28
    bsdf.inputs["Metallic"].default_value = 0.72
    return mat


def make_anomalous_basalt_shader():
    """Shattered dark obsidian-basalt with domain-warped razor-thin glowing cyan fissures."""
    mat = bpy.data.materials.new("grav_behemoth_basalt_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    n = nt.nodes.new("ShaderNodeTexNoise")
    n.inputs["Scale"].default_value = 6.5
    n.inputs["Detail"].default_value = 8.0
    n.inputs["Roughness"].default_value = 0.72
    nt.links.new(tc.outputs["Object"], n.inputs["Vector"])

    rock_ramp = nt.nodes.new("ShaderNodeValToRGB")
    rock_ramp.color_ramp.elements[0].position = 0.22
    rock_ramp.color_ramp.elements[0].color = (0.025, 0.030, 0.045, 1.0)  # pitch obsidian
    rock_ramp.color_ramp.elements[1].position = 0.80
    rock_ramp.color_ramp.elements[1].color = (0.10, 0.115, 0.16, 1.0)    # dark basalt slate
    nt.links.new(n.outputs["Fac"], rock_ramp.inputs["Fac"])

    # Domain-warped jagged lightning-like gravitational fissures (NOT regular polygons!)
    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 5.4
    warp.inputs["Detail"].default_value = 7.0
    warp.inputs["Roughness"].default_value = 0.68
    nt.links.new(tc.outputs["Object"], warp.inputs["Vector"])

    w_sc = nt.nodes.new("ShaderNodeVectorMath")
    w_sc.operation = "SCALE"
    w_sc.inputs["Scale"].default_value = 0.34
    nt.links.new(warp.outputs["Color"], w_sc.inputs[0])

    w_ad = nt.nodes.new("ShaderNodeVectorMath")
    w_ad.operation = "ADD"
    nt.links.new(tc.outputs["Object"], w_ad.inputs[0])
    nt.links.new(w_sc.outputs["Vector"], w_ad.inputs[1])

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 5.6
    nt.links.new(w_ad.outputs["Vector"], vor.inputs["Vector"])

    # Razor-thin bright cyan fissures masked so only fractured seams glow
    vein = nt.nodes.new("ShaderNodeValToRGB")
    vein.color_ramp.elements[0].position = 0.0
    vein.color_ramp.elements[0].color = (0.45, 0.92, 1.0, 1.0)
    vein.color_ramp.elements[1].position = 0.032
    vein.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], vein.inputs["Fac"])

    vein_mask = nt.nodes.new("ShaderNodeValToRGB")
    vein_mask.color_ramp.elements[0].position = 0.34
    vein_mask.color_ramp.elements[0].color = (0.15, 0.15, 0.15, 1.0)
    vein_mask.color_ramp.elements[1].position = 0.68
    vein_mask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(n.outputs["Fac"], vein_mask.inputs["Fac"])

    vein_final = nt.nodes.new("ShaderNodeMix")
    vein_final.data_type = "RGBA"
    vein_final.blend_type = "MULTIPLY"
    vein_final.inputs["Factor"].default_value = 1.0
    nt.links.new(vein.outputs["Color"], vein_final.inputs["A"])
    nt.links.new(vein_mask.outputs["Color"], vein_final.inputs["B"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.22

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.72
    nt.links.new(rock_ramp.outputs["Color"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    add_v = nt.nodes.new("ShaderNodeMix")
    add_v.data_type = "RGBA"
    add_v.blend_type = "ADD"
    add_v.inputs["Factor"].default_value = 0.70
    nt.links.new(mul.outputs["Result"], add_v.inputs["A"])
    nt.links.new(vein_final.outputs["Result"], add_v.inputs["B"])

    nt.links.new(add_v.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(vein_final.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.15
    bsdf.inputs["Roughness"].default_value = 0.72
    bsdf.inputs["Metallic"].default_value = 0.12
    return mat


def make_plasma_core_shader():
    """Boiling solar-amber plasma weakpoint cores with molten dark magnetic veins."""
    mat = bpy.data.materials.new("grav_behemoth_core_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 5.2
    warp.inputs["Detail"].default_value = 6.0
    nt.links.new(tc.outputs["Object"], warp.inputs["Vector"])

    w_scale = nt.nodes.new("ShaderNodeVectorMath")
    w_scale.operation = "SCALE"
    w_scale.inputs["Scale"].default_value = 0.26
    nt.links.new(warp.outputs["Color"], w_scale.inputs[0])

    w_add = nt.nodes.new("ShaderNodeVectorMath")
    w_add.operation = "ADD"
    nt.links.new(tc.outputs["Object"], w_add.inputs[0])
    nt.links.new(w_scale.outputs["Vector"], w_add.inputs[1])

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 8.2
    nt.links.new(w_add.outputs["Vector"], vor.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.02
    ramp.color_ramp.elements[0].color = (0.32, 0.06, 0.01, 1.0)    # dark molten filament
    e1 = ramp.color_ramp.elements.new(0.15)
    e1.color = (0.98, 0.40, 0.04, 1.0)                              # fiery orange
    e2 = ramp.color_ramp.elements.new(0.38)
    e2.color = (1.0, 0.72, 0.12, 1.0)                               # signature amber-gold
    ramp.color_ramp.elements[1].position = 0.70
    ramp.color_ramp.elements[1].color = (1.0, 0.96, 0.72, 1.0)      # incandescent core
    nt.links.new(vor.outputs["Distance"], ramp.inputs["Fac"])

    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Base Color"])
    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.75
    bsdf.inputs["Roughness"].default_value = 0.12
    bsdf.inputs["Metallic"].default_value = 0.0
    return mat


def bake_clean_maps(obj, proc_mat, final_mat_name, img_size=512,
                    roughness_val=0.44, metallic_val=0.45, emissive_strength=0.6,
                    bake_emit=True):
    """Bakes compact Albedo(+AO) and optional Emissive maps into glTF Principled BSDF."""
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


def make_emissive_mat(name, base_rgba, emit_rgb, emit_strength=2.2, roughness=0.14):
    mat = bpy.data.materials.new(name)
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    bsdf.inputs["Base Color"].default_value = base_rgba
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = 0.0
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
    limb_l.location = (-0.82, 0.04, 2.22)
    limb_l.parent = mob_body

    limb_r = bpy.data.objects.new("limb_r", None)
    bpy.context.collection.objects.link(limb_r)
    limb_r.location = (0.82, 0.04, 2.22)
    limb_r.parent = mob_body

    core_pivot = (0.0, 0.04, 2.52)
    weakpoint_glow = bpy.data.objects.new("weakpoint_glow", None)
    bpy.context.collection.objects.link(weakpoint_glow)
    weakpoint_glow.location = core_pivot
    weakpoint_glow.parent = mob_body

    grav_halo = bpy.data.objects.new("grav_halo", None)
    bpy.context.collection.objects.link(grav_halo)
    grav_halo.location = (0.0, 0.02, 3.12)
    grav_halo.parent = mob_body

    # Build sculpted meshes
    hull_obj = build_behemoth_armor_hull()
    steel_obj = build_behemoth_steel_frame()
    basalt_obj = build_behemoth_basalt_crust()
    visor_obj = build_head_visor()

    arm_l_armor, arm_l_steel, arm_l_glow = build_behemoth_arm("grav_behemoth_arm_l", -1.0)
    arm_r_armor, arm_r_steel, arm_r_glow = build_behemoth_arm("grav_behemoth_arm_r", +1.0)

    cores_obj = build_weakpoint_cores(core_pivot)
    halo_rock_obj, halo_energy_obj = build_grav_halo()

    # Bake Cycles textures (compact 512/256 maps, self-only AO, zero cross-object stains!)
    armor_body_proc = make_weathered_armor_shader(apply_ground_grime=True, apply_hazard_stripes=True)
    armor_arm_proc = make_weathered_armor_shader(apply_ground_grime=False, apply_hazard_stripes=False)
    steel_proc = make_piston_steel_shader()
    basalt_proc = make_anomalous_basalt_shader()
    core_proc = make_plasma_core_shader()

    bake_clean_maps(hull_obj, armor_body_proc, "grav_behemoth_hull_mat",
                    img_size=512, roughness_val=0.44, metallic_val=0.48, emissive_strength=0.55, bake_emit=True)
    bake_clean_maps(steel_obj, steel_proc, "grav_behemoth_steel_mat",
                    img_size=256, roughness_val=0.28, metallic_val=0.72, emissive_strength=0.0, bake_emit=False)
    bake_clean_maps(basalt_obj, basalt_proc, "grav_behemoth_basalt_mat",
                    img_size=256, roughness_val=0.72, metallic_val=0.12, emissive_strength=1.15, bake_emit=True)

    bake_clean_maps(arm_l_armor, armor_arm_proc, "grav_behemoth_arm_l_armor_mat",
                    img_size=256, roughness_val=0.44, metallic_val=0.48, emissive_strength=0.45, bake_emit=True)
    bake_clean_maps(arm_l_steel, steel_proc, "grav_behemoth_arm_l_steel_mat",
                    img_size=128, roughness_val=0.28, metallic_val=0.72, emissive_strength=0.0, bake_emit=False)

    bake_clean_maps(arm_r_armor, armor_arm_proc, "grav_behemoth_arm_r_armor_mat",
                    img_size=256, roughness_val=0.44, metallic_val=0.48, emissive_strength=0.45, bake_emit=True)
    bake_clean_maps(arm_r_steel, steel_proc, "grav_behemoth_arm_r_steel_mat",
                    img_size=128, roughness_val=0.28, metallic_val=0.72, emissive_strength=0.0, bake_emit=False)

    bake_clean_maps(cores_obj, core_proc, "grav_behemoth_weakpoint_mat",
                    img_size=256, roughness_val=0.12, metallic_val=0.0, emissive_strength=1.75, bake_emit=True)
    bake_clean_maps(halo_rock_obj, basalt_proc, "grav_behemoth_halo_rock_mat",
                    img_size=256, roughness_val=0.72, metallic_val=0.12, emissive_strength=1.15, bake_emit=True)

    # Crisp pure emissive materials for visor, wrist coils, and grav halo energy loop
    cyan_mat = make_emissive_mat("grav_behemoth_cyan_energy_mat",
                                 (0.42, 0.88, 1.0, 1.0), (0.36, 0.84, 1.0), emit_strength=2.2)
    halo_energy_mat = make_emissive_mat("grav_behemoth_halo_energy_mat",
                                        (0.45, 0.90, 1.0, 1.0), (0.38, 0.86, 1.0), emit_strength=2.4)
    visor_mat = make_emissive_mat("grav_behemoth_visor_mat",
                                  (0.75, 0.96, 1.0, 1.0), (0.52, 0.90, 1.0), emit_strength=2.8)

    visor_obj.data.materials.append(visor_mat)
    arm_l_glow.data.materials.append(cyan_mat)
    arm_r_glow.data.materials.append(cyan_mat)
    halo_energy_obj.data.materials.append(halo_energy_mat)

    # Parent meshes to articulated pivots
    hull_obj.parent = mob_body
    steel_obj.parent = mob_body
    basalt_obj.parent = mob_body
    visor_obj.parent = mob_body

    arm_l_armor.parent = limb_l
    arm_l_steel.parent = limb_l
    arm_l_glow.parent = limb_l

    arm_r_armor.parent = limb_r
    arm_r_steel.parent = limb_r
    arm_r_glow.parent = limb_r

    cores_obj.parent = weakpoint_glow
    halo_rock_obj.parent = grav_halo
    halo_energy_obj.parent = grav_halo

    all_objs = [
        hull_obj, steel_obj, basalt_obj, visor_obj,
        arm_l_armor, arm_l_steel, arm_l_glow,
        arm_r_armor, arm_r_steel, arm_r_glow,
        cores_obj, halo_rock_obj, halo_energy_obj,
    ]
    total_tris = 0
    for o in all_objs:
        o.data.validate(verbose=False)
        tris = sum(max(0, len(p.vertices) - 2) for p in o.data.polygons)
        total_tris += tris
        print(f"[build_grav_behemoth_glb] {o.name}: {tris} tris")
    print(f"[build_grav_behemoth_glb] TOTAL TRIS = {total_tris}")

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
        export_image_quality=80,
        export_draco_mesh_compression_enable=False,
    )
    sz = os.path.getsize(out_path)
    print(f"[build_grav_behemoth_glb] Exported {out_path} ({sz / 1024.0:.1f} KiB)")


if __name__ == "__main__":
    main()
