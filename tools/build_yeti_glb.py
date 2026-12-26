# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic sculptor and Cycles 3-map PBR baker for the Cryo Zone
Apex Hominid: `YETI` (`assets/models/mobs/yeti.glb`).

Pass-2 Museum-Grade Sculpt (~2.38 m tall hunched shaggy simian-humanoid):
  - Distinct muscular hominid torso (broad chest, carved waist, massive deltoids),
  - Clearly separated proud forward-jutting skull with sagittal crest, heavy
    overhanging supraorbital brow ridge, dark frost-weathered leathery ape face
    mask, flattened nostrils, roaring fanged mouth, and piercing ice-blue eyes,
  - Extra-long knuckle-dragging shaggy arms (`limb_l`/`limb_r`) with broad hands,
  - Thick bowed snow-stalker legs (`leg_rl`/`leg_rr`) grounded flush at Z = 0.000,
  - Jagged crystalline frost & icicle ridges crusted along shoulders & forearms.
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


def make_yeti_fur_shader():
    return make_organic_fur_shader(
        "yeti_fur_proc",
        primary_rgb=(0.56, 0.61, 0.67),
        belly_rgb=(0.34, 0.40, 0.48),
        dorsal_rgb=(0.82, 0.87, 0.92),
        accent_rgb=(0.30, 0.39, 0.50),
        z_belly=0.45,
        z_dorsal=2.15,
        fur_scale=28.0,
        fur_stretch_y=1.4,
        bump_strength=0.78,
        rough_base=0.86,
        rough_var=0.10,
        ao_darkness=0.58,
        mud_z_max=0.42,
        mud_rgb=(0.38, 0.54, 0.68),
    )


def build_yeti_torso_and_head():
    # Pass 2: Properly proportioned gorilla-hominid anatomy (calibrated for true 1:1 metaballs!)
    sb = OrganicSculptBuilder("yeti_torso_mesh", resolution=0.020)
    # Pelvis -> tapered athletic waist -> broad hunched ribcage -> massive traps -> forward neck!
    sb.add_spine_chain(
        [
            (0.0, -0.14, 0.90),   # pelvis hunched back
            (0.0, -0.06, 1.18),   # muscular waist
            (0.0, 0.06,  1.50),   # hunched ape ribcage
            (0.0, 0.14,  1.76),   # towering hunched trapezius hump
            (0.0, 0.24,  1.92),   # muscular forward-leaning neck
        ],
        [0.24, 0.22, 0.30, 0.27, 0.15],
        aspect_x=[1.08, 1.02, 1.20, 1.24, 0.95],
        aspect_z=[0.92, 0.98, 1.02, 0.94, 0.95],
    )
    # Distinct pectoral shelf, broad deltoids, muscular glutes & layered shaggy fur tufts
    sb.add_mirrored_ellipsoid((0.16, 0.26, 1.54), (0.14, 0.12, 0.13))
    sb.add_mirrored_ellipsoid((0.36, 0.10, 1.72), (0.16, 0.16, 0.17))
    sb.add_mirrored_ellipsoid((0.17, -0.14, 0.88), (0.15, 0.15, 0.16))  # smooth hip/glute sockets
    for side in (-1.0, 1.0):
        for iz in range(3):
            sb.add_ellipsoid((side * (0.28 + iz * 0.08), -0.04 + iz * 0.06, 1.84 - iz * 0.14),
                             (0.11, 0.13, 0.095))
    # Forward-jutting fierce cranium with gorilla sagittal crest & cheek/beard fur ruffs
    sb.add_ellipsoid((0.0, 0.32, 2.06), (0.145, 0.165, 0.155))
    sb.add_ellipsoid((0.0, 0.26, 2.18), (0.075, 0.135, 0.085))
    sb.add_mirrored_ellipsoid((0.135, 0.36, 1.97), (0.075, 0.095, 0.088))
    sb.add_ellipsoid((0.0, 0.42, 2.09), (0.128, 0.080, 0.050))
    sb.add_ellipsoid((0.0, 0.40, 1.83), (0.095, 0.090, 0.080))  # frost-matted chin beard ruff

    body_obj = sb.build_mesh(
        target_tris=7200, smooth_iters=3, voxel_size=0.018,
        fur_displace_strength=0.022, fur_noise_scale=0.072,
    )

    # Prominent dark frost-weathered leathery ape face mask with sculpted eyelids, brow, nostrils & jaw!
    bm_face = bmesh.new()
    add_ellipsoid_mesh(bm_face, (0.0, 0.44, 2.01), (0.114, 0.092, 0.118), u_segs=18, v_segs=14)
    # Heavy gnarled supraorbital brow ridge + cheek malar arches framing deep eye sockets
    add_curved_tube(
        bm_face,
        [(-0.115, 0.47, 2.085), (-0.045, 0.535, 2.105), (0.045, 0.535, 2.105), (0.115, 0.47, 2.085)],
        [0.025, 0.034, 0.034, 0.025], segs=10,
    )
    for side in (-1.0, 1.0):
        # Upper & lower sculpted leathery eyelids cradling each fierce ice-blue eye!
        add_curved_tube(
            bm_face,
            [(side * 0.030, 0.525, 2.066), (side * 0.056, 0.538, 2.072), (side * 0.084, 0.518, 2.062)],
            [0.008, 0.011, 0.008], segs=8,
        )
        add_curved_tube(
            bm_face,
            [(side * 0.032, 0.522, 2.036), (side * 0.056, 0.534, 2.032), (side * 0.082, 0.514, 2.038)],
            [0.008, 0.010, 0.008], segs=8,
        )
        # Flared ape nostril wings
        add_ellipsoid_mesh(bm_face, (side * 0.032, 0.532, 1.995), (0.024, 0.026, 0.020), u_segs=10, v_segs=8)
    # Broad nasal bridge + snarling upper lip + open lower mandible
    add_ellipsoid_mesh(bm_face, (0.0, 0.525, 2.012), (0.034, 0.036, 0.030), u_segs=12, v_segs=10)
    add_ellipsoid_mesh(bm_face, (0.0, 0.52, 1.952), (0.088, 0.058, 0.030), u_segs=12, v_segs=8)
    add_ellipsoid_mesh(bm_face, (0.0, 0.50, 1.862), (0.082, 0.068, 0.036), rot=(0.24, 0.0, 0.0), u_segs=12, v_segs=8)
    for side in (-1.0, 1.0):
        add_hollow_ear(bm_face, (side * 0.162, 0.33, 2.02), height=0.085, width=0.055,
                       depth=0.026, rot=(0.05, side * 0.72, -side * 0.25), tip_round=0.80)
    face_obj = bmesh_to_object(bm_face, "yeti_face_skin", subdiv_levels=1)

    bm_ice = bmesh.new()
    for sx, sy, sz, ln in [
        (-0.38, 0.02, 1.84, 0.22), (0.40, -0.02, 1.82, 0.24),
        (-0.24, -0.10, 1.88, 0.18), (0.24, -0.11, 1.86, 0.20),
        (0.0, -0.14, 1.92, 0.22),
    ]:
        add_curved_tube(bm_ice, [(sx, sy, sz), (sx * 1.08, sy - 0.06, sz + ln * 0.55),
                                 (sx * 1.12, sy - 0.12, sz + ln)], [0.045, 0.028, 0.007], segs=6)
    for side in (-1.0, 1.0):
        add_curved_tube(bm_ice, [(side * 0.042, 0.555, 1.942), (side * 0.040, 0.562, 1.902)], [0.011, 0.0025], segs=6)
        add_curved_tube(bm_ice, [(side * 0.036, 0.548, 1.875), (side * 0.036, 0.556, 1.910)], [0.010, 0.0025], segs=6)
    ice_obj = bmesh_to_object(bm_ice, "yeti_frost_crust", subdiv_levels=1)

    bm_eyes = bmesh.new()
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm_eyes, (side * 0.056, 0.526, 2.052), (0.015, 0.014, 0.012), u_segs=10, v_segs=8)
    eyes_obj = bmesh_to_object(bm_eyes, "yeti_eyes_glow")

    return body_obj, face_obj, ice_obj, eyes_obj


