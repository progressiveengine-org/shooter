# SPDX-License-Identifier: AGPL-3.0-only
"""
Clean-room Blender 5.3 eldritch-monolith + fractured-concrete sculptor and
Cycles PBR baker for the Step-16 `KINETIC` levitating telekinetic mob
(`assets/models/mobs/kinetic.glb`).

Sculpts a hovering, menacing telekinetic relic-entity tearing broken reinforced
concrete slabs into orbit around its fractured obsidian shell:
  - `mob_body`       : 4 split levitating obsidian-basalt carapace shells with
                       jagged crown horns, 3 hanging stalactite tail spines,
                       layered orbital aperture brow framing the cyclops eye,
                       and dark industrial containment clamps (`Z: 0.56..1.92 m`)
  - `weakpoint_glow` : Hypnotic glowing violet cyclops eye with textured iris
                       plasma veins, twin forward focus rings, and inner core
                       glimpse glowing through the carapace seams (pivot `(0, 0.25, 1.35)`)
  - `grav_halo`      : Counter-rotating twin dark-alloy gyroscope astrolabe
                       rings studded with obsidian rune fins around `Z = 1.32 m`
  - `limb_l`         : Orbiting jagged shattered concrete slab A + twisted rusty
                       rebar rods + violet telekinetic grip edge glow
  - `limb_r`         : Orbiting jagged shattered concrete slab B + twisted rebar
  - `orbit_shard_c`  : Orbiting jagged shattered concrete slab C + twisted rebar

Coordinate convention:
  - Blender Z-up (+Y forward, +Z up, levitating cleanly at Z = 0.56..1.92 m,
    core centered at Z = 1.32 m) -> glTF Y-up (-Z forward, +Y up), matching
    `Mob3DRenderer` exactly.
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
    return os.path.abspath("assets/models/mobs/kinetic.glb")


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
# Reusable BMesh primitives
# ---------------------------------------------------------------------------

def _append_sub(bm, sub):
    bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
    tmp = bpy.data.meshes.new("_tmp_kin")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def add_curved_tube(bm, pts, radii, segs=8, cap_start=True, cap_end=True,
                    ridge_amp=0.0, ridge_freq=3.0):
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
        v1 = sub.verts.new(vecs[-1] + (vecs[-1] - vecs[-2]).normalized() * (radii[-1] * 0.70))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((rings[-1][j], rings[-1][jn], v1))
    _append_sub(bm, sub)


def add_torus_arc(bm, center, major_r, minor_r, start_ang, end_ang,
                  rot=(0.0, 0.0, 0.0), major_segs=24, minor_segs=6, closed=True):
    sub = bmesh.new()
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    rings = []
    steps = major_segs if closed else major_segs + 1
    for i in range(steps):
        t = i / major_segs
        ang = start_ang + (end_ang - start_ang) * t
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


def add_obsidian_shard(bm, center, radii, rot=(0.0, 0.0, 0.0), seed=0.0,
                       subdivs=2, jaggedness=0.24, tip_taper=0.45):
    sub = bmesh.new()
    bmesh.ops.create_icosphere(sub, subdivisions=subdivs, radius=1.0)
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    rx, ry, rz = radii
    for v in sub.verts:
        p = v.co
        n1 = noise.noise(p * 2.2 + Vector((seed, -seed * 1.4, seed * 0.9)))
        n2 = noise.noise(p * 4.5 + Vector((-seed * 0.8, seed * 2.0, -seed * 1.1)))
        disp = 1.0 + jaggedness * (0.65 * n1 + 0.35 * (1.0 - abs(n2)))
        taper = max(tip_taper, 1.0 - (1.0 - tip_taper) * abs(p.z))
        local = Vector((p.x * rx * disp * taper,
                        p.y * ry * disp * taper,
                        p.z * rz * disp))
        v.co = (rm @ local) + c
    _append_sub(bm, sub)


def add_bevel_box(bm, center, size, rot=(0.0, 0.0, 0.0), bevel=0.018,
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
            offset=min(bevel, min(sx, sy, sz) * 0.35),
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
# 1. Fractured Levitating Obsidian Carapace Shell & Crown/Tail Spines
# ---------------------------------------------------------------------------

def build_kinetic_obsidian_shell():
    bm = bmesh.new()

    # 4 split hovering curved obsidian carapace petals cradling the inner violet core
    # Widened front opening (+-46 deg from +Y) so the cyclops eye stares cleanly out!
    petal_angles = [
        math.radians(42.0),    # front-right cheek/flank wing
        math.radians(138.0),   # front-left cheek/flank wing
        math.radians(-48.0),   # rear-right dorsal wing
        math.radians(-132.0),  # rear-left dorsal wing
    ]
    for idx, ang in enumerate(petal_angles):
        ca, sa = math.cos(ang), math.sin(ang)
        is_front = sa > 0.0
        pts = []
        rads = []
        steps = 20
        for s in range(steps):
            t = s / (steps - 1)
            # Sweeps from pointed lower stalactite tail (Z=0.62) around belly to jagged horn crown (Z=1.92)
            z = 0.62 + t * (1.30 if not is_front else 1.24)
            bow = 0.27 + 0.14 * math.sin(t * math.pi)
            if is_front:
                bow += 0.05 * math.sin(t * math.pi)
            pts.append((ca * bow, sa * bow, z))
            r = 0.118 * math.sin(t * math.pi * 0.92 + 0.10) + 0.015
            rads.append(r)
        add_curved_tube(bm, pts, rads, segs=12, cap_start=True, cap_end=True,
                        ridge_amp=0.22, ridge_freq=3.0)

    # Dorsal occipital spine crest rising dramatically behind the crown (Z = 1.15..1.94 m)
    add_obsidian_shard(bm, (0.0, -0.26, 1.54), (0.16, 0.14, 0.42),
                       rot=(-0.18, 0.0, 0.0), seed=1.4, subdivs=2, jaggedness=0.26, tip_taper=0.28)
    # Rear lower obsidian mantle armor block
    add_obsidian_shard(bm, (0.0, -0.24, 1.14), (0.20, 0.15, 0.28),
                       rot=(0.16, 0.0, 0.0), seed=2.9, subdivs=2, jaggedness=0.24, tip_taper=0.45)

    # 3 hanging jagged obsidian stalactite tail-spines beneath the core (Z = 0.56..1.00 m)
    tail_specs = [
        ((0.0, -0.04, 0.80), (0.095, 0.095, 0.26), (0.06, 0.0, 0.0), 4.1),
        ((-0.14, -0.06, 0.86), (0.068, 0.068, 0.22), (0.10, -0.18, 0.0), 5.3),
        ((0.14, -0.06, 0.86), (0.068, 0.068, 0.22), (0.10, 0.18, 0.0), 6.5),
    ]
    for pos, rad, rot, sd in tail_specs:
        add_obsidian_shard(bm, pos, rad, rot=rot, seed=sd, subdivs=2, jaggedness=0.26, tip_taper=0.22)

    # Aggressive layered brow hood & lower orbital jaw framing the glowing violet cyclops eye!
    # Upper overhanging obsidian brow crest
    add_bevel_box(bm, (0.0, 0.24, 1.56), (0.34, 0.22, 0.11),
                  rot=(0.30, 0.0, 0.0), bevel=0.022,
                  taper_top=(0.76, 0.72), taper_bot=(1.06, 1.0))
    # Twin predatory V-angled brow horns flanking the eye
    for s in (-1.0, 1.0):
        add_obsidian_shard(bm, (0.18 * s, 0.22, 1.68), (0.065, 0.085, 0.22),
                           rot=(-0.38, -0.32 * s, 0.0), seed=8.0 + s * 1.5,
                           subdivs=2, jaggedness=0.24, tip_taper=0.20)
        # Cheek/temple razor armor fins framing left & right of eye
        add_bevel_box(bm, (0.21 * s, 0.23, 1.34), (0.08, 0.18, 0.26),
                      rot=(0.0, 0.0, -0.34 * s), bevel=0.016,
                      taper_top=(0.82, 0.85), taper_bot=(0.72, 0.85))
    # Pointed lower chin / orbital jaw fang under the eye
    add_bevel_box(bm, (0.0, 0.23, 1.11), (0.26, 0.20, 0.10),
                  rot=(-0.34, 0.0, 0.0), bevel=0.020,
                  taper_top=(1.08, 0.96), taper_bot=(0.64, 0.70))

    # Recessed dark orbital bezel ring tightly cradling the glowing eye orb
    add_torus_arc(bm, (0.0, 0.235, 1.35), 0.165, 0.032, 0.0, 2.0 * math.pi,
                  rot=(math.pi * 0.5, 0.0, 0.0), major_segs=16, minor_segs=6, closed=True)

    return finalize_mesh_obj("kinetic_obsidian_shell", bm, smooth=True, uv_island_margin=0.018)


# ---------------------------------------------------------------------------
# 2. Twin Counter-Rotating Dark-Steel Gyroscope Astrolabe Rings (`grav_halo`)
# ---------------------------------------------------------------------------

def build_kinetic_gyro_rings():
    bm_metal = bmesh.new()
    bm_glow = bmesh.new()

    # Outer segmented dark-alloy astrolabe ring tilted steeply so it frames the
    # obsidian monolith diagonally and NEVER cuts horizontally across the eye!
    outer_rot = (0.76, -0.44, 0.0)
    outer_rm = Euler(outer_rot, "XYZ").to_matrix().to_4x4()
    for i in range(6):
        a0 = (2.0 * math.pi * i) / 6.0 + 0.10
        a1 = (2.0 * math.pi * (i + 1)) / 6.0 - 0.10
        add_torus_arc(bm_metal, (0.0, 0.0, 0.0), 0.56, 0.024, a0, a1,
                      rot=outer_rot, major_segs=8, minor_segs=6, closed=False)
        am = 0.5 * (a0 + a1)
        p = outer_rm @ Vector((math.cos(am) * 0.60, math.sin(am) * 0.60, 0.0))
        add_bevel_box(bm_metal, p, (0.045, 0.085, 0.032),
                      rot=(outer_rot[0], outer_rot[1], am), bevel=0.008)

    # Inner opposing diagonal thin gimbal ring (r = 0.48 m)
    add_torus_arc(bm_metal, (0.0, 0.0, 0.0), 0.48, 0.014, 0.0, 2.0 * math.pi,
                  rot=(-0.72, 0.52, 0.0), major_segs=32, minor_segs=6, closed=True)

    # Luminous violet telekinetic filament tracing cleanly inside the outer gyro ring
    add_torus_arc(bm_glow, (0.0, 0.0, 0.0), 0.56, 0.010, 0.0, 2.0 * math.pi,
                  rot=outer_rot, major_segs=36, minor_segs=6, closed=True)

    obj_metal = finalize_mesh_obj("kinetic_gyro_metal", bm_metal, smooth=False, uv_island_margin=0.02)
    obj_glow = finalize_mesh_obj("kinetic_gyro_filament", bm_glow, smooth=True, uv_island_margin=0.02)
    return obj_metal, obj_glow


# ---------------------------------------------------------------------------
# 3. Hypnotic Violet Cyclops Eye, Dark Slit Pupil & Inner Heart (`weakpoint_glow`)
# ---------------------------------------------------------------------------

def build_kinetic_eye_and_core(pivot):
    bm_eye = bmesh.new()
    bm_rings = bmesh.new()
    bm_pupil = bmesh.new()
    px, py, pz = pivot

    # Main glowing violet cyclops eye sphere nestled right at pivot (0, 0.25, 1.35)
    sub = bmesh.new()
    bmesh.ops.create_icosphere(sub, subdivisions=3, radius=0.148)
    for v in sub.verts:
        v.co = Vector((v.co.x * 1.0, v.co.y * 0.86, v.co.z * 1.0))
    _append_sub(bm_eye, sub)

    # Menacing pitch-black vertical slit pupil embedded cleanly on the front face of the iris!
    sub_p = bmesh.new()
    bmesh.ops.create_icosphere(sub_p, subdivisions=3, radius=1.0)
    for v in sub_p.verts:
        # Sharp narrow cat/relic vertical slit
        v.co = Vector((v.co.x * 0.028, v.co.y * 0.025 + 0.122, v.co.z * 0.095))
    _append_sub(bm_pupil, sub_p)

    # Inner glowing violet core hidden inside the split obsidian carapace (visible through back/side seams!)
    sub_core = bmesh.new()
    bmesh.ops.create_icosphere(sub_core, subdivisions=3, radius=0.19)
    for v in sub_core.verts:
        n = noise.noise(v.co * 8.0 + Vector((1.2, 2.4, -0.7)))
        v.co = Vector((v.co.x * 0.92 * (1.0 + 0.08 * n) - px,
                       v.co.y * 0.96 * (1.0 + 0.08 * n) + (0.0 - py),
                       v.co.z * 1.48 * (1.0 + 0.08 * n) + (1.32 - pz)))
    _append_sub(bm_eye, sub_core)

    # Concentric telekinetic targeting/iris halo rings floating cleanly in front of the eye!
    add_torus_arc(bm_rings, (0.0, 0.115, 0.0), 0.195, 0.013, 0.0, 2.0 * math.pi,
                  rot=(math.pi * 0.5, 0.0, 0.0), major_segs=28, minor_segs=6, closed=True)
    add_torus_arc(bm_rings, (0.0, 0.160, 0.0), 0.112, 0.009, 0.0, 2.0 * math.pi,
                  rot=(math.pi * 0.5, 0.0, 0.0), major_segs=24, minor_segs=6, closed=True)

    obj_eye = finalize_mesh_obj("kinetic_cyclops_eye", bm_eye, smooth=True, uv_island_margin=0.02)
    obj_rings = finalize_mesh_obj("kinetic_eye_focus_rings", bm_rings, smooth=True, uv_island_margin=0.02)
    obj_pupil = finalize_mesh_obj("kinetic_eye_slit_pupil", bm_pupil, smooth=True, uv_island_margin=0.02)
    return obj_eye, obj_rings, obj_pupil


# ---------------------------------------------------------------------------
# 4. Orbiting Jagged Concrete Debris Slabs + Twisted Rusty Rebar (`limb_l`, `limb_r`, `orbit_shard_c`)
# ---------------------------------------------------------------------------

def build_orbiting_debris_slab(name, size_xyz, seed):
    """Builds a gritty jagged reinforced concrete chunk + bent rebar rods around local `(0, 0, 0)`."""
    bm_conc = bmesh.new()
    bm_rebar = bmesh.new()
    sx, sy, sz = size_xyz

    sub = bmesh.new()
    bmesh.ops.create_cube(sub, size=1.0)
    bmesh.ops.subdivide_edges(sub, edges=list(sub.edges), cuts=3, use_grid_fill=True)
    for v in sub.verts:
        p = Vector((v.co.x * sx, v.co.y * sy, v.co.z * sz))
        n1 = noise.noise(p * 7.0 + Vector((seed * 2.1, -seed * 1.3, seed * 0.7)))
        n2 = noise.noise(p * 14.0 + Vector((-seed, seed * 1.7, -seed * 2.2)))
        p.x += 0.058 * n1 + 0.020 * n2
        p.y += 0.058 * n1 + 0.020 * n2
        p.z += 0.045 * n1 + 0.016 * n2
        v.co = p
    _append_sub(bm_conc, sub)

    # 3 thicker bent rusty steel rebar rods poking dramatically out of the torn concrete chunk!
    for k in range(3):
        ang = seed * 1.7 + k * 2.094
        ca, sa = math.cos(ang), math.sin(ang)
        z_off = (k - 1.0) * 0.048
        p0 = Vector((ca * 0.04, sa * 0.04, z_off))
        p1 = Vector((ca * (sx * 0.56), sa * (sy * 0.56), z_off + 0.03 * math.sin(seed + k)))
        p2 = Vector((ca * (sx * 0.96) - sa * 0.06, sa * (sy * 0.96) + ca * 0.06,
                     z_off + 0.07 * math.cos(seed + k)))
        add_curved_tube(bm_rebar, [p0, p1, p2], [0.015, 0.014, 0.011], segs=7)

    obj_conc = finalize_mesh_obj(name + "_concrete", bm_conc, smooth=False, uv_island_margin=0.02)
    obj_rebar = finalize_mesh_obj(name + "_rebar", bm_rebar, smooth=False, uv_island_margin=0.02)
    return obj_conc, obj_rebar


# ---------------------------------------------------------------------------
# Procedural Cycles PBR Shaders (Pitch Obsidian + Gritty Gray Concrete!)
# ---------------------------------------------------------------------------

def make_obsidian_shell_shader():
    """Pitch-black glossy volcanic obsidian carapace with razor-thin glowing violet cracks."""
    mat = bpy.data.materials.new("kinetic_obsidian_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    n = nt.nodes.new("ShaderNodeTexNoise")
    n.inputs["Scale"].default_value = 5.5
    n.inputs["Detail"].default_value = 8.0
    n.inputs["Roughness"].default_value = 0.68
    nt.links.new(tc.outputs["Object"], n.inputs["Vector"])

    # Deep sinister pitch obsidian base (high contrast against glowing violet eye!)
    rock = nt.nodes.new("ShaderNodeValToRGB")
    rock.color_ramp.elements[0].position = 0.24
    rock.color_ramp.elements[0].color = (0.008, 0.009, 0.016, 1.0)
    rock.color_ramp.elements[1].position = 0.82
    rock.color_ramp.elements[1].color = (0.036, 0.040, 0.064, 1.0)
    nt.links.new(n.outputs["Fac"], rock.inputs["Fac"])

    # Subtle metallic slate-violet edge highlights via Pointiness
    edge = nt.nodes.new("ShaderNodeValToRGB")
    edge.color_ramp.elements[0].position = 0.525
    edge.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    edge.color_ramp.elements[1].position = 0.595
    edge.color_ramp.elements[1].color = (0.14, 0.11, 0.22, 1.0)
    nt.links.new(geom.outputs["Pointiness"], edge.inputs["Fac"])

    add_e = nt.nodes.new("ShaderNodeMix")
    add_e.data_type = "RGBA"
    add_e.blend_type = "ADD"
    add_e.inputs["Factor"].default_value = 0.45
    nt.links.new(rock.outputs["Color"], add_e.inputs["A"])
    nt.links.new(edge.outputs["Color"], add_e.inputs["B"])

    # Self-only Cycles AO grounding inner carapace ribs
    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.24

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.84
    nt.links.new(add_e.outputs["Result"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    # Domain-warped razor-thin electric-violet telekinetic fracture veins
    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 5.2
    warp.inputs["Detail"].default_value = 6.0
    nt.links.new(tc.outputs["Object"], warp.inputs["Vector"])

    w_sc = nt.nodes.new("ShaderNodeVectorMath")
    w_sc.operation = "SCALE"
    w_sc.inputs["Scale"].default_value = 0.28
    nt.links.new(warp.outputs["Color"], w_sc.inputs[0])

    w_ad = nt.nodes.new("ShaderNodeVectorMath")
    w_ad.operation = "ADD"
    nt.links.new(tc.outputs["Object"], w_ad.inputs[0])
    nt.links.new(w_sc.outputs["Vector"], w_ad.inputs[1])

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 6.2
    nt.links.new(w_ad.outputs["Vector"], vor.inputs["Vector"])

    vein = nt.nodes.new("ShaderNodeValToRGB")
    vein.color_ramp.elements[0].position = 0.0
    vein.color_ramp.elements[0].color = (0.76, 0.34, 1.0, 1.0)
    vein.color_ramp.elements[1].position = 0.024
    vein.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], vein.inputs["Fac"])

    vmask = nt.nodes.new("ShaderNodeValToRGB")
    vmask.color_ramp.elements[0].position = 0.48
    vmask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    vmask.color_ramp.elements[1].position = 0.74
    vmask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(n.outputs["Fac"], vmask.inputs["Fac"])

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
    nt.links.new(mul.outputs["Result"], add_v.inputs["A"])
    nt.links.new(vein_m.outputs["Result"], add_v.inputs["B"])

    nt.links.new(add_v.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(vein_m.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.25
    bsdf.inputs["Roughness"].default_value = 0.24
    bsdf.inputs["Metallic"].default_value = 0.42
    return mat


def make_cyclops_eye_shader():
    """Hypnotic glowing violet telekinetic eye with blazing plasma iris and intense core."""
    mat = bpy.data.materials.new("kinetic_eye_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    # Domain-warped swirling violet plasma filaments across the eye & inner singularity
    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 6.5
    warp.inputs["Detail"].default_value = 6.0
    nt.links.new(tc.outputs["Object"], warp.inputs["Vector"])

    w_sc = nt.nodes.new("ShaderNodeVectorMath")
    w_sc.operation = "SCALE"
    w_sc.inputs["Scale"].default_value = 0.24
    nt.links.new(warp.outputs["Color"], w_sc.inputs[0])

    w_ad = nt.nodes.new("ShaderNodeVectorMath")
    w_ad.operation = "ADD"
    nt.links.new(tc.outputs["Object"], w_ad.inputs[0])
    nt.links.new(w_sc.outputs["Vector"], w_ad.inputs[1])

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 9.5
    nt.links.new(w_ad.outputs["Vector"], vor.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.02
    ramp.color_ramp.elements[0].color = (0.14, 0.02, 0.28, 1.0)    # deep abyssal purple filament
    e1 = ramp.color_ramp.elements.new(0.16)
    e1.color = (0.56, 0.20, 0.96, 1.0)                              # rich telekinetic violet
    e2 = ramp.color_ramp.elements.new(0.42)
    e2.color = (0.82, 0.56, 1.0, 1.0)                               # electric lavender
    ramp.color_ramp.elements[1].position = 0.72
    ramp.color_ramp.elements[1].color = (1.0, 0.94, 1.0, 1.0)       # blazing white-violet center
    nt.links.new(vor.outputs["Distance"], ramp.inputs["Fac"])

    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Base Color"])
    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 2.0
    bsdf.inputs["Roughness"].default_value = 0.08
    bsdf.inputs["Metallic"].default_value = 0.0
    return mat


def make_telekinetic_concrete_shader():
    """Gritty dark-gray industrial concrete chunks with localized razor-thin violet grip cracks."""
    mat = bpy.data.materials.new("kinetic_debris_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    n = nt.nodes.new("ShaderNodeTexNoise")
    n.inputs["Scale"].default_value = 11.0
    n.inputs["Detail"].default_value = 8.0
    n.inputs["Roughness"].default_value = 0.74
    nt.links.new(tc.outputs["Object"], n.inputs["Vector"])

    # Gritty neutral charcoal-gray concrete (NO washed-out purple cast!)
    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.24
    ramp.color_ramp.elements[0].color = (0.045, 0.048, 0.052, 1.0)
    ramp.color_ramp.elements[1].position = 0.80
    ramp.color_ramp.elements[1].color = (0.145, 0.148, 0.152, 1.0)
    nt.links.new(n.outputs["Fac"], ramp.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.18

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.80
    nt.links.new(ramp.outputs["Color"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    # Hairline violet telekinetic fracture seams gripping the concrete chunk
    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 9.0
    nt.links.new(tc.outputs["Object"], vor.inputs["Vector"])

    seam = nt.nodes.new("ShaderNodeValToRGB")
    seam.color_ramp.elements[0].position = 0.0
    seam.color_ramp.elements[0].color = (0.72, 0.30, 1.0, 1.0)
    seam.color_ramp.elements[1].position = 0.025
    seam.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], seam.inputs["Fac"])

    smask = nt.nodes.new("ShaderNodeValToRGB")
    smask.color_ramp.elements[0].position = 0.56
    smask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    smask.color_ramp.elements[1].position = 0.80
    smask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(n.outputs["Fac"], smask.inputs["Fac"])

    seam_m = nt.nodes.new("ShaderNodeMix")
    seam_m.data_type = "RGBA"
    seam_m.blend_type = "MULTIPLY"
    seam_m.inputs["Factor"].default_value = 1.0
    nt.links.new(seam.outputs["Color"], seam_m.inputs["A"])
    nt.links.new(smask.outputs["Color"], seam_m.inputs["B"])

    nt.links.new(mul.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(seam_m.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.05
    bsdf.inputs["Roughness"].default_value = 0.90
    bsdf.inputs["Metallic"].default_value = 0.0
    return mat


def bake_clean_maps(obj, proc_mat, final_mat_name, img_size=512,
                    roughness_val=0.35, metallic_val=0.30, emissive_strength=1.0,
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


def make_simple_mat(name, base_rgba, emit_rgb=None, emit_strength=0.0, roughness=0.45, metallic=0.50):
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

    # Articulated glTF hierarchy matching Mob3DRenderer
    mob_body = bpy.data.objects.new("mob_body", None)
    bpy.context.collection.objects.link(mob_body)
    mob_body.location = (0.0, 0.0, 0.0)

    # 3 orbiting concrete+rebar shards at 120-deg rest positions around Z = 1.32 m
    orbit_r = 0.68
    limb_l = bpy.data.objects.new("limb_l", None)
    bpy.context.collection.objects.link(limb_l)
    limb_l.location = (orbit_r, 0.0, 1.32)
    limb_l.parent = mob_body

    limb_r = bpy.data.objects.new("limb_r", None)
    bpy.context.collection.objects.link(limb_r)
    limb_r.location = (-orbit_r * 0.5, orbit_r * 0.866, 1.36)
    limb_r.parent = mob_body

    orbit_shard_c = bpy.data.objects.new("orbit_shard_c", None)
    bpy.context.collection.objects.link(orbit_shard_c)
    orbit_shard_c.location = (-orbit_r * 0.5, -orbit_r * 0.866, 1.28)
    orbit_shard_c.parent = mob_body

    eye_pivot = (0.0, 0.25, 1.35)
    weakpoint_glow = bpy.data.objects.new("weakpoint_glow", None)
    bpy.context.collection.objects.link(weakpoint_glow)
    weakpoint_glow.location = eye_pivot
    weakpoint_glow.parent = mob_body

    grav_halo = bpy.data.objects.new("grav_halo", None)
    bpy.context.collection.objects.link(grav_halo)
    grav_halo.location = (0.0, 0.0, 1.32)
    grav_halo.parent = mob_body

    # Sculpt meshes
    shell_obj = build_kinetic_obsidian_shell()
    gyro_metal_obj, gyro_glow_obj = build_kinetic_gyro_rings()
    eye_obj, eye_rings_obj, pupil_obj = build_kinetic_eye_and_core(eye_pivot)

    shard_a_conc, shard_a_rebar = build_orbiting_debris_slab("kinetic_shard_a", (0.34, 0.22, 0.16), 1.3)
    shard_b_conc, shard_b_rebar = build_orbiting_debris_slab("kinetic_shard_b", (0.28, 0.26, 0.18), 4.7)
    shard_c_conc, shard_c_rebar = build_orbiting_debris_slab("kinetic_shard_c", (0.32, 0.19, 0.20), 8.2)

    # Bake Cycles textures (self-only AO, zero cross-object stains!)
    bake_clean_maps(shell_obj, make_obsidian_shell_shader(), "kinetic_obsidian_mat",
                    img_size=512, roughness_val=0.24, metallic_val=0.42, emissive_strength=1.25, bake_emit=True)
    bake_clean_maps(eye_obj, make_cyclops_eye_shader(), "kinetic_eye_mat",
                    img_size=256, roughness_val=0.08, metallic_val=0.0, emissive_strength=2.10, bake_emit=True)

    conc_proc = make_telekinetic_concrete_shader()
    bake_clean_maps(shard_a_conc, conc_proc, "kinetic_shard_a_mat",
                    img_size=256, roughness_val=0.90, metallic_val=0.0, emissive_strength=1.05, bake_emit=True)
    bake_clean_maps(shard_b_conc, conc_proc, "kinetic_shard_b_mat",
                    img_size=256, roughness_val=0.90, metallic_val=0.0, emissive_strength=1.05, bake_emit=True)
    bake_clean_maps(shard_c_conc, conc_proc, "kinetic_shard_c_mat",
                    img_size=256, roughness_val=0.90, metallic_val=0.0, emissive_strength=1.05, bake_emit=True)

    alloy_mat = make_simple_mat("kinetic_gyro_alloy_mat", (0.09, 0.10, 0.15, 1.0),
                                roughness=0.30, metallic=0.80)
    violet_glow_mat = make_simple_mat("kinetic_violet_ring_mat", (0.76, 0.42, 1.0, 1.0),
                                      emit_rgb=(0.68, 0.34, 1.0), emit_strength=2.5, roughness=0.10, metallic=0.0)
    pupil_mat = make_simple_mat("kinetic_slit_pupil_mat", (0.01, 0.005, 0.02, 1.0),
                                roughness=0.05, metallic=0.10)
    rebar_mat = make_simple_mat("kinetic_rebar_rust_mat", (0.24, 0.11, 0.05, 1.0),
                                roughness=0.72, metallic=0.58)

    gyro_metal_obj.data.materials.append(alloy_mat)
    gyro_glow_obj.data.materials.append(violet_glow_mat)
    eye_rings_obj.data.materials.append(violet_glow_mat)
    pupil_obj.data.materials.append(pupil_mat)
    shard_a_rebar.data.materials.append(rebar_mat)
    shard_b_rebar.data.materials.append(rebar_mat)
    shard_c_rebar.data.materials.append(rebar_mat)

    # Parent meshes to pivots
    shell_obj.parent = mob_body
    gyro_metal_obj.parent = grav_halo
    gyro_glow_obj.parent = grav_halo
    eye_obj.parent = weakpoint_glow
    eye_rings_obj.parent = weakpoint_glow
    pupil_obj.parent = weakpoint_glow

    shard_a_conc.parent = limb_l
    shard_a_rebar.parent = limb_l
    shard_b_conc.parent = limb_r
    shard_b_rebar.parent = limb_r
    shard_c_conc.parent = orbit_shard_c
    shard_c_rebar.parent = orbit_shard_c

    all_objs = [
        shell_obj, gyro_metal_obj, gyro_glow_obj, eye_obj, eye_rings_obj, pupil_obj,
        shard_a_conc, shard_a_rebar, shard_b_conc, shard_b_rebar, shard_c_conc, shard_c_rebar,
    ]
    total_tris = 0
    for o in all_objs:
        o.data.validate(verbose=False)
        tris = sum(max(0, len(p.vertices) - 2) for p in o.data.polygons)
        total_tris += tris
        print(f"[build_kinetic_glb] {o.name}: {tris} tris")
    print(f"[build_kinetic_glb] TOTAL TRIS = {total_tris}")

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
    print(f"[build_kinetic_glb] Exported {out_path} ({sz / 1024.0:.1f} KiB)")


if __name__ == "__main__":
    main()
