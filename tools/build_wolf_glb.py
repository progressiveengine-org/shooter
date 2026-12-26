# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Step-18
Eurasian Timber Wolf (`assets/models/wildlife/wolf.glb`).

Anatomy (~0.85 m tall at ears, ~1.40 m nose-to-tail, nose toward Blender +Y -> glTF -Z):
  - Seamless metaball-fused head/neck/ruff/ribcage/waist/haunches (no boxy primitives),
  - Tapered muzzle with nostrils, wet black nose, upper/lower jaw contours, amber eyes,
  - Concave hollow pointed ears + thick layered winter neck ruff,
  - 4 digitigrade articulated legs (`leg_fl`, `leg_fr`, `leg_rl`, `leg_rr`) with
    distinct elbows, hocks, 4 toes & dark claws grounded flush at Z = 0.000,
  - Sweeping bushy tail (`animal_tail`),
  - Cycles 512x512 baked BaseColor + Normal + Roughness (grizzled silver-grey coat,
    cream belly & lower muzzle, dark charcoal dorsal stripe & tail tip).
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
    add_hollow_ear,
    bake_atlas_pbr_maps,
    bmesh_to_object,
    create_empty,
    ground_and_export_glb,
    make_glossy_detail_mat,
    make_organic_fur_shader,
    parse_output_path,
    reset_scene,
    smart_uv_unwrap,
)


