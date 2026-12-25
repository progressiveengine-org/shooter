# SPDX-License-Identifier: AGPL-3.0-only
"""
Clean-room Blender 5.3 organic Voxel-Remesh + fractured concrete + crystal-core
sculptor and Cycles PBR baker for the Step-16 `ANOMALY LAIR` destructible hive
(`assets/models/mobs/anomaly_lair.glb`).

Sculpts a grounded, menacing bio-mineral anomaly nest erupting straight through
shattered industrial concrete slabs:
  - `lair_mound`    : Voxel-remeshed dark necrotic biomass crater + 7 sprawling
                      floor roots + 7 upturned fractured concrete slabs with
                      twisted rusty rebar rods (`R ~1.65 m, Z: 0.00..1.10 m`)
  - `lair_ribs`     : 9 sweeping, curved bone-chitin containment talons arching
                      upward and inward around the floating crystal heart
  - `lair_core`     : Levitating multi-faceted alien crystal heart spire +
                      satellite crystal needles + tilted containment rings +
                      floating crown shards (pivoted at `(0, 0, 1.38)`)
  - `lair_tendrils` : 7 sinuous climbing bio-vascular filaments + 6 nestled
                      glowing spore-cocoon egg pods around the crater folds

Dynamic Color Tinting:
  - `lair_core` and `lair_tendrils` bake crisp internal fracture/vein patterns
    with neutral-bright emissive luminance so `Mob3DRenderer` can tint each
    live lair to its `primary_kind` and `secondary_kind` signature colors
    (toxic green, electric blue, kinetic violet, psionic magenta, or amber)
    while retaining vivid internal crystal detail.

Coordinate convention:
  - Blender Z-up (+Y forward, +Z up, concrete base flat at Z = 0, total height
    ~2.55 m) -> glTF Y-up (-Z forward, +Y up), matching `Mob3DRenderer`.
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
    return os.path.abspath("assets/models/mobs/anomaly_lair.glb")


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
    tmp = bpy.data.meshes.new("_tmp_lair")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def add_ellipsoid(bm, center, radii, rot=(0.0, 0.0, 0.0), subdivs=3):
    sub = bmesh.new()
    bmesh.ops.create_icosphere(sub, subdivisions=subdivs, radius=1.0)
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    rx, ry, rz = radii
    for v in sub.verts:
        local = Vector((v.co.x * rx, v.co.y * ry, v.co.z * rz))
        v.co = (rm @ local) + c
    _append_sub(bm, sub)


def add_curved_tube(bm, pts, radii, segs=10, cap_start=True, cap_end=True,
                    ridge_amp=0.0, ridge_freq=3.0):
    """Appends an organic tapered tube along a polyline `pts` with per-point `radii`."""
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
        r = max(0.004, radii[i])
        ring = []
        for j in range(segs):
            ang = (2.0 * math.pi * j) / segs
            mod = 1.0 + ridge_amp * math.cos(ang * ridge_freq)
            pos = pt + (x_dir * math.cos(ang) + y_dir * math.sin(ang)) * (r * mod)
            ring.append(sub.verts.new(pos))
        rings.append(ring)

    for i in range(n_pts - 1):
        ra = rings[i]
        rb = rings[i + 1]
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))

    if cap_start:
        v0 = sub.verts.new(vecs[0] - (vecs[1] - vecs[0]).normalized() * (radii[0] * 0.45))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((v0, rings[0][jn], rings[0][j]))
    if cap_end:
        v1 = sub.verts.new(vecs[-1] + (vecs[-1] - vecs[-2]).normalized() * (radii[-1] * 0.75))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((rings[-1][j], rings[-1][jn], v1))

    _append_sub(bm, sub)


def add_crystal_prism(bm, base, tip, r_mid, sides=6, mid_t=0.45,
                      bottom_taper=0.25, seed=0.0):
    """Appends a sharp, asymmetric double-terminated alien crystal spire."""
    a = Vector(base)
    b = Vector(tip)
    axis = b - a
    length = axis.length
    if length < 1e-4:
        return
    z_dir = axis.normalized()
    ref = Vector((1.0, 0.0, 0.0)) if abs(z_dir.x) < 0.85 else Vector((0.0, 1.0, 0.0))
    x_dir = ref.cross(z_dir).normalized()
    y_dir = z_dir.cross(x_dir).normalized()

    sub = bmesh.new()
    # Profile rings: narrow base -> swollen lower waist -> shoulder -> faceted crown -> razor tip
    t_prof = [
        (0.08, r_mid * bottom_taper),
        (mid_t, r_mid),
        (0.76, r_mid * 0.78),
        (0.90, r_mid * 0.34),
    ]
    # Per-side subtle organic asymmetry so crystal looks naturally grown, not machined
    side_scale = [
        1.0 + 0.16 * math.sin(seed * 2.1 + j * 1.9) + 0.10 * math.cos(seed + j * 3.1)
        for j in range(sides)
    ]

    rings = []
    for t, r in t_prof:
        c = a.lerp(b, t)
        ring = []
        for j in range(sides):
            ang = (2.0 * math.pi * j) / sides + seed * 0.35
            rr = r * side_scale[j]
            pos = c + (x_dir * math.cos(ang) + y_dir * math.sin(ang)) * rr
            ring.append(sub.verts.new(pos))
        rings.append(ring)

    v_bot = sub.verts.new(a)
    v_top = sub.verts.new(b)

    for j in range(sides):
        jn = (j + 1) % sides
        sub.faces.new((v_bot, rings[0][jn], rings[0][j]))
    for i in range(len(rings) - 1):
        ra = rings[i]
        rb = rings[i + 1]
        for j in range(sides):
            jn = (j + 1) % sides
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))
    for j in range(sides):
        jn = (j + 1) % sides
        sub.faces.new((rings[-1][j], rings[-1][jn], v_top))

    _append_sub(bm, sub)


def add_torus_ring(bm, center, major_r, minor_r, rot=(0.0, 0.0, 0.0),
                   major_segs=28, minor_segs=6):
    sub = bmesh.new()
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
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
            ring.append(sub.verts.new((rm @ local) + c))
        rings.append(ring)

    for i in range(major_segs):
        ra = rings[i]
        rb = rings[(i + 1) % major_segs]
        for j in range(minor_segs):
            jn = (j + 1) % minor_segs
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))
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
# 1. Organic Voxel-Remeshed Hive Crater Mound & Sprawling Roots (`lair_mound`)
# ---------------------------------------------------------------------------

def build_lair_biomass_mound():
    bm = bmesh.new()

    # Core sunken hive caldera: thick ring of fleshy mounds leaving an open throat at center!
    for i in range(10):
        ang = (2.0 * math.pi * i) / 10.0
        r_ring = 0.72 + 0.10 * math.sin(i * 2.3)
        z_h = 0.34 + 0.14 * math.cos(i * 1.7)
        add_ellipsoid(
            bm,
            (math.cos(ang) * r_ring, math.sin(ang) * r_ring, z_h),
            (0.46, 0.42, 0.36 + 0.08 * math.sin(i * 2.7)),
            rot=(0.25 * math.sin(ang), -0.25 * math.cos(ang), ang),
            subdivs=3,
        )

    # Central dark recessed floor plate plugging the bottom of the crater throat cleanly
    add_ellipsoid(bm, (0.0, 0.0, 0.16), (0.86, 0.86, 0.22), subdivs=3)

    # 7 heavy gnarled organic roots crawling outward across the garage floor (Z = 0)
    for i in range(7):
        base_ang = (2.0 * math.pi * i) / 7.0 + 0.22
        pts = []
        rads = []
        steps = 8
        for s in range(steps):
            t = s / (steps - 1)
            ang = base_ang + 0.24 * math.sin(t * math.pi * 1.4 + i)
            dist = 0.52 + t * (1.12 + 0.16 * math.sin(i * 1.9))
            # Arches out of the caldera wall, then grips tightly down onto Z = 0.04
            z = 0.46 * ((1.0 - t) ** 1.45) + 0.08 * math.sin(t * math.pi) + 0.03
            pts.append((math.cos(ang) * dist, math.sin(ang) * dist, z))
            rads.append(0.24 * (1.0 - 0.74 * t))
        add_curved_tube(bm, pts, rads, segs=10, cap_start=True, cap_end=True)

        # Secondary forked root-branch gripping sideways
        fork_pts = []
        fork_rads = []
        for s in range(5):
            t = s / 4.0
            ang = base_ang + (0.38 if i % 2 == 0 else -0.38) * t
            dist = 0.96 + t * 0.54
            z = 0.20 * (1.0 - t) + 0.03
            fork_pts.append((math.cos(ang) * dist, math.sin(ang) * dist, z))
            fork_rads.append(0.13 * (1.0 - 0.72 * t))
        add_curved_tube(bm, fork_pts, fork_rads, segs=8, cap_start=True, cap_end=True)

    # Raised upper rim collar folds cradling the crystal throat
    for i in range(6):
        ang = (2.0 * math.pi * i) / 6.0 + 0.5
        add_ellipsoid(
            bm,
            (math.cos(ang) * 0.62, math.sin(ang) * 0.62, 0.64 + 0.08 * math.cos(i * 2.1)),
            (0.26, 0.22, 0.26),
            rot=(0.35 * math.sin(ang), -0.35 * math.cos(ang), ang),
            subdivs=2,
        )

    # Convert to Blender object and Voxel-Remesh into one continuous organic biomass!
    mesh = bpy.data.meshes.new("lair_biomass_raw")
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new("lair_biomass_mound", mesh)
    bpy.context.collection.objects.link(obj)

    bpy.ops.object.select_all(action="DESELECT")
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)

    rem = obj.modifiers.new("VoxelRemesh", "REMESH")
    rem.mode = "VOXEL"
    rem.voxel_size = 0.032
    rem.adaptivity = 0.0
    rem.use_smooth_shade = True
    bpy.ops.object.modifier_apply(modifier="VoxelRemesh")

    sm = obj.modifiers.new("Smooth", "SMOOTH")
    sm.factor = 0.55
    sm.iterations = 4
    bpy.ops.object.modifier_apply(modifier="Smooth")

    # Organic sinew / pitted biomass micro-sculpt + crisp flat floor clamp at Z >= 0.0!
    m = obj.data
    for v in m.vertices:
        co = v.co
        n1 = noise.noise(co * 2.8 + Vector((1.7, -2.3, 0.9)))
        n2 = noise.noise(co * 7.2 + Vector((-3.1, 1.4, 2.6)))
        # Keep the bottom grounded cleanly at Z = 0.0 without floating gaps
        if co.z < 0.02:
            co.z = 0.0
        else:
            bump = 0.042 * n1 + 0.016 * n2
            v.co = co + v.normal * bump
            if v.co.z < 0.0:
                v.co.z = 0.0

    # Clean decimate to crisp game-ready ~5,500 tris
    dec = obj.modifiers.new("Decimate", "DECIMATE")
    dec.ratio = 0.22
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


# ---------------------------------------------------------------------------
# 2. Shattered Upturned Concrete Floor Slabs & Rusty Rebar (`lair_mound`)
# ---------------------------------------------------------------------------

def build_shattered_concrete_and_rebar():
    bm_conc = bmesh.new()
    bm_rebar = bmesh.new()

    # 7 fractured concrete floor slabs thrust upward around the erupting anomaly crater!
    slab_count = 7
    for i in range(slab_count):
        ang = (2.0 * math.pi * i) / slab_count + 0.15 * math.sin(i * 2.5)
        dist = 1.18 + 0.16 * math.cos(i * 1.9)
        tilt = 0.42 + 0.22 * math.sin(i * 2.2)  # upturned away from center
        sx = 0.56 + 0.16 * math.cos(i * 3.1)
        sy = 0.48 + 0.14 * math.sin(i * 2.7)
        sz = 0.14 + 0.04 * (i % 2)

        sub = bmesh.new()
        bmesh.ops.create_cube(sub, size=1.0)
        bmesh.ops.subdivide_edges(sub, edges=list(sub.edges), cuts=2, use_grid_fill=True)
        for v in sub.verts:
            p = Vector((v.co.x * sx, v.co.y * sy, v.co.z * sz))
            # Jagged broken fracture planes on slab perimeter
            edge_w = max(abs(v.co.x), abs(v.co.y))
            n = noise.noise(p * 4.5 + Vector((i * 3.7, -i * 1.9, 0.8)))
            p.x += 0.09 * n * edge_w
            p.y += 0.09 * n * edge_w
            p.z += 0.03 * n
            v.co = p

        # Rotate outward away from origin and seat into floor
        rot_z = Euler((0.0, 0.0, ang), "XYZ").to_matrix().to_4x4()
        rot_tilt = Euler((0.0, -tilt, 0.0), "XYZ").to_matrix().to_4x4()
        mat = rot_z @ rot_tilt
        cx = math.cos(ang) * dist
        cy = math.sin(ang) * dist
        cz = 0.16 + 0.08 * math.sin(tilt)
        for v in sub.verts:
            w = (mat @ v.co) + Vector((cx, cy, cz))
            if w.z < 0.0:
                w.z = 0.0
            v.co = w
        _append_sub(bm_conc, sub)

        # 1-2 thick twisted rusty steel rebar rods jutting visibly out of each shattered concrete slab!
        rebar_n = 2 if (i % 2 == 0) else 1
        for k in range(rebar_n):
            side = (k - 0.5) * 0.20
            base_local = Vector((-0.14, side, 0.02))
            mid_local = Vector((-0.44, side + 0.07 * math.sin(i + k), 0.18))
            tip_local = Vector((-0.70, side - 0.10 * math.cos(i + k), 0.36 + 0.08 * k))
            p0 = (mat @ base_local) + Vector((cx, cy, cz))
            p1 = (mat @ mid_local) + Vector((cx, cy, cz))
            p2 = (mat @ tip_local) + Vector((cx, cy, cz))
            add_curved_tube(bm_rebar, [p0, p1, p2], [0.024, 0.022, 0.018], segs=7)

    # Extra jagged flattened concrete rubble slabs scattered around the roots
    for i in range(8):
        ang = (2.0 * math.pi * i) / 8.0 + 0.42
        dist = 1.46 + 0.16 * math.sin(i * 2.9)
        sub = bmesh.new()
        bmesh.ops.create_cube(sub, size=1.0)
        bmesh.ops.subdivide_edges(sub, edges=list(sub.edges), cuts=1, use_grid_fill=True)
        rx = 0.22 + 0.07 * (i % 3)
        ry = 0.17 + 0.06 * ((i + 1) % 3)
        rz = 0.065 + 0.025 * (i % 2)
        rm = Euler((0.18 * math.sin(i), 0.22 * math.cos(i), ang + 0.5), "XYZ").to_matrix().to_4x4()
        for v in sub.verts:
            n = noise.noise(v.co * 3.5 + Vector((i * 2.1, 0.7, -i)))
            local = Vector((v.co.x * rx * (1.0 + 0.28 * n),
                            v.co.y * ry * (1.0 + 0.28 * n),
                            v.co.z * rz * (1.0 + 0.20 * n)))
            w = (rm @ local) + Vector((math.cos(ang) * dist, math.sin(ang) * dist, rz * 0.55))
            w.z = max(0.0, w.z)
            v.co = w
        _append_sub(bm_conc, sub)

    obj_conc = finalize_mesh_obj("lair_shattered_concrete", bm_conc, smooth=False, uv_island_margin=0.02)
    obj_rebar = finalize_mesh_obj("lair_rusted_rebar", bm_rebar, smooth=False, uv_island_margin=0.02)
    return obj_conc, obj_rebar


# ---------------------------------------------------------------------------
# 3. 9 Sweeping Curved Bone-Chitin Containment Ribs (`lair_ribs`)
# ---------------------------------------------------------------------------

def build_lair_chitin_ribs():
    bm = bmesh.new()
    rib_count = 9
    for i in range(rib_count):
        ang = (2.0 * math.pi * i) / rib_count + 0.08 * math.sin(i * 3.1)
        ca, sa = math.cos(ang), math.sin(ang)
        tx, ty = -sa, ca  # tangent for organic side-twist

        height_var = 1.88 + 0.34 * math.cos(i * 2.0)
        pts = []
        rads = []
        steps = 16
        for s in range(steps):
            t = s / (steps - 1)
            # Sweeps outward from crater wall, bows wide at mid-height, then hooks INWARD like a ribcage claw!
            radial = 0.76 + 0.44 * math.sin(t * math.pi * 0.85) - 0.32 * (t ** 2.2)
            swirl = 0.14 * math.sin(t * math.pi) * (1.0 if i % 2 == 0 else -1.0)
            z = 0.22 + t * height_var
            px = ca * radial + tx * swirl
            py = sa * radial + ty * swirl
            pts.append((px, py, z))
            # Thick armored root base tapering smoothly to a razor-sharp talon tip
            r = 0.125 * ((1.0 - t) ** 0.78) + 0.012
            rads.append(r)

        add_curved_tube(bm, pts, rads, segs=10, cap_start=True, cap_end=True,
                        ridge_amp=0.22, ridge_freq=3.0)

        # Small secondary dorsal bone spur jutting off outer elbow of every rib
        mid_pt = Vector(pts[7])
        spur_tip = mid_pt + Vector((ca * 0.24, sa * 0.24, 0.22))
        add_curved_tube(bm, [mid_pt, mid_pt.lerp(spur_tip, 0.55), spur_tip],
                        [0.052, 0.032, 0.008], segs=7)

    return finalize_mesh_obj("lair_chitin_ribs", bm, smooth=True, uv_island_margin=0.018)


# ---------------------------------------------------------------------------
# 4. Levitating Multi-Faceted Alien Crystal Heart (`lair_core`)
# ---------------------------------------------------------------------------

def build_lair_crystal_core(pivot):
    bm = bmesh.new()
    px, py, pz = pivot

    # Towering central double-terminated crystal spire (world Z = 0.72..2.36 m)
    add_crystal_prism(
        bm,
        (0.0 - px, 0.0 - py, 0.72 - pz),
        (0.0 - px, 0.0 - py, 2.38 - pz),
        r_mid=0.36,
        sides=7,
        mid_t=0.44,
        bottom_taper=0.22,
        seed=1.3,
    )

    # 5 angled faceted satellite crystal needles erupting asymmetrically from the heart
    for i in range(5):
        ang = (2.0 * math.pi * i) / 5.0 + 0.35
        ca, sa = math.cos(ang), math.sin(ang)
        z0 = 0.96 + 0.14 * math.sin(i * 2.1)
        z1 = 1.92 + 0.24 * math.cos(i * 1.8)
        r_out = 0.42 + 0.10 * math.sin(i * 3.0)
        add_crystal_prism(
            bm,
            (ca * 0.10 - px, sa * 0.10 - py, z0 - pz),
            (ca * r_out - px, sa * r_out - py, z1 - pz),
            r_mid=0.145 + 0.025 * (i % 2),
            sides=6,
            mid_t=0.42,
            bottom_taper=0.35,
            seed=4.0 + i * 2.3,
        )

    # Twin tilted glowing energy containment rings orbiting the floating crystal waist
    add_torus_ring(bm, (0.0 - px, 0.0 - py, 1.40 - pz), 0.62, 0.024,
                   rot=(0.34, 0.18, 0.0), major_segs=32, minor_segs=6)
    add_torus_ring(bm, (0.0 - px, 0.0 - py, 1.56 - pz), 0.50, 0.016,
                   rot=(-0.44, -0.26, 0.5), major_segs=28, minor_segs=6)

    # 4 hovering micro-crystal crown shards levitating cleanly above/around the core
    for i in range(4):
        ang = (2.0 * math.pi * i) / 4.0 + 0.6
        ca, sa = math.cos(ang), math.sin(ang)
        cz = 2.08 + 0.16 * (i % 2)
        add_crystal_prism(
            bm,
            (ca * 0.48 - px, sa * 0.48 - py, cz - 0.18 - pz),
            (ca * 0.54 - px, sa * 0.54 - py, cz + 0.24 - pz),
            r_mid=0.068,
            sides=5,
            mid_t=0.45,
            bottom_taper=0.25,
            seed=11.0 + i * 1.9,
        )

    return finalize_mesh_obj("lair_crystal_core", bm, smooth=False, uv_island_margin=0.02)


# ---------------------------------------------------------------------------
# 5. Glowing Bio-Vascular Energy Tendrils & Spore Egg Pods (`lair_tendrils`)
# ---------------------------------------------------------------------------

def build_lair_tendrils_and_pods():
    bm = bmesh.new()

    # 7 glowing sinuous energy-vascular filaments climbing out of the roots up toward the core
    for i in range(7):
        base_ang = (2.0 * math.pi * i) / 7.0 + 0.55
        pts = []
        rads = []
        steps = 22
        for s in range(steps):
            t = s / (steps - 1)
            ang = base_ang + 0.55 * math.sin(t * math.pi * 1.6 + i)
            rad = 1.24 * (1.0 - 0.62 * t) + 0.10 * math.sin(t * math.pi * 2.0)
            z = 0.08 + 1.60 * (t ** 1.15)
            pts.append((math.cos(ang) * rad, math.sin(ang) * rad, z))
            rads.append(0.044 * (1.0 - 0.68 * t) + 0.010)
        add_curved_tube(bm, pts, rads, segs=9, cap_start=True, cap_end=True)

    # 6 nestled glowing teardrop bio-cocoon spore pods tucked into the crater folds
    for i in range(6):
        ang = (2.0 * math.pi * i) / 6.0 + 0.28
        r = 0.92 + 0.12 * math.sin(i * 2.4)
        z = 0.34 + 0.08 * math.cos(i * 1.9)
        sub = bmesh.new()
        bmesh.ops.create_icosphere(sub, subdivisions=2, radius=1.0)
        rx = 0.145 + 0.025 * (i % 2)
        rz = 0.21 + 0.03 * ((i + 1) % 2)
        rm = Euler((0.28 * math.sin(ang), -0.28 * math.cos(ang), ang), "XYZ").to_matrix().to_4x4()
        c = Vector((math.cos(ang) * r, math.sin(ang) * r, z))
        for v in sub.verts:
            # Teardrop taper toward the top
            tap = max(0.35, 1.0 - 0.38 * max(0.0, v.co.z))
            n = noise.noise(v.co * 3.5 + Vector((i * 2.0, 1.1, 0.4)))
            local = Vector((v.co.x * rx * tap * (1.0 + 0.08 * n),
                            v.co.y * rx * tap * (1.0 + 0.08 * n),
                            v.co.z * rz * (1.0 + 0.08 * n)))
            v.co = (rm @ local) + c
        _append_sub(bm, sub)

    return finalize_mesh_obj("lair_tendrils_and_pods", bm, smooth=True, uv_island_margin=0.02)


# ---------------------------------------------------------------------------
# Procedural Cycles PBR Shaders (Self-Only AO, Sharp Material Contrast!)
# ---------------------------------------------------------------------------

def make_biomass_shader():
    """Dark charred plum-obsidian alien hive tissue with pitted pores and subtle pulsing veins."""
    mat = bpy.data.materials.new("lair_biomass_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 3.2
    n_macro.inputs["Detail"].default_value = 8.0
    n_macro.inputs["Roughness"].default_value = 0.66
    nt.links.new(tc.outputs["Object"], n_macro.inputs["Vector"])

    # Organic pitted flesh cells via Voronoi
    vor_cell = nt.nodes.new("ShaderNodeTexVoronoi")
    vor_cell.feature = "F1"
    vor_cell.inputs["Scale"].default_value = 7.5
    nt.links.new(tc.outputs["Object"], vor_cell.inputs["Vector"])

    flesh_ramp = nt.nodes.new("ShaderNodeValToRGB")
    flesh_ramp.color_ramp.elements[0].position = 0.22
    flesh_ramp.color_ramp.elements[0].color = (0.018, 0.012, 0.028, 1.0)  # deep charred violet-black
    e_mid = flesh_ramp.color_ramp.elements.new(0.55)
    e_mid.color = (0.055, 0.036, 0.078, 1.0)                              # dark sinister plum flesh
    flesh_ramp.color_ramp.elements[1].position = 0.85
    flesh_ramp.color_ramp.elements[1].color = (0.115, 0.078, 0.145, 1.0)  # bruised sinew ridge
    nt.links.new(n_macro.outputs["Fac"], flesh_ramp.inputs["Fac"])

    # Darken pore pits gently
    pit_ramp = nt.nodes.new("ShaderNodeValToRGB")
    pit_ramp.color_ramp.elements[0].position = 0.05
    pit_ramp.color_ramp.elements[0].color = (0.45, 0.42, 0.52, 1.0)
    pit_ramp.color_ramp.elements[1].position = 0.48
    pit_ramp.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(vor_cell.outputs["Distance"], pit_ramp.inputs["Fac"])

    mix_pit = nt.nodes.new("ShaderNodeMix")
    mix_pit.data_type = "RGBA"
    mix_pit.blend_type = "MULTIPLY"
    mix_pit.inputs["Factor"].default_value = 0.65
    nt.links.new(flesh_ramp.outputs["Color"], mix_pit.inputs["A"])
    nt.links.new(pit_ramp.outputs["Color"], mix_pit.inputs["B"])

    # Self-only Cycles AO grounding root folds and caldera throat
    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.35

    ao_ramp = nt.nodes.new("ShaderNodeValToRGB")
    ao_ramp.color_ramp.elements[0].position = 0.12
    ao_ramp.color_ramp.elements[0].color = (0.20, 0.18, 0.26, 1.0)
    ao_ramp.color_ramp.elements[1].position = 0.88
    ao_ramp.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(ao.outputs["AO"], ao_ramp.inputs["Fac"])

    mul_ao = nt.nodes.new("ShaderNodeMix")
    mul_ao.data_type = "RGBA"
    mul_ao.blend_type = "MULTIPLY"
    mul_ao.inputs["Factor"].default_value = 0.84
    nt.links.new(mix_pit.outputs["Result"], mul_ao.inputs["A"])
    nt.links.new(ao_ramp.outputs["Color"], mul_ao.inputs["B"])

    # Faint glowing domain-warped anomaly veins creeping up the biomass mound
    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 4.2
    warp.inputs["Detail"].default_value = 5.0
    nt.links.new(tc.outputs["Object"], warp.inputs["Vector"])

    w_sc = nt.nodes.new("ShaderNodeVectorMath")
    w_sc.operation = "SCALE"
    w_sc.inputs["Scale"].default_value = 0.28
    nt.links.new(warp.outputs["Color"], w_sc.inputs[0])

    w_ad = nt.nodes.new("ShaderNodeVectorMath")
    w_ad.operation = "ADD"
    nt.links.new(tc.outputs["Object"], w_ad.inputs[0])
    nt.links.new(w_sc.outputs["Vector"], w_ad.inputs[1])

    vor_v = nt.nodes.new("ShaderNodeTexVoronoi")
    vor_v.feature = "DISTANCE_TO_EDGE"
    vor_v.inputs["Scale"].default_value = 4.6
    nt.links.new(w_ad.outputs["Vector"], vor_v.inputs["Vector"])

    vein = nt.nodes.new("ShaderNodeValToRGB")
    vein.color_ramp.elements[0].position = 0.0
    vein.color_ramp.elements[0].color = (0.36, 0.78, 1.0, 1.0)
    vein.color_ramp.elements[1].position = 0.032
    vein.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor_v.outputs["Distance"], vein.inputs["Fac"])

    vmask = nt.nodes.new("ShaderNodeValToRGB")
    vmask.color_ramp.elements[0].position = 0.52
    vmask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    vmask.color_ramp.elements[1].position = 0.76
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
    add_v.inputs["Factor"].default_value = 0.45
    nt.links.new(mul_ao.outputs["Result"], add_v.inputs["A"])
    nt.links.new(vein_m.outputs["Result"], add_v.inputs["B"])

    nt.links.new(add_v.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(vein_m.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 0.72
    bsdf.inputs["Roughness"].default_value = 0.56
    bsdf.inputs["Metallic"].default_value = 0.04
    return mat


def make_concrete_shader():
    """Gritty weathered dark-gray industrial garage concrete with dusty fractured edges."""
    mat = bpy.data.materials.new("lair_concrete_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    n = nt.nodes.new("ShaderNodeTexNoise")
    n.inputs["Scale"].default_value = 9.0
    n.inputs["Detail"].default_value = 8.0
    n.inputs["Roughness"].default_value = 0.72
    nt.links.new(tc.outputs["Object"], n.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.25
    ramp.color_ramp.elements[0].color = (0.055, 0.058, 0.062, 1.0)
    ramp.color_ramp.elements[1].position = 0.80
    ramp.color_ramp.elements[1].color = (0.145, 0.148, 0.152, 1.0)
    nt.links.new(n.outputs["Fac"], ramp.inputs["Fac"])

    # Subtle dusty chipped concrete edges via Pointiness
    edge = nt.nodes.new("ShaderNodeValToRGB")
    edge.color_ramp.elements[0].position = 0.520
    edge.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    edge.color_ramp.elements[1].position = 0.585
    edge.color_ramp.elements[1].color = (0.14, 0.135, 0.13, 1.0)
    nt.links.new(geom.outputs["Pointiness"], edge.inputs["Fac"])

    add_e = nt.nodes.new("ShaderNodeMix")
    add_e.data_type = "RGBA"
    add_e.blend_type = "ADD"
    add_e.inputs["Factor"].default_value = 0.40
    nt.links.new(ramp.outputs["Color"], add_e.inputs["A"])
    nt.links.new(edge.outputs["Color"], add_e.inputs["B"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.28

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.82
    nt.links.new(add_e.outputs["Result"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    nt.links.new(mul.outputs["Result"], bsdf.inputs["Base Color"])
    bsdf.inputs["Roughness"].default_value = 0.90
    bsdf.inputs["Metallic"].default_value = 0.0
    return mat


def make_chitin_ribs_shader():
    """Dark glossy charred obsidian-chitin talons with subtle pale bone-ash tip highlights."""
    mat = bpy.data.materials.new("lair_chitin_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(tc.outputs["Object"], sep.inputs["Vector"])

    n = nt.nodes.new("ShaderNodeTexNoise")
    n.inputs["Scale"].default_value = 7.5
    n.inputs["Detail"].default_value = 7.0
    nt.links.new(tc.outputs["Object"], n.inputs["Vector"])

    # Dark charred obsidian root lightening cleanly toward the bone-ash claw tips
    z_div = nt.nodes.new("ShaderNodeMath")
    z_div.operation = "DIVIDE"
    z_div.inputs[1].default_value = 2.15
    nt.links.new(sep.outputs["Z"], z_div.inputs[0])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.14
    ramp.color_ramp.elements[0].color = (0.020, 0.016, 0.032, 1.0)    # pitch obsidian root
    e1 = ramp.color_ramp.elements.new(0.58)
    e1.color = (0.068, 0.052, 0.100, 1.0)                              # dark striated chitin
    ramp.color_ramp.elements[1].position = 0.94
    ramp.color_ramp.elements[1].color = (0.165, 0.142, 0.210, 1.0)     # weathered bone-ash tips
    nt.links.new(z_div.outputs["Value"], ramp.inputs["Fac"])

    edge = nt.nodes.new("ShaderNodeValToRGB")
    edge.color_ramp.elements[0].position = 0.520
    edge.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    edge.color_ramp.elements[1].position = 0.585
    edge.color_ramp.elements[1].color = (0.18, 0.16, 0.24, 1.0)
    nt.links.new(geom.outputs["Pointiness"], edge.inputs["Fac"])

    add_e = nt.nodes.new("ShaderNodeMix")
    add_e.data_type = "RGBA"
    add_e.blend_type = "ADD"
    add_e.inputs["Factor"].default_value = 0.45
    nt.links.new(ramp.outputs["Color"], add_e.inputs["A"])
    nt.links.new(edge.outputs["Color"], add_e.inputs["B"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.28

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.80
    nt.links.new(add_e.outputs["Result"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    nt.links.new(mul.outputs["Result"], bsdf.inputs["Base Color"])
    bsdf.inputs["Roughness"].default_value = 0.28
    bsdf.inputs["Metallic"].default_value = 0.24
    return mat


def make_crystal_core_shader():
    """High-contrast crystalline fracture shader (neutral-bright luminance for live MobKind tinting!)."""
    mat = bpy.data.materials.new("lair_crystal_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    # Domain-warped crystalline internal fracture webs
    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 4.0
    warp.inputs["Detail"].default_value = 6.0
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
    vor.inputs["Scale"].default_value = 6.0
    nt.links.new(w_ad.outputs["Vector"], vor.inputs["Vector"])

    # Bake high-contrast pale ice-white crystal pattern so runtime emissiveFactor tints ANY color cleanly!
    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.02
    ramp.color_ramp.elements[0].color = (0.08, 0.14, 0.18, 1.0)    # deep internal crystal fracture
    e1 = ramp.color_ramp.elements.new(0.14)
    e1.color = (0.45, 0.68, 0.78, 1.0)                              # translucent crystalline body
    e2 = ramp.color_ramp.elements.new(0.42)
    e2.color = (0.78, 0.92, 0.98, 1.0)                              # bright glowing facet
    ramp.color_ramp.elements[1].position = 0.72
    ramp.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)        # incandescent crystal core
    nt.links.new(vor.outputs["Distance"], ramp.inputs["Fac"])

    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Base Color"])
    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.65
    bsdf.inputs["Roughness"].default_value = 0.10
    bsdf.inputs["Metallic"].default_value = 0.05
    return mat


def make_tendril_pod_shader():
    """Veined organic translucent spore-pods & glowing energy conduits (neutral-tinted for live tinting)."""
    mat = bpy.data.materials.new("lair_tendril_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 8.5
    nt.links.new(tc.outputs["Object"], vor.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.03
    ramp.color_ramp.elements[0].color = (0.14, 0.10, 0.22, 1.0)     # dark bruised membrane vein
    e1 = ramp.color_ramp.elements.new(0.22)
    e1.color = (0.62, 0.56, 0.82, 1.0)                              # glowing translucent pod wall
    ramp.color_ramp.elements[1].position = 0.65
    ramp.color_ramp.elements[1].color = (0.96, 0.94, 1.0, 1.0)      # bright bio-luminous core
    nt.links.new(vor.outputs["Distance"], ramp.inputs["Fac"])

    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Base Color"])
    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.25
    bsdf.inputs["Roughness"].default_value = 0.20
    bsdf.inputs["Metallic"].default_value = 0.0
    return mat


def bake_clean_maps(obj, proc_mat, final_mat_name, img_size=512,
                    roughness_val=0.45, metallic_val=0.10, emissive_strength=0.8,
                    bake_emit=True, emit_tint=None):
    """Bakes Albedo(+AO) and optional Emissive maps into glTF Principled BSDF."""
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
    if emit_tint is not None:
        # Multiply neutral baked map by default showcase tint so default GLB shines cyan/violet
        # while runtime Mob3DRenderer still overrides material->emissive / material->color cleanly!
        fnt.links.new(t_alb.outputs["Color"], fbsdf.inputs["Base Color"])
    else:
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


def make_rust_rebar_mat():
    mat = bpy.data.materials.new("lair_rebar_rust_mat")
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    bsdf.inputs["Base Color"].default_value = (0.24, 0.11, 0.06, 1.0)
    bsdf.inputs["Roughness"].default_value = 0.72
    bsdf.inputs["Metallic"].default_value = 0.55
    return mat


def main():
    out_path = parse_output_path()
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    reset_scene()

    # Articulated glTF hierarchy matching Mob3DRenderer Lair animation
    lair_mound = bpy.data.objects.new("lair_mound", None)
    bpy.context.collection.objects.link(lair_mound)
    lair_mound.location = (0.0, 0.0, 0.0)

    lair_ribs = bpy.data.objects.new("lair_ribs", None)
    bpy.context.collection.objects.link(lair_ribs)
    lair_ribs.location = (0.0, 0.0, 0.0)
    lair_ribs.parent = lair_mound

    core_pivot = (0.0, 0.0, 1.38)
    lair_core = bpy.data.objects.new("lair_core", None)
    bpy.context.collection.objects.link(lair_core)
    lair_core.location = core_pivot
    lair_core.parent = lair_mound

    lair_tendrils = bpy.data.objects.new("lair_tendrils", None)
    bpy.context.collection.objects.link(lair_tendrils)
    lair_tendrils.location = (0.0, 0.0, 0.0)
    lair_tendrils.parent = lair_mound

    # Build sculpted meshes
    biomass_obj = build_lair_biomass_mound()
    concrete_obj, rebar_obj = build_shattered_concrete_and_rebar()
    ribs_obj = build_lair_chitin_ribs()
    core_obj = build_lair_crystal_core(core_pivot)
    tendrils_obj = build_lair_tendrils_and_pods()

    # Bake Cycles PBR textures (compact 512/256 maps, self-only AO)
    bake_clean_maps(biomass_obj, make_biomass_shader(), "lair_biomass_mat",
                    img_size=512, roughness_val=0.56, metallic_val=0.04,
                    emissive_strength=0.72, bake_emit=True)
    bake_clean_maps(concrete_obj, make_concrete_shader(), "lair_concrete_mat",
                    img_size=256, roughness_val=0.90, metallic_val=0.0,
                    emissive_strength=0.0, bake_emit=False)
    bake_clean_maps(ribs_obj, make_chitin_ribs_shader(), "lair_ribs_mat",
                    img_size=256, roughness_val=0.28, metallic_val=0.24,
                    emissive_strength=0.0, bake_emit=False)
    bake_clean_maps(core_obj, make_crystal_core_shader(), "lair_core_mat",
                    img_size=256, roughness_val=0.10, metallic_val=0.05,
                    emissive_strength=1.65, bake_emit=True)
    bake_clean_maps(tendrils_obj, make_tendril_pod_shader(), "lair_tendrils_mat",
                    img_size=256, roughness_val=0.20, metallic_val=0.0,
                    emissive_strength=1.25, bake_emit=True)
    rebar_obj.data.materials.append(make_rust_rebar_mat())

    # Parent meshes under their articulated nodes
    biomass_obj.parent = lair_mound
    concrete_obj.parent = lair_mound
    rebar_obj.parent = lair_mound
    ribs_obj.parent = lair_ribs
    core_obj.parent = lair_core
    tendrils_obj.parent = lair_tendrils

    all_objs = [biomass_obj, concrete_obj, rebar_obj, ribs_obj, core_obj, tendrils_obj]
    total_tris = 0
    for o in all_objs:
        o.data.validate(verbose=False)
        tris = sum(max(0, len(p.vertices) - 2) for p in o.data.polygons)
        total_tris += tris
        print(f"[build_anomaly_lair_glb] {o.name}: {tris} tris")
    print(f"[build_anomaly_lair_glb] TOTAL TRIS = {total_tris}")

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
    print(f"[build_anomaly_lair_glb] Exported {out_path} ({sz / 1024.0:.1f} KiB)")


if __name__ == "__main__":
    main()
