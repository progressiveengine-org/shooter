# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Step-18
European Mountain Ram / Mouflon (`assets/models/wildlife/mountain_ram.glb`).

Anatomy (~0.95 m tall, muscular quarry climber):
  - Compact muscular barrel torso, thick neck ruff, sturdy ovine haunches,
  - Roman-nosed sheep skull, flared concave side ears, golden horizontal eyes,
  - Massive heavy ribbed spiral curved horns (`animal_horns`, `ram_horn_bone_mat`)
    curling back, down, and forward past the cheeks with deep sculpted annuli rings,
  - 4 sturdy quarry-climbing legs (`leg_fl`, `leg_fr`, `leg_rl`, `leg_rr`) with
    split cloven hooves grounded flush at Z = 0.000 + short tail (`animal_tail`),
  - Cycles 512x512 baked BaseColor + Normal + Roughness (coarse grey-brown wool,
    dark chest ruff, pale saddle/belly).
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


def make_ram_wool_shader():
    return make_organic_fur_shader(
        "ram_wool_proc",
        primary_rgb=(0.35, 0.29, 0.23),
        belly_rgb=(0.72, 0.68, 0.60),
        dorsal_rgb=(0.20, 0.16, 0.12),
        accent_rgb=(0.56, 0.51, 0.44),
        z_belly=0.38,
        z_dorsal=0.80,
        fur_scale=28.0,
        fur_stretch_y=2.2,
        bump_strength=0.60,
        rough_base=0.90,
        rough_var=0.08,
        ao_darkness=0.44,
        mud_z_max=0.18,
        mud_rgb=(0.14, 0.12, 0.10),
    )


def make_ram_horn_shader():
    """Ribbed weathered keratin mountain-ram horn with annual growth bands."""
    return make_organic_fur_shader(
        "ram_horn_bone_proc",
        primary_rgb=(0.48, 0.40, 0.29),
        belly_rgb=(0.34, 0.28, 0.20),
        dorsal_rgb=(0.58, 0.50, 0.37),
        z_belly=0.62,
        z_dorsal=0.96,
        fur_scale=52.0,
        fur_stretch_y=0.6,
        bump_strength=0.65,
        rough_base=0.46,
        rough_var=0.14,
        ao_darkness=0.52,
    )


def build_ram_body():
    sb = OrganicSculptBuilder("ram_body_mesh", resolution=0.013)
    sb.add_spine_chain(
        [
            (0.0, -0.45, 0.62),
            (0.0, -0.26, 0.65),
            (0.0, -0.02, 0.64),
            (0.0, 0.22,  0.66),
            (0.0, 0.36,  0.70),
        ],
        [0.135, 0.165, 0.182, 0.195, 0.148],
        aspect_x=[0.90, 0.92, 0.92, 0.95, 0.92],
        aspect_z=[0.98, 1.02, 1.05, 1.12, 1.08],
    )
    # Thick woolly chest ruff & muscular shoulders/haunches
    sb.add_ellipsoid((0.0, 0.30, 0.56), (0.14, 0.16, 0.14))
    sb.add_mirrored_ellipsoid((0.115, 0.22, 0.59), (0.075, 0.12, 0.14))
    sb.add_mirrored_ellipsoid((0.115, -0.32, 0.58), (0.080, 0.13, 0.14))
    return sb.build_mesh(
        target_tris=4800, smooth_iters=3, voxel_size=0.011,
        fur_displace_strength=0.012, fur_noise_scale=0.048,
    )


def build_ram_head_and_horns(pivot):
    sb = OrganicSculptBuilder("ram_head_mesh", resolution=0.009)
    sb.add_capsule((0.0, 0.34, 0.68), (0.0, 0.45, 0.78), 0.122, 0.092)
    sb.add_ellipsoid((0.0, 0.48, 0.80), (0.088, 0.102, 0.088))
    # Roman-nosed arched ovine bridge tapering cleanly to blunt grazing muzzle
    sb.add_capsule((0.0, 0.52, 0.795), (0.0, 0.665, 0.718), 0.068, 0.038, aspect_x=0.88, aspect_z=0.94)
    sb.add_capsule((0.0, 0.51, 0.745), (0.0, 0.642, 0.695), 0.052, 0.030, aspect_x=0.86, aspect_z=0.75)
    sb.add_mirrored_ball((0.064, 0.542, 0.798), 0.020, negative=True)
    sb.add_mirrored_ball((0.015, 0.682, 0.715), 0.010, negative=True)

    head_obj = sb.build_mesh(
        target_tris=2800, smooth_iters=3, voxel_size=0.008,
        fur_displace_strength=0.005, fur_noise_scale=0.04,
        pivot_offset=pivot,
    )

    bm_ears = bmesh.new()
    for side in (-1.0, 1.0):
        add_hollow_ear(
            bm_ears,
            (side * 0.076, 0.445, 0.792),
            height=0.095, width=0.052, depth=0.022,
            rot=(0.10, side * 1.12, -side * 0.30),
            tip_round=0.42,
        )
    ears_obj = bmesh_to_object(bm_ears, "ram_ears_mesh", subdiv_levels=1, pivot_offset=pivot)

    # MASSIVE heavy ribbed 300-degree spiral curved horns rooted into skull crest!
    bm_horns = bmesh.new()
    for side in (-1.0, 1.0):
        pts = []
        rads = []
        n_steps = 26
        for i in range(n_steps):
            t = i / (n_steps - 1)
            ang = math.radians(-18.0 + t * 295.0)
            curl_r = 0.135 * (0.86 + 0.14 * math.sin(t * math.pi))
            x = side * (0.038 + 0.145 * (t ** 0.78) + 0.045 * math.sin(t * math.pi * 1.4))
            y = 0.475 - math.sin(ang) * curl_r + 0.055 * (t ** 1.6)
            z = 0.840 + math.cos(ang) * curl_r - 0.095 * t
            pts.append((x, y, z))
            rads.append(0.046 * (1.0 - 0.78 * (t ** 1.15)))
        add_curved_tube(
            bm_horns, pts, rads, segs=10,
            aspect_x=0.86, aspect_y=1.18,
            ridge_amp=0.14, ridge_freq=18.0,
        )
    horns_obj = bmesh_to_object(bm_horns, "ram_horns_mesh", subdiv_levels=1, pivot_offset=pivot)

    bm_eyes = bmesh.new()
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm_eyes, (side * 0.058, 0.542, 0.796), (0.013, 0.015, 0.012), u_segs=10, v_segs=8)
    eyes_obj = bmesh_to_object(bm_eyes, "ram_eyes_mesh", pivot_offset=pivot)

    return head_obj, ears_obj, horns_obj, eyes_obj


