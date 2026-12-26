# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 sculptor and Cycles 3-map PBR baker for the 8th Step-16 mob:
`PHANTOM` (`assets/models/mobs/phantom.glb`).

Anatomy & silhouette (~1.82 m tall, hunched cyber-skeletal stealth stalker):
  - `mob_body`: hunched skeletal ribcage, articulated cybernetic spine vertebrae,
    angular stealth skull cowl with recessed optic visor, tattered multi-strip
    phase shroud draping from hunched shoulders with jagged torn hem strips.
  - `weakpoint_glow`: pulsing cyan cyber-phase chest reactor core + twin glowing
    cyan ocular slits recessed under the cowl.
  - `limb_l` / `limb_r`: elongated gaunt upper/lower arms with forearm stabilizer
    fins and 5 long articulated curved cyber-clawed fingers per hand.
  - `leg_rl` / `leg_rr`: digitigrade cyber-skeletal legs with thigh pistons,
    blade-strut shins, and clawed stealth feet grounded flush at Z = 0.000.
"""

import math
import os
import sys
import bmesh
import bpy
from mathutils import Euler, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sculpt_common import (
    OrganicSculptBuilder,
    add_bevel_box,
    add_curved_tube,
    add_ellipsoid_mesh,
    bake_atlas_pbr_maps,
    bake_pbr_maps,
    bmesh_to_object,
    create_empty,
    ground_and_export_glb,
    make_glossy_detail_mat,
    make_organic_fur_shader,
    parse_output_path,
    reset_scene,
    smart_uv_unwrap,
)


def make_phantom_shroud_shader():
    """Dark weathered optical-cloak weave with cyan phase edge-circuitry & AO."""
    mat = bpy.data.materials.new("phantom_shroud_proc")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(geom.outputs["Position"], sep.inputs["Vector"])

    # Fine micro-carbon stealth fabric weave + tattered dirt gradient
    n_weave = nt.nodes.new("ShaderNodeTexVoronoi")
    n_weave.inputs["Scale"].default_value = 95.0
    nt.links.new(geom.outputs["Position"], n_weave.inputs["Vector"])

    n_noise = nt.nodes.new("ShaderNodeTexNoise")
    n_noise.inputs["Scale"].default_value = 11.0
    n_noise.inputs["Detail"].default_value = 8.0
    n_noise.inputs["Roughness"].default_value = 0.65
    nt.links.new(geom.outputs["Position"], n_noise.inputs["Vector"])

    # Faint optical-cloak hex shimmer veins
    wave = nt.nodes.new("ShaderNodeTexWave")
    wave.wave_type = "BANDS"
    wave.inputs["Scale"].default_value = 14.0
    wave.inputs["Distortion"].default_value = 6.5
    wave.inputs["Detail"].default_value = 4.0
    nt.links.new(geom.outputs["Position"], wave.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.18
    ramp.color_ramp.elements[0].color = (0.045, 0.068, 0.095, 1.0)
    e1 = ramp.color_ramp.elements.new(0.58)
    e1.color = (0.11, 0.17, 0.22, 1.0)
    ramp.color_ramp.elements[2].position = 0.88
    ramp.color_ramp.elements[2].color = (0.18, 0.30, 0.38, 1.0)
    nt.links.new(n_noise.outputs["Fac"], ramp.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 8
    ao.inputs["Distance"].default_value = 0.22
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.55
    nt.links.new(ramp.outputs["Color"], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    # Roughness variation across carbon panels vs frayed cloth
    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.2
    r_map.inputs["From Max"].default_value = 0.85
    r_map.inputs["To Min"].default_value = 0.28
    r_map.inputs["To Max"].default_value = 0.78
    r_map.clamp = True
    nt.links.new(n_noise.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.32

    # Crisp bump from weave + folds
    mix_h = nt.nodes.new("ShaderNodeMath")
    mix_h.operation = "MULTIPLY_ADD"
    mix_h.inputs[1].default_value = 0.55
    nt.links.new(n_weave.outputs["Distance"], mix_h.inputs[0])
    nt.links.new(n_noise.outputs["Fac"], mix_h.inputs[2])
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.45
    bump.inputs["Distance"].default_value = 0.012
    nt.links.new(mix_h.outputs["Value"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])

    # Subtle cyan phase circuit threads on edges
    em_ramp = nt.nodes.new("ShaderNodeValToRGB")
    em_ramp.color_ramp.elements[0].position = 0.86
    em_ramp.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    em_ramp.color_ramp.elements[1].position = 0.96
    em_ramp.color_ramp.elements[1].color = (0.08, 0.58, 0.75, 1.0)
    nt.links.new(wave.outputs["Fac"], em_ramp.inputs["Fac"])
    nt.links.new(em_ramp.outputs["Color"], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 0.65
    return mat


def make_phantom_skeleton_shader():
    """Dark titanium cyber-bone exoskeleton with metallic wear and normal relief."""
    return make_organic_fur_shader(
        "phantom_skel_proc",
        primary_rgb=(0.14, 0.17, 0.22),
        belly_rgb=(0.08, 0.10, 0.14),
        dorsal_rgb=(0.24, 0.29, 0.35),
        z_belly=0.25,
        z_dorsal=1.70,
        fur_scale=28.0,
        fur_stretch_y=1.4,
        bump_strength=0.38,
        rough_base=0.38,
        rough_var=0.14,
        ao_darkness=0.50,
        metallic=0.72,
    )


def build_phantom_torso_and_head():
    """Hunched cyber-skeletal torso, ribcage, spine, pelvis, and hooded skull."""
    sb = OrganicSculptBuilder("phantom_torso_skel", resolution=0.014)
    # Pelvis & lumbar spine curving forward into a stealth predator hunch
    sb.add_ellipsoid((0.0, -0.05, 0.92), (0.14, 0.10, 0.09))
    sb.add_spine_chain(
        [
            (0.0, -0.06, 0.92),
            (0.0, -0.09, 1.08),
            (0.0, -0.08, 1.24),
            (0.0, -0.01, 1.40),
            (0.0, 0.11, 1.54),
            (0.0, 0.22, 1.62),
        ],
        [0.085, 0.072, 0.082, 0.105, 0.085, 0.068],
        aspect_x=1.05,
        aspect_z=0.95,
    )
    # Hunched muscular shoulder yoke + clavicles
    sb.add_mirrored_capsule((0.03, 0.02, 1.44), (0.24, 0.05, 1.42), 0.078, 0.068)
    sb.add_mirrored_ellipsoid((0.23, 0.03, 1.43), (0.08, 0.09, 0.085))
    # Gaunt skull cranium & jaw protruding forward under hood
    sb.add_ellipsoid((0.0, 0.24, 1.66), (0.095, 0.115, 0.105))
    sb.add_ellipsoid((0.0, 0.30, 1.60), (0.068, 0.085, 0.065), rot=(0.25, 0.0, 0.0))
    # Carve recessed optic visor & hollow chest cavity for the glowing phase core!
    sb.add_ellipsoid((0.0, 0.33, 1.64), (0.072, 0.042, 0.032), negative=True)
    sb.add_ellipsoid((0.0, 0.09, 1.32), (0.085, 0.075, 0.095), negative=True)

    torso_obj = sb.build_mesh(target_tris=4600, smooth_iters=3, voxel_size=0.012)

    # Add crisp cyber-skeletal ribs, dorsal spine fins, collarbone pistons & jaw mandible via BMesh
    bm = bmesh.new()
    # 5 pairs of curved skeletal ribs wrapping around the recessed cyan chest core
    for idx in range(5):
        z_rib = 1.42 - idx * 0.062
        y_back = -0.09 + idx * 0.010
        w_rib = 0.155 - idx * 0.012
        y_front = 0.11 - idx * 0.012
        for side in (-1.0, 1.0):
            pts = [
                (side * 0.03, y_back, z_rib + 0.015),
                (side * (w_rib * 0.82), y_back + 0.05, z_rib + 0.005),
                (side * w_rib, (y_back + y_front) * 0.5, z_rib - 0.010),
                (side * (w_rib * 0.65), y_front, z_rib - 0.022),
                (side * 0.055, y_front + 0.01, z_rib - 0.018),
            ]
            add_curved_tube(bm, pts, [0.016, 0.014, 0.013, 0.011, 0.009], segs=7)

    # 7 protruding dorsal cyber-vertebrae ridges along the hunched spine
    for idx in range(7):
        t = idx / 6.0
        y_s = -0.08 - 0.05 * math.sin(t * math.pi) + 0.16 * t
        z_s = 0.98 + 0.58 * t
        add_bevel_box(bm, (0.0, y_s - 0.045, z_s), (0.028, 0.072, 0.036),
                      rot=(-0.45 + 0.3 * t, 0.0, 0.0), bevel=0.006, segs=1)

    # Angular stealth skull face-plate + brow ridge + respirator vents
    add_bevel_box(bm, (0.0, 0.30, 1.67), (0.145, 0.065, 0.032), rot=(0.22, 0.0, 0.0), bevel=0.007, segs=1)
    for side in (-1.0, 1.0):
        add_bevel_box(bm, (side * 0.068, 0.28, 1.60), (0.032, 0.082, 0.052),
                      rot=(0.18, 0.0, side * 0.28), bevel=0.006, segs=1)
        # Shoulder phase-emitter fins
        add_bevel_box(bm, (side * 0.24, -0.02, 1.50), (0.035, 0.12, 0.095),
                      rot=(-0.35, side * 0.22, side * 0.15), bevel=0.006, segs=1)

    rib_obj = bmesh_to_object(bm, "phantom_cyber_ribs", subdiv_levels=1)
    return torso_obj, rib_obj


def build_phantom_shroud():
    """Tattered optical-cloak hood & layered jagged phase-shroud ribbons."""
    bm = bmesh.new()

    # Deep pointed assassin/stalker hood fitted closely over the hunched skull
    hood_rings = []
    n_u = 14
    n_v = 9
    for iv in range(n_v):
        t = iv / (n_v - 1)  # 0 = rear neck base, 1 = overhanging stealth brow rim
        y_c = -0.05 + t * 0.42
        z_c = 1.48 + 0.19 * math.sin(t * math.pi * 0.80) - 0.03 * (t ** 2)
        rx = 0.132 + 0.028 * math.sin(t * math.pi)
        rz = 0.125 + 0.028 * math.sin(t * math.pi)
        ring = []
        for iu in range(n_u):
            # Arch wrapping lower around cheekbones (-32 deg to +212 deg)
            ang = math.radians(-32.0 + (iu / (n_u - 1)) * 244.0)
            x = math.cos(ang) * rx
            z = z_c + math.sin(ang) * rz
            crest = 0.028 * max(0.0, math.sin(ang)) ** 3 * (0.35 + 0.65 * t)
            y_rim = y_c + (0.048 if iv == n_v - 1 else 0.0) * max(0.0, math.sin(ang))
            ring.append(bm.verts.new((x, y_rim, z + crest)))
        hood_rings.append(ring)
    for iv in range(n_v - 1):
        for iu in range(n_u - 1):
            bm.faces.new((hood_rings[iv][iu], hood_rings[iv][iu + 1],
                          hood_rings[iv + 1][iu + 1], hood_rings[iv + 1][iu]))

    # Draped continuous shoulder cowl mantle bridging hood base into tattered ribbons
    mantle_rings = []
    for iv in range(4):
        v = iv / 3.0
        z_m = 1.56 - v * 0.20
        rx_m = 0.15 + v * 0.17
        ry_m = 0.14 + v * 0.12
        y_shift = 0.04 - v * 0.06
        m_ring = []
        for iu in range(16):
            ang = math.radians(60.0 + (iu / 15.0) * 240.0)  # wraps back & shoulders, opens at front chest core
            x = math.sin(ang) * rx_m
            y = math.cos(ang) * ry_m + y_shift
            m_ring.append(bm.verts.new((x, y, z_m - 0.03 * abs(math.sin(ang)) * v)))
        mantle_rings.append(m_ring)
    for iv in range(3):
        for iu in range(15):
            bm.faces.new((mantle_rings[iv][iu], mantle_rings[iv][iu + 1],
                          mantle_rings[iv + 1][iu + 1], mantle_rings[iv + 1][iu]))

    # 11 tattered cloak ribbons draping from shoulders & upper back with jagged torn tails
    for i in range(11):
        frac = (i / 10.0) * 2.0 - 1.0  # -1..+1 around rear/sides of shoulders
        ang_sh = math.radians(180.0 + frac * 112.0)  # centered behind (-Y), wrapping to flanks
        len_strip = 0.88 + 0.28 * math.cos(frac * 2.4) + 0.14 * ((i % 3) - 1)
        w_top = 0.095
        w_bot = 0.022 + 0.018 * (i % 2)
        n_seg = 9
        strip_rows = []
        for s in range(n_seg):
            u = s / (n_seg - 1)
            r_rad = 0.21 + 0.11 * u + 0.035 * math.sin(u * 4.2 + i)
            z = 1.46 - u * len_strip
            cx = math.sin(ang_sh) * r_rad
            cy = math.cos(ang_sh) * r_rad - 0.04 * u
            # Tangential vector perpendicular to radial
            tx, ty = math.cos(ang_sh), -math.sin(ang_sh)
            w = w_top * (1.0 - 0.72 * (u ** 1.25))
            # Jagged flutter offset near bottom
            flutter = 0.025 * (u ** 2) * math.sin(i * 1.9 + u * 6.0)
            p_l = bm.verts.new((cx - tx * w * 0.5 + flutter, cy - ty * w * 0.5, z))
            p_m = bm.verts.new((cx + math.sin(ang_sh) * 0.016 + flutter, cy + math.cos(ang_sh) * 0.016, z - 0.008 * u))
            p_r = bm.verts.new((cx + tx * w * 0.5 + flutter, cy + ty * w * 0.5, z))
            strip_rows.append((p_l, p_m, p_r))
        for s in range(n_seg - 1):
            a0, a1, a2 = strip_rows[s]
            b0, b1, b2 = strip_rows[s + 1]
            bm.faces.new((a0, a1, b1, b0))
            bm.faces.new((a1, a2, b2, b1))

    # Solidify cloth ribbons slightly so both sides catch studio & WebGL lighting cleanly
    shroud_obj = bmesh_to_object(bm, "phantom_shroud_mesh", subdiv_levels=1)
    bpy.ops.object.select_all(action="DESELECT")
    bpy.context.view_layer.objects.active = shroud_obj
    shroud_obj.select_set(True)
    sol = shroud_obj.modifiers.new("Solidify", "SOLIDIFY")
    sol.thickness = 0.012
    sol.offset = 0.0
    bpy.ops.object.modifier_apply(modifier=sol.name)
    shroud_obj.select_set(False)
    return shroud_obj


def build_phantom_arm(name: str, side: float, pivot):
    """Elongated gaunt stealth arm with forearm blade-fin & 5 long curved claws."""
    px, py, pz = pivot
    bm = bmesh.new()
    # Shoulder joint + gaunt upper arm -> bent elbow -> elongated forearm -> wrist
    sh = Vector((px, py, pz))
    el = Vector((px + side * 0.09, py - 0.03, pz - 0.34))
    wr = Vector((px + side * 0.05, py + 0.24, pz - 0.56))
    add_curved_tube(bm, [sh, sh.lerp(el, 0.5), el], [0.052, 0.038, 0.034], segs=10)
    add_curved_tube(bm, [el, el.lerp(wr, 0.5), wr], [0.034, 0.030, 0.024], segs=10)
    # Armored shoulder pauldron shard & forearm stabilizer fin
    add_bevel_box(bm, sh + Vector((side * 0.03, 0.0, 0.03)), (0.08, 0.12, 0.09),
                  rot=(0.15, side * 0.35, 0.0), bevel=0.008, segs=1)
    add_bevel_box(bm, el.lerp(wr, 0.55) + Vector((side * 0.025, -0.02, -0.02)),
                  (0.018, 0.22, 0.048), rot=(-0.45, 0.0, side * 0.12), bevel=0.005, segs=1)
    # Palm fused directly to wrist (zero detachment gap!) + 5 elongated curved cyber-claws!
    palm = wr + Vector((0.0, 0.038, -0.018))
    add_curved_tube(bm, [wr, palm], [0.026, 0.028], segs=10)
    add_ellipsoid_mesh(bm, palm, (0.036, 0.056, 0.024), rot=(-0.30, 0.0, 0.0), u_segs=10, v_segs=8)
    finger_offsets = [
        (-side * 0.034, 0.01, -0.01, 0.13),   # thumb
        (-side * 0.020, 0.04, 0.00, 0.19),    # index
        (0.000,         0.05, 0.005, 0.21),   # middle (longest predatory claw)
        (side * 0.018,  0.04, 0.00, 0.18),    # ring
        (side * 0.032,  0.02, -0.01, 0.15),   # pinky
    ]
    for fx, fy, fz, flen in finger_offsets:
        p0 = palm + Vector((fx, fy, fz))
        p1 = p0 + Vector((fx * 0.4, flen * 0.45, -flen * 0.18))
        p2 = p1 + Vector((fx * 0.3, flen * 0.35, -flen * 0.34))
        p3 = p2 + Vector((fx * 0.1, flen * 0.18, -flen * 0.42))
        add_curved_tube(bm, [p0, p1, p2, p3], [0.0085, 0.0068, 0.0048, 0.0018], segs=6)

    return bmesh_to_object(bm, name, subdiv_levels=1, pivot_offset=pivot)


def build_phantom_leg(name: str, side: float, pivot):
    """Digitigrade cyber-skeletal stealth leg grounded cleanly at Z = 0.000."""
    px, py, pz = pivot
    bm = bmesh.new()
    hip = Vector((px, py, pz))
    knee = Vector((px + side * 0.03, py + 0.12, 0.54))
    hock = Vector((px + side * 0.02, py - 0.10, 0.24))
    foot = Vector((px + side * 0.02, py + 0.05, 0.032))
    add_curved_tube(bm, [hip, hip.lerp(knee, 0.5), knee], [0.068, 0.054, 0.042], segs=10)
    add_curved_tube(bm, [knee, knee.lerp(hock, 0.5), hock], [0.040, 0.030, 0.026], segs=10)
    add_curved_tube(bm, [hock, hock.lerp(foot, 0.5), foot], [0.025, 0.022, 0.024], segs=9)
    # Rear hydraulic calf tendon piston
    add_curved_tube(bm, [knee + Vector((0.0, -0.05, 0.0)), hock + Vector((0.0, -0.03, 0.02))],
                    [0.012, 0.010], segs=6)
    # Knee armor guard
    add_bevel_box(bm, knee + Vector((0.0, 0.045, 0.01)), (0.065, 0.055, 0.095),
                  rot=(0.20, 0.0, 0.0), bevel=0.007, segs=1)
    # 3 clawed stealth toes flat on Z = 0.000 + rear spur
    for tx, ty, tlen in [(-0.032, 0.02, 0.11), (0.0, 0.03, 0.13), (0.032, 0.02, 0.11)]:
        t0 = foot + Vector((tx, ty, 0.0))
        t1 = foot + Vector((tx * 1.15, ty + tlen * 0.65, -0.016))
        t2 = foot + Vector((tx * 1.20, ty + tlen, -0.026))
        add_curved_tube(bm, [t0, t1, t2], [0.013, 0.010, 0.004], segs=6)
    add_curved_tube(bm, [foot + Vector((0.0, -0.02, 0.0)), foot + Vector((0.0, -0.09, -0.024))],
                    [0.012, 0.005], segs=6)
    return bmesh_to_object(bm, name, subdiv_levels=1, pivot_offset=pivot)


def build_phantom_core_and_eyes(core_pivot):
    """Pulsing cyan phase core inside ribcage + glowing twin visor eyes."""
    bm = bmesh.new()
    cx, cy, cz = core_pivot
    # Faceted phase-crystal core + inner plasma halo rings
    add_ellipsoid_mesh(bm, (cx, cy, cz), (0.068, 0.058, 0.088), u_segs=14, v_segs=10)
    # Twin glowing cyan stealth eye slits recessed inside skull hood
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm, (side * 0.042, 0.325, 1.642), (0.022, 0.014, 0.008),
                           rot=(0.10, side * 0.18, -side * 0.22), u_segs=10, v_segs=8)
    return bmesh_to_object(bm, "phantom_phase_core_glow", subdiv_levels=1, pivot_offset=core_pivot)


def main():
    out_path = parse_output_path("assets/models/mobs/phantom.glb")
    reset_scene(samples=16)

    mob_body = create_empty("mob_body", (0.0, 0.0, 0.0))
    sh_l = (-0.25, 0.04, 1.42)
    sh_r = (0.25, 0.04, 1.42)
    hip_l = (-0.11, -0.05, 0.90)
    hip_r = (0.11, -0.05, 0.90)
    core_p = (0.0, 0.07, 1.32)

    limb_l = create_empty("limb_l", sh_l, parent=mob_body)
    limb_r = create_empty("limb_r", sh_r, parent=mob_body)
    leg_rl = create_empty("leg_rl", hip_l, parent=mob_body)
    leg_rr = create_empty("leg_rr", hip_r, parent=mob_body)
    weakpoint_glow = create_empty("weakpoint_glow", core_p, parent=mob_body)

    torso_obj, rib_obj = build_phantom_torso_and_head()
    shroud_obj = build_phantom_shroud()
    arm_l_obj = build_phantom_arm("phantom_arm_l", -1.0, sh_l)
    arm_r_obj = build_phantom_arm("phantom_arm_r", 1.0, sh_r)
    leg_l_obj = build_phantom_leg("phantom_leg_l", -1.0, hip_l)
    leg_r_obj = build_phantom_leg("phantom_leg_r", 1.0, hip_r)
    core_obj = build_phantom_core_and_eyes(core_p)

    # IMPORTANT: Cloak/body material names MUST start with `phantom_` (without `glow`/`aura`)
    # so `Mob3DRenderer` registers them into `rig.cloak_materials` for optical cloak & FLIR!
    shroud_proc = make_phantom_shroud_shader()
    skel_proc = make_phantom_skeleton_shader()

    bake_pbr_maps(shroud_obj, shroud_proc, "phantom_shroud_mat", img_size=1024,
                  metallic_val=0.28, bake_normal=True, bake_roughness=True,
                  bake_emit=True, emit_strength=0.65, alpha_mode="BLEND", alpha_val=0.86)
    bake_atlas_pbr_maps([torso_obj, rib_obj, arm_l_obj, arm_r_obj, leg_l_obj, leg_r_obj],
                        skel_proc, "phantom_body_mat", img_size=1024,
                        metallic_val=0.74, bake_normal=True, bake_roughness=True,
                        alpha_mode="BLEND", alpha_val=0.92)

    core_mat = make_glossy_detail_mat(
        "phantom_core_glow_mat",
        (0.55, 0.96, 1.0, 1.0),
        roughness=0.10,
        metallic=0.05,
        emit_rgb=(0.18, 0.88, 1.0),
        emit_strength=2.6,
    )
    core_obj.data.materials.append(core_mat)

    torso_obj.parent = mob_body
    rib_obj.parent = mob_body
    shroud_obj.parent = mob_body
    arm_l_obj.parent = limb_l
    arm_r_obj.parent = limb_r
    leg_l_obj.parent = leg_rl
    leg_r_obj.parent = leg_rr
    core_obj.parent = weakpoint_glow

    all_objs = [torso_obj, rib_obj, shroud_obj, arm_l_obj, arm_r_obj, leg_l_obj, leg_r_obj, core_obj]
    ground_and_export_glb(mob_body, all_objs, out_path, tag="build_phantom_glb")


if __name__ == "__main__":
    main()