def build_yeti_arm(name: str, side: float, pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.019)
    sh = Vector((px - side * 0.05, py, pz + 0.02))
    el = Vector((px + side * 0.16, py - 0.04, 1.22))
    wr = Vector((px + side * 0.14, py + 0.18, 0.66))
    hd = Vector((px + side * 0.12, py + 0.22, 0.50))
    sb.add_spine_chain([sh, el, wr, hd], [0.145, 0.125, 0.112, 0.102])
    # Shaggy forearm hair fringes hanging along outer radius
    sb.add_capsule(el + Vector((side * 0.06, -0.04, -0.06)),
                   wr + Vector((side * 0.05, -0.02, 0.04)), 0.062, 0.045)
    arm_obj = sb.build_mesh(
        target_tris=1850, smooth_iters=2, voxel_size=0.018,
        fur_displace_strength=0.014, fur_noise_scale=0.075,
        pivot_offset=pivot,
    )
    # Sculpted leathery curled 5-finger primate hand + dark curved claws!
    bm_hd = bmesh.new()
    add_ellipsoid_mesh(bm_hd, (hd.x, hd.y + 0.02, hd.z - 0.01), (0.078, 0.056, 0.065), u_segs=12, v_segs=10)
    # Opposable thumb + 4 curled powerful knuckle fingers
    thumb_pts = [
        (hd.x - side * 0.055, hd.y + 0.03, hd.z - 0.02),
        (hd.x - side * 0.095, hd.y + 0.08, hd.z - 0.08),
        (hd.x - side * 0.075, hd.y + 0.12, hd.z - 0.13),
    ]
    add_curved_tube(bm_hd, thumb_pts, [0.024, 0.018, 0.010], segs=8)
    for fx, fz_off in [(-0.056, 0.0), (-0.019, -0.012), (0.019, -0.010), (0.054, 0.005)]:
        f_pts = [
            (hd.x + fx, hd.y + 0.025, hd.z - 0.04 + fz_off),
            (hd.x + fx * 1.12, hd.y + 0.065, hd.z - 0.13 + fz_off),
            (hd.x + fx * 1.05, hd.y + 0.035, hd.z - 0.21 + fz_off),
            (hd.x + fx * 0.96, hd.y - 0.010, hd.z - 0.255 + fz_off),
        ]
        add_curved_tube(bm_hd, f_pts, [0.023, 0.019, 0.014, 0.004], segs=8)
    hand_obj = bmesh_to_object(bm_hd, name + "_hand_claws", pivot_offset=pivot)
    return arm_obj, hand_obj


