# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Step-18
Feral Village Shepherd-Mix Dog (`assets/models/wildlife/feral_dog.glb`).

Anatomy (~0.72 m tall, lean scarred scavenger):
  - Lean narrow torso with subtle sculpted ribcage definition along flanks,
  - Asymmetric ears (one erect hollow ear, one folded notched scarred ear!),
  - Tapered shepherd muzzle, dark wet nose, intense dark-amber eyes,
  - Separate darker pack-alpha dorsal neck mane (`animal_mane`) toggled by
    `Wildlife3DRenderer` when `animal.is_pack_alpha == true`,
  - 4 lean articulated legs (`leg_fl`, `leg_fr`, `leg_rl`, `leg_rr`) with toes
    and claws grounded flush at Z = 0.000, plus curved tail (`animal_tail`),
  - Cycles 512x512 baked BaseColor + Normal + Roughness (matted mottled tan/black
    shepherd saddle fur + mud-dusted paws).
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
    bake_pbr_maps,
    bmesh_to_object,
    create_empty,
    ground_and_export_glb,
    make_glossy_detail_mat,
    make_organic_fur_shader,
    parse_output_path,
    reset_scene,
)


def make_feral_dog_shader():
    return make_organic_fur_shader(
        "feral_dog_fur_proc",
        primary_rgb=(0.42, 0.30, 0.17),
        belly_rgb=(0.56, 0.46, 0.32),
        dorsal_rgb=(0.09, 0.08, 0.075),
        accent_rgb=(0.18, 0.14, 0.10),
        z_belly=0.28,
        z_dorsal=0.60,
        fur_scale=38.0,
        fur_stretch_y=3.5,
        bump_strength=0.52,
        rough_base=0.86,
        rough_var=0.14,
        ao_darkness=0.44,
        mud_z_max=0.18,
        mud_rgb=(0.15, 0.11, 0.08),
    )


def make_alpha_mane_shader():
    return make_organic_fur_shader(
        "feral_dog_mane_proc",
        primary_rgb=(0.08, 0.07, 0.065),
        belly_rgb=(0.14, 0.11, 0.08),
        dorsal_rgb=(0.04, 0.038, 0.038),
        z_belly=0.45,
        z_dorsal=0.72,
        fur_scale=34.0,
        fur_stretch_y=3.0,
        bump_strength=0.62,
        rough_base=0.90,
        rough_var=0.08,
        ao_darkness=0.50,
    )


def build_dog_body():
    sb = OrganicSculptBuilder("dog_body_mesh", resolution=0.011)
    # Lean gaunt torso with tucked hungry waist & subtle sculpted rib ridges!
    sb.add_spine_chain(
        [
            (0.0, -0.37, 0.47),
            (0.0, -0.24, 0.50),
            (0.0, -0.09, 0.47),   # gaunt tucked flank
            (0.0, 0.09,  0.49),   # deep lean ribcage
            (0.0, 0.24,  0.52),   # narrow athletic shoulders
            (0.0, 0.32,  0.55),   # neck base
        ],
        [0.085, 0.112, 0.092, 0.128, 0.122, 0.096],
        aspect_x=[0.80, 0.84, 0.72, 0.78, 0.84, 0.88],
        aspect_z=[0.95, 1.00, 0.90, 1.15, 1.10, 1.02],
    )
    # 4 subtle gaunt rib ridges along each side of ribcage
    for i in range(4):
        y_r = 0.01 + i * 0.045
        sb.add_mirrored_capsule((0.088, y_r, 0.54), (0.076, y_r + 0.02, 0.41), 0.014, 0.010)
    sb.add_mirrored_ellipsoid((0.078, 0.22, 0.48), (0.052, 0.095, 0.105))
    sb.add_mirrored_ellipsoid((0.078, -0.26, 0.45), (0.058, 0.11, 0.105))
    sb.add_ellipsoid((0.0, -0.10, 0.34), (0.10, 0.13, 0.055), negative=True)
    return sb.build_mesh(
        target_tris=4600, smooth_iters=2, voxel_size=0.010,
        fur_displace_strength=0.007, fur_noise_scale=0.048,
    )


