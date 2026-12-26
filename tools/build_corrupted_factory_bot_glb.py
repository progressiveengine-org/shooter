# SPDX-License-Identifier: AGPL-3.0-only
"""
Sculpts and Cycles-PBR-bakes assets/models/robots/corrupted_factory_bot.glb
(anomalous VW Baunatal industrial manipulator automaton with hydraulic pincers,
armored turret torso, exposed copper hydraulic hoses, flickering crimson optic,
and sparking anomaly veins).

Usage:
  blender --background --python tools/build_corrupted_factory_bot_glb.py -- assets/models/robots/corrupted_factory_bot.glb
"""

import math
import os
import sys
import bmesh
import bpy
from mathutils import Euler, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sculpt_common import (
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
)


def make_industrial_metal_shader(name, base_rgb=(0.56, 0.42, 0.08), dark_rgb=(0.14, 0.15, 0.17),
                                 rust_rgb=(0.28, 0.14, 0.06), metallic=0.68, rough=0.46):
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(geom.outputs["Position"], sep.inputs["Vector"])

    n_wear = nt.nodes.new("ShaderNodeTexNoise")
    n_wear.inputs["Scale"].default_value = 9.5
    n_wear.inputs["Detail"].default_value = 10.0
    n_wear.inputs["Roughness"].default_value = 0.65
    nt.links.new(geom.outputs["Position"], n_wear.inputs["Vector"])

    n_fine = nt.nodes.new("ShaderNodeTexNoise")
    n_fine.inputs["Scale"].default_value = 42.0
    n_fine.inputs["Detail"].default_value = 8.0
    nt.links.new(geom.outputs["Position"], n_fine.inputs["Vector"])

    # Hazard stripe / worn paint split along Z
    stripe = nt.nodes.new("ShaderNodeTexWave")
    stripe.wave_type = "BANDS"
    stripe.bands_direction = "DIAGONAL"
    stripe.inputs["Scale"].default_value = 3.2
    stripe.inputs["Distortion"].default_value = 0.35
    nt.links.new(geom.outputs["Position"], stripe.inputs["Vector"])

    ramp_paint = nt.nodes.new("ShaderNodeValToRGB")
    ramp_paint.color_ramp.elements[0].position = 0.35
    ramp_paint.color_ramp.elements[0].color = (*dark_rgb, 1.0)
    ramp_paint.color_ramp.elements[1].position = 0.65
    ramp_paint.color_ramp.elements[1].color = (*base_rgb, 1.0)
    nt.links.new(stripe.outputs["Fac"], ramp_paint.inputs["Fac"])

    # Rust & grime patches
    rust_ramp = nt.nodes.new("ShaderNodeValToRGB")
    rust_ramp.color_ramp.elements[0].position = 0.56
    rust_ramp.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    rust_ramp.color_ramp.elements[1].position = 0.78
    rust_ramp.color_ramp.elements[1].color = (0.78, 0.78, 0.78, 1.0)
    nt.links.new(n_wear.outputs["Fac"], rust_ramp.inputs["Fac"])

    mix_rust = nt.nodes.new("ShaderNodeMix")
    mix_rust.data_type = "RGBA"
    mix_rust.inputs[7].default_value = (*rust_rgb, 1.0)
    nt.links.new(rust_ramp.outputs["Color"], mix_rust.inputs["Factor"])
    nt.links.new(ramp_paint.outputs["Color"], mix_rust.inputs[6])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 4
    ao.inputs["Distance"].default_value = 0.25
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.48
    nt.links.new(mix_rust.outputs[2], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    bsdf.inputs["Metallic"].default_value = metallic
    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.25
    r_map.inputs["From Max"].default_value = 0.80
    r_map.inputs["To Min"].default_value = max(0.18, rough - 0.16)
    r_map.inputs["To Max"].default_value = min(0.92, rough + 0.28)
    r_map.clamp = True
    nt.links.new(n_wear.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])

    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.36
    bump.inputs["Distance"].default_value = 0.012
    nt.links.new(n_fine.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    return mat


def add_bolt_ring(bm, center, radius, count, axis="Z", bolt_r=0.014, bolt_h=0.012):
    cx, cy, cz = center
    for i in range(count):
        ang = (2.0 * math.pi * i) / count
        if axis == "Z":
            p = (cx + math.cos(ang) * radius, cy + math.sin(ang) * radius, cz)
        elif axis == "Y":
            p = (cx + math.cos(ang) * radius, cy, cz + math.sin(ang) * radius)
        else:
            p = (cx, cy + math.cos(ang) * radius, cz + math.sin(ang) * radius)
        add_ellipsoid_mesh(bm, p, (bolt_r, bolt_r, bolt_h), u_segs=8, v_segs=6)


def add_cylinder_seg(bm, p0, p1, r0, r1=None, segs=16):
    r1 = r0 if r1 is None else r1
    add_curved_tube(bm, [p0, p1], [r0, r1], segs=segs, cap_start=True, cap_end=True)


def build_manipulator_arm(side: int, pivot_pos):
    bm = bmesh.new()
    s = float(side)
    px, py, pz = pivot_pos
    # Shoulder housing & swivel collar
    add_bevel_box(bm, (px + s * 0.08, py, pz), (0.18, 0.22, 0.22), bevel=0.022, segs=3)
    add_cylinder_seg(bm, (px, py, pz), (px + s * 0.22, py, pz), 0.085, 0.075, segs=18)
    add_bolt_ring(bm, (px + s * 0.17, py, pz), 0.068, 8, axis="X", bolt_r=0.010, bolt_h=0.010)

    # Upper articulated robotic boom
    elbow = (px + s * 0.28, py + 0.16, pz - 0.34)
    add_curved_tube(bm, [(px + s * 0.18, py, pz), (px + s * 0.25, py + 0.08, pz - 0.16), elbow],
                    [0.072, 0.064, 0.058], segs=14)
    # Parallel hydraulic cylinder along upper boom
    add_cylinder_seg(bm, (px + s * 0.14, py + 0.07, pz + 0.05), (px + s * 0.22, py + 0.18, pz - 0.20), 0.026, 0.026, segs=12)
    add_cylinder_seg(bm, (px + s * 0.22, py + 0.18, pz - 0.20), (elbow[0] - s * 0.02, elbow[1] + 0.04, elbow[2] + 0.02), 0.015, 0.015, segs=10)
    # Elbow rotary servo drum
    add_cylinder_seg(bm, (elbow[0] - s * 0.07, elbow[1], elbow[2]), (elbow[0] + s * 0.07, elbow[1], elbow[2]), 0.078, 0.078, segs=18)
    add_bolt_ring(bm, (elbow[0] + s * 0.07, elbow[1], elbow[2]), 0.058, 6, axis="X", bolt_r=0.009, bolt_h=0.009)

    # Forearm boom extending forward (+Y)
    wrist = (elbow[0] - s * 0.05, elbow[1] + 0.44, elbow[2] + 0.08)
    add_curved_tube(bm, [elbow, ((elbow[0] + wrist[0]) * 0.5, elbow[1] + 0.22, elbow[2] + 0.03), wrist],
                    [0.056, 0.048, 0.044], segs=14)
    add_bevel_box(bm, ((elbow[0] + wrist[0]) * 0.5, elbow[1] + 0.20, elbow[2] + 0.08),
                  (0.085, 0.26, 0.065), rot=(0.15, 0.0, 0.0), bevel=0.012, segs=2)

    # Flexible hydraulic hose looping over elbow
    add_curved_tube(
        bm,
        [
            (px + s * 0.16, py - 0.04, pz - 0.04),
            (px + s * 0.34, py + 0.04, pz - 0.18),
            (elbow[0] + s * 0.09, elbow[1] - 0.04, elbow[2] - 0.05),
            (wrist[0] + s * 0.04, wrist[1] - 0.10, wrist[2] - 0.04),
        ],
        [0.016, 0.016, 0.015, 0.014],
        segs=10,
    )

    # Heavy dual-jaw hydraulic pincer claw on wrist
    add_cylinder_seg(bm, (wrist[0], wrist[1] - 0.04, wrist[2]), (wrist[0], wrist[1] + 0.07, wrist[2]), 0.052, 0.048, segs=16)
    for jw in (-1.0, 1.0):
        j_pts = [
            (wrist[0] + jw * 0.045, wrist[1] + 0.06, wrist[2]),
            (wrist[0] + jw * 0.115, wrist[1] + 0.17, wrist[2] + 0.01),
            (wrist[0] + jw * 0.092, wrist[1] + 0.29, wrist[2] - 0.01),
            (wrist[0] + jw * 0.025, wrist[1] + 0.35, wrist[2] - 0.02),
        ]
        add_curved_tube(bm, j_pts, [0.026, 0.024, 0.018, 0.008], segs=10, aspect_x=0.65, aspect_y=1.35)
        # Serrated inner teeth
        for ti in range(3):
            add_bevel_box(
                bm,
                (wrist[0] + jw * (0.075 - ti * 0.016), wrist[1] + 0.18 + ti * 0.048, wrist[2]),
                (0.028, 0.018, 0.024),
                rot=(0.0, 0.0, jw * 0.45),
                bevel=0.003,
                segs=1,
            )

    # Right arm gets an underslung plasma weld torch nozzle
    if side < 0:
        add_cylinder_seg(bm, (wrist[0], wrist[1] + 0.02, wrist[2] - 0.065),
                         (wrist[0], wrist[1] + 0.24, wrist[2] - 0.075), 0.022, 0.014, segs=12)

    obj = bmesh_to_object(bm, f"bot_arm_{'l' if side > 0 else 'r'}", subdiv_levels=0, pivot_offset=pivot_pos)
    obj.location = Vector(pivot_pos)
    return obj


def build_corrupted_factory_bot(out_path: str):
    reset_scene(samples=4)
    root = create_empty("corrupted_factory_bot_root")

    # 1. Heavy industrial tracked + articulated tri-strut mobility chassis
    bm_chassis = bmesh.new()
    # Lower armored drive carriage
    add_bevel_box(bm_chassis, (0.0, 0.0, 0.28), (0.64, 0.72, 0.22), bevel=0.032, taper_top=(0.90, 0.88), segs=3)
    # Left and right armored crawler track pods with drive sprockets and tread lugs
    for sx in (-0.39, 0.39):
        add_bevel_box(bm_chassis, (sx, 0.0, 0.20), (0.20, 0.94, 0.26), bevel=0.045, segs=3)
        # Front/rear heavy sprocket wheels + road rollers
        for wy, wz, wr in ((0.38, 0.20, 0.155), (-0.38, 0.20, 0.155), (0.14, 0.14, 0.105), (-0.14, 0.14, 0.105)):
            add_cylinder_seg(bm_chassis, (sx - 0.115, wy, wz), (sx + 0.115, wy, wz), wr, wr, segs=18)
            add_bolt_ring(bm_chassis, (sx + (0.118 if sx > 0 else -0.118), wy, wz), wr * 0.56, 6, axis="X", bolt_r=0.011, bolt_h=0.010)
        # Grouser track pads along ground and top
        for ti in range(-5, 6):
            ty = ti * 0.082
            add_bevel_box(bm_chassis, (sx, ty, 0.026), (0.21, 0.052, 0.034), bevel=0.005, segs=1)
            add_bevel_box(bm_chassis, (sx, ty, 0.352), (0.21, 0.052, 0.028), bevel=0.005, segs=1)
        # Track suspension struts to main chassis
        for wy in (-0.24, 0.24):
            add_cylinder_seg(bm_chassis, (sx * 0.72, wy, 0.26), (sx * 0.40, wy, 0.32), 0.036, 0.036, segs=12)

    # Heavy turret waist slewing ring & gear teeth
    add_cylinder_seg(bm_chassis, (0.0, 0.0, 0.39), (0.0, 0.0, 0.56), 0.25, 0.22, segs=24)
    add_bolt_ring(bm_chassis, (0.0, 0.0, 0.54), 0.21, 14, axis="Z", bolt_r=0.012, bolt_h=0.012)
    chassis_obj = bmesh_to_object(bm_chassis, "bot_chassis")
    chassis_obj.parent = root

    # 2. Articulated Torso Turret & Armored Sensor Head
    bm_torso = bmesh.new()
    # Core armored chest housing (tapered, chamfered, industrial VW stamping robot silhouette)
    add_bevel_box(bm_torso, (0.0, 0.02, 0.96), (0.64, 0.56, 0.64), bevel=0.048,
                  taper_top=(0.86, 0.84), taper_bot=(0.78, 0.82), segs=3)
    # Sloped upper cowl & side radiator vents
    add_bevel_box(bm_torso, (0.0, 0.06, 1.24), (0.50, 0.44, 0.18), bevel=0.035, taper_top=(0.76, 0.76), segs=3)
    for sx in (-0.34, 0.34):
        for zi in range(4):
            add_bevel_box(bm_torso, (sx, -0.04, 0.78 + zi * 0.095), (0.055, 0.28, 0.042),
                          rot=(0.0, 0.22 if sx > 0 else -0.22, 0.0), bevel=0.007, segs=2)
    # Rear cooling pack, battery drum & exhaust pipes
    add_bevel_box(bm_torso, (0.0, -0.32, 0.96), (0.48, 0.22, 0.52), bevel=0.028, segs=3)
    for sx in (-0.14, 0.14):
        add_cylinder_seg(bm_torso, (sx, -0.38, 1.18), (sx, -0.44, 1.48), 0.034, 0.028, segs=12)
        add_curved_tube(bm_torso, [(sx, -0.34, 0.72), (sx * 1.45, -0.26, 0.58), (sx * 1.35, -0.10, 0.46)],
                        [0.020, 0.019, 0.018], segs=10)
    # Front warning bumper & chest access hatch with bolts
    add_bevel_box(bm_torso, (0.0, 0.31, 0.90), (0.42, 0.06, 0.36), bevel=0.014, segs=2)
    add_bolt_ring(bm_torso, (0.0, 0.345, 0.90), 0.14, 8, axis="Y", bolt_r=0.010, bolt_h=0.008)

    # Articulated armored optical head turret with recessed dark steel lens bezel & visor hood
    add_cylinder_seg(bm_torso, (0.0, 0.06, 1.32), (0.0, 0.08, 1.44), 0.12, 0.10, segs=18)
    add_bevel_box(bm_torso, (0.0, 0.12, 1.56), (0.34, 0.36, 0.24), bevel=0.036,
                  taper_top=(0.82, 0.85), segs=3)
    # Protective steel optical housing shroud ring around the crimson eye
    add_cylinder_seg(bm_torso, (0.0, 0.27, 1.55), (0.0, 0.355, 1.55), 0.095, 0.088, segs=22)
    add_bolt_ring(bm_torso, (0.0, 0.348, 1.55), 0.080, 6, axis="Y", bolt_r=0.009, bolt_h=0.008)
    # Cracked brow visor shroud jutting over optic
    add_bevel_box(bm_torso, (0.0, 0.29, 1.65), (0.36, 0.16, 0.06), rot=(0.24, 0.0, 0.0), bevel=0.012, segs=2)
    # Ripped-open dangling industrial umbilical cable bundle hanging from lower chest hatch
    add_curved_tube(bm_torso,
                    [(-0.06, 0.32, 0.78), (-0.12, 0.38, 0.62), (-0.04, 0.35, 0.46)],
                    [0.016, 0.014, 0.012], segs=8)
    add_curved_tube(bm_torso,
                    [(0.08, 0.32, 0.80), (0.15, 0.40, 0.66), (0.10, 0.34, 0.50)],
                    [0.014, 0.012, 0.010], segs=8)
    # Side telemetry antenna + bent warning beacon
    add_cylinder_seg(bm_torso, (0.16, 0.02, 1.66), (0.20, -0.04, 1.98), 0.012, 0.005, segs=10)
    add_cylinder_seg(bm_torso, (-0.14, 0.04, 1.66), (-0.15, 0.04, 1.76), 0.032, 0.026, segs=12)

    torso_obj = bmesh_to_object(bm_torso, "bot_torso")
    torso_obj.parent = root

    # 3. Articulated Manipulator Arms (Left & Right)
    arm_l = build_manipulator_arm(+1, (0.34, 0.04, 1.10))
    arm_r = build_manipulator_arm(-1, (-0.34, 0.04, 1.10))
    arm_l.parent = torso_obj
    arm_r.parent = torso_obj

    # 4. Flickering Crimson Optic Eye protruding cleanly inside bolted steel bezel + target laser + strobe
    bm_optic = bmesh.new()
    add_ellipsoid_mesh(bm_optic, (0.0, 0.365, 1.55), (0.062, 0.028, 0.062), u_segs=18, v_segs=14)
    # Inner glowing scanner ring around primary lens
    add_curved_tube(bm_optic, [(0.0, 0.352, 1.55), (0.0, 0.362, 1.55)], [0.072, 0.066], segs=22)
    # Secondary target laser lens + top strobe beacon dome
    add_ellipsoid_mesh(bm_optic, (-0.118, 0.315, 1.54), (0.022, 0.018, 0.022), u_segs=10, v_segs=8)
    add_ellipsoid_mesh(bm_optic, (-0.15, 0.04, 1.78), (0.026, 0.026, 0.032), u_segs=12, v_segs=10)
    optic_obj = bmesh_to_object(bm_optic, "bot_crimson_optic")
    optic_obj.parent = torso_obj

    bm_veins = bmesh.new()
    # Sparking anomaly filaments crawling across chest seam, neck collar & plasma weld torch!
    for pts in (
        [(0.06, 0.34, 1.05), (0.14, 0.33, 0.94), (0.22, 0.28, 0.85), (0.32, 0.18, 0.98)],
        [(-0.08, 0.34, 0.88), (-0.18, 0.32, 0.98), (-0.28, 0.22, 1.08)],
        [(0.0, 0.22, 1.36), (0.09, 0.20, 1.44), (0.14, 0.24, 1.54)],
        [(0.34, 0.14, 1.12), (0.44, 0.18, 1.02), (0.48, 0.24, 0.92)],
        [(-0.34, 0.14, 1.12), (-0.44, 0.18, 1.02), (-0.48, 0.24, 0.92)],
    ):
        add_curved_tube(bm_veins, pts, [0.009, 0.012, 0.010, 0.007][:len(pts)], segs=8)
    veins_obj = bmesh_to_object(bm_veins, "bot_anomaly_veins")
    veins_obj.parent = torso_obj

    # Bake 1024x1024 PBR atlas across heavy painted metal + dark chassis + arms
    paint_shader = make_industrial_metal_shader(
        "proc_bot_paint",
        base_rgb=(0.64, 0.44, 0.06),
        dark_rgb=(0.11, 0.12, 0.14),
        rust_rgb=(0.24, 0.11, 0.05),
        metallic=0.72,
        rough=0.44,
    )
    steel_shader = make_industrial_metal_shader(
        "proc_bot_steel",
        base_rgb=(0.20, 0.22, 0.24),
        dark_rgb=(0.08, 0.09, 0.10),
        rust_rgb=(0.22, 0.12, 0.06),
        metallic=0.84,
        rough=0.38,
    )
    bake_atlas_pbr_maps([torso_obj, arm_l, arm_r], paint_shader, "bot_industrial_pbr", img_size=1024, metallic_val=0.68)
    bake_pbr_maps(chassis_obj, steel_shader, "bot_chassis_pbr", img_size=512, metallic_val=0.82)

    optic_mat = make_glossy_detail_mat(
        "bot_red_optic_glow", (0.92, 0.04, 0.02, 1.0), roughness=0.08, metallic=0.1,
        emit_rgb=(1.0, 0.04, 0.02), emit_strength=3.6,
    )
    optic_obj.data.materials.append(optic_mat)

    vein_mat = make_glossy_detail_mat(
        "bot_anomaly_arc_glow", (0.18, 0.85, 1.0, 1.0), roughness=0.15, metallic=0.2,
        emit_rgb=(0.15, 0.82, 1.0), emit_strength=4.5,
    )
    veins_obj.data.materials.append(vein_mat)

    all_meshes = [chassis_obj, torso_obj, arm_l, arm_r, optic_obj, veins_obj]
    ground_and_export_glb(root, all_meshes, out_path, tag="build_corrupted_factory_bot_glb")


if __name__ == "__main__":
    out = parse_output_path("assets/models/robots/corrupted_factory_bot.glb")
    build_corrupted_factory_bot(out)