def build_yeti_leg(name: str, side: float, pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.019)
    hip = Vector((px - side * 0.03, py, pz + 0.05))
    kn = Vector((px + side * 0.06, py + 0.08, 0.54))
    an = Vector((px + side * 0.04, py - 0.04, 0.14))
    ft = Vector((px + side * 0.04, py + 0.10, 0.062))
    sb.add_spine_chain([hip, kn, an, ft], [0.165, 0.135, 0.10, 0.088])
    sb.add_ellipsoid((ft.x, ft.y + 0.04, 0.052), (0.095, 0.165, 0.048))
    leg_obj = sb.build_mesh(
        target_tris=1700, smooth_iters=2, voxel_size=0.018,
        fur_displace_strength=0.012, fur_noise_scale=0.075,
        pivot_offset=pivot,
    )
    bm_ft = bmesh.new()
    for tx in (-0.062, -0.031, 0.0, 0.031, 0.062):
        add_curved_tube(
            bm_ft,
            [(ft.x + tx, ft.y + 0.15, 0.042),
             (ft.x + tx, ft.y + 0.205, 0.030),
             (ft.x + tx, ft.y + 0.245, 0.008)],
            [0.018, 0.013, 0.004], segs=7,
        )
    toes_obj = bmesh_to_object(bm_ft, name + "_toes_claws", pivot_offset=pivot)
    return leg_obj, toes_obj


def main():
    out_path = parse_output_path("assets/models/mobs/yeti.glb")
    reset_scene(samples=16)

    mob_body = create_empty("mob_body", (0.0, 0.0, 0.0))
    sh_l, sh_r = (-0.44, 0.10, 1.70), (0.44, 0.10, 1.70)
    hip_l, hip_r = (-0.20, -0.12, 0.90), (0.20, -0.12, 0.90)

    limb_l = create_empty("limb_l", sh_l, parent=mob_body)
    limb_r = create_empty("limb_r", sh_r, parent=mob_body)
    leg_rl = create_empty("leg_rl", hip_l, parent=mob_body)
    leg_rr = create_empty("leg_rr", hip_r, parent=mob_body)
    weakpoint_glow = create_empty("weakpoint_glow", (0.0, 0.44, 2.17), parent=mob_body)

    body_obj, face_obj, ice_obj, eyes_obj = build_yeti_torso_and_head()
    al, hl = build_yeti_arm("yeti_arm_l", -1.0, sh_l)
    ar, hr = build_yeti_arm("yeti_arm_r", 1.0, sh_r)
    ll, tl = build_yeti_leg("yeti_leg_l", -1.0, hip_l)
    lr, tr = build_yeti_leg("yeti_leg_r", 1.0, hip_r)

    body_obj.parent = mob_body
    face_obj.parent = mob_body
    ice_obj.parent = mob_body
    eyes_obj.parent = mob_body
    al.parent = limb_l
    hl.parent = limb_l
    ar.parent = limb_r
    hr.parent = limb_r
    ll.parent = leg_rl
    tl.parent = leg_rl
    lr.parent = leg_rr
    tr.parent = leg_rr
    bpy.context.view_layer.update()

    bake_atlas_pbr_maps(
        [body_obj, al, ar, ll, lr], make_yeti_fur_shader(), "yeti_fur_mat",
        img_size=1024, bake_normal=True, bake_roughness=True,
    )
    skin_mat = make_glossy_detail_mat("yeti_skin_mat", (0.14, 0.16, 0.20, 1.0), roughness=0.62)
    for o in (face_obj, hl, hr, tl, tr):
        o.data.materials.append(skin_mat)
    ice_obj.data.materials.append(make_glossy_detail_mat("yeti_ice_mat", (0.80, 0.92, 1.0, 1.0), roughness=0.14,
                                                         emit_rgb=(0.35, 0.65, 0.90), emit_strength=0.30))
    eyes_obj.data.materials.append(make_glossy_detail_mat("yeti_eyes_glow_mat", (0.55, 0.92, 1.0, 1.0), roughness=0.06,
                                                          emit_rgb=(0.38, 0.88, 1.0), emit_strength=2.2))

    all_objs = [body_obj, face_obj, ice_obj, eyes_obj, al, hl, ar, hr, ll, tl, lr, tr]
    ground_and_export_glb(mob_body, all_objs, out_path, tag="build_yeti_glb")


if __name__ == "__main__":
    main()