def build_alpha_mane():
    """Shaggy raised darker hackles/mane crest along neck & shoulders for pack alpha."""
    sb = OrganicSculptBuilder("dog_alpha_mane_mesh", resolution=0.011)
    for i in range(6):
        t = i / 5.0
        y = 0.08 + t * 0.28
        z = 0.56 + 0.05 * math.sin(t * math.pi)
        sb.add_ellipsoid((0.0, y, z), (0.065 - 0.012 * t, 0.065, 0.052))
        sb.add_mirrored_ellipsoid((0.058, y, z - 0.03), (0.036, 0.052, 0.042))
    return sb.build_mesh(
        target_tris=1200, smooth_iters=2, voxel_size=0.010,
        fur_displace_strength=0.010, fur_noise_scale=0.038,
    )


def build_dog_head(pivot):
    sb = OrganicSculptBuilder("dog_head_mesh", resolution=0.008)
    sb.add_capsule((0.0, 0.29, 0.54), (0.0, 0.40, 0.61), 0.088, 0.072)
    sb.add_ellipsoid((0.0, 0.43, 0.63), (0.070, 0.085, 0.068))
    sb.add_capsule((0.0, 0.47, 0.618), (0.0, 0.615, 0.585), 0.048, 0.025, aspect_x=0.88, aspect_z=0.86)
    sb.add_capsule((0.0, 0.46, 0.580), (0.0, 0.592, 0.562), 0.038, 0.020, aspect_x=0.86, aspect_z=0.72)
    sb.add_mirrored_ball((0.040, 0.488, 0.632), 0.019, negative=True)
    sb.add_ellipsoid((0.0, 0.565, 0.573), (0.036, 0.055, 0.008), negative=True)
    head_obj = sb.build_mesh(
        target_tris=2800, smooth_iters=2, voxel_size=0.007,
        fur_displace_strength=0.004, fur_noise_scale=0.035,
        pivot_offset=pivot,
    )

    # ASYMMETRIC ears rooted cleanly into skull: left erect, right battle-folded!
    bm_ears = bmesh.new()
    add_hollow_ear(
        bm_ears, (-0.044, 0.415, 0.658),
        height=0.105, width=0.062, depth=0.026,
        rot=(0.15, -0.18, 0.24), tip_round=0.22,
    )
    add_hollow_ear(
        bm_ears, (0.048, 0.415, 0.650),
        height=0.095, width=0.062, depth=0.025,
        rot=(0.72, 0.55, -0.35), tip_round=0.30,
    )
    ears_obj = bmesh_to_object(bm_ears, "dog_ears_mesh", subdiv_levels=1, pivot_offset=pivot)

    bm_nose = bmesh.new()
    add_ellipsoid_mesh(bm_nose, (0.0, 0.622, 0.588), (0.021, 0.018, 0.015), u_segs=12, v_segs=10)
    nose_obj = bmesh_to_object(bm_nose, "dog_nose_mesh", pivot_offset=pivot)

    bm_eyes = bmesh.new()
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm_eyes, (side * 0.034, 0.488, 0.630), (0.012, 0.012, 0.011), u_segs=10, v_segs=8)
    eyes_obj = bmesh_to_object(bm_eyes, "dog_eyes_mesh", pivot_offset=pivot)

    return head_obj, ears_obj, nose_obj, eyes_obj


def build_dog_leg(name: str, side: float, is_front: bool, pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.009)
    if is_front:
        p0 = (px, py, pz)
        p1 = (px, py - 0.03, 0.30)
        p2 = (px, py + 0.008, 0.12)
        p3 = (px, py + 0.028, 0.026)
        sb.add_spine_chain([p0, p1, p2, p3], [0.052, 0.034, 0.022, 0.026], aspect_x=0.88, aspect_z=1.0)
    else:
        p0 = (px, py, pz)
        p1 = (px, py + 0.045, 0.33)
        p2 = (px, py - 0.068, 0.16)
        p3 = (px, py - 0.008, 0.026)
        sb.add_spine_chain([p0, p1, p2, p3], [0.058, 0.040, 0.023, 0.026], aspect_x=0.88, aspect_z=1.0)
    paw_x, paw_y = p3[0], p3[1]
    for tx, ty in [(-0.016, 0.022), (-0.005, 0.032), (0.005, 0.032), (0.016, 0.022)]:
        sb.add_ellipsoid((paw_x + tx, paw_y + ty, 0.016), (0.009, 0.018, 0.013))
    leg_obj = sb.build_mesh(target_tris=1050, smooth_iters=2, voxel_size=0.008, pivot_offset=pivot)

    bm_c = bmesh.new()
    for tx, ty in [(-0.016, 0.036), (-0.005, 0.046), (0.005, 0.046), (0.016, 0.036)]:
        add_curved_tube(bm_c, [(paw_x + tx, paw_y + ty, 0.014), (paw_x + tx, paw_y + ty + 0.013, 0.004)],
                        [0.0038, 0.0014], segs=5)
    claws_obj = bmesh_to_object(bm_c, name + "_claws", pivot_offset=pivot)
    return leg_obj, claws_obj


