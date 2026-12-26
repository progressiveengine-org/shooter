# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Step-18
European Wild Boar (`assets/models/wildlife/wild_boar.glb`).

Anatomy (~0.95 m tall at bristled shoulder crest, stocky powerful European Sus scrofa):
  - Front-heavy muscular wedge torso, thick neck, high bristled dorsal ridge,
    sloped hindquarters, short tufted tail (`animal_tail`),
  - Elongated wedge snout ending in flat rooting nose disc with nostrils,
    tufted hollow ears, deep-set dark glossy eyes (`boar_eye_mat`),
  - Prominent upward-curved ivory tusks (`animal_tusks`, `boar_tusk_bone_mat`),
  - 4 stocky articulated legs (`leg_fl`, `leg_fr`, `leg_rl`, `leg_rr`) with
    split cloven hooves & dewclaws grounded flush at Z = 0.000,
  - Cycles 512x512 baked BaseColor + Normal + Roughness (coarse dark-brown bristled
    hide, charcoal dorsal bristles, wet mud-caked snout and lower legs).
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
)


def make_boar_hide_shader():
    return make_organic_fur_shader(
        "boar_hide_proc",
        primary_rgb=(0.15, 0.11, 0.085),
        belly_rgb=(0.20, 0.16, 0.13),
        dorsal_rgb=(0.06, 0.05, 0.045),
        accent_rgb=(0.26, 0.21, 0.16),
        z_belly=0.28,
        z_dorsal=0.84,
        fur_scale=36.0,
        fur_stretch_y=3.2,
        bump_strength=0.58,
        rough_base=0.86,
        rough_var=0.14,
        ao_darkness=0.45,
        mud_z_max=0.34,
        mud_rgb=(0.11, 0.082, 0.058),
    )


def build_boar_body():
    sb = OrganicSculptBuilder("boar_body_mesh", resolution=0.014)
    # Massive front-heavy wedge body sloping down toward compact hindquarters
    sb.add_spine_chain(
        [
            (0.0, -0.52, 0.56),   # rump
            (0.0, -0.32, 0.64),   # hindquarters
            (0.0, -0.05, 0.66),   # barrel mid-torso
            (0.0, 0.22,  0.70),   # massive muscular shoulder hump
            (0.0, 0.42,  0.66),   # thick powerful neck base
        ],
        [0.145, 0.195, 0.235, 0.255, 0.205],
        aspect_x=[0.88, 0.90, 0.88, 0.92, 0.90],
        aspect_z=[0.95, 1.02, 1.08, 1.15, 1.05],
    )
    # Prominent bristled dorsal ridge fused seamlessly into neck & shoulder crest
    for i in range(9):
        t = i / 8.0
        y = -0.22 + t * 0.68
        z = 0.76 + 0.08 * math.sin(t * math.pi)
        sb.add_ellipsoid((0.0, y, z), (0.048, 0.085, 0.072 - 0.014 * abs(t - 0.6)))
    # Deep hanging barrel belly & sternum so European Sus scrofa reads powerfully stocky
    sb.add_ellipsoid((0.0, 0.06, 0.50), (0.165, 0.34, 0.16))
    # Heavy shoulder shields & ham muscles
    sb.add_mirrored_ellipsoid((0.14, 0.24, 0.56), (0.095, 0.16, 0.17))
    sb.add_mirrored_ellipsoid((0.12, -0.36, 0.52), (0.088, 0.15, 0.15))
    return sb.build_mesh(
        target_tris=5200, smooth_iters=3, voxel_size=0.012,
        fur_displace_strength=0.010, fur_noise_scale=0.05,
    )


