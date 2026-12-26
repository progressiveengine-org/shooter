# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Step-18
Western Capercaillie Woodland Grouse (`assets/models/wildlife/capercaillie.glb`).

Anatomy (~0.56 m tall standing, iconic Tetrao urogallus):
  - Plump feathered grouse body with proud thick upright neck & throat beard,
  - Sculpted head with vivid crimson-red supraorbital eye-wattle combs,
    hooked pale-ivory curved beak (`cap_beak_bone_mat`), dark glossy bird eyes,
  - Huge fanned rosette of 15 sculpted 3D tail-feather blades (`animal_tail`),
  - 2 articulated multi-feather wings (`wing_l`, `wing_r`, layered chestnut flight
    feathers ready for live 3D flapping & ground tucking!),
  - 2 feathered avian legs (`leg_rl`, `leg_rr`) with 3 forward + 1 rear clawed
    toes grounded flush at Z = 0.000,
  - Cycles 512x512 baked BaseColor + Normal + Roughness (iridescent dark-green
    breast, slate-charcoal neck/tail with white speckles, rich chestnut wings).
"""

import math
import os
import sys
import bmesh
import bpy
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sculpt_common import (
    OrganicSculptBuilder,
    add_curved_tube,
    add_ellipsoid_mesh,
    add_feather_blade,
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


def make_capercaillie_body_shader():
    """Slate-charcoal neck/back transitioning into iridescent emerald-green breast."""
    mat = bpy.data.materials.new("cap_body_proc")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(geom.outputs["Position"], sep.inputs["Vector"])

    # Feather-scale Voronoi + fine barb noise
    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.inputs["Scale"].default_value = 52.0
    nt.links.new(geom.outputs["Position"], vor.inputs["Vector"])

    n_barb = nt.nodes.new("ShaderNodeTexNoise")
    n_barb.inputs["Scale"].default_value = 65.0
    n_barb.inputs["Detail"].default_value = 8.0
    nt.links.new(geom.outputs["Position"], n_barb.inputs["Vector"])

    # Iridescent dark-green breast zone (front Y > 0.06 and Z in [0.18, 0.42])!
    y_rng = nt.nodes.new("ShaderNodeMapRange")
    y_rng.inputs["From Min"].default_value = 0.02
    y_rng.inputs["From Max"].default_value = 0.14
    y_rng.clamp = True
    nt.links.new(sep.outputs["Y"], y_rng.inputs["Value"])

    z_rng = nt.nodes.new("ShaderNodeMapRange")
    z_rng.inputs["From Min"].default_value = 0.44
    z_rng.inputs["From Max"].default_value = 0.28
    z_rng.clamp = True
    nt.links.new(sep.outputs["Z"], z_rng.inputs["Value"])

    breast_mask = nt.nodes.new("ShaderNodeMath")
    breast_mask.operation = "MULTIPLY"
    nt.links.new(y_rng.outputs["Result"], breast_mask.inputs[0])
    nt.links.new(z_rng.outputs["Result"], breast_mask.inputs[1])

    # Base dark slate-charcoal feather tone -> iridescent metallic-green breast
    mix_col = nt.nodes.new("ShaderNodeMix")
    mix_col.data_type = "RGBA"
    mix_col.inputs[6].default_value = (0.085, 0.095, 0.105, 1.0)     # charcoal-slate head/neck/back
    mix_col.inputs[7].default_value = (0.035, 0.24, 0.135, 1.0)     # iridescent dark-green breast!
    nt.links.new(breast_mask.outputs["Value"], mix_col.inputs["Factor"])

    # Subtle feather-edge highlights + AO
    v_ramp = nt.nodes.new("ShaderNodeValToRGB")
    v_ramp.color_ramp.elements[0].position = 0.15
    v_ramp.color_ramp.elements[0].color = (0.72, 0.72, 0.72, 1.0)
    v_ramp.color_ramp.elements[1].position = 0.85
    v_ramp.color_ramp.elements[1].color = (1.28, 1.28, 1.28, 1.0)
    nt.links.new(vor.outputs["Distance"], v_ramp.inputs["Fac"])

    mul_f = nt.nodes.new("ShaderNodeMix")
    mul_f.data_type = "RGBA"
    mul_f.blend_type = "MULTIPLY"
    mul_f.inputs["Factor"].default_value = 0.65
    nt.links.new(mix_col.outputs[2], mul_f.inputs[6])
    nt.links.new(v_ramp.outputs["Color"], mul_f.inputs[7])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 8
    ao.inputs["Distance"].default_value = 0.14
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.40
    nt.links.new(mul_f.outputs[2], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    # Metallic sheen on iridescent breast!
    m_mul = nt.nodes.new("ShaderNodeMath")
    m_mul.operation = "MULTIPLY"
    m_mul.inputs[1].default_value = 0.45
    nt.links.new(breast_mask.outputs["Value"], m_mul.inputs[0])
    nt.links.new(m_mul.outputs["Value"], bsdf.inputs["Metallic"])

    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.0
    r_map.inputs["From Max"].default_value = 1.0
    r_map.inputs["To Min"].default_value = 0.66
    r_map.inputs["To Max"].default_value = 0.32
    nt.links.new(breast_mask.outputs["Value"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])

    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.45
    bump.inputs["Distance"].default_value = 0.008
    nt.links.new(vor.outputs["Distance"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    return mat


def make_capercaillie_wing_shader():
    """Rich barred dark chestnut-brown wing plumage."""
    return make_organic_fur_shader(
        "cap_wing_proc",
        primary_rgb=(0.28, 0.14, 0.075),
        belly_rgb=(0.16, 0.09, 0.055),
        dorsal_rgb=(0.36, 0.19, 0.10),
        accent_rgb=(0.09, 0.07, 0.06),
        z_belly=0.14,
        z_dorsal=0.38,
        fur_scale=46.0,
        fur_stretch_y=3.0,
        bump_strength=0.48,
        rough_base=0.68,
        rough_var=0.14,
        ao_darkness=0.40,
    )


def make_capercaillie_tail_shader():
    """Dark black-charcoal fanned tail feathers with subtle white woodland flecks."""
    return make_organic_fur_shader(
        "cap_tail_proc",
        primary_rgb=(0.055, 0.058, 0.065),
        belly_rgb=(0.04, 0.042, 0.048),
        dorsal_rgb=(0.08, 0.085, 0.092),
        accent_rgb=(0.68, 0.68, 0.66),
        z_belly=0.22,
        z_dorsal=0.58,
        fur_scale=42.0,
        fur_stretch_y=5.0,
        bump_strength=0.42,
        rough_base=0.58,
        rough_var=0.12,
        ao_darkness=0.38,
    )


def build_cap_body():
    sb = OrganicSculptBuilder("cap_body_mesh", resolution=0.009)
    # Plump proud grouse chest & rounded avian torso + upright neck
    sb.add_spine_chain(
        [
            (0.0, -0.22, 0.25),   # tail base
            (0.0, -0.08, 0.27),   # rounded back
            (0.0, 0.08,  0.29),   # plump iridescent breast
            (0.0, 0.17,  0.37),   # thick proud lower neck
            (0.0, 0.20,  0.46),   # upper neck + beard ruff
        ],
        [0.082, 0.132, 0.145, 0.098, 0.066],
        aspect_x=[0.90, 0.96, 1.00, 0.92, 0.88],
        aspect_z=[0.88, 0.96, 1.05, 1.00, 1.02],
    )
    # Feathered chin beard tuft
    sb.add_ellipsoid((0.0, 0.245, 0.44), (0.042, 0.048, 0.055))
    return sb.build_mesh(
        target_tris=3800, smooth_iters=3, voxel_size=0.008,
        fur_displace_strength=0.005, fur_noise_scale=0.036,
    )


def build_cap_head(pivot):
    sb = OrganicSculptBuilder("cap_head_mesh", resolution=0.007)
    sb.add_ellipsoid((0.0, 0.21, 0.515), (0.052, 0.068, 0.056))
    sb.add_ellipsoid((0.0, 0.235, 0.475), (0.042, 0.048, 0.042))  # chin beard feathers
    head_obj = sb.build_mesh(target_tris=1400, smooth_iters=2, voxel_size=0.006, pivot_offset=pivot)

    # Hooked pale-ivory curved grouse beak rooted cleanly into face!
    bm_beak = bmesh.new()
    add_curved_tube(
        bm_beak,
        [(0.0, 0.258, 0.514), (0.0, 0.308, 0.510), (0.0, 0.338, 0.494)],
        [0.022, 0.015, 0.003], segs=8, aspect_x=0.82, aspect_y=1.08,
    )
    add_curved_tube(
        bm_beak,
        [(0.0, 0.256, 0.498), (0.0, 0.304, 0.494), (0.0, 0.324, 0.490)],
        [0.016, 0.011, 0.003], segs=7,
    )
    beak_obj = bmesh_to_object(bm_beak, "cap_beak_mesh", subdiv_levels=1, pivot_offset=pivot)

    # Vivid crimson-red supraorbital eye-wattle combs
    bm_wattle = bmesh.new()
    for side in (-1.0, 1.0):
        add_curved_tube(
            bm_wattle,
            [
                (side * 0.038, 0.220, 0.538),
                (side * 0.044, 0.242, 0.546),
                (side * 0.040, 0.262, 0.538),
            ],
            [0.009, 0.013, 0.008], segs=7,
        )
    wattle_obj = bmesh_to_object(bm_wattle, "cap_wattle_mesh", subdiv_levels=1, pivot_offset=pivot)

    bm_eyes = bmesh.new()
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm_eyes, (side * 0.039, 0.242, 0.522), (0.010, 0.010, 0.010), u_segs=10, v_segs=8)
    eyes_obj = bmesh_to_object(bm_eyes, "cap_eyes_mesh", pivot_offset=pivot)

    return head_obj, beak_obj, wattle_obj, eyes_obj


def build_cap_fanned_tail(pivot):
    """Iconic huge upright fanned tail rosette of 15 arched 3D feather blades!"""
    bm = bmesh.new()
    n_feathers = 15
    for i in range(n_feathers):
        frac = (i / (n_feathers - 1)) * 2.0 - 1.0  # -1..+1
        spread_ang = frac * math.radians(74.0)
        len_f = 0.32 + 0.05 * math.cos(frac * 1.4)
        # Fan fans upward (+Z) and slightly backward (-Y)
        rot = (math.radians(52.0 + 6.0 * abs(frac)), 0.0, math.pi + spread_ang)
        add_feather_blade(
            bm,
            (math.sin(spread_ang) * 0.025, -0.02, 0.01 + 0.01 * (1.0 - abs(frac))),
            length=len_f, width=0.056, thickness=0.008,
            rot=rot, arch=0.025, segs=6,
        )
    return bmesh_to_object(bm, "cap_fanned_tail_mesh", subdiv_levels=1)


def build_cap_wing(name: str, side: float):
    """Multi-layered feathered grouse wing extending outward along +/-X (flaps on Z, tucks on Y!)."""
    bm = bmesh.new()
    # Shoulder covert bulk
    add_ellipsoid_mesh(bm, (side * 0.075, -0.03, 0.0), (0.095, 0.085, 0.032), u_segs=10, v_segs=8)
    # 9 overlapping primary & secondary flight feather blades fanning outward and slightly back
    for i in range(9):
        t = i / 8.0
        base = (side * (0.04 + t * 0.14), 0.02 - t * 0.06, -0.005 * (i % 2))
        flen = 0.22 + 0.11 * math.sin(t * math.pi * 0.85)
        yaw = -side * (math.radians(82.0) + t * math.radians(28.0))
        add_feather_blade(
            bm, base, length=flen, width=0.048, thickness=0.007,
            rot=(0.06, side * (-0.08 - 0.10 * t), yaw), arch=0.022, segs=5,
        )
    return bmesh_to_object(bm, name, subdiv_levels=1)


def build_cap_leg(name: str, side: float, pivot):
    px, py, pz = pivot
    bm = bmesh.new()
    p0 = Vector((px, py, pz))
    p1 = Vector((px, py - 0.04, 0.12))   # avian ankle/tarsus joint
    p2 = Vector((px, py + 0.01, 0.014))  # foot base
    add_curved_tube(bm, [p0, p1], [0.034, 0.015], segs=8)   # feathered drumstick
    add_curved_tube(bm, [p1, p2], [0.013, 0.011], segs=8)   # scaly tarsus
    # 3 forward toes + 1 rear hallux grounded cleanly at Z = 0.000
    for ang_deg, tlen in [(-28.0, 0.068), (0.0, 0.082), (28.0, 0.068)]:
        rad = math.radians(ang_deg)
        tip = p2 + Vector((math.sin(rad) * tlen, math.cos(rad) * tlen, -0.010))
        add_curved_tube(bm, [p2, p2.lerp(tip, 0.7), tip], [0.007, 0.005, 0.002], segs=5)
    add_curved_tube(bm, [p2, p2 + Vector((0.0, -0.038, -0.008))], [0.006, 0.002], segs=5)
    return bmesh_to_object(bm, name, subdiv_levels=1, pivot_offset=pivot)


def main():
    out_path = parse_output_path("assets/models/wildlife/capercaillie.glb")
    reset_scene(samples=16)

    animal_body = create_empty("animal_body", (0.0, 0.0, 0.0))
    head_p = (0.0, 0.21, 0.49)
    tail_p = (0.0, -0.22, 0.26)
    wl_p = (-0.125, 0.03, 0.29)
    wr_p = (0.125, 0.03, 0.29)
    ll_p = (-0.065, -0.01, 0.21)
    lr_p = (0.065, -0.01, 0.21)

    animal_head = create_empty("animal_head", head_p, parent=animal_body)
    animal_tail = create_empty("animal_tail", tail_p, parent=animal_body)
    wing_l = create_empty("wing_l", wl_p, parent=animal_body)
    wing_r = create_empty("wing_r", wr_p, parent=animal_body)
    leg_rl = create_empty("leg_rl", ll_p, parent=animal_body)
    leg_rr = create_empty("leg_rr", lr_p, parent=animal_body)

    body_obj = build_cap_body()
    head_obj, beak_obj, wattle_obj, eyes_obj = build_cap_head(head_p)
    tail_obj = build_cap_fanned_tail(tail_p)
    wl_obj = build_cap_wing("cap_wing_l", -1.0)
    wr_obj = build_cap_wing("cap_wing_r", 1.0)
    ll_obj = build_cap_leg("cap_leg_rl", -1.0, ll_p)
    lr_obj = build_cap_leg("cap_leg_rr", 1.0, lr_p)

    body_obj.parent = animal_body
    head_obj.parent = animal_head
    beak_obj.parent = animal_head
    wattle_obj.parent = animal_head
    eyes_obj.parent = animal_head
    tail_obj.parent = animal_tail
    wl_obj.parent = wing_l
    wr_obj.parent = wing_r
    ll_obj.parent = leg_rl
    lr_obj.parent = leg_rr
    bpy.context.view_layer.update()

    body_proc = make_capercaillie_body_shader()
    wing_proc = make_capercaillie_wing_shader()
    tail_proc = make_capercaillie_tail_shader()

    bake_atlas_pbr_maps([body_obj, head_obj], body_proc, "cap_body_mat", img_size=1024, metallic_val=0.22,
                        bake_normal=True, bake_roughness=True)
    bake_pbr_maps(tail_obj, tail_proc, "cap_tail_mat", img_size=512, bake_normal=True, bake_roughness=True)
    bake_atlas_pbr_maps([wl_obj, wr_obj], wing_proc, "cap_wings_mat", img_size=1024, bake_normal=True, bake_roughness=True)

    beak_mat = make_glossy_detail_mat("cap_beak_bone_mat", (0.86, 0.80, 0.64, 1.0), roughness=0.26)
    wattle_mat = make_glossy_detail_mat("cap_wattle_mat", (0.86, 0.08, 0.06, 1.0), roughness=0.32,
                                        emit_rgb=(0.45, 0.04, 0.03), emit_strength=0.25)
    eye_mat = make_glossy_detail_mat("cap_eye_mat", (0.04, 0.03, 0.02, 1.0), roughness=0.04)
    leg_mat = make_glossy_detail_mat("cap_leg_bone_mat", (0.24, 0.21, 0.18, 1.0), roughness=0.65)
    beak_obj.data.materials.append(beak_mat)
    wattle_obj.data.materials.append(wattle_mat)
    eyes_obj.data.materials.append(eye_mat)
    ll_obj.data.materials.append(leg_mat)
    lr_obj.data.materials.append(leg_mat)

    all_objs = [body_obj, head_obj, beak_obj, wattle_obj, eyes_obj, tail_obj, wl_obj, wr_obj, ll_obj, lr_obj]
    ground_and_export_glb(animal_body, all_objs, out_path, tag="build_capercaillie_glb")


if __name__ == "__main__":
    main()