def build_dog_tail(pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder("dog_tail_mesh", resolution=0.010)
    sb.add_spine_chain(
        [(px, py, pz), (px, py - 0.12, pz - 0.05), (px, py - 0.24, pz - 0.11), (px, py - 0.34, pz - 0.06)],
        [0.032, 0.040, 0.036, 0.018],
    )
    return sb.build_mesh(target_tris=900, smooth_iters=2, voxel_size=0.009, pivot_offset=pivot)


def main():
    out_path = parse_output_path("assets/models/wildlife/feral_dog.glb")
    reset_scene(samples=16)

    animal_body = create_empty("animal_body", (0.0, 0.0, 0.0))
    head_p = (0.0, 0.33, 0.56)
    tail_p = (0.0, -0.38, 0.47)
    fl_p = (-0.088, 0.21, 0.45)
    fr_p = (0.088, 0.21, 0.45)
    rl_p = (-0.088, -0.27, 0.46)
    rr_p = (0.088, -0.27, 0.46)

    animal_head = create_empty("animal_head", head_p, parent=animal_body)
    animal_tail = create_empty("animal_tail", tail_p, parent=animal_body)
    animal_mane = create_empty("animal_mane", (0.0, 0.0, 0.0), parent=animal_body)
    leg_fl = create_empty("leg_fl", fl_p, parent=animal_body)
    leg_fr = create_empty("leg_fr", fr_p, parent=animal_body)
    leg_rl = create_empty("leg_rl", rl_p, parent=animal_body)
    leg_rr = create_empty("leg_rr", rr_p, parent=animal_body)

    body_obj = build_dog_body()
    mane_obj = build_alpha_mane()
    head_obj, ears_obj, nose_obj, eyes_obj = build_dog_head(head_p)
    tail_obj = build_dog_tail(tail_p)
    l_fl, c_fl = build_dog_leg("dog_leg_fl", -1.0, True, fl_p)
    l_fr, c_fr = build_dog_leg("dog_leg_fr", 1.0, True, fr_p)
    l_rl, c_rl = build_dog_leg("dog_leg_rl", -1.0, False, rl_p)
    l_rr, c_rr = build_dog_leg("dog_leg_rr", 1.0, False, rr_p)

    body_obj.parent = animal_body
    mane_obj.parent = animal_mane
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

    fur_proc = make_feral_dog_shader()
    mane_proc = make_alpha_mane_shader()
    bake_atlas_pbr_maps(
        [body_obj, head_obj, ears_obj, tail_obj, l_fl, l_fr, l_rl, l_rr],
        fur_proc, "dog_coat_mat", img_size=1024, bake_normal=True, bake_roughness=True,
    )
    bake_pbr_maps(mane_obj, mane_proc, "dog_alpha_mane_mat", img_size=512, bake_normal=True, bake_roughness=True)

    nose_mat = make_glossy_detail_mat("dog_nose_mat", (0.03, 0.025, 0.025, 1.0), roughness=0.15)
    eye_mat = make_glossy_detail_mat("dog_eye_mat", (0.55, 0.34, 0.09, 1.0), roughness=0.06)
    claw_mat = make_glossy_detail_mat("dog_claw_bone_mat", (0.09, 0.08, 0.075, 1.0), roughness=0.35)
    nose_obj.data.materials.append(nose_mat)
    eyes_obj.data.materials.append(eye_mat)
    for c_o in (c_fl, c_fr, c_rl, c_rr):
        c_o.data.materials.append(claw_mat)

    all_objs = [body_obj, mane_obj, head_obj, ears_obj, nose_obj, eyes_obj, tail_obj,
                l_fl, l_fr, l_rl, l_rr, c_fl, c_fr, c_rl, c_rr]
    ground_and_export_glb(animal_body, all_objs, out_path, tag="build_feral_dog_glb")


if __name__ == "__main__":
    main()