def build_boar_head_and_tusks(pivot):
    sb = OrganicSculptBuilder("boar_head_mesh", resolution=0.010)
    # Heavy wedge skull tapering steeply to rooting snout
    sb.add_ellipsoid((0.0, 0.48, 0.66), (0.145, 0.165, 0.145))
    sb.add_mirrored_ellipsoid((0.10, 0.50, 0.57), (0.075, 0.095, 0.085))  # bristled cheek jowls
    sb.add_capsule((0.0, 0.56, 0.64), (0.0, 0.82, 0.54), 0.105, 0.056, aspect_x=0.88, aspect_z=0.92)
    # Lower jaw
    sb.add_capsule((0.0, 0.54, 0.54), (0.0, 0.76, 0.49), 0.072, 0.038, aspect_x=0.86, aspect_z=0.72)
    # Prominent flat circular rooting nose disc at tip!
    sb.add_ellipsoid((0.0, 0.845, 0.535), (0.058, 0.026, 0.052), rot=(0.25, 0.0, 0.0))
    # Carve twin nostrils & recessed eye sockets
    sb.add_mirrored_ball((0.022, 0.865, 0.542), 0.014, negative=True)
    sb.add_mirrored_ball((0.088, 0.605, 0.665), 0.022, negative=True)

    head_obj = sb.build_mesh(
        target_tris=3200, smooth_iters=3, voxel_size=0.009,
        fur_displace_strength=0.005, fur_noise_scale=0.04,
        pivot_offset=pivot,
    )

    # Erect hairy tufted ears perched cleanly above the broad shoulder/head ridge
    bm_ears = bmesh.new()
    for side in (-1.0, 1.0):
        add_hollow_ear(
            bm_ears,
            (side * 0.115, 0.545, 0.805),
            height=0.135, width=0.092, depth=0.036,
            rot=(0.12, side * 0.36, -side * 0.28),
            tip_round=0.32,
        )
    ears_obj = bmesh_to_object(bm_ears, "boar_ears_mesh", subdiv_levels=1, pivot_offset=pivot)

    # Curved sharp ivory lower tusks + upper whetters!
    bm_tusks = bmesh.new()
    for side in (-1.0, 1.0):
        # Lower primary saber tusk curving outward & sharply upward
        pts_low = [
            (side * 0.048, 0.70, 0.515),
            (side * 0.088, 0.735, 0.525),
            (side * 0.118, 0.755, 0.575),
            (side * 0.112, 0.752, 0.635),
        ]
        add_curved_tube(bm_tusks, pts_low, [0.017, 0.014, 0.010, 0.003], segs=8)
        # Upper grinding whetter tusk
        pts_up = [
            (side * 0.052, 0.72, 0.548),
            (side * 0.085, 0.74, 0.558),
            (side * 0.098, 0.745, 0.585),
        ]
        add_curved_tube(bm_tusks, pts_up, [0.014, 0.011, 0.005], segs=7)
    tusks_obj = bmesh_to_object(bm_tusks, "boar_tusks_mesh", subdiv_levels=1, pivot_offset=pivot)

    bm_eyes = bmesh.new()
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm_eyes, (side * 0.075, 0.610, 0.658), (0.014, 0.014, 0.012), u_segs=10, v_segs=8)
    eyes_obj = bmesh_to_object(bm_eyes, "boar_eyes_mesh", pivot_offset=pivot)

    return head_obj, ears_obj, tusks_obj, eyes_obj


def build_boar_leg(name: str, side: float, is_front: bool, pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.010)
    if is_front:
        p0 = (px, py, pz)
        p1 = (px + side * 0.01, py - 0.02, 0.30)
        p2 = (px + side * 0.005, py + 0.01, 0.11)
        sb.add_spine_chain([p0, p1, p2], [0.082, 0.054, 0.036], aspect_x=0.92, aspect_z=1.0)
    else:
        p0 = (px, py, pz)
        p1 = (px + side * 0.01, py + 0.04, 0.32)
        p2 = (px + side * 0.005, py - 0.05, 0.14)
        p3 = (px + side * 0.005, py - 0.01, 0.08)
        sb.add_spine_chain([p0, p1, p2, p3], [0.086, 0.058, 0.038, 0.034], aspect_x=0.92, aspect_z=1.0)
    leg_obj = sb.build_mesh(target_tris=1200, smooth_iters=2, voxel_size=0.009, pivot_offset=pivot)

    # Split cloven hooves + rear dewclaws grounded cleanly at Z = 0.000
    hx = px + side * 0.005
    hy = (py + 0.01) if is_front else (py - 0.01)
    bm_hoof = bmesh.new()
    for dx in (-0.018, 0.018):
        add_curved_tube(bm_hoof, [(hx + dx, hy, 0.095), (hx + dx * 1.1, hy + 0.025, 0.012)],
                        [0.017, 0.016], segs=7)
    # Rear dewclaws
    for dx in (-0.022, 0.022):
        add_curved_tube(bm_hoof, [(hx + dx, hy - 0.025, 0.105), (hx + dx, hy - 0.048, 0.055)],
                        [0.010, 0.006], segs=6)
    hoof_obj = bmesh_to_object(bm_hoof, name + "_hoof", pivot_offset=pivot)
    return leg_obj, hoof_obj


