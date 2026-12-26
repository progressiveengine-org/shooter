# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Step-18
European Brown Bear (`assets/models/wildlife/brown_bear.glb`).

Anatomy (~1.25 m tall on all fours at shoulder hump, massive Ursus arctos):
  - Prominent humped muscular shoulders, broad barrel ribcage, thick neck,
    broad domed skull with rounded concave ears, heavy muzzle, wet black nose,
    glossy dark eyes, short stub tail (`animal_tail`),
  - 4 massive plantigrade legs (`leg_fl`, `leg_fr`, `leg_rl`, `leg_rr`) with
    broad 5-toed paws and long curved claws grounded flush at Z = 0.000,
  - Cycles 512x512 baked BaseColor + Normal + Roughness (dense dark-brown shaggy
    fur with lighter grizzled hump highlights and darker legs/paws).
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
    make_organic_fur_shader,
    parse_output_path,
    reset_scene,
)


def make_bear_fur_shader():
    return make_organic_fur_shader(
        "bear_fur_proc",
        primary_rgb=(0.17, 0.11, 0.072),
        belly_rgb=(0.10, 0.068, 0.048),
        dorsal_rgb=(0.24, 0.17, 0.115),
        accent_rgb=(0.095, 0.062, 0.042),
        z_belly=0.22,
        z_dorsal=1.18,
        fur_scale=30.0,
        fur_stretch_y=2.8,
        bump_strength=0.56,
        rough_base=0.88,
        rough_var=0.10,
        ao_darkness=0.45,
        mud_z_max=0.22,
        mud_rgb=(0.065, 0.048, 0.036),
    )


def build_bear_body():
    sb = OrganicSculptBuilder("bear_body_mesh", resolution=0.017)
    sb.add_spine_chain(
        [
            (0.0, -0.76, 0.78),   # muscular rump
            (0.0, -0.44, 0.84),   # pelvis
            (0.0, -0.05, 0.85),   # broad barrel ribcage
            (0.0, 0.34,  0.90),   # athletic shoulder hump
            (0.0, 0.62,  0.88),   # thick powerful neck
        ],
        [0.20, 0.25, 0.29, 0.30, 0.21],
        aspect_x=[0.92, 0.96, 0.98, 1.00, 0.94],
        aspect_z=[0.95, 1.00, 1.04, 1.12, 1.00],
    )
    # Prominent athletic shoulder hump ridge
    sb.add_ellipsoid((0.0, 0.32, 1.07), (0.16, 0.19, 0.11))
    # Powerful shoulder blades & haunches
    sb.add_mirrored_ellipsoid((0.21, 0.35, 0.80), (0.11, 0.19, 0.21))
    sb.add_mirrored_ellipsoid((0.20, -0.50, 0.75), (0.11, 0.20, 0.19))
    # Natural deep chest & belly contour
    sb.add_ellipsoid((0.0, 0.04, 0.64), (0.22, 0.36, 0.14))
    return sb.build_mesh(
        target_tris=5400, smooth_iters=3, voxel_size=0.015,
        fur_displace_strength=0.014, fur_noise_scale=0.065,
    )


def build_bear_head(pivot):
    sb = OrganicSculptBuilder("bear_head_mesh", resolution=0.012)
    # Broad domed bear skull, fluffy jowls, strong blunt-tapered snout & jaw
    sb.add_ellipsoid((0.0, 0.74, 0.94), (0.185, 0.20, 0.175))
    sb.add_mirrored_ellipsoid((0.145, 0.72, 0.88), (0.11, 0.12, 0.105))   # wide cheek fur ruffs
    sb.add_capsule((0.0, 0.84, 0.92), (0.0, 1.09, 0.865), 0.112, 0.068, aspect_x=0.95, aspect_z=0.90)
    sb.add_capsule((0.0, 0.82, 0.83), (0.0, 1.04, 0.805), 0.088, 0.052, aspect_x=0.90, aspect_z=0.72)
    # Brow ridge & deep-set eye sockets + mouth groove
    sb.add_mirrored_ellipsoid((0.075, 0.89, 1.01), (0.042, 0.048, 0.025))
    sb.add_mirrored_ball((0.082, 0.905, 0.965), 0.026, negative=True)
    sb.add_ellipsoid((0.0, 0.99, 0.835), (0.072, 0.095, 0.014), negative=True)

    head_obj = sb.build_mesh(
        target_tris=3200, smooth_iters=3, voxel_size=0.011,
        fur_displace_strength=0.008, fur_noise_scale=0.05,
        pivot_offset=pivot,
    )

    # Rounded concave bear ears rooted solidly into top of cranium
    bm_ears = bmesh.new()
    for side in (-1.0, 1.0):
        add_hollow_ear(
            bm_ears,
            (side * 0.125, 0.74, 1.052),
            height=0.112, width=0.108, depth=0.040,
            rot=(0.10, side * 0.34, -side * 0.20),
            tip_round=0.92,
        )
    ears_obj = bmesh_to_object(bm_ears, "bear_ears_mesh", subdiv_levels=1, pivot_offset=pivot)

    bm_nose = bmesh.new()
    add_ellipsoid_mesh(bm_nose, (0.0, 1.115, 0.872), (0.044, 0.034, 0.032), u_segs=14, v_segs=10)
    nose_obj = bmesh_to_object(bm_nose, "bear_nose_mesh", pivot_offset=pivot)

    bm_eyes = bmesh.new()
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm_eyes, (side * 0.072, 0.910, 0.962), (0.016, 0.016, 0.014), u_segs=12, v_segs=10)
    eyes_obj = bmesh_to_object(bm_eyes, "bear_eyes_mesh", pivot_offset=pivot)

    return head_obj, ears_obj, nose_obj, eyes_obj


