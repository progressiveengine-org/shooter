# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Step-18
Giant Forest Hunting Spider (`assets/models/wildlife/forest_spider.glb`).

Anatomy (~0.48 m tall, ~1.10 m legspan, nose/fangs toward Blender +Y -> glTF -Z):
  - Hairy fused cephalothorax + plump ovoid abdomen with dorsal woodland chevrons
    and rear spinnerets,
  - Pedipalps + twin curved chelicerae with venomous green-tipped fangs
    (`wildlife_spider_venom` material name for live Wildlife3DRenderer drip pulse!),
  - 8 glossy black arachnid eyes arranged in two realistic rows (`spider_eye_mat`),
  - 8 articulated multi-jointed hairy legs (`spider_leg_0` .. `spider_leg_7`) arching
    above carapace height and tapering cleanly to tarsal claws on Z = 0.000,
  - Cycles 512x512 baked BaseColor + Normal + Roughness (mottled dark olive-charcoal
    chitin & fine bristly arachnid hairs).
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
    bake_atlas_pbr_maps,
    bmesh_to_object,
    create_empty,
    ground_and_export_glb,
    make_glossy_detail_mat,
    parse_output_path,
    reset_scene,
)


def make_spider_chitin_shader():
    """Hairy dark forest-brown/charcoal spider chitin with ochre woodland chevron bands."""
    mat = bpy.data.materials.new("spider_chitin_proc")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    wave = nt.nodes.new("ShaderNodeTexWave")
    wave.wave_type = "BANDS"
    wave.bands_direction = "Y"
    wave.inputs["Scale"].default_value = 9.0
    wave.inputs["Distortion"].default_value = 4.2
    wave.inputs["Detail"].default_value = 4.0
    nt.links.new(geom.outputs["Position"], wave.inputs["Vector"])

    n_hair = nt.nodes.new("ShaderNodeTexNoise")
    n_hair.inputs["Scale"].default_value = 55.0
    n_hair.inputs["Detail"].default_value = 10.0
    n_hair.inputs["Roughness"].default_value = 0.72
    nt.links.new(geom.outputs["Position"], n_hair.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.22
    ramp.color_ramp.elements[0].color = (0.045, 0.042, 0.036, 1.0)  # deep forest charcoal
    e1 = ramp.color_ramp.elements.new(0.62)
    e1.color = (0.14, 0.11, 0.068, 1.0)                             # earthy moss-brown
    ramp.color_ramp.elements[2].position = 0.86
    ramp.color_ramp.elements[2].color = (0.32, 0.24, 0.12, 1.0)     # ochre camouflage chevron
    nt.links.new(wave.outputs["Fac"], ramp.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 8
    ao.inputs["Distance"].default_value = 0.14
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.48
    nt.links.new(ramp.outputs["Color"], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.2
    r_map.inputs["From Max"].default_value = 0.8
    r_map.inputs["To Min"].default_value = 0.34
    r_map.inputs["To Max"].default_value = 0.74
    r_map.clamp = True
    nt.links.new(n_hair.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.08

    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.55
    bump.inputs["Distance"].default_value = 0.012
    nt.links.new(n_hair.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    return mat


def build_spider_body():
    """Hairy cephalothorax, narrow pedicel waist, plump ovoid abdomen, spinnerets, pedipalps."""
    sb = OrganicSculptBuilder("spider_body_mesh", resolution=0.010)
    # Cephalothorax (prosoma)
    sb.add_ellipsoid((0.0, 0.11, 0.24), (0.145, 0.165, 0.115))
    sb.add_ellipsoid((0.0, 0.21, 0.25), (0.095, 0.085, 0.088))   # ocular turret front
    # Narrow waist (pedicel)
    sb.add_ellipsoid((0.0, -0.05, 0.23), (0.055, 0.055, 0.050))
    # Plump tapered ovoid abdomen (opisthosoma)
    sb.add_ellipsoid((0.0, -0.25, 0.29), (0.195, 0.245, 0.175), rot=(0.14, 0.0, 0.0))
    sb.add_ellipsoid((0.0, -0.43, 0.25), (0.095, 0.105, 0.092))
    # Rear spinneret cones
    sb.add_mirrored_capsule((0.025, -0.47, 0.23), (0.042, -0.54, 0.21), 0.024, 0.011)
    # Muscular chelicerae bases & tactile pedipalps flanking the fangs
    sb.add_mirrored_ellipsoid((0.046, 0.285, 0.205), (0.040, 0.052, 0.058))
    sb.add_mirrored_capsule((0.085, 0.23, 0.21), (0.145, 0.36, 0.23), 0.026, 0.018)
    sb.add_mirrored_capsule((0.145, 0.36, 0.23), (0.125, 0.44, 0.12), 0.018, 0.012)

    body_obj = sb.build_mesh(
        target_tris=4600, smooth_iters=2, voxel_size=0.009,
        fur_displace_strength=0.007, fur_noise_scale=0.032,
    )

    # 8 glossy dark arachnid eyes in two realistic rows!
    bm_eyes = bmesh.new()
    # Front primary median + lateral eyes (4)
    for x, y, z, r in [
        (-0.024, 0.292, 0.278, 0.018), (0.024, 0.292, 0.278, 0.018),
        (-0.058, 0.276, 0.268, 0.014), (0.058, 0.276, 0.268, 0.014),
        # Upper posterior row (4)
        (-0.038, 0.266, 0.304, 0.013), (0.038, 0.266, 0.304, 0.013),
        (-0.072, 0.246, 0.294, 0.012), (0.072, 0.246, 0.294, 0.012),
    ]:
        add_ellipsoid_mesh(bm_eyes, (x, y, z), (r, r, r), u_segs=10, v_segs=8)
    eyes_obj = bmesh_to_object(bm_eyes, "spider_eyes_mesh")

    # Twin curved venomous fangs (`wildlife_spider_venom`)
    bm_fangs = bmesh.new()
    for side in (-1.0, 1.0):
        pts = [
            (side * 0.044, 0.312, 0.175),
            (side * 0.040, 0.345, 0.142),
            (side * 0.024, 0.340, 0.105),
            (side * 0.014, 0.322, 0.088),
        ]
        add_curved_tube(bm_fangs, pts, [0.017, 0.013, 0.007, 0.002], segs=8)
    fangs_obj = bmesh_to_object(bm_fangs, "spider_fangs_mesh", subdiv_levels=1)

    return body_obj, eyes_obj, fangs_obj


def build_spider_leg(index: int, side: float, pair_idx: int, pivot):
    """Multi-jointed arachnid leg (coxa -> rising femur -> patella knee -> tibia -> tarsus claw)."""
    px, py, pz = pivot
    # Fan angles across the 4 pairs (front-to-back)
    yaw_deg = [52.0, 20.0, -18.0, -56.0][pair_idx]
    reach = [0.46, 0.44, 0.42, 0.49][pair_idx]
    arch_h = [0.44, 0.46, 0.43, 0.45][pair_idx]
    rad = math.radians(yaw_deg)
    dx = side * math.cos(rad)
    dy = math.sin(rad)

    p0 = Vector((px, py, pz))
    p1 = p0 + Vector((dx * reach * 0.44, dy * reach * 0.44, arch_h - pz))       # high femur-patella knee
    p2 = p0 + Vector((dx * reach * 0.78, dy * reach * 0.78, arch_h * 0.45 - pz))  # tibia joint
    p3 = Vector((px + dx * reach, py + dy * reach, 0.006))                     # tarsus tip grounded!

    bm = bmesh.new()
    # Segmented arachnid joints with slightly swollen patella/tibia knuckles & fine bristles
    add_curved_tube(bm, [p0, p0.lerp(p1, 0.5), p1], [0.028, 0.025, 0.021], segs=8)
    add_ellipsoid_mesh(bm, p1, (0.023, 0.023, 0.023), u_segs=8, v_segs=6)
    add_curved_tube(bm, [p1, p1.lerp(p2, 0.5), p2], [0.020, 0.016, 0.014], segs=8)
    add_ellipsoid_mesh(bm, p2, (0.015, 0.015, 0.015), u_segs=8, v_segs=6)
    add_curved_tube(bm, [p2, p2.lerp(p3, 0.5), p3], [0.013, 0.009, 0.004], segs=7)

    # Small spiky leg setae / spines along tibia
    for frac in (0.35, 0.65):
        sp = p1.lerp(p2, frac)
        add_curved_tube(bm, [sp, sp + Vector((dx * 0.015, dy * 0.015, -0.022))], [0.004, 0.001], segs=4)

    return bmesh_to_object(bm, f"spider_leg_mesh_{index}", subdiv_levels=1, pivot_offset=pivot)


def main():
    out_path = parse_output_path("assets/models/wildlife/forest_spider.glb")
    reset_scene(samples=16)

    animal_body = create_empty("animal_body", (0.0, 0.0, 0.0))
    body_obj, eyes_obj, fangs_obj = build_spider_body()
    body_obj.parent = animal_body
    eyes_obj.parent = animal_body
    fangs_obj.parent = animal_body

    leg_objs = []
    # 8 legs: indices 0..3 left (front->back), 4..7 right (front->back)
    y_offsets = [0.20, 0.14, 0.08, 0.02]
    for s_idx, side in enumerate((-1.0, 1.0)):
        for p_idx in range(4):
            idx = s_idx * 4 + p_idx
            piv = (side * 0.115, y_offsets[p_idx], 0.22)
            l_empty = create_empty(f"spider_leg_{idx}", piv, parent=animal_body)
            lo = build_spider_leg(idx, side, p_idx, piv)
            lo.parent = l_empty
            leg_objs.append(lo)

    bpy.context.view_layer.update()

    chitin_proc = make_spider_chitin_shader()
    bake_atlas_pbr_maps([body_obj] + leg_objs, chitin_proc, "spider_chitin_mat", img_size=1024,
                        metallic_val=0.06, bake_normal=True, bake_roughness=True)

    eye_mat = make_glossy_detail_mat("spider_eye_mat", (0.02, 0.025, 0.03, 1.0), roughness=0.03,
                                     emit_rgb=(0.06, 0.12, 0.16), emit_strength=0.35)
    # Exact material name checked by Wildlife3DRenderer for live venom drip pulse!
    venom_mat = make_glossy_detail_mat("wildlife_spider_venom", (0.18, 0.72, 0.16, 1.0), roughness=0.14,
                                       emit_rgb=(0.24, 0.90, 0.18), emit_strength=1.35)
    eyes_obj.data.materials.append(eye_mat)
    fangs_obj.data.materials.append(venom_mat)

    all_objs = [body_obj, eyes_obj, fangs_obj] + leg_objs
    ground_and_export_glb(animal_body, all_objs, out_path, tag="build_forest_spider_glb")


if __name__ == "__main__":
    main()
