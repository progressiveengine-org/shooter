# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Cryo Zone
Apex Predator: `POLAR BEAR` (`assets/models/mobs/polar_bear.glb`).

Anatomy (~1.42 m shoulder height, longer sleeker Arctic skull & heavier neck
than brown bear, Ursus maritimus):
  - Articulated `mob_body`, `limb_l`/`limb_r` (front legs), `leg_rl`/`leg_rr`
    (hind legs), `weakpoint_glow` (ice-blue predator eyes),
  - Streamlined powerful Arctic shoulders, long muscular neck, elongated Roman
    skull with black wet snout & nostrils, small rounded hollow Arctic ears,
  - Broad furry snow-shoe 5-toed paws with long dark curved claws grounded at Z = 0,
  - Cycles 1024x1024 baked BaseColor + Normal + Roughness (dense cream-white
    winter coat with pale ice-blue shadow tint & frost-dusted lower legs).
"""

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


def make_polar_fur_shader():
    return make_organic_fur_shader(
        "polar_bear_fur_proc",
        primary_rgb=(0.74, 0.72, 0.66),
        belly_rgb=(0.56, 0.59, 0.63),
        dorsal_rgb=(0.86, 0.85, 0.80),
        accent_rgb=(0.52, 0.59, 0.67),
        z_belly=0.28,
        z_dorsal=1.32,
        fur_scale=34.0,
        fur_stretch_y=3.0,
        bump_strength=0.68,
        rough_base=0.86,
        rough_var=0.10,
        ao_darkness=0.52,
        mud_z_max=0.26,
        mud_rgb=(0.48, 0.60, 0.72),
    )


def build_polar_body_and_head():
    sb = OrganicSculptBuilder("polar_body_mesh", resolution=0.018)
    # Longer streamlined neck, deep swimming brisket & muscular Arctic haunches
    sb.add_spine_chain(
        [
            (0.0, -0.68, 0.89),   # compact powerful Arctic rump over hind legs
            (0.0, -0.44, 0.95),   # muscular pelvis
            (0.0, -0.04, 0.96),   # massive deep ribcage
            (0.0, 0.34,  0.99),   # broad swimming shoulders
            (0.0, 0.68,  1.00),   # thick muscular Arctic neck
            (0.0, 0.97,  1.03),   # powerful elongated skull cranium
        ],
        [0.22, 0.27, 0.31, 0.31, 0.22, 0.155],
        aspect_x=[0.96, 1.04, 1.06, 1.04, 0.95, 0.90],
        aspect_z=[0.98, 1.04, 1.12, 1.12, 1.02, 0.94],
    )
    # Deep brisket chest, muscular shoulder blades, haunches & brow ridges
    sb.add_ellipsoid((0.0, 0.22, 0.72), (0.21, 0.28, 0.16))
    sb.add_mirrored_ellipsoid((0.23, 0.34, 0.84), (0.15, 0.24, 0.25))
    sb.add_mirrored_ellipsoid((0.23, -0.50, 0.82), (0.15, 0.24, 0.24))
    sb.add_mirrored_ellipsoid((0.068, 1.09, 1.095), (0.038, 0.048, 0.024))
    # Fuller Roman Arctic muzzle + strong jaw + nostril/mouth crease + eye sockets
    sb.add_capsule((0.0, 1.04, 1.02), (0.0, 1.30, 0.96), 0.118, 0.068, aspect_x=0.92, aspect_z=0.92)
    sb.add_capsule((0.0, 1.01, 0.94), (0.0, 1.25, 0.91), 0.092, 0.054, aspect_x=0.90, aspect_z=0.76)
    sb.add_mirrored_ball((0.074, 1.11, 1.06), 0.024, negative=True)
    sb.add_ellipsoid((0.0, 1.20, 0.935), (0.072, 0.092, 0.014), negative=True)
    # Small authentic tucked Arctic bob-tail merged solidly into rump
    sb.add_ellipsoid((0.0, -0.85, 0.83), (0.052, 0.058, 0.050))

    body_obj = sb.build_mesh(
        target_tris=7800, smooth_iters=3, voxel_size=0.016,
        fur_displace_strength=0.014, fur_noise_scale=0.065,
    )

    bm_ears = bmesh.new()
    for side in (-1.0, 1.0):
        add_hollow_ear(bm_ears, (side * 0.104, 0.94, 1.125), height=0.066, width=0.072,
                       depth=0.028, rot=(0.12, side * 0.36, -side * 0.16), tip_round=0.96)
    ears_obj = bmesh_to_object(bm_ears, "polar_ears_mesh", subdiv_levels=1)

    bm_nose = bmesh.new()
    add_ellipsoid_mesh(bm_nose, (0.0, 1.335, 0.968), (0.048, 0.036, 0.032), u_segs=14, v_segs=10)
    nose_obj = bmesh_to_object(bm_nose, "polar_nose_mesh")

    bm_eyes = bmesh.new()
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm_eyes, (side * 0.068, 1.118, 1.058), (0.015, 0.015, 0.013), u_segs=10, v_segs=8)
    eyes_obj = bmesh_to_object(bm_eyes, "polar_eyes_mesh")
    return body_obj, ears_obj, nose_obj, eyes_obj


def build_polar_leg(name: str, side: float, is_front: bool, pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.015)
    if is_front:
        p0, p1, p2, p3 = (px - side * 0.02, py, pz + 0.06), (px + side * 0.02, py - 0.04, 0.46), (px + side * 0.01, py + 0.02, 0.16), (px + side * 0.01, py + 0.06, 0.058)
        sb.add_spine_chain([p0, p1, p2, p3], [0.165, 0.128, 0.106, 0.115])
    else:
        p0, p1, p2, p3 = (px - side * 0.02, py, pz + 0.06), (px + side * 0.02, py + 0.06, 0.48), (px + side * 0.01, py - 0.08, 0.18), (px + side * 0.01, py + 0.02, 0.058)
        sb.add_spine_chain([p0, p1, p2, p3], [0.175, 0.132, 0.102, 0.115])
    paw_x, paw_y = p3[0], p3[1]
    sb.add_ellipsoid((paw_x, paw_y + 0.04, 0.048), (0.115, 0.145, 0.048))
    # Feathered Arctic leg fringe tuft along rear of foreleg / hock + 5 sculpted toe pads
    if is_front:
        sb.add_capsule((px, py - 0.09, 0.56), (px, py - 0.08, 0.20), 0.052, 0.036)
    for tx, ty in [(-0.070, 0.115), (-0.035, 0.140), (0.0, 0.150), (0.035, 0.140), (0.070, 0.115)]:
        sb.add_ellipsoid((paw_x + tx, paw_y + ty, 0.036), (0.022, 0.034, 0.026))
    leg_obj = sb.build_mesh(
        target_tris=1400, smooth_iters=2, voxel_size=0.013,
        fur_displace_strength=0.010, fur_noise_scale=0.06,
        pivot_offset=pivot,
    )
    bm_c = bmesh.new()
    for tx, ty in [(-0.072, 0.13), (-0.036, 0.16), (0.0, 0.172), (0.036, 0.16), (0.072, 0.13)]:
        add_curved_tube(bm_c, [(paw_x + tx, paw_y + ty, 0.042),
                               (paw_x + tx, paw_y + ty + 0.042, 0.026),
                               (paw_x + tx, paw_y + ty + 0.068, 0.006)],
                        [0.011, 0.008, 0.0025], segs=6)
    claws_obj = bmesh_to_object(bm_c, name + "_claws", pivot_offset=pivot)
    return leg_obj, claws_obj


def main():
    out_path = parse_output_path("assets/models/mobs/polar_bear.glb")
    reset_scene(samples=16)

    mob_body = create_empty("mob_body", (0.0, 0.0, 0.0))
    fl_p, fr_p = (-0.25, 0.36, 0.74), (0.25, 0.36, 0.74)
    rl_p, rr_p = (-0.24, -0.54, 0.72), (0.24, -0.54, 0.72)

    limb_l = create_empty("limb_l", fl_p, parent=mob_body)
    limb_r = create_empty("limb_r", fr_p, parent=mob_body)
    leg_rl = create_empty("leg_rl", rl_p, parent=mob_body)
    leg_rr = create_empty("leg_rr", rr_p, parent=mob_body)
    weakpoint_glow = create_empty("weakpoint_glow", (0.0, 1.15, 1.06), parent=mob_body)

    body_obj, ears_obj, nose_obj, eyes_obj = build_polar_body_and_head()
    l_fl, c_fl = build_polar_leg("polar_leg_fl", -1.0, True, fl_p)
    l_fr, c_fr = build_polar_leg("polar_leg_fr", 1.0, True, fr_p)
    l_rl, c_rl = build_polar_leg("polar_leg_rl", -1.0, False, rl_p)
    l_rr, c_rr = build_polar_leg("polar_leg_rr", 1.0, False, rr_p)

    body_obj.parent = mob_body
    ears_obj.parent = mob_body
    nose_obj.parent = mob_body
    eyes_obj.parent = mob_body
    l_fl.parent = limb_l
    c_fl.parent = limb_l
    l_fr.parent = limb_r
    c_fr.parent = limb_r
    l_rl.parent = leg_rl
    c_rl.parent = leg_rl
    l_rr.parent = leg_rr
    c_rr.parent = leg_rr
    bpy.context.view_layer.update()

    bake_atlas_pbr_maps(
        [body_obj, ears_obj, l_fl, l_fr, l_rl, l_rr], make_polar_fur_shader(), "polar_bear_fur_mat",
        img_size=1024, bake_normal=True, bake_roughness=True,
    )
    nose_obj.data.materials.append(make_glossy_detail_mat("polar_nose_mat", (0.025, 0.025, 0.03, 1.0), roughness=0.14))
    eyes_obj.data.materials.append(make_glossy_detail_mat("polar_eye_mat", (0.10, 0.14, 0.18, 1.0), roughness=0.05))
    claw_mat = make_glossy_detail_mat("polar_claw_bone_mat", (0.08, 0.08, 0.09, 1.0), roughness=0.32)
    for c_o in (c_fl, c_fr, c_rl, c_rr):
        c_o.data.materials.append(claw_mat)

    all_objs = [body_obj, ears_obj, nose_obj, eyes_obj, l_fl, l_fr, l_rl, l_rr, c_fl, c_fr, c_rl, c_rr]
    ground_and_export_glb(mob_body, all_objs, out_path, tag="build_polar_bear_glb")


if __name__ == "__main__":
    main()