def make_wolf_fur_shader():
    """Grizzled silver-grey wolf coat, cream belly/muzzle, charcoal dorsal stripe."""
    mat = bpy.data.materials.new("wolf_fur_proc")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(geom.outputs["Position"], sep.inputs["Vector"])

    # Anisotropic directional fur grain along Y (nose-to-tail)
    mapping = nt.nodes.new("ShaderNodeMapping")
    mapping.inputs["Scale"].default_value = (44.0, 9.5, 44.0)
    nt.links.new(geom.outputs["Position"], mapping.inputs["Vector"])

    n_fur = nt.nodes.new("ShaderNodeTexNoise")
    n_fur.inputs["Scale"].default_value = 1.6
    n_fur.inputs["Detail"].default_value = 10.0
    n_fur.inputs["Roughness"].default_value = 0.72
    nt.links.new(mapping.outputs["Vector"], n_fur.inputs["Vector"])

    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 5.5
    n_macro.inputs["Detail"].default_value = 5.0
    nt.links.new(geom.outputs["Position"], n_macro.inputs["Vector"])

    # Vertical countershading: cream belly (Z < 0.44) -> silver-grey flank -> dark dorsal (Z > 0.66)
    map_z = nt.nodes.new("ShaderNodeMapRange")
    map_z.inputs["From Min"].default_value = 0.36
    map_z.inputs["From Max"].default_value = 0.76
    map_z.clamp = True
    nt.links.new(sep.outputs["Z"], map_z.inputs["Value"])

    # Narrow dorsal charcoal stripe where |X| is small AND Z is high!
    abs_x = nt.nodes.new("ShaderNodeMath")
    abs_x.operation = "ABSOLUTE"
    nt.links.new(sep.outputs["X"], abs_x.inputs[0])

    stripe_x = nt.nodes.new("ShaderNodeMapRange")
    stripe_x.inputs["From Min"].default_value = 0.12
    stripe_x.inputs["From Max"].default_value = 0.0
    stripe_x.clamp = True
    nt.links.new(abs_x.outputs["Value"], stripe_x.inputs["Value"])

    stripe_mask = nt.nodes.new("ShaderNodeMath")
    stripe_mask.operation = "MULTIPLY"
    nt.links.new(stripe_x.outputs["Result"], stripe_mask.inputs[0])
    nt.links.new(map_z.outputs["Result"], stripe_mask.inputs[1])

    # Base countershading ramp (cream belly -> tawny/silver-grey flank)
    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.14
    ramp.color_ramp.elements[0].color = (0.72, 0.67, 0.58, 1.0)   # cream belly & lower muzzle
    e1 = ramp.color_ramp.elements.new(0.48)
    e1.color = (0.38, 0.36, 0.33, 1.0)                            # grizzled silver-grey flank
    ramp.color_ramp.elements[2].position = 0.85
    ramp.color_ramp.elements[2].color = (0.21, 0.20, 0.19, 1.0)   # dark upper back
    nt.links.new(map_z.outputs["Result"], ramp.inputs["Fac"])

    # Layer dark charcoal dorsal stripe down spine
    mix_dorsal = nt.nodes.new("ShaderNodeMix")
    mix_dorsal.data_type = "RGBA"
    mix_dorsal.inputs[7].default_value = (0.075, 0.072, 0.070, 1.0)
    nt.links.new(stripe_mask.outputs["Value"], mix_dorsal.inputs["Factor"])
    nt.links.new(ramp.outputs["Color"], mix_dorsal.inputs[6])

    # Grizzled guard-hair strand contrast
    s_ramp = nt.nodes.new("ShaderNodeValToRGB")
    s_ramp.color_ramp.elements[0].position = 0.24
    s_ramp.color_ramp.elements[0].color = (0.58, 0.56, 0.55, 1.0)
    s_ramp.color_ramp.elements[1].position = 0.78
    s_ramp.color_ramp.elements[1].color = (1.32, 1.30, 1.26, 1.0)
    nt.links.new(n_fur.outputs["Fac"], s_ramp.inputs["Fac"])

    mul_fur = nt.nodes.new("ShaderNodeMix")
    mul_fur.data_type = "RGBA"
    mul_fur.blend_type = "MULTIPLY"
    mul_fur.inputs["Factor"].default_value = 0.75
    nt.links.new(mix_dorsal.outputs[2], mul_fur.inputs[6])
    nt.links.new(s_ramp.outputs["Color"], mul_fur.inputs[7])

    # Ambient occlusion crevices
    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 8
    ao.inputs["Distance"].default_value = 0.16
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.42
    nt.links.new(mul_fur.outputs[2], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    # Roughness variation (matte fur)
    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.25
    r_map.inputs["From Max"].default_value = 0.78
    r_map.inputs["To Min"].default_value = 0.72
    r_map.inputs["To Max"].default_value = 0.94
    r_map.clamp = True
    nt.links.new(n_fur.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.0

    # Fur strand normal relief
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.48
    bump.inputs["Distance"].default_value = 0.014
    nt.links.new(n_fur.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    return mat


def build_wolf_body():
    """Seamless organic wolf torso, arched deep ribcage, tucked athletic waist,
    muscular shoulders & haunches, and thick winter neck ruff."""
    sb = OrganicSculptBuilder("wolf_body_mesh", resolution=0.013)
    # Thoracic spine, deep chest, tucked loin, sloping athletic croup
    sb.add_spine_chain(
        [
            (0.0, -0.44, 0.56),   # rump / tail base
            (0.0, -0.32, 0.61),   # muscular pelvis / croup
            (0.0, -0.14, 0.58),   # tucked athletic waist
            (0.0, 0.08,  0.59),   # deep ribcage
            (0.0, 0.26,  0.63),   # powerful shoulder yoke / withers
            (0.0, 0.36,  0.66),   # thick neck ruff base
        ],
        [0.105, 0.145, 0.128, 0.165, 0.168, 0.135],
        aspect_x=[0.85, 0.90, 0.80, 0.86, 0.92, 0.95],
        aspect_z=[0.95, 1.02, 0.95, 1.15, 1.12, 1.05],
    )
    # Deep sternum & chest keel between front legs
    sb.add_ellipsoid((0.0, 0.24, 0.50), (0.115, 0.18, 0.12))
    # Prominent muscular scapulae (shoulders) and thigh haunches
    sb.add_mirrored_ellipsoid((0.095, 0.24, 0.57), (0.068, 0.12, 0.13), rot=(0.25, 0.0, 0.0))
    sb.add_mirrored_ellipsoid((0.095, -0.30, 0.54), (0.072, 0.13, 0.12), rot=(-0.22, 0.0, 0.0))
    # Sculpted layered thick winter ruff sweeping back smoothly around neck & chest
    for ang_deg in (-52, -26, 0, 26, 52):
        rad = math.radians(ang_deg)
        sb.add_ellipsoid(
            (math.sin(rad) * 0.10, 0.29 + math.cos(rad) * 0.03, 0.60 - abs(rad) * 0.04),
            (0.048, 0.085, 0.062),
            rot=(-0.38, 0.0, -rad * 0.35),
        )
    # Subtle tucked belly hollow under loin
    sb.add_ellipsoid((0.0, -0.14, 0.42), (0.12, 0.15, 0.065), negative=True)

    return sb.build_mesh(
        target_tris=5200, smooth_iters=3, voxel_size=0.011,
        fur_displace_strength=0.008, fur_noise_scale=0.055,
    )


def build_wolf_head(pivot):
    """Organic lupine head: wide cranium, cheek ruffs, tapered snout, nostrils,
    recessed eye sockets, separate hollow ears, wet black nose, amber eyes."""
    sb = OrganicSculptBuilder("wolf_head_mesh", resolution=0.009)
    # Neck transition -> cranium -> brow -> cheekbones -> tapered muzzle -> lower jaw
    sb.add_capsule((0.0, 0.32, 0.64), (0.0, 0.46, 0.72), 0.115, 0.092, aspect_x=0.92, aspect_z=1.02)
    sb.add_ellipsoid((0.0, 0.50, 0.74), (0.088, 0.105, 0.082))                  # cranium
    sb.add_mirrored_ellipsoid((0.068, 0.48, 0.70), (0.055, 0.065, 0.052))       # fluffy cheek ruff
    sb.add_capsule((0.0, 0.54, 0.73), (0.0, 0.71, 0.695), 0.062, 0.032, aspect_x=0.90, aspect_z=0.88)  # upper snout
    sb.add_capsule((0.0, 0.54, 0.685), (0.0, 0.685, 0.668), 0.046, 0.024, aspect_x=0.88, aspect_z=0.72) # lower jaw
    # Prominent brow ridges & carved eye sockets
    sb.add_mirrored_ellipsoid((0.044, 0.555, 0.772), (0.028, 0.036, 0.018))
    sb.add_mirrored_ball((0.048, 0.568, 0.742), 0.024, negative=True)
    # Subtle mouth slit groove
    sb.add_ellipsoid((0.0, 0.65, 0.680), (0.042, 0.065, 0.009), negative=True)

    head_obj = sb.build_mesh(
        target_tris=3200, smooth_iters=3, voxel_size=0.008,
        fur_displace_strength=0.004, fur_noise_scale=0.038,
        pivot_offset=pivot,
    )

    # Concave hollow pointed wolf ears rooted solidly into top of cranium
    bm_ears = bmesh.new()
    for side in (-1.0, 1.0):
        add_hollow_ear(
            bm_ears,
            (side * 0.052, 0.485, 0.778),
            height=0.115, width=0.072, depth=0.030,
            rot=(0.16, side * 0.18, -side * 0.28),
            tip_round=0.18,
        )
    ears_obj = bmesh_to_object(bm_ears, "wolf_ears_mesh", subdiv_levels=1, pivot_offset=pivot)

    # Wet glossy black nose pad flush with snout + recessed amber eyes
    bm_nose = bmesh.new()
    add_ellipsoid_mesh(bm_nose, (0.0, 0.718, 0.698), (0.025, 0.022, 0.019), u_segs=14, v_segs=10)
    nose_obj = bmesh_to_object(bm_nose, "wolf_nose_mesh", pivot_offset=pivot)

    bm_eyes = bmesh.new()
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm_eyes, (side * 0.040, 0.568, 0.742), (0.013, 0.013, 0.012), u_segs=12, v_segs=10)
    eyes_obj = bmesh_to_object(bm_eyes, "wolf_eyes_mesh", pivot_offset=pivot)

    return head_obj, ears_obj, nose_obj, eyes_obj


def build_wolf_leg(name: str, side: float, is_front: bool, pivot):
    """Articulated digitigrade wolf leg with elbow/hock bend, 4 sculpted toes & claws."""
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.010)
    if is_front:
        p0 = (px, py, pz)
        p1 = (px + side * 0.01, py - 0.04, 0.36)   # elbow tucked slightly back
        p2 = (px + side * 0.005, py + 0.01, 0.14)  # wrist / pastern
        p3 = (px + side * 0.005, py + 0.035, 0.032) # paw pad
        sb.add_spine_chain([p0, p1, p2, p3], [0.064, 0.044, 0.028, 0.032], aspect_x=0.88, aspect_z=1.0)
    else:
        p0 = (px, py, pz)
        p1 = (px + side * 0.015, py + 0.05, 0.39)  # muscular stifle/knee forward
        p2 = (px + side * 0.005, py - 0.08, 0.19)  # canine hock back
        p3 = (px + side * 0.005, py - 0.01, 0.032) # hind paw pad
        sb.add_spine_chain([p0, p1, p2, p3], [0.072, 0.050, 0.028, 0.032], aspect_x=0.88, aspect_z=1.0)

    # 4 distinct sculpted toes at paw bottom
    paw_y = p3[1]
    paw_x = p3[0]
    for tx, ty in [(-0.020, 0.028), (-0.007, 0.042), (0.007, 0.042), (0.020, 0.028)]:
        sb.add_ellipsoid((paw_x + tx, paw_y + ty, 0.020), (0.011, 0.022, 0.016))

    leg_obj = sb.build_mesh(target_tris=1250, smooth_iters=2, voxel_size=0.009, pivot_offset=pivot)

    # Dark curved claws on each toe touching Z = 0.002
    bm_claws = bmesh.new()
    for tx, ty in [(-0.020, 0.046), (-0.007, 0.060), (0.007, 0.060), (0.020, 0.046)]:
        c0 = (paw_x + tx, paw_y + ty, 0.018)
        c1 = (paw_x + tx, paw_y + ty + 0.016, 0.006)
        add_curved_tube(bm_claws, [c0, c1], [0.0045, 0.0018], segs=5)
    claws_obj = bmesh_to_object(bm_claws, name + "_claws", pivot_offset=pivot)
    return leg_obj, claws_obj


def build_wolf_tail(pivot):
    """Bushy sweeping winter wolf tail."""
    px, py, pz = pivot
    sb = OrganicSculptBuilder("wolf_tail_mesh", resolution=0.011)
    sb.add_spine_chain(
        [
            (px, py, pz),
            (px, py - 0.14, pz - 0.08),
            (px, py - 0.28, pz - 0.20),
            (px, py - 0.40, pz - 0.27),
            (px, py - 0.48, pz - 0.24),
        ],
        [0.044, 0.066, 0.072, 0.056, 0.028],
        aspect_x=0.88,
        aspect_z=1.05,
    )
    return sb.build_mesh(
        target_tris=1200, smooth_iters=2, voxel_size=0.010,
        fur_displace_strength=0.009, fur_noise_scale=0.045,
        pivot_offset=pivot,
    )


def main():
    out_path = parse_output_path("assets/models/wildlife/wolf.glb")
    reset_scene(samples=16)

    animal_body = create_empty("animal_body", (0.0, 0.0, 0.0))
    head_p = (0.0, 0.38, 0.68)
    tail_p = (0.0, -0.45, 0.56)
    fl_p = (-0.105, 0.24, 0.54)
    fr_p = (0.105, 0.24, 0.54)
    rl_p = (-0.105, -0.32, 0.55)
    rr_p = (0.105, -0.32, 0.55)

    animal_head = create_empty("animal_head", head_p, parent=animal_body)
    animal_tail = create_empty("animal_tail", tail_p, parent=animal_body)
    leg_fl = create_empty("leg_fl", fl_p, parent=animal_body)
    leg_fr = create_empty("leg_fr", fr_p, parent=animal_body)
    leg_rl = create_empty("leg_rl", rl_p, parent=animal_body)
    leg_rr = create_empty("leg_rr", rr_p, parent=animal_body)

    body_obj = build_wolf_body()
    head_obj, ears_obj, nose_obj, eyes_obj = build_wolf_head(head_p)
    tail_obj = build_wolf_tail(tail_p)
    l_fl, c_fl = build_wolf_leg("wolf_leg_fl", -1.0, True, fl_p)
    l_fr, c_fr = build_wolf_leg("wolf_leg_fr", 1.0, True, fr_p)
    l_rl, c_rl = build_wolf_leg("wolf_leg_rl", -1.0, False, rl_p)
    l_rr, c_rr = build_wolf_leg("wolf_leg_rr", 1.0, False, rr_p)

    # Parent before baking so world-space coordinates match exact anatomical heights!
    body_obj.parent = animal_body
    head_obj.parent = animal_head
    ears_obj.parent = animal_head
    nose_obj.parent = animal_head
    eyes_obj.parent = animal_head
    tail_obj.parent = animal_tail
    l_fl.parent = leg_fl
    c_fl.parent = leg_fl
    l_fr.parent = leg_fr
    c_fr.parent = leg_fr
    l_rl.parent = leg_rl
    c_rl.parent = leg_rl
    l_rr.parent = leg_rr
    c_rr.parent = leg_rr
    bpy.context.view_layer.update()

    fur_proc = make_wolf_fur_shader()
    bake_atlas_pbr_maps(
        [body_obj, head_obj, ears_obj, tail_obj, l_fl, l_fr, l_rl, l_rr],
        fur_proc, "wolf_coat_mat", img_size=1024, bake_normal=True, bake_roughness=True,
    )

    nose_mat = make_glossy_detail_mat("wolf_nose_mat", (0.03, 0.028, 0.03, 1.0), roughness=0.14)
    eye_mat = make_glossy_detail_mat("wolf_eye_mat", (0.78, 0.52, 0.12, 1.0), roughness=0.06,
                                     emit_rgb=(0.68, 0.42, 0.08), emit_strength=0.45)
    claw_mat = make_glossy_detail_mat("wolf_claw_bone_mat", (0.09, 0.08, 0.075, 1.0), roughness=0.35)
    nose_obj.data.materials.append(nose_mat)
    eyes_obj.data.materials.append(eye_mat)
    for c_o in (c_fl, c_fr, c_rl, c_rr):
        c_o.data.materials.append(claw_mat)

    all_objs = [body_obj, head_obj, ears_obj, nose_obj, eyes_obj, tail_obj,
                l_fl, l_fr, l_rl, l_rr, c_fl, c_fr, c_rl, c_rr]
    ground_and_export_glb(animal_body, all_objs, out_path, tag="build_wolf_glb")


if __name__ == "__main__":
    main()
