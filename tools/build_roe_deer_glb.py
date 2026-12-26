# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Step-18
European Roe Deer Buck (`assets/models/wildlife/roe_deer.glb`).

Anatomy (~1.08 m tall to antler tips, graceful Capreolus capreolus):
  - Slender athletic torso, arched graceful neck, sculpted narrow deer head with
    dark muzzle, large expressive glossy dark eyes, tall hollow oval ears,
  - Delicate pearled forked 3-point antlers (`animal_horns`, `deer_antler_bone_mat`),
  - Distinct bright white rump patch (`Spiegel`) in world-space shader,
  - 4 long slender articulated legs (`leg_fl`, `leg_fr`, `leg_rl`, `leg_rr`) with
    clean hock angle and delicate cloven black hooves grounded at Z = 0.000,
  - Cycles 512x512 baked BaseColor + Normal + Roughness (warm reddish-brown coat,
    pale cream throat/belly, bright white rump patch).
"""

import math
import os
import sys
import bmesh
import bpy

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sculpt_common import (
    OrganicSculptBuilder,
    add_curved_tube,
    add_ellipsoid_mesh,
    add_hollow_ear,
    bake_atlas_pbr_maps,
    bmesh_to_object,
    create_empty,
    ground_and_export_glb,
    make_glossy_detail_mat,
    parse_output_path,
    reset_scene,
)


def make_roe_deer_coat_shader():
    """Warm reddish-chestnut roe deer coat, cream belly/throat & bright white rump patch."""
    mat = bpy.data.materials.new("roe_deer_coat_proc")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(geom.outputs["Position"], sep.inputs["Vector"])

    # Fine short sleek deer hair grain
    mapping = nt.nodes.new("ShaderNodeMapping")
    mapping.inputs["Scale"].default_value = (56.0, 14.0, 56.0)
    nt.links.new(geom.outputs["Position"], mapping.inputs["Vector"])

    n_hair = nt.nodes.new("ShaderNodeTexNoise")
    n_hair.inputs["Scale"].default_value = 1.8
    n_hair.inputs["Detail"].default_value = 9.0
    n_hair.inputs["Roughness"].default_value = 0.65
    nt.links.new(mapping.outputs["Vector"], n_hair.inputs["Vector"])

    # Vertical coat gradient: pale cream belly -> rich reddish-brown flank -> darker chestnut spine
    map_z = nt.nodes.new("ShaderNodeMapRange")
    map_z.inputs["From Min"].default_value = 0.44
    map_z.inputs["From Max"].default_value = 0.80
    map_z.clamp = True
    nt.links.new(sep.outputs["Z"], map_z.inputs["Value"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.12
    ramp.color_ramp.elements[0].color = (0.76, 0.69, 0.56, 1.0)    # cream belly & inner legs
    e1 = ramp.color_ramp.elements.new(0.45)
    e1.color = (0.48, 0.23, 0.105, 1.0)                            # rich warm reddish-brown
    ramp.color_ramp.elements[2].position = 0.88
    ramp.color_ramp.elements[2].color = (0.31, 0.145, 0.068, 1.0)  # deep chestnut back
    nt.links.new(map_z.outputs["Result"], ramp.inputs["Fac"])

    # Iconic bright white roe-deer rump patch (`Spiegel`) at rear Y < -0.34, Z in [0.46, 0.72]!
    rump_y = nt.nodes.new("ShaderNodeMapRange")
    rump_y.inputs["From Min"].default_value = -0.33
    rump_y.inputs["From Max"].default_value = -0.43
    rump_y.clamp = True
    nt.links.new(sep.outputs["Y"], rump_y.inputs["Value"])

    rump_z = nt.nodes.new("ShaderNodeMapRange")
    rump_z.inputs["From Min"].default_value = 0.44
    rump_z.inputs["From Max"].default_value = 0.56
    rump_z.clamp = True
    nt.links.new(sep.outputs["Z"], rump_z.inputs["Value"])

    rump_mask = nt.nodes.new("ShaderNodeMath")
    rump_mask.operation = "MULTIPLY"
    nt.links.new(rump_y.outputs["Result"], rump_mask.inputs[0])
    nt.links.new(rump_z.outputs["Result"], rump_mask.inputs[1])

    mix_rump = nt.nodes.new("ShaderNodeMix")
    mix_rump.data_type = "RGBA"
    mix_rump.inputs[7].default_value = (0.90, 0.88, 0.83, 1.0)
    nt.links.new(rump_mask.outputs["Value"], mix_rump.inputs["Factor"])
    nt.links.new(ramp.outputs["Color"], mix_rump.inputs[6])

    # Fine coat sheen & AO
    s_ramp = nt.nodes.new("ShaderNodeValToRGB")
    s_ramp.color_ramp.elements[0].position = 0.25
    s_ramp.color_ramp.elements[0].color = (0.76, 0.74, 0.72, 1.0)
    s_ramp.color_ramp.elements[1].position = 0.80
    s_ramp.color_ramp.elements[1].color = (1.18, 1.16, 1.12, 1.0)
    nt.links.new(n_hair.outputs["Fac"], s_ramp.inputs["Fac"])

    mul_hair = nt.nodes.new("ShaderNodeMix")
    mul_hair.data_type = "RGBA"
    mul_hair.blend_type = "MULTIPLY"
    mul_hair.inputs["Factor"].default_value = 0.65
    nt.links.new(mix_rump.outputs[2], mul_hair.inputs[6])
    nt.links.new(s_ramp.outputs["Color"], mul_hair.inputs[7])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 8
    ao.inputs["Distance"].default_value = 0.14
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.36
    nt.links.new(mul_hair.outputs[2], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.25
    r_map.inputs["From Max"].default_value = 0.78
    r_map.inputs["To Min"].default_value = 0.62
    r_map.inputs["To Max"].default_value = 0.82
    r_map.clamp = True
    nt.links.new(n_hair.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.0

    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.34
    bump.inputs["Distance"].default_value = 0.008
    nt.links.new(n_hair.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    return mat


def build_deer_body():
    sb = OrganicSculptBuilder("deer_body_mesh", resolution=0.012)
    sb.add_spine_chain(
        [
            (0.0, -0.44, 0.68),   # high athletic rump (roe deer croup sits slightly high!)
            (0.0, -0.28, 0.70),   # pelvis
            (0.0, -0.08, 0.66),   # slim waist
            (0.0, 0.14,  0.65),   # deep narrow chest
            (0.0, 0.30,  0.68),   # slender shoulder / neck base
        ],
        [0.105, 0.132, 0.115, 0.138, 0.112],
        aspect_x=[0.78, 0.80, 0.74, 0.76, 0.78],
        aspect_z=[1.05, 1.05, 0.96, 1.14, 1.08],
    )
    sb.add_mirrored_ellipsoid((0.072, 0.24, 0.60), (0.048, 0.10, 0.12))
    sb.add_mirrored_ellipsoid((0.078, -0.32, 0.60), (0.056, 0.12, 0.13))
    return sb.build_mesh(target_tris=4600, smooth_iters=3, voxel_size=0.010)


def build_deer_neck_head_and_antlers(neck_p, head_p):
    # Graceful upright neck
    sb_n = OrganicSculptBuilder("deer_neck_mesh", resolution=0.010)
    sb_n.add_capsule((0.0, 0.26, 0.66), (0.0, 0.42, 0.90), 0.082, 0.055, aspect_x=0.82, aspect_z=1.0)
    neck_obj = sb_n.build_mesh(target_tris=1400, smooth_iters=3, voxel_size=0.009, pivot_offset=neck_p)

    # Sculpted delicate roe deer head
    sb_h = OrganicSculptBuilder("deer_head_mesh", resolution=0.008)
    sb_h.add_ellipsoid((0.0, 0.44, 0.93), (0.062, 0.082, 0.064))
    sb_h.add_capsule((0.0, 0.47, 0.92), (0.0, 0.62, 0.875), 0.046, 0.025, aspect_x=0.84, aspect_z=0.88)
    sb_h.add_capsule((0.0, 0.47, 0.885), (0.0, 0.60, 0.855), 0.035, 0.018, aspect_x=0.82, aspect_z=0.72)
    sb_h.add_mirrored_ball((0.044, 0.495, 0.935), 0.018, negative=True)
    head_obj = sb_h.build_mesh(target_tris=2200, smooth_iters=3, voxel_size=0.007, pivot_offset=head_p)

    # Tall delicate upright concave roe-deer ears rooted cleanly into skull
    bm_ears = bmesh.new()
    for side in (-1.0, 1.0):
        add_hollow_ear(
            bm_ears,
            (side * 0.042, 0.415, 0.955),
            height=0.125, width=0.064, depth=0.024,
            rot=(0.14, side * 0.32, -side * 0.35),
            tip_round=0.45,
        )
    ears_obj = bmesh_to_object(bm_ears, "deer_ears_mesh", subdiv_levels=1, pivot_offset=head_p)

    # Delicate forked 3-point roe buck antlers rooted into skull pedicles
    bm_ant = bmesh.new()
    for side in (-1.0, 1.0):
        # Main upright pearled beam
        beam = [
            (side * 0.024, 0.455, 0.958),
            (side * 0.042, 0.450, 1.040),
            (side * 0.060, 0.432, 1.115),
            (side * 0.056, 0.418, 1.175),
        ]
        add_curved_tube(bm_ant, beam, [0.011, 0.0085, 0.0065, 0.0022], segs=7, ridge_amp=0.14, ridge_freq=6.0)
        # Forward brow tine
        brow = [
            (side * 0.042, 0.450, 1.040),
            (side * 0.058, 0.488, 1.078),
            (side * 0.062, 0.515, 1.112),
        ]
        add_curved_tube(bm_ant, brow, [0.007, 0.0045, 0.0018], segs=6)
        # Rear fork tine
        rear = [
            (side * 0.056, 0.436, 1.095),
            (side * 0.072, 0.402, 1.125),
            (side * 0.075, 0.382, 1.152),
        ]
        add_curved_tube(bm_ant, rear, [0.0065, 0.0042, 0.0018], segs=6)
    antlers_obj = bmesh_to_object(bm_ant, "deer_antlers_mesh", subdiv_levels=1, pivot_offset=head_p)

    bm_nose = bmesh.new()
    add_ellipsoid_mesh(bm_nose, (0.0, 0.626, 0.876), (0.018, 0.016, 0.014), u_segs=12, v_segs=10)
    nose_obj = bmesh_to_object(bm_nose, "deer_nose_mesh", pivot_offset=head_p)

    bm_eyes = bmesh.new()
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm_eyes, (side * 0.038, 0.494, 0.932), (0.013, 0.014, 0.013), u_segs=12, v_segs=10)
    eyes_obj = bmesh_to_object(bm_eyes, "deer_eyes_mesh", pivot_offset=head_p)

    return neck_obj, head_obj, ears_obj, antlers_obj, nose_obj, eyes_obj


def build_deer_leg(name: str, side: float, is_front: bool, pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.009)
    if is_front:
        p0 = (px, py, pz)
        p1 = (px, py - 0.03, 0.40)
        p2 = (px, py + 0.005, 0.22)
        p3 = (px, py + 0.012, 0.065)
        sb.add_spine_chain([p0, p1, p2, p3], [0.040, 0.024, 0.016, 0.014])
    else:
        p0 = (px, py, pz)
        p1 = (px, py + 0.055, 0.44)
        p2 = (px, py - 0.075, 0.25)
        p3 = (px, py - 0.015, 0.065)
        sb.add_spine_chain([p0, p1, p2, p3], [0.048, 0.029, 0.018, 0.014])
    leg_obj = sb.build_mesh(target_tris=1050, smooth_iters=2, voxel_size=0.008, pivot_offset=pivot)

    hy = p3[1]
    bm_h = bmesh.new()
    for dx in (-0.009, 0.009):
        add_curved_tube(bm_h, [(px + dx, hy, 0.068), (px + dx * 1.05, hy + 0.018, 0.008)],
                        [0.010, 0.011], segs=6)
    hoof_obj = bmesh_to_object(bm_h, name + "_hoof", pivot_offset=pivot)
    return leg_obj, hoof_obj


def main():
    out_path = parse_output_path("assets/models/wildlife/roe_deer.glb")
    reset_scene(samples=16)

    animal_body = create_empty("animal_body", (0.0, 0.0, 0.0))
    neck_p = (0.0, 0.28, 0.68)
    head_p = (0.0, 0.42, 0.90)
    tail_p = (0.0, -0.47, 0.65)
    fl_p = (-0.082, 0.22, 0.58)
    fr_p = (0.082, 0.22, 0.58)
    rl_p = (-0.086, -0.32, 0.60)
    rr_p = (0.086, -0.32, 0.60)

    animal_neck = create_empty("animal_neck", neck_p, parent=animal_body)
    animal_head = create_empty("animal_head", (head_p[0] - neck_p[0], head_p[1] - neck_p[1], head_p[2] - neck_p[2]),
                               parent=animal_neck)
    animal_horns = create_empty("animal_horns", (0.0, 0.0, 0.0), parent=animal_head)
    animal_tail = create_empty("animal_tail", tail_p, parent=animal_body)
    leg_fl = create_empty("leg_fl", fl_p, parent=animal_body)
    leg_fr = create_empty("leg_fr", fr_p, parent=animal_body)
    leg_rl = create_empty("leg_rl", rl_p, parent=animal_body)
    leg_rr = create_empty("leg_rr", rr_p, parent=animal_body)

    body_obj = build_deer_body()
    neck_obj, head_obj, ears_obj, antlers_obj, nose_obj, eyes_obj = build_deer_neck_head_and_antlers(neck_p, head_p)
    l_fl, h_fl = build_deer_leg("deer_leg_fl", -1.0, True, fl_p)
    l_fr, h_fr = build_deer_leg("deer_leg_fr", 1.0, True, fr_p)
    l_rl, h_rl = build_deer_leg("deer_leg_rl", -1.0, False, rl_p)
    l_rr, h_rr = build_deer_leg("deer_leg_rr", 1.0, False, rr_p)

    # Tiny white bob tail
    bm_t = bmesh.new()
    add_ellipsoid_mesh(bm_t, (0.0, -0.025, -0.015), (0.022, 0.032, 0.024), u_segs=10, v_segs=8)
    tail_obj = bmesh_to_object(bm_t, "deer_tail_mesh")

    body_obj.parent = animal_body
    neck_obj.parent = animal_neck
    head_obj.parent = animal_head
    ears_obj.parent = animal_head
    nose_obj.parent = animal_head
    eyes_obj.parent = animal_head
    antlers_obj.parent = animal_horns
    tail_obj.parent = animal_tail
    l_fl.parent = leg_fl
    h_fl.parent = leg_fl
    l_fr.parent = leg_fr
    h_fr.parent = leg_fr
    l_rl.parent = leg_rl
    h_rl.parent = leg_rl
    l_rr.parent = leg_rr
    h_rr.parent = leg_rr
    bpy.context.view_layer.update()

    coat_proc = make_roe_deer_coat_shader()
    bake_atlas_pbr_maps(
        [body_obj, neck_obj, head_obj, ears_obj, tail_obj, l_fl, l_fr, l_rl, l_rr],
        coat_proc, "deer_coat_mat", img_size=1024, bake_normal=True, bake_roughness=True,
    )

    antler_mat = make_glossy_detail_mat("deer_antler_bone_mat", (0.58, 0.50, 0.39, 1.0), roughness=0.48)
    hoof_mat = make_glossy_detail_mat("deer_hoof_bone_mat", (0.06, 0.055, 0.05, 1.0), roughness=0.32)
    nose_mat = make_glossy_detail_mat("deer_nose_mat", (0.03, 0.028, 0.028, 1.0), roughness=0.14)
    eye_mat = make_glossy_detail_mat("deer_eye_mat", (0.05, 0.035, 0.025, 1.0), roughness=0.04)
    antlers_obj.data.materials.append(antler_mat)
    nose_obj.data.materials.append(nose_mat)
    eyes_obj.data.materials.append(eye_mat)
    for h_o in (h_fl, h_fr, h_rl, h_rr):
        h_o.data.materials.append(hoof_mat)

    all_objs = [body_obj, neck_obj, head_obj, ears_obj, antlers_obj, nose_obj, eyes_obj, tail_obj,
                l_fl, l_fr, l_rl, l_rr, h_fl, h_fr, h_rl, h_rr]
    ground_and_export_glb(animal_body, all_objs, out_path, tag="build_roe_deer_glb")


if __name__ == "__main__":
    main()