def build_boar_tail(pivot):
    px, py, pz = pivot
    bm = bmesh.new()
    pts = [
        (px, py, pz),
        (px, py - 0.08, pz - 0.07),
        (px + 0.02, py - 0.12, pz - 0.16),
        (px + 0.01, py - 0.14, pz - 0.25),
    ]
    add_curved_tube(bm, pts, [0.022, 0.015, 0.013, 0.026], segs=8)
    return bmesh_to_object(bm, "boar_tail_mesh", subdiv_levels=1, pivot_offset=pivot)


def main():
    out_path = parse_output_path("assets/models/wildlife/wild_boar.glb")
    reset_scene(samples=16)

    animal_body = create_empty("animal_body", (0.0, 0.0, 0.0))
    head_p = (0.0, 0.44, 0.64)
    tail_p = (0.0, -0.54, 0.56)
    fl_p = (-0.135, 0.25, 0.50)
    fr_p = (0.135, 0.25, 0.50)
    rl_p = (-0.125, -0.36, 0.48)
    rr_p = (0.125, -0.36, 0.48)

    animal_head = create_empty("animal_head", head_p, parent=animal_body)
    animal_tusks = create_empty("animal_tusks", head_p, parent=animal_body)
    animal_tail = create_empty("animal_tail", tail_p, parent=animal_body)
    leg_fl = create_empty("leg_fl", fl_p, parent=animal_body)
    leg_fr = create_empty("leg_fr", fr_p, parent=animal_body)
    leg_rl = create_empty("leg_rl", rl_p, parent=animal_body)
    leg_rr = create_empty("leg_rr", rr_p, parent=animal_body)

    body_obj = build_boar_body()
    head_obj, ears_obj, tusks_obj, eyes_obj = build_boar_head_and_tusks(head_p)
    tail_obj = build_boar_tail(tail_p)
    l_fl, h_fl = build_boar_leg("boar_leg_fl", -1.0, True, fl_p)
    l_fr, h_fr = build_boar_leg("boar_leg_fr", 1.0, True, fr_p)
    l_rl, h_rl = build_boar_leg("boar_leg_rl", -1.0, False, rl_p)
    l_rr, h_rr = build_boar_leg("boar_leg_rr", 1.0, False, rr_p)

    body_obj.parent = animal_body
    head_obj.parent = animal_head
    ears_obj.parent = animal_head
    eyes_obj.parent = animal_head
    tusks_obj.parent = animal_tusks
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

    hide_proc = make_boar_hide_shader()
    bake_atlas_pbr_maps(
        [body_obj, head_obj, ears_obj, tail_obj, l_fl, l_fr, l_rl, l_rr],
        hide_proc, "boar_hide_mat", img_size=1024, bake_normal=True, bake_roughness=True,
    )

    tusk_mat = make_glossy_detail_mat("boar_tusk_bone_mat", (0.86, 0.82, 0.70, 1.0), roughness=0.28)
    hoof_mat = make_glossy_detail_mat("boar_hoof_bone_mat", (0.07, 0.06, 0.055, 1.0), roughness=0.38)
    eye_mat = make_glossy_detail_mat("boar_eye_mat", (0.14, 0.08, 0.04, 1.0), roughness=0.06)
    tusks_obj.data.materials.append(tusk_mat)
    eyes_obj.data.materials.append(eye_mat)
    for h_o in (h_fl, h_fr, h_rl, h_rr):
        h_o.data.materials.append(hoof_mat)

    all_objs = [body_obj, head_obj, ears_obj, tusks_obj, eyes_obj, tail_obj,
                l_fl, l_fr, l_rl, l_rr, h_fl, h_fr, h_rl, h_rr]
    ground_and_export_glb(animal_body, all_objs, out_path, tag="build_wild_boar_glb")


if __name__ == "__main__":
    main()
