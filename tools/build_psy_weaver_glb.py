# SPDX-License-Identifier: AGPL-3.0-only
"""
Clean-room Blender 5.3 dark-robed wraith / psionic-cranium sculptor and Cycles
PBR baker for the Step-16 `PSY-WEAVER` psychic suppressor mob
(`assets/models/mobs/psy_weaver.glb`).

Sculpts a haunting, tall, gaunt dark-robed psychic caster hovering slightly off
the deck:
  - `mob_body`       : Billowing multi-fold tattered robes with ragged hovering
                       hem, 4 hanging ceremonial stoles, gaunt desiccated
                       ribcage chest, winged high gothic collar, dark neural
                       shoulder pauldrons, dorsal spine antennae, hollowed
                       gaunt mask face, and burning magenta eyes (`Z: 0.04..1.72 m`)
  - `limb_l`         : Left shoulder-pivoted elongated gaunt channeling arm,
                       draped tattered sleeve, metallic neural wrist shackle,
                       4 spindly claws, and floating palm psionic spark orb
  - `limb_r`         : Right shoulder-pivoted elongated gaunt channeling arm
  - `weakpoint_glow` : Swollen exposed bioluminescent magenta neural cranium
                       with convoluted synaptic folds + 7 curved obsidian-metal
                       crown spikes (pivoted at `(0.0, 0.02, 1.72)`)
  - `grav_halo`      : Concentric tilted magenta psionic suppression rings +
                       6 orbiting dark obsidian rune-shards around `Z = 1.18 m`

Coordinate convention:
  - Blender Z-up (+Y forward, +Z up, hovering robe hem at Z = 0.04 m, crown
    reaching ~2.04 m) -> glTF Y-up (-Z forward, +Y up), matching `Mob3DRenderer`.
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
    return os.path.abspath("assets/models/mobs/psy_weaver.glb")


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
    tmp = bpy.data.meshes.new("_tmp_psy")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def add_curved_tube(bm, pts, radii, segs=10, cap_start=True, cap_end=True,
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
        r = max(0.003, radii[i])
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
        v0 = sub.verts.new(vecs[0] - (vecs[1] - vecs[0]).normalized() * (radii[0] * 0.40))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((v0, rings[0][jn], rings[0][j]))
    if cap_end:
        v1 = sub.verts.new(vecs[-1] + (vecs[-1] - vecs[-2]).normalized() * (radii[-1] * 0.70))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((rings[-1][j], rings[-1][jn], v1))
    _append_sub(bm, sub)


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


def add_bevel_box(bm, center, size, rot=(0.0, 0.0, 0.0), bevel=0.015,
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


def add_torus_ring(bm, center, major_r, minor_r, rot=(0.0, 0.0, 0.0),
                   major_segs=32, minor_segs=6):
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


def finalize_mesh_obj(name, bm, smooth=True, uv_island_margin=0.018):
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
# 1. Flowing Tattered Dark Robes, High Gothic Collar & Draped Stoles (`mob_body`)
# ---------------------------------------------------------------------------

def build_psy_weaver_robes():
    bm = bmesh.new()

    # Sweeping multi-fold hovering robe body from ragged bottom hem (Z=0.05) to shoulders (Z=1.54)
    rings = []
    n_z = 22
    n_ang = 32
    for iz in range(n_z):
        t = iz / (n_z - 1)  # 0 at bottom hem, 1 at shoulder/neck collar
        z_base = 0.08 + t * 1.44
        # Bell silhouette: wide tattered hem -> pinched gaunt waist (t=0.62) -> flared shoulders (t=0.92) -> neck
        if t < 0.62:
            u = t / 0.62
            rx = 0.44 * (1.0 - u) + 0.16 * u
            ry = 0.39 * (1.0 - u) + 0.14 * u
        elif t < 0.92:
            u = (t - 0.62) / 0.30
            rx = 0.16 * (1.0 - u) + 0.27 * u
            ry = 0.14 * (1.0 - u) + 0.19 * u
        else:
            u = (t - 0.92) / 0.08
            rx = 0.27 * (1.0 - u) + 0.14 * u
            ry = 0.19 * (1.0 - u) + 0.13 * u

        # Slight forward ethereal lean & back-swept billowing hem
        y_shift = -0.09 * ((1.0 - t) ** 1.6) + 0.03 * math.sin(t * math.pi)
        fold_amp = 0.055 * ((1.0 - t) ** 0.75) + 0.008

        ring = []
        for j in range(n_ang):
            ang = (2.0 * math.pi * j) / n_ang
            # Deep vertical drapery folds + wind flutter
            fold = (
                0.65 * math.sin(ang * 7.0 + 0.5 * t)
                + 0.35 * math.cos(ang * 11.0 - 0.9 * t)
            )
            r_mod = 1.0 + fold_amp * fold / max(0.14, rx)
            # Ragged jagged hem tatters at the bottom edge (t near 0)
            hem_jag = 0.0
            if t < 0.18:
                jag_w = (0.18 - t) / 0.18
                hem_jag = 0.10 * jag_w * (0.5 + 0.5 * math.sin(ang * 6.0 + 0.7) * math.cos(ang * 3.0))
            x = math.cos(ang) * rx * r_mod
            y = math.sin(ang) * ry * r_mod + y_shift
            z = max(0.03, z_base + hem_jag)
            ring.append(bm.verts.new(Vector((x, y, z))))
        rings.append(ring)

    for iz in range(n_z - 1):
        ra = rings[iz]
        rb = rings[iz + 1]
        for j in range(n_ang):
            jn = (j + 1) % n_ang
            bm.faces.new((ra[j], ra[jn], rb[jn], rb[j]))

    # Cap underside deeply recessed inside the skirt so it looks hollow and eerie from below
    v_bot = bm.verts.new(Vector((0.0, -0.06, 0.34)))
    for j in range(n_ang):
        jn = (j + 1) % n_ang
        bm.faces.new((v_bot, rings[0][jn], rings[0][j]))
    v_top = bm.verts.new(Vector((0.0, 0.0, 1.54)))
    for j in range(n_ang):
        jn = (j + 1) % n_ang
        bm.faces.new((rings[-1][j], rings[-1][jn], v_top))

    # --- High Winged Gothic Mantle Collar framing the head from behind & sides ---
    c_rings = []
    n_cz = 7
    n_ca = 18
    for iz in range(n_cz):
        t = iz / (n_cz - 1)
        z = 1.46 + t * 0.34
        rad_x = 0.18 + 0.12 * (t ** 1.1)
        rad_y = 0.16 + 0.11 * (t ** 1.1)
        ring = []
        for j in range(n_ca):
            # Open in front (+Y is pi/2): spans from +40 deg around the back to +140 deg
            u = j / (n_ca - 1)
            ang = math.radians(142.0) + u * math.radians(256.0)
            # Sweeping bat-wing collar crest peak in rear/sides
            wing_h = 0.08 * t * (0.5 + 0.5 * math.cos((u - 0.5) * math.pi * 2.5))
            x = math.cos(ang) * rad_x
            y = math.sin(ang) * rad_y - 0.04 * t
            ring.append(bm.verts.new(Vector((x, y, z + wing_h))))
        c_rings.append(ring)

    # Give the gothic collar real thickness by extruding faces slightly
    sub_c = bmesh.new()
    sc_rings = [[sub_c.verts.new(v.co) for v in r] for r in c_rings]
    for iz in range(n_cz - 1):
        for j in range(n_ca - 1):
            sub_c.faces.new((sc_rings[iz][j], sc_rings[iz][j + 1],
                             sc_rings[iz + 1][j + 1], sc_rings[iz + 1][j]))
    bmesh.ops.recalc_face_normals(sub_c, faces=sub_c.faces)
    res = bmesh.ops.extrude_face_region(sub_c, geom=sub_c.faces[:])
    ex_verts = [g for g in res["geom"] if isinstance(g, bmesh.types.BMVert)]
    for v in ex_verts:
        out_dir = Vector((v.co.x, v.co.y, 0.0))
        if out_dir.length > 1e-4:
            out_dir.normalize()
        v.co += out_dir * 0.024
    _append_sub(bm, sub_c)
    # Remove temporary collar verts from main bm (only kept in sub_c)
    for r in c_rings:
        for v in r:
            bm.verts.remove(v)

    # --- 4 Flowing Tattered Ceremonial Ribbon Stoles hanging cleanly outside the torso ---
    stole_angles = [
        (math.radians(74.0), 0.27, 1.38, 0.22),    # front-right hanging stole
        (math.radians(106.0), 0.27, 1.38, 0.28),   # front-left hanging stole
        (math.radians(-68.0), 0.28, 1.44, 0.16),   # rear-right billowing cloak banner
        (math.radians(-112.0), 0.28, 1.44, 0.18),  # rear-left billowing cloak banner
    ]
    for idx, (ang, r_top, z_top, z_bot) in enumerate(stole_angles):
        ca, sa = math.cos(ang), math.sin(ang)
        pts = []
        rads = []
        steps = 12
        for s in range(steps):
            t = s / (steps - 1)
            z = z_top * (1.0 - t) + z_bot * t
            rad = r_top + 0.18 * (t ** 1.1) + 0.03 * math.sin(t * math.pi * 2.0 + idx)
            sway = 0.035 * math.sin(t * math.pi * 1.5 + idx * 1.7)
            pts.append((ca * rad - sa * sway, sa * rad + ca * sway, z))
            rads.append(0.042 * (1.0 - 0.58 * t))
        add_curved_tube(bm, pts, rads, segs=6, cap_start=True, cap_end=True,
                        ridge_amp=0.35, ridge_freq=2.0)

    return finalize_mesh_obj("psy_weaver_robes", bm, smooth=True, uv_island_margin=0.018)


# ---------------------------------------------------------------------------
# 2. Dark Neural Harness, Pauldrons, Dorsal Spine Antennae & Gaunt Ribcage
# ---------------------------------------------------------------------------

def build_psy_weaver_armor_and_mask():
    bm_metal = bmesh.new()
    bm_flesh = bmesh.new()

    # Layered dark obsidian-metal shoulder mantle bar & sweeping spiked pauldrons
    add_bevel_box(bm_metal, (0.0, 0.0, 1.49), (0.62, 0.24, 0.09),
                  bevel=0.018, taper_top=(0.94, 0.88))
    for s in (-1.0, 1.0):
        # Sweeping sharp gothic pauldron wing
        add_bevel_box(bm_metal, (0.31 * s, 0.0, 1.54), (0.18, 0.26, 0.12),
                      rot=(0.06, -0.32 * s, 0.0), bevel=0.016,
                      taper_top=(0.72, 0.80))
        # Curved dorsal psionic receiver spire jutting off each pauldron!
        pts = [
            (0.32 * s, -0.04, 1.56),
            (0.38 * s, -0.10, 1.72),
            (0.35 * s, -0.14, 1.88),
        ]
        add_curved_tube(bm_metal, pts, [0.042, 0.022, 0.006], segs=7)

    # Dorsal neural vertebrae & spine conduit rod running down the back
    for iz in range(5):
        z = 1.10 + iz * 0.095
        y = -0.17 - 0.02 * math.sin(iz * 0.8)
        add_bevel_box(bm_metal, (0.0, y, z), (0.10 - iz * 0.008, 0.08, 0.055),
                      rot=(-0.22, 0.0, 0.0), bevel=0.012, taper_top=(0.78, 0.72))

    # Exposed bony rib-arches & dark neural sternum plate hugging cleanly outside the robe chest!
    add_bevel_box(bm_metal, (0.0, 0.195, 1.32), (0.14, 0.06, 0.28),
                  rot=(0.08, 0.0, 0.0), bevel=0.014,
                  taper_top=(1.15, 0.90), taper_bot=(0.55, 0.80))
    for ir in range(4):
        z = 1.20 + ir * 0.068
        w = 0.15 + 0.025 * ir
        for s in (-1.0, 1.0):
            pts = [
                (0.04 * s, 0.225, z),
                (w * 0.78 * s, 0.205, z + 0.012),
                (w * 1.04 * s, 0.11, z + 0.024),
            ]
            add_curved_tube(bm_flesh, pts, [0.017, 0.015, 0.011], segs=6)

    # Gaunt neck tendons + hollowed lower face mask / cheekbones cradling the exposed cranium!
    add_curved_tube(bm_flesh, [(0.0, 0.0, 1.48), (0.0, 0.02, 1.62)], [0.072, 0.062], segs=10)
    # Desiccated lower skull / gaunt jaw & hollowed cheeks (Z = 1.56..1.72 m)
    add_ellipsoid(bm_flesh, (0.0, 0.035, 1.64), (0.105, 0.115, 0.105), subdivs=3)
    # Sharp gaunt angular iron-maw respirator mask covering lower jaw cleanly below eyes
    add_bevel_box(bm_metal, (0.0, 0.12, 1.590), (0.13, 0.095, 0.085),
                  rot=(-0.22, 0.0, 0.0), bevel=0.016,
                  taper_top=(1.08, 0.92), taper_bot=(0.56, 0.68))
    # Sloped dark brow-cheek ridges framing cleanly BELOW & OUTSIDE the glowing eyes
    for s in (-1.0, 1.0):
        add_bevel_box(bm_metal, (0.082 * s, 0.112, 1.622), (0.068, 0.065, 0.036),
                      rot=(-0.10, -0.26 * s, -0.32 * s), bevel=0.010)
    # Dark metallic neural circlet bolted around the temples below the glowing brain!
    add_torus_ring(bm_metal, (0.0, 0.025, 1.715), 0.158, 0.022,
                   rot=(-0.12, 0.0, 0.0), major_segs=24, minor_segs=6)

    obj_metal = finalize_mesh_obj("psy_weaver_harness", bm_metal, smooth=False, uv_island_margin=0.02)
    obj_flesh = finalize_mesh_obj("psy_weaver_gaunt_body", bm_flesh, smooth=True, uv_island_margin=0.02)
    return obj_metal, obj_flesh


# ---------------------------------------------------------------------------
# 3. Exposed Bioluminescent Neural Cranium & Spiked Crown (`weakpoint_glow`)
# ---------------------------------------------------------------------------

def build_psy_weaver_crown(pivot):
    bm_brain = bmesh.new()
    bm_spikes = bmesh.new()
    px, py, pz = pivot

    # Swollen exposed glowing magenta neural cranium (organic brain hemispheres + sulci!)
    for s in (-1.0, 1.0):
        sub = bmesh.new()
        bmesh.ops.create_icosphere(sub, subdivisions=3, radius=1.0)
        for v in sub.verts:
            p = v.co
            # Deep convoluted brain-lobe folds via multi-octave ridged noise
            n1 = noise.noise(p * 3.8 + Vector((s * 1.4, 0.7, 2.1)))
            n2 = noise.noise(p * 7.5 + Vector((-s * 0.9, 2.3, -1.2)))
            ridge = 1.0 - 0.14 * abs(n1) - 0.06 * abs(n2)
            local = Vector((
                p.x * 0.115 * ridge + 0.052 * s,
                p.y * 0.165 * ridge - 0.015,
                p.z * 0.145 * ridge + 0.055,
            ))
            v.co = local
        _append_sub(bm_brain, sub)

    # Glowing magenta psychic halo crest behind the cranium
    add_torus_ring(bm_brain, (0.0, -0.04, 0.10), 0.185, 0.014,
                   rot=(math.pi * 0.5 - 0.18, 0.0, 0.0), major_segs=28, minor_segs=6)

    # 7 sweeping curved dark-obsidian crown talons framing the SIDES and BACK of the brain
    # (leaves the glowing forehead/brain open and menacing from the front!)
    for i in range(7):
        ang = math.radians(-118.0) + (math.radians(236.0) * i) / 6.0  # centered on -Y (rear), flaring to temples
        ca, sa = math.cos(ang - math.pi * 0.5), math.sin(ang - math.pi * 0.5)
        h = 0.35 - 0.022 * abs(i - 3)
        pts = [
            (ca * 0.148, sa * 0.148, -0.01),
            (ca * 0.228, sa * 0.228, h * 0.50),
            (ca * 0.195, sa * 0.195, h),
        ]
        add_curved_tube(bm_spikes, pts, [0.026, 0.016, 0.004], segs=7)

    # Glowing burning narrow eyes clearly visible in front of the mask sockets
    for s in (-1.0, 1.0):
        add_ellipsoid(
            bm_brain,
            (0.044 * s - px, 0.146 - py, 1.662 - pz),
            (0.024, 0.016, 0.013),
            rot=(0.0, 0.0, -0.28 * s),
            subdivs=2,
        )
    # Glowing psionic sternum sigil crystal recessed on chest plate
    add_ellipsoid(
        bm_brain,
        (0.0 - px, 0.228 - py, 1.34 - pz),
        (0.036, 0.022, 0.072),
        subdivs=2,
    )

    obj_brain = finalize_mesh_obj("psy_weaver_neural_cranium", bm_brain, smooth=True, uv_island_margin=0.02)
    obj_spikes = finalize_mesh_obj("psy_weaver_crown_spikes", bm_spikes, smooth=False, uv_island_margin=0.02)
    return obj_brain, obj_spikes


# ---------------------------------------------------------------------------
# 4. Elongated Gaunt Channeling Arms + Clawed Hands + Palm Orbs (`limb_l`, `limb_r`)
# ---------------------------------------------------------------------------

def build_psy_weaver_arm(name, side_sign):
    """Builds an elongated gaunt spellcasting arm around `(0, 0, 0)` shoulder pivot, reaching forward (+Y)."""
    bm_sleeve = bmesh.new()
    bm_hand = bmesh.new()
    bm_metal = bmesh.new()
    bm_orb = bmesh.new()
    s = side_sign

    # Upper arm & bent gaunt forearm reaching ominously forward (+Y)
    arm_pts = [
        (0.0, 0.0, 0.0),
        (0.08 * s, 0.16, -0.20),   # gaunt elbow
        (0.06 * s, 0.40, -0.14),   # raised forearm
        (0.03 * s, 0.60, -0.06),   # withered wrist
    ]
    add_curved_tube(bm_sleeve, arm_pts, [0.072, 0.056, 0.044, 0.036], segs=9)

    # Draped hanging tattered sleeve cuff drooping beneath elbow/forearm!
    for k in range(3):
        u = k / 2.0
        y0 = 0.20 + u * 0.24
        z0 = -0.18 + u * 0.08
        hang = 0.30 - u * 0.06
        pts = [
            (0.07 * s, y0, z0),
            (0.08 * s, y0 - 0.04, z0 - hang * 0.55),
            (0.06 * s, y0 - 0.09, z0 - hang),
        ]
        add_curved_tube(bm_sleeve, pts, [0.042, 0.030, 0.008], segs=6)

    # Dark metal neural shackle cuff around the wrist
    add_torus_ring(bm_metal, (0.03 * s, 0.58, -0.07), 0.046, 0.015,
                   rot=(math.pi * 0.5 - 0.35, 0.0, 0.0), major_segs=14, minor_segs=6)

    # Gaunt bony palm + 4 long spindly crooked channeling claws!
    palm = Vector((0.03 * s, 0.65, -0.04))
    add_ellipsoid(bm_hand, palm, (0.044, 0.065, 0.030), rot=(0.25, 0.0, 0.0), subdivs=2)
    for f in range(4):
        spread = (f - 1.5) * 0.026
        f_pts = [
            (palm.x + spread, palm.y + 0.04, palm.z + 0.01),
            (palm.x + spread * 1.45, palm.y + 0.13, palm.z + 0.035),
            (palm.x + spread * 1.70, palm.y + 0.21, palm.z - 0.015),
        ]
        add_curved_tube(bm_hand, f_pts, [0.013, 0.009, 0.003], segs=6)

    # Floating glowing magenta psionic energy orb hovering cleanly above the splayed claws!
    add_ellipsoid(bm_orb, (palm.x - 0.01 * s, palm.y + 0.10, palm.z + 0.09),
                  (0.046, 0.046, 0.046), subdivs=2)

    obj_sleeve = finalize_mesh_obj(name + "_sleeve", bm_sleeve, smooth=True, uv_island_margin=0.02)
    obj_hand = finalize_mesh_obj(name + "_hand", bm_hand, smooth=True, uv_island_margin=0.02)
    obj_metal = finalize_mesh_obj(name + "_shackle", bm_metal, smooth=False, uv_island_margin=0.02)
    obj_orb = finalize_mesh_obj(name + "_orb", bm_orb, smooth=True, uv_island_margin=0.02)
    return obj_sleeve, obj_hand, obj_metal, obj_orb


# ---------------------------------------------------------------------------
# 5. Orbiting Psionic Suppression Rings & Obsidian Rune Shards (`grav_halo`)
# ---------------------------------------------------------------------------

def build_psy_weaver_ring():
    bm_energy = bmesh.new()
    bm_runes = bmesh.new()

    # Primary outer luminous magenta suppression ring + tilted harmonic inner ring
    add_torus_ring(bm_energy, (0.0, 0.0, 0.0), 0.62, 0.018, rot=(0.10, -0.06, 0.0),
                   major_segs=40, minor_segs=6)
    add_torus_ring(bm_energy, (0.0, 0.0, 0.05), 0.48, 0.012, rot=(-0.16, 0.12, 0.0),
                   major_segs=36, minor_segs=6)

    # 6 floating jagged obsidian psychic rune-shards orbiting along the outer ring
    for i in range(6):
        ang = (2.0 * math.pi * i) / 6.0
        ca, sa = math.cos(ang), math.sin(ang)
        z = 0.06 * math.sin(ang * 2.0)
        add_bevel_box(
            bm_runes,
            (ca * 0.64, sa * 0.64, z),
            (0.042, 0.088, 0.155),
            rot=(0.18 * sa, -0.18 * ca, ang),
            bevel=0.008,
            taper_top=(0.45, 0.45),
            taper_bot=(0.45, 0.45),
        )
        # Small glowing psychic node dot inside each shard
        add_ellipsoid(bm_energy, (ca * 0.64, sa * 0.64, z), (0.028, 0.028, 0.028), subdivs=2)

    obj_energy = finalize_mesh_obj("psy_weaver_ring_energy", bm_energy, smooth=True, uv_island_margin=0.02)
    obj_runes = finalize_mesh_obj("psy_weaver_ring_runes", bm_runes, smooth=False, uv_island_margin=0.02)
    return obj_energy, obj_runes


# ---------------------------------------------------------------------------
# Procedural Cycles PBR Shaders (Self-Only AO, Dark Occult Cloth + Neon Brain!)
# ---------------------------------------------------------------------------

def make_occult_robe_shader():
    """Dark weathered charcoal-eggplant ceremonial cloth with subtle magenta hem rune veins."""
    mat = bpy.data.materials.new("psy_robe_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 4.2
    n_macro.inputs["Detail"].default_value = 7.0
    n_macro.inputs["Roughness"].default_value = 0.68
    nt.links.new(tc.outputs["Object"], n_macro.inputs["Vector"])

    # Fine woven cloth grain
    n_weave = nt.nodes.new("ShaderNodeTexNoise")
    n_weave.inputs["Scale"].default_value = 34.0
    n_weave.inputs["Detail"].default_value = 5.0
    nt.links.new(tc.outputs["Object"], n_weave.inputs["Vector"])

    cloth = nt.nodes.new("ShaderNodeValToRGB")
    cloth.color_ramp.elements[0].position = 0.22
    cloth.color_ramp.elements[0].color = (0.015, 0.010, 0.024, 1.0)   # abyssal charcoal-violet
    e1 = cloth.color_ramp.elements.new(0.55)
    e1.color = (0.048, 0.032, 0.072, 1.0)                             # dark ritual eggplant
    cloth.color_ramp.elements[1].position = 0.86
    cloth.color_ramp.elements[1].color = (0.105, 0.075, 0.145, 1.0)   # dusty weathered folds
    nt.links.new(n_macro.outputs["Fac"], cloth.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.28

    mul_ao = nt.nodes.new("ShaderNodeMix")
    mul_ao.data_type = "RGBA"
    mul_ao.blend_type = "MULTIPLY"
    mul_ao.inputs["Factor"].default_value = 0.86
    nt.links.new(cloth.outputs["Color"], mul_ao.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul_ao.inputs["B"])

    # Faint glowing magenta psychic threads along high-noise fabric seams
    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 7.2
    nt.links.new(tc.outputs["Object"], vor.inputs["Vector"])

    thread = nt.nodes.new("ShaderNodeValToRGB")
    thread.color_ramp.elements[0].position = 0.0
    thread.color_ramp.elements[0].color = (0.86, 0.32, 0.98, 1.0)
    thread.color_ramp.elements[1].position = 0.020
    thread.color_ramp.elements[1].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], thread.inputs["Fac"])

    tmask = nt.nodes.new("ShaderNodeValToRGB")
    tmask.color_ramp.elements[0].position = 0.62
    tmask.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    tmask.color_ramp.elements[1].position = 0.82
    tmask.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    nt.links.new(n_macro.outputs["Fac"], tmask.inputs["Fac"])

    tmul = nt.nodes.new("ShaderNodeMix")
    tmul.data_type = "RGBA"
    tmul.blend_type = "MULTIPLY"
    tmul.inputs["Factor"].default_value = 1.0
    nt.links.new(thread.outputs["Color"], tmul.inputs["A"])
    nt.links.new(tmask.outputs["Color"], tmul.inputs["B"])

    nt.links.new(mul_ao.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(tmul.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 0.65
    bsdf.inputs["Roughness"].default_value = 0.84
    bsdf.inputs["Metallic"].default_value = 0.02
    return mat


def make_neural_cranium_shader():
    """Exposed bioluminescent magenta brain lobes with dark synaptic sulci and hot pink-white core."""
    mat = bpy.data.materials.new("psy_cranium_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")

    # Domain-warped organic brain sulci / glowing synaptic plasma
    warp = nt.nodes.new("ShaderNodeTexNoise")
    warp.inputs["Scale"].default_value = 6.5
    warp.inputs["Detail"].default_value = 7.0
    nt.links.new(tc.outputs["Object"], warp.inputs["Vector"])

    w_sc = nt.nodes.new("ShaderNodeVectorMath")
    w_sc.operation = "SCALE"
    w_sc.inputs["Scale"].default_value = 0.26
    nt.links.new(warp.outputs["Color"], w_sc.inputs[0])

    w_ad = nt.nodes.new("ShaderNodeVectorMath")
    w_ad.operation = "ADD"
    nt.links.new(tc.outputs["Object"], w_ad.inputs[0])
    nt.links.new(w_sc.outputs["Vector"], w_ad.inputs[1])

    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 11.0
    nt.links.new(w_ad.outputs["Vector"], vor.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.025
    ramp.color_ramp.elements[0].color = (0.14, 0.02, 0.20, 1.0)    # dark synaptic furrow
    e1 = ramp.color_ramp.elements.new(0.16)
    e1.color = (0.68, 0.16, 0.86, 1.0)                              # deep electric orchid
    e2 = ramp.color_ramp.elements.new(0.42)
    e2.color = (0.94, 0.44, 0.98, 1.0)                              # signature psionic magenta
    ramp.color_ramp.elements[1].position = 0.72
    ramp.color_ramp.elements[1].color = (1.0, 0.92, 1.0, 1.0)       # blazing psychic core
    nt.links.new(vor.outputs["Distance"], ramp.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.12

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.48
    nt.links.new(ramp.outputs["Color"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    nt.links.new(mul.outputs["Result"], bsdf.inputs["Base Color"])
    nt.links.new(mul.outputs["Result"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 1.95
    bsdf.inputs["Roughness"].default_value = 0.16
    bsdf.inputs["Metallic"].default_value = 0.0
    return mat


def make_gaunt_flesh_shader():
    """Desiccated pale corpse-ash skin for bony ribs, neck, and gaunt clawed hands."""
    mat = bpy.data.materials.new("psy_flesh_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    n = nt.nodes.new("ShaderNodeTexNoise")
    n.inputs["Scale"].default_value = 9.0
    n.inputs["Detail"].default_value = 7.0
    nt.links.new(tc.outputs["Object"], n.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.24
    ramp.color_ramp.elements[0].color = (0.14, 0.11, 0.16, 1.0)
    ramp.color_ramp.elements[1].position = 0.80
    ramp.color_ramp.elements[1].color = (0.32, 0.27, 0.34, 1.0)
    nt.links.new(n.outputs["Fac"], ramp.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.only_local = True
    ao.samples = 16
    ao.inputs["Distance"].default_value = 0.16

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.78
    nt.links.new(ramp.outputs["Color"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    nt.links.new(mul.outputs["Result"], bsdf.inputs["Base Color"])
    bsdf.inputs["Roughness"].default_value = 0.60
    bsdf.inputs["Metallic"].default_value = 0.02
    return mat


def make_dark_alloy_shader():
    """Weathered dark gunmetal-obsidian for neural harness, mask, crown talons, and rune shards."""
    mat = bpy.data.materials.new("psy_alloy_proc")
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    n = nt.nodes.new("ShaderNodeTexNoise")
    n.inputs["Scale"].default_value = 10.0
    n.inputs["Detail"].default_value = 6.0
    nt.links.new(tc.outputs["Object"], n.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.25
    ramp.color_ramp.elements[0].color = (0.04, 0.04, 0.065, 1.0)
    ramp.color_ramp.elements[1].position = 0.80
    ramp.color_ramp.elements[1].color = (0.14, 0.12, 0.19, 1.0)
    nt.links.new(n.outputs["Fac"], ramp.inputs["Fac"])

    edge = nt.nodes.new("ShaderNodeValToRGB")
    edge.color_ramp.elements[0].position = 0.520
    edge.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    edge.color_ramp.elements[1].position = 0.585
    edge.color_ramp.elements[1].color = (0.30, 0.22, 0.36, 1.0)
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
    ao.inputs["Distance"].default_value = 0.20

    mul = nt.nodes.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 0.78
    nt.links.new(add_e.outputs["Result"], mul.inputs["A"])
    nt.links.new(ao.outputs["Color"], mul.inputs["B"])

    nt.links.new(mul.outputs["Result"], bsdf.inputs["Base Color"])
    bsdf.inputs["Roughness"].default_value = 0.32
    bsdf.inputs["Metallic"].default_value = 0.68
    return mat


def bake_clean_maps(obj, proc_mat, final_mat_name, img_size=512,
                    roughness_val=0.50, metallic_val=0.10, emissive_strength=0.8,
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


def make_emissive_mat(name, base_rgba, emit_rgb, emit_strength=2.5, roughness=0.10):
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
    limb_l.location = (-0.29, 0.02, 1.46)
    limb_l.parent = mob_body

    limb_r = bpy.data.objects.new("limb_r", None)
    bpy.context.collection.objects.link(limb_r)
    limb_r.location = (0.29, 0.02, 1.46)
    limb_r.parent = mob_body

    crown_pivot = (0.0, 0.02, 1.72)
    weakpoint_glow = bpy.data.objects.new("weakpoint_glow", None)
    bpy.context.collection.objects.link(weakpoint_glow)
    weakpoint_glow.location = crown_pivot
    weakpoint_glow.parent = mob_body

    grav_halo = bpy.data.objects.new("grav_halo", None)
    bpy.context.collection.objects.link(grav_halo)
    grav_halo.location = (0.0, 0.0, 1.18)
    grav_halo.parent = mob_body

    # Sculpt meshes
    robes_obj = build_psy_weaver_robes()
    harness_obj, flesh_obj = build_psy_weaver_armor_and_mask()
    cranium_obj, spikes_obj = build_psy_weaver_crown(crown_pivot)

    arm_l_sleeve, arm_l_hand, arm_l_shackle, arm_l_orb = build_psy_weaver_arm("psy_weaver_arm_l", -1.0)
    arm_r_sleeve, arm_r_hand, arm_r_shackle, arm_r_orb = build_psy_weaver_arm("psy_weaver_arm_r", +1.0)

    ring_energy_obj, ring_runes_obj = build_psy_weaver_ring()

    # Bake Cycles textures (compact 512/256 maps, self-only AO!)
    robe_proc = make_occult_robe_shader()
    alloy_proc = make_dark_alloy_shader()
    flesh_proc = make_gaunt_flesh_shader()

    bake_clean_maps(robes_obj, robe_proc, "psy_weaver_robes_mat",
                    img_size=512, roughness_val=0.84, metallic_val=0.02, emissive_strength=0.65, bake_emit=True)
    bake_clean_maps(harness_obj, alloy_proc, "psy_weaver_harness_mat",
                    img_size=256, roughness_val=0.32, metallic_val=0.68, emissive_strength=0.0, bake_emit=False)
    bake_clean_maps(flesh_obj, flesh_proc, "psy_weaver_flesh_mat",
                    img_size=256, roughness_val=0.60, metallic_val=0.02, emissive_strength=0.0, bake_emit=False)
    bake_clean_maps(cranium_obj, make_neural_cranium_shader(), "psy_weaver_cranium_mat",
                    img_size=256, roughness_val=0.16, metallic_val=0.0, emissive_strength=1.95, bake_emit=True)
    bake_clean_maps(spikes_obj, alloy_proc, "psy_weaver_spikes_mat",
                    img_size=128, roughness_val=0.28, metallic_val=0.72, emissive_strength=0.0, bake_emit=False)

    bake_clean_maps(arm_l_sleeve, robe_proc, "psy_weaver_arm_l_sleeve_mat",
                    img_size=256, roughness_val=0.84, metallic_val=0.02, emissive_strength=0.55, bake_emit=True)
    bake_clean_maps(arm_r_sleeve, robe_proc, "psy_weaver_arm_r_sleeve_mat",
                    img_size=256, roughness_val=0.84, metallic_val=0.02, emissive_strength=0.55, bake_emit=True)
    bake_clean_maps(arm_l_hand, flesh_proc, "psy_weaver_arm_l_hand_mat",
                    img_size=128, roughness_val=0.60, metallic_val=0.02, emissive_strength=0.0, bake_emit=False)
    bake_clean_maps(arm_r_hand, flesh_proc, "psy_weaver_arm_r_hand_mat",
                    img_size=128, roughness_val=0.60, metallic_val=0.02, emissive_strength=0.0, bake_emit=False)

    shackle_mat = bpy.data.materials.new("psy_weaver_shackle_mat")
    sb = shackle_mat.node_tree.nodes.get("Principled BSDF")
    sb.inputs["Base Color"].default_value = (0.09, 0.08, 0.14, 1.0)
    sb.inputs["Roughness"].default_value = 0.30
    sb.inputs["Metallic"].default_value = 0.78

    magenta_mat = make_emissive_mat("psy_weaver_magenta_energy_mat",
                                    (0.92, 0.18, 0.98, 1.0), (0.94, 0.16, 1.0), emit_strength=1.65)
    ring_mat = make_emissive_mat("psy_weaver_ring_energy_mat",
                                 (0.92, 0.18, 0.98, 1.0), (0.94, 0.16, 1.0), emit_strength=1.55)
    rune_mat = bpy.data.materials.new("psy_weaver_rune_obsidian_mat")
    rb = rune_mat.node_tree.nodes.get("Principled BSDF")
    rb.inputs["Base Color"].default_value = (0.04, 0.03, 0.07, 1.0)
    rb.inputs["Roughness"].default_value = 0.25
    rb.inputs["Metallic"].default_value = 0.62

    arm_l_shackle.data.materials.append(shackle_mat)
    arm_r_shackle.data.materials.append(shackle_mat)
    arm_l_orb.data.materials.append(magenta_mat)
    arm_r_orb.data.materials.append(magenta_mat)
    ring_energy_obj.data.materials.append(ring_mat)
    ring_runes_obj.data.materials.append(rune_mat)

    # Parent meshes to articulated pivots
    robes_obj.parent = mob_body
    harness_obj.parent = mob_body
    flesh_obj.parent = mob_body

    cranium_obj.parent = weakpoint_glow
    spikes_obj.parent = weakpoint_glow

    arm_l_sleeve.parent = limb_l
    arm_l_hand.parent = limb_l
    arm_l_shackle.parent = limb_l
    arm_l_orb.parent = limb_l

    arm_r_sleeve.parent = limb_r
    arm_r_hand.parent = limb_r
    arm_r_shackle.parent = limb_r
    arm_r_orb.parent = limb_r

    ring_energy_obj.parent = grav_halo
    ring_runes_obj.parent = grav_halo

    all_objs = [
        robes_obj, harness_obj, flesh_obj, cranium_obj, spikes_obj,
        arm_l_sleeve, arm_l_hand, arm_l_shackle, arm_l_orb,
        arm_r_sleeve, arm_r_hand, arm_r_shackle, arm_r_orb,
        ring_energy_obj, ring_runes_obj,
    ]
    total_tris = 0
    for o in all_objs:
        o.data.validate(verbose=False)
        tris = sum(max(0, len(p.vertices) - 2) for p in o.data.polygons)
        total_tris += tris
        print(f"[build_psy_weaver_glb] {o.name}: {tris} tris")
    print(f"[build_psy_weaver_glb] TOTAL TRIS = {total_tris}")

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
    print(f"[build_psy_weaver_glb] Exported {out_path} ({sz / 1024.0:.1f} KiB)")


if __name__ == "__main__":
    main()