def build_bear_leg(name: str, side: float, is_front: bool, pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.014)
    if is_front:
        p0 = (px, py, pz)
        p1 = (px + side * 0.02, py - 0.04, 0.42)
        p2 = (px + side * 0.01, py + 0.02, 0.15)
        p3 = (px + side * 0.01, py + 0.06, 0.055)
        sb.add_spine_chain([p0, p1, p2, p3], [0.145, 0.115, 0.092, 0.095], aspect_x=0.95, aspect_z=1.0)
    else:
        p0 = (px, py, pz)
        p1 = (px + side * 0.02, py + 0.05, 0.44)
        p2 = (px + side * 0.01, py - 0.09, 0.17)
        p3 = (px + side * 0.01, py + 0.02, 0.055)
        sb.add_spine_chain([p0, p1, p2, p3], [0.155, 0.120, 0.088, 0.095], aspect_x=0.95, aspect_z=1.0)

    # Broad plantigrade 5-toed bear paw
    paw_x, paw_y = p3[0], p3[1]
    sb.add_ellipsoid((paw_x, paw_y + 0.03, 0.045), (0.095, 0.125, 0.045))
    for tx, ty in [(-0.062, 0.10), (-0.031, 0.125), (0.0, 0.135), (0.031, 0.125), (0.062, 0.10)]:
        sb.add_ellipsoid((paw_x + tx, paw_y + ty, 0.036), (0.022, 0.034, 0.026))

    leg_obj = sb.build_mesh(
        target_tris=1300, smooth_iters=2, voxel_size=0.012,
        fur_displace_strength=0.008, fur_noise_scale=0.055,
        pivot_offset=pivot,
    )

    # 5 long curved bear claws grounded at Z = 0.005!
    bm_claws = bmesh.new()
    for tx, ty in [(-0.062, 0.125), (-0.031, 0.150), (0.0, 0.160), (0.031, 0.150), (0.062, 0.125)]:
        c0 = (paw_x + tx, paw_y + ty, 0.040)
        c1 = (paw_x + tx, paw_y + ty + 0.045, 0.026)
        c2 = (paw_x + tx, paw_y + ty + 0.072, 0.006)
        add_curved_tube(bm_claws, [c0, c1, c2], [0.010, 0.007, 0.0025], segs=6)
    claws_obj = bmesh_to_object(bm_claws, name + "_claws", pivot_offset=pivot)
    return leg_obj, claws_obj


def build_bear_tail(pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder("bear_tail_mesh", resolution=0.012)
    sb.add_ellipsoid((px, py - 0.06, pz - 0.04), (0.065, 0.085, 0.068))
    return sb.build_mesh(target_tris=500, smooth_iters=2, pivot_offset=pivot)


def main():
    out_path = parse_output_path("assets/models/wildlife/brown_bear.glb")
    reset_scene(samples=16)

    animal_body = create_empty("animal_body", (0.0, 0.0, 0.0))
    head_p = (0.0, 0.66, 0.92)
    tail_p = (0.0, -0.82, 0.78)
    fl_p = (-0.23, 0.36, 0.68)
    fr_p = (0.23, 0.36, 0.68)
    rl_p = (-0.22, -0.52, 0.66)
    rr_p = (0.22, -0.52, 0.66)

    animal_head = create_empty("animal_head", head_p, parent=animal_body)
    animal_tail = create_empty("animal_tail", tail_p, parent=animal_body)
    leg_fl = create_empty("leg_fl", fl_p, parent=animal_body)
    leg_fr = create_empty("leg_fr", fr_p, parent=animal_body)
    leg_rl = create_empty("leg_rl", rl_p, parent=animal_body)
    leg_rr = create_empty("leg_rr", rr_p, parent=animal_body)

    body_obj = build_bear_body()
    head_obj, ears_obj, nose_obj, eyes_obj = build_bear_head(head_p)
    tail_obj = build_bear_tail(tail_p)
    l_fl, c_fl = build_bear_leg("bear_leg_fl", -1.0, True, fl_p)
    l_fr, c_fr = build_bear_leg("bear_leg_fr", 1.0, True, fr_p)
    l_rl, c_rl = build_bear_leg("bear_leg_rl", -1.0, False, rl_p)
    l_rr, c_rr = build_bear_leg("bear_leg_rr", 1.0, False, rr_p)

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

    fur_proc = make_bear_fur_shader()
    bake_atlas_pbr_maps(
        [body_obj, head_obj, ears_obj, tail_obj, l_fl, l_fr, l_rl, l_rr],
        fur_proc, "bear_fur_mat", img_size=1024, bake_normal=True, bake_roughness=True,
    )

    nose_mat = make_glossy_detail_mat("bear_nose_mat", (0.03, 0.025, 0.025, 1.0), roughness=0.14)
    eye_mat = make_glossy_detail_mat("bear_eye_mat", (0.16, 0.09, 0.04, 1.0), roughness=0.05)
    claw_mat = make_glossy_detail_mat("bear_claw_bone_mat", (0.28, 0.24, 0.19, 1.0), roughness=0.32)
    nose_obj.data.materials.append(nose_mat)
    eyes_obj.data.materials.append(eye_mat)
    for c_o in (c_fl, c_fr, c_rl, c_rr):
        c_o.data.materials.append(claw_mat)

    all_objs = [body_obj, head_obj, ears_obj, nose_obj, eyes_obj, tail_obj,
                l_fl, l_fr, l_rl, l_rr, c_fl, c_fr, c_rl, c_rr]
    ground_and_export_glb(animal_body, all_objs, out_path, tag="build_brown_bear_glb")


if __name__ == "__main__":
    main()