def build_ram_leg(name: str, side: float, is_front: bool, pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.010)
    if is_front:
        p0 = (px, py, pz)
        p1 = (px, py - 0.025, 0.34)
        p2 = (px, py + 0.008, 0.14)
        p3 = (px, py + 0.012, 0.068)
        sb.add_spine_chain([p0, p1, p2, p3], [0.068, 0.042, 0.026, 0.024])
    else:
        p0 = (px, py, pz)
        p1 = (px, py + 0.048, 0.37)
        p2 = (px, py - 0.065, 0.19)
        p3 = (px, py - 0.010, 0.068)
        sb.add_spine_chain([p0, p1, p2, p3], [0.074, 0.046, 0.028, 0.024])
    leg_obj = sb.build_mesh(target_tris=1050, smooth_iters=2, voxel_size=0.009, pivot_offset=pivot)

    hy = p3[1]
    bm_h = bmesh.new()
    for dx in (-0.014, 0.014):
        add_curved_tube(bm_h, [(px + dx, hy, 0.074), (px + dx * 1.08, hy + 0.022, 0.008)],
                        [0.014, 0.015], segs=7)
    hoof_obj = bmesh_to_object(bm_h, name + "_hoof", pivot_offset=pivot)
    return leg_obj, hoof_obj


def main():
    out_path = parse_output_path("assets/models/wildlife/mountain_ram.glb")
    reset_scene(samples=16)

    animal_body = create_empty("animal_body", (0.0, 0.0, 0.0))
    head_p = (0.0, 0.38, 0.72)
    tail_p = (0.0, -0.48, 0.60)
    fl_p = (-0.118, 0.22, 0.54)
    fr_p = (0.118, 0.22, 0.54)
    rl_p = (-0.118, -0.32, 0.54)
    rr_p = (0.118, -0.32, 0.54)

    animal_head = create_empty("animal_head", head_p, parent=animal_body)
    animal_horns = create_empty("animal_horns", (0.0, 0.0, 0.0), parent=animal_head)
    animal_tail = create_empty("animal_tail", tail_p, parent=animal_body)
    leg_fl = create_empty("leg_fl", fl_p, parent=animal_body)
    leg_fr = create_empty("leg_fr", fr_p, parent=animal_body)
    leg_rl = create_empty("leg_rl", rl_p, parent=animal_body)
    leg_rr = create_empty("leg_rr", rr_p, parent=animal_body)

    body_obj = build_ram_body()
    head_obj, ears_obj, horns_obj, eyes_obj = build_ram_head_and_horns(head_p)
    l_fl, h_fl = build_ram_leg("ram_leg_fl", -1.0, True, fl_p)
    l_fr, h_fr = build_ram_leg("ram_leg_fr", 1.0, True, fr_p)
    l_rl, h_rl = build_ram_leg("ram_leg_rl", -1.0, False, rl_p)
    l_rr, h_rr = build_ram_leg("ram_leg_rr", 1.0, False, rr_p)

    bm_t = bmesh.new()
    add_curved_tube(bm_t, [(0.0, 0.0, 0.0), (0.0, -0.06, -0.06), (0.0, -0.08, -0.14)],
                    [0.032, 0.028, 0.016], segs=8)
    tail_obj = bmesh_to_object(bm_t, "ram_tail_mesh", subdiv_levels=1)

    body_obj.parent = animal_body
    head_obj.parent = animal_head
    ears_obj.parent = animal_head
    eyes_obj.parent = animal_head
    horns_obj.parent = animal_horns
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

    wool_proc = make_ram_wool_shader()
    horn_proc = make_ram_horn_shader()
    bake_atlas_pbr_maps(
        [body_obj, head_obj, ears_obj, tail_obj, l_fl, l_fr, l_rl, l_rr],
        wool_proc, "ram_wool_mat", img_size=1024, bake_normal=True, bake_roughness=True,
    )
    bake_pbr_maps(horns_obj, horn_proc, "ram_horn_bone_mat", img_size=512, bake_normal=True, bake_roughness=True)

    hoof_mat = make_glossy_detail_mat("ram_hoof_bone_mat", (0.07, 0.065, 0.06, 1.0), roughness=0.34)
    eye_mat = make_glossy_detail_mat("ram_eye_mat", (0.72, 0.56, 0.14, 1.0), roughness=0.05)
    eyes_obj.data.materials.append(eye_mat)
    for h_o in (h_fl, h_fr, h_rl, h_rr):
        h_o.data.materials.append(hoof_mat)

    all_objs = [body_obj, head_obj, ears_obj, horns_obj, eyes_obj, tail_obj,
                l_fl, l_fr, l_rl, l_rr, h_fl, h_fr, h_rl, h_rr]
    ground_and_export_glb(animal_body, all_objs, out_path, tag="build_mountain_ram_glb")


if __name__ == "__main__":
    main()
