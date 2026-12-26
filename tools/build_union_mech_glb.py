# SPDX-License-Identifier: AGPL-3.0-only
"""
Sculpts and Cycles-PBR-bakes assets/models/robots/union_mech.glb
(Baunatal Union heavy workshop-built industrial bipedal walker: riveted steel
armored chassis, reverse-jointed hydraulic legs with pistons & hoses, external
tubular roll-cage cockpit with tinted canopy, twin caged roof floodlights,
pneumatic rock-breaker left arm, and rotary seismic autocannon right arm).

Usage:
  blender --background --python tools/build_union_mech_glb.py -- assets/models/robots/union_mech.glb
"""

import math
import os
import sys
import bmesh
import bpy
from mathutils import Euler, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sculpt_common import (
    add_bevel_box,
    add_curved_tube,
    add_ellipsoid_mesh,
    bake_atlas_pbr_maps,
    bake_pbr_maps,
    bmesh_to_object,
    create_empty,
    ground_and_export_glb,
    make_glossy_detail_mat,
    parse_output_path,
    reset_scene,
)


def add_cyl(bm, p0, p1, r0, r1=None, segs=16):
    add_curved_tube(bm, [p0, p1], [r0, r0 if r1 is None else r1], segs=segs, cap_start=True, cap_end=True)


def add_rivet_line(bm, p0, p1, count, r=0.016):
    a, b = Vector(p0), Vector(p1)
    for i in range(count):
        t = i / max(1, count - 1)
        add_ellipsoid_mesh(bm, a.lerp(b, t), (r, r, r), u_segs=6, v_segs=5)


def make_mech_paint_shader(name, paint_rgb=(0.24, 0.29, 0.23), stripe_rgb=(0.76, 0.34, 0.06),
                           steel_rgb=(0.16, 0.17, 0.19), metallic=0.66, rough=0.48,
                           stripe_z_min=2.02, stripe_z_max=2.38):
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(geom.outputs["Position"], sep.inputs["Vector"])

    n_chip = nt.nodes.new("ShaderNodeTexNoise")
    n_chip.inputs["Scale"].default_value = 4.2
    n_chip.inputs["Detail"].default_value = 10.0
    n_chip.inputs["Roughness"].default_value = 0.68
    nt.links.new(geom.outputs["Position"], n_chip.inputs["Vector"])

    n_micro = nt.nodes.new("ShaderNodeTexNoise")
    n_micro.inputs["Scale"].default_value = 28.0
    n_micro.inputs["Detail"].default_value = 8.0
    nt.links.new(geom.outputs["Position"], n_micro.inputs["Vector"])

    # Safety-orange industrial stripe band around target height window
    band_lo = nt.nodes.new("ShaderNodeMapRange")
    band_lo.inputs["From Min"].default_value = stripe_z_min
    band_lo.inputs["From Max"].default_value = stripe_z_min + 0.05
    band_lo.clamp = True
    nt.links.new(sep.outputs["Z"], band_lo.inputs["Value"])

    band_hi = nt.nodes.new("ShaderNodeMapRange")
    band_hi.inputs["From Min"].default_value = stripe_z_max
    band_hi.inputs["From Max"].default_value = stripe_z_max - 0.06
    band_hi.clamp = True
    nt.links.new(sep.outputs["Z"], band_hi.inputs["Value"])

    band_mul = nt.nodes.new("ShaderNodeMath")
    band_mul.operation = "MULTIPLY"
    nt.links.new(band_lo.outputs["Result"], band_mul.inputs[0])
    nt.links.new(band_hi.outputs["Result"], band_mul.inputs[1])

    mix_stripe = nt.nodes.new("ShaderNodeMix")
    mix_stripe.data_type = "RGBA"
    mix_stripe.inputs[6].default_value = (*paint_rgb, 1.0)
    mix_stripe.inputs[7].default_value = (*stripe_rgb, 1.0)
    nt.links.new(band_mul.outputs["Value"], mix_stripe.inputs["Factor"])

    # Chipped bare steel & weld wear
    chip_ramp = nt.nodes.new("ShaderNodeValToRGB")
    chip_ramp.color_ramp.elements[0].position = 0.56
    chip_ramp.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    chip_ramp.color_ramp.elements[1].position = 0.75
    chip_ramp.color_ramp.elements[1].color = (0.85, 0.85, 0.85, 1.0)
    nt.links.new(n_chip.outputs["Fac"], chip_ramp.inputs["Fac"])

    mix_steel = nt.nodes.new("ShaderNodeMix")
    mix_steel.data_type = "RGBA"
    mix_steel.inputs[7].default_value = (*steel_rgb, 1.0)
    nt.links.new(chip_ramp.outputs["Color"], mix_steel.inputs["Factor"])
    nt.links.new(mix_stripe.outputs[2], mix_steel.inputs[6])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 4
    ao.inputs["Distance"].default_value = 0.45
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.46
    nt.links.new(mix_steel.outputs[2], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    bsdf.inputs["Metallic"].default_value = metallic
    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.25
    r_map.inputs["From Max"].default_value = 0.80
    r_map.inputs["To Min"].default_value = max(0.20, rough - 0.16)
    r_map.inputs["To Max"].default_value = min(0.92, rough + 0.26)
    r_map.clamp = True
    nt.links.new(n_chip.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])

    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.34
    bump.inputs["Distance"].default_value = 0.018
    nt.links.new(n_micro.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    return mat


def build_hydraulic_leg(side: int):
    bm = bmesh.new()
    s = float(side)
    hip = (s * 0.68, 0.0, 1.56)
    knee = (s * 0.78, 0.34, 1.02)
    ankle = (s * 0.76, -0.14, 0.34)
    foot_c = (s * 0.76, 0.06, 0.10)

    # Hip rotary drum & armored skirt plate
    add_cyl(bm, (s * 0.38, 0.0, 1.56), (s * 0.84, 0.0, 1.56), 0.18, 0.16, segs=18)
    add_bevel_box(bm, (s * 0.80, 0.08, 1.46), (0.22, 0.46, 0.34), rot=(-0.22, s * 0.14, 0.0), bevel=0.026, segs=2)

    # Upper thigh beam + dual external hydraulic shock pistons & coiled spring sleeve
    add_bevel_box(bm, (s * 0.74, 0.17, 1.29), (0.26, 0.34, 0.62), rot=(0.56, 0.0, 0.0), bevel=0.028, segs=3)
    add_cyl(bm, (s * 0.72, -0.06, 1.44), (s * 0.75, 0.16, 1.10), 0.058, 0.058, segs=14)
    add_cyl(bm, (s * 0.75, 0.16, 1.10), (s * 0.77, 0.30, 0.96), 0.038, 0.038, segs=12)
    # External lateral coil-over hydraulic stabilizer visible from front view!
    add_curved_tube(bm, [(s * 0.92, 0.06, 1.44), (s * 0.96, 0.24, 1.10)], [0.052, 0.048], segs=14, ridge_amp=0.18, ridge_freq=9.0)

    # Knee drum & heavy bolted steel guard plate
    add_cyl(bm, (knee[0] - 0.18, knee[1], knee[2]), (knee[0] + 0.18, knee[1], knee[2]), 0.16, 0.16, segs=18)
    add_bevel_box(bm, (knee[0], knee[1] + 0.17, knee[2] + 0.04), (0.34, 0.16, 0.34), rot=(-0.28, 0.0, 0.0), bevel=0.024, segs=2)
    add_rivet_line(bm, (knee[0] - 0.11, knee[1] + 0.25, knee[2] + 0.14), (knee[0] + 0.11, knee[1] + 0.25, knee[2] + 0.14), 4, r=0.016)

    # Reverse-jointed lower shin strut + rear shock piston + external ankle damper + hydraulic hose
    add_bevel_box(bm, (s * 0.77, 0.10, 0.68), (0.24, 0.26, 0.80), rot=(-0.62, 0.0, 0.0), bevel=0.026, segs=3)
    add_cyl(bm, (s * 0.76, 0.14, 0.94), (s * 0.76, -0.14, 0.44), 0.050, 0.050, segs=14)
    add_curved_tube(bm, [(s * 0.92, 0.22, 0.94), (s * 0.92, -0.06, 0.38)], [0.042, 0.038], segs=12, ridge_amp=0.16, ridge_freq=8.0)
    add_curved_tube(
        bm,
        [(s * 0.62, -0.10, 1.46), (s * 0.92, 0.06, 1.14), (s * 0.94, 0.24, 0.94), (s * 0.88, -0.02, 0.48)],
        [0.026, 0.026, 0.024, 0.024],
        segs=10,
    )

    # Ankle ball joint & wide heroic industrial 3-toe footpad with heavy steel grip treads
    add_cyl(bm, (ankle[0] - 0.15, ankle[1], ankle[2]), (ankle[0] + 0.15, ankle[1], ankle[2]), 0.12, 0.12, segs=16)
    add_bevel_box(bm, (foot_c[0], foot_c[1] - 0.06, 0.14), (0.46, 0.54, 0.16), bevel=0.024, taper_top=(0.82, 0.80), segs=3)
    for tx in (-0.18, 0.18):
        add_bevel_box(bm, (foot_c[0] + tx, foot_c[1] + 0.32, 0.068), (0.17, 0.34, 0.136),
                      rot=(0.08, 0.0, -s * 0.08), bevel=0.018, taper_top=(0.85, 0.75), segs=2)
    add_bevel_box(bm, (foot_c[0], foot_c[1] - 0.39, 0.072), (0.28, 0.28, 0.144),
                  rot=(-0.12, 0.0, 0.0), bevel=0.018, segs=2)

    obj = bmesh_to_object(bm, f"mech_leg_{'l' if side > 0 else 'r'}", pivot_offset=hip)
    obj.location = Vector(hip)

    # Polished steel hydraulic piston rods & ankle actuators for metallic rim contrast
    bm_cr = bmesh.new()
    add_cyl(bm_cr, (s * 0.75, 0.14, 1.14), (s * 0.78, 0.31, 0.96), 0.032, 0.032, segs=12)
    add_cyl(bm_cr, (s * 0.76, -0.02, 0.72), (s * 0.76, -0.15, 0.36), 0.030, 0.030, segs=12)
    add_cyl(bm_cr, (s * 0.92, 0.08, 1.46), (s * 0.96, 0.26, 1.06), 0.026, 0.026, segs=10)
    chrome_obj = bmesh_to_object(bm_cr, f"mech_leg_{'l' if side > 0 else 'r'}_chrome", pivot_offset=hip)
    chrome_obj.parent = obj
    return obj, chrome_obj


def build_mech_arms():
    # Left arm: Heavy pneumatic rock-breaker / hydraulic clamp for Rift rubble & Leviathan grappling
    piv_l = (0.94, 0.04, 2.52)
    bm_l = bmesh.new()
    add_bevel_box(bm_l, (1.02, 0.04, 2.56), (0.34, 0.46, 0.42), bevel=0.036, taper_top=(0.86, 0.84), segs=3)
    add_cyl(bm_l, (0.82, 0.04, 2.52), (1.14, 0.04, 2.52), 0.14, 0.14, segs=16)
    # Upper arm & hydraulic elbow
    add_bevel_box(bm_l, (1.10, 0.14, 2.10), (0.24, 0.26, 0.58), rot=(0.24, 0.0, 0.0), bevel=0.026, segs=2)
    add_cyl(bm_l, (0.98, 0.24, 1.82), (1.22, 0.24, 1.82), 0.12, 0.12, segs=16)
    # Massive pneumatic pile-driver / breaker forearm + twin grapple jaws
    add_bevel_box(bm_l, (1.10, 0.62, 1.86), (0.30, 0.78, 0.30), bevel=0.030, segs=3)
    add_cyl(bm_l, (1.10, 0.96, 1.86), (1.10, 1.38, 1.86), 0.075, 0.042, segs=16)
    for jz in (-0.12, 0.12):
        add_curved_tube(
            bm_l,
            [(1.10, 0.96, 1.86 + jz), (1.10, 1.18, 1.86 + jz * 1.45), (1.10, 1.34, 1.86 + jz * 0.55)],
            [0.042, 0.034, 0.018],
            segs=10,
        )
    arm_l = bmesh_to_object(bm_l, "mech_arm_l", pivot_offset=piv_l)
    arm_l.location = Vector(piv_l)

    # Right arm: Twin-barrel heavy seismic autocannon / harpoon launcher pod
    piv_r = (-0.94, 0.04, 2.52)
    bm_r = bmesh.new()
    add_bevel_box(bm_r, (-1.02, 0.04, 2.56), (0.34, 0.46, 0.42), bevel=0.036, taper_top=(0.86, 0.84), segs=3)
    add_cyl(bm_r, (-0.82, 0.04, 2.52), (-1.14, 0.04, 2.52), 0.14, 0.14, segs=16)
    add_bevel_box(bm_r, (-1.10, 0.14, 2.10), (0.24, 0.26, 0.58), rot=(0.24, 0.0, 0.0), bevel=0.026, segs=2)
    add_cyl(bm_r, (-0.98, 0.24, 1.82), (-1.22, 0.24, 1.82), 0.12, 0.12, segs=16)
    # Armored gun receiver housing + ammo drum + articulated steel belt feed chute
    add_bevel_box(bm_r, (-1.10, 0.58, 1.86), (0.34, 0.74, 0.34), bevel=0.028, segs=3)
    add_cyl(bm_r, (-1.30, 0.46, 1.72), (-1.30, 0.46, 2.04), 0.145, 0.145, segs=20)
    add_curved_tube(
        bm_r,
        [(-1.28, 0.52, 1.98), (-1.24, 0.64, 2.06), (-1.14, 0.68, 2.00)],
        [0.045, 0.045, 0.040], segs=8,
    )
    # Twin long heavy recoiling cannon barrels with ribbed cooling jackets & perforated muzzle brakes
    for bx in (-1.01, -1.19):
        add_cyl(bm_r, (bx, 0.92, 1.88), (bx, 1.66, 1.88), 0.048, 0.038, segs=16)
        add_curved_tube(bm_r, [(bx, 0.94, 1.88), (bx, 1.32, 1.88)], [0.062, 0.056], segs=16, ridge_amp=0.10, ridge_freq=9.0)
        add_bevel_box(bm_r, (bx, 1.68, 1.88), (0.095, 0.14, 0.095), bevel=0.012, segs=2)
    # Underslung seismic anchor spike launcher
    add_cyl(bm_r, (-1.10, 0.88, 1.70), (-1.10, 1.32, 1.70), 0.042, 0.026, segs=14)
    arm_r = bmesh_to_object(bm_r, "mech_arm_r", pivot_offset=piv_r)
    arm_r.location = Vector(piv_r)
    return arm_l, arm_r


def build_union_mech(out_path: str):
    reset_scene(samples=4)
    root = create_empty("union_mech_root")

    # 1. Pelvis & Waist Rotation Ring
    bm_pelvis = bmesh.new()
    add_bevel_box(bm_pelvis, (0.0, 0.0, 1.56), (0.96, 0.68, 0.38), bevel=0.042, taper_bot=(0.76, 0.78), segs=3)
    add_cyl(bm_pelvis, (0.0, 0.0, 1.74), (0.0, 0.0, 1.94), 0.44, 0.40, segs=24)
    pelvis_obj = bmesh_to_object(bm_pelvis, "mech_pelvis")
    pelvis_obj.parent = root

    # 2. Riveted Workshop Hull, Sloped Cockpit, Tubular Steel Roll-Cage & Rear Powerpack
    bm_hull = bmesh.new()
    # Main armored cockpit cab with sloped faceted side-cheek fairings & workshop gussets
    add_bevel_box(bm_hull, (0.0, 0.04, 2.48), (1.36, 1.22, 1.06), bevel=0.075,
                  taper_top=(0.82, 0.80), taper_bot=(0.84, 0.86), segs=3)
    # Angled side-armor cheek pods, shoulder lifting lugs & bolted reinforcement ribs
    for sx in (-1.0, 1.0):
        add_bevel_box(bm_hull, (sx * 0.72, 0.06, 2.46), (0.20, 0.92, 0.72),
                      rot=(0.0, sx * 0.14, sx * 0.08), bevel=0.032, taper_top=(0.75, 0.80), segs=2)
        add_bevel_box(bm_hull, (sx * 0.56, 0.34, 3.04), (0.28, 0.36, 0.14),
                      rot=(0.12, sx * 0.24, 0.0), bevel=0.018, segs=2)
        # Heavy crane lifting eye-ring atop each shoulder deck
        add_curved_tube(bm_hull,
                        [(sx * 0.44, -0.04, 3.04), (sx * 0.44, -0.04, 3.22),
                         (sx * 0.58, -0.04, 3.22), (sx * 0.58, -0.04, 3.04)],
                        [0.024, 0.024, 0.024, 0.024], segs=8)
        # Exposed hydraulic power hoses routing from rear diesel pack to shoulder joints
        add_curved_tube(bm_hull,
                        [(sx * 0.50, -0.66, 2.74), (sx * 0.86, -0.44, 2.78),
                         (sx * 0.94, -0.14, 2.66), (sx * 0.90, 0.04, 2.52)],
                        [0.030, 0.028, 0.028, 0.026], segs=10)
        add_curved_tube(bm_hull,
                        [(sx * 0.44, -0.68, 2.28), (sx * 0.76, -0.36, 2.12),
                         (sx * 0.62, -0.06, 1.72)],
                        [0.026, 0.026, 0.024], segs=10)
        # Side weld rivet strips along cab cheeks
        add_rivet_line(bm_hull, (sx * 0.80, -0.34, 2.20), (sx * 0.80, 0.44, 2.20), 7, r=0.018)
        add_rivet_line(bm_hull, (sx * 0.78, -0.32, 2.72), (sx * 0.78, 0.42, 2.72), 7, r=0.018)
    # Forward armored chin glacis plate with heavy tow shackles, spare track bumper & rivets
    add_bevel_box(bm_hull, (0.0, 0.68, 2.16), (1.12, 0.30, 0.46), rot=(0.35, 0.0, 0.0), bevel=0.030, segs=3)
    add_bevel_box(bm_hull, (0.0, 0.82, 2.02), (0.98, 0.14, 0.16), rot=(0.15, 0.0, 0.0), bevel=0.018, segs=2)
    add_rivet_line(bm_hull, (-0.48, 0.79, 2.02), (0.48, 0.79, 2.02), 8, r=0.018)
    add_rivet_line(bm_hull, (-0.48, 0.74, 2.34), (0.48, 0.74, 2.34), 8, r=0.018)
    for sx in (-0.36, 0.36):
        add_curved_tube(bm_hull, [(sx, 0.76, 2.02), (sx, 0.90, 2.02), (sx, 0.90, 2.14), (sx, 0.76, 2.14)],
                        [0.024, 0.024, 0.024, 0.024], segs=8)

    # External tubular steel roll-cage framing the cockpit canopy!
    cage_paths = [
        [(-0.56, 0.56, 2.28), (-0.58, 0.78, 2.52), (-0.50, 0.66, 2.98), (-0.50, 0.14, 3.12)],
        [(0.56, 0.56, 2.28), (0.58, 0.78, 2.52), (0.50, 0.66, 2.98), (0.50, 0.14, 3.12)],
        [(-0.58, 0.78, 2.52), (0.0, 0.84, 2.54), (0.58, 0.78, 2.52)],
        [(-0.50, 0.66, 2.98), (0.0, 0.70, 3.00), (0.50, 0.66, 2.98)],
        [(0.0, 0.84, 2.54), (0.0, 0.70, 3.00)],
        [(-0.50, 0.14, 3.12), (0.50, 0.14, 3.12)],
    ]
    for path in cage_paths:
        add_curved_tube(bm_hull, path, [0.028] * len(path), segs=10)

    # Roof hatch, twin caged floodlight housings, spare steel fuel drum, and radio whip antenna
    add_bevel_box(bm_hull, (0.0, -0.05, 3.08), (0.74, 0.68, 0.14), bevel=0.024, segs=2)
    for sx in (-0.36, 0.36):
        add_bevel_box(bm_hull, (sx, 0.54, 3.14), (0.26, 0.20, 0.18), bevel=0.020, segs=2)
        # Protective steel cage bars over each roof floodlight
        for bx in (-0.07, 0.0, 0.07):
            add_cyl(bm_hull, (sx + bx, 0.66, 3.06), (sx + bx, 0.66, 3.22), 0.008, 0.008, segs=6)
        add_cyl(bm_hull, (sx - 0.11, 0.66, 3.14), (sx + 0.11, 0.66, 3.14), 0.008, 0.008, segs=6)
    add_cyl(bm_hull, (0.52, -0.35, 3.08), (0.58, -0.44, 3.68), 0.016, 0.007, segs=8)
    # Shoulder-mounted triple smoke/flare discharger pod on right roof deck!
    for di in range(3):
        add_cyl(bm_hull, (-0.54 - di * 0.08, 0.22, 3.12), (-0.58 - di * 0.09, 0.42, 3.28), 0.036, 0.032, segs=12)
    # Cylindrical auxiliary air-compressor tank slung under rear generator
    add_cyl(bm_hull, (-0.42, -0.78, 1.88), (0.42, -0.78, 1.88), 0.14, 0.14, segs=18)

    # Heavy VW diesel-electric rear generator pack, twin muffled exhaust stacks & radiator louvers
    add_bevel_box(bm_hull, (0.0, -0.78, 2.48), (1.16, 0.58, 0.96), bevel=0.045, segs=3)
    for sx in (-0.42, 0.42):
        add_cyl(bm_hull, (sx, -0.84, 2.94), (sx, -0.92, 3.58), 0.068, 0.058, segs=16)
        # Perforated muffler heat-shield drum around each exhaust stack
        add_curved_tube(bm_hull, [(sx, -0.86, 3.04), (sx, -0.90, 3.42)], [0.098, 0.094], segs=18, ridge_amp=0.08, ridge_freq=7.0)
        add_cyl(bm_hull, (sx, -0.92, 3.58), (sx, -1.04, 3.66), 0.058, 0.052, segs=14)
        # Side climbing ladder rungs on rear chassis
        for ri in range(5):
            add_cyl(bm_hull, (sx * 1.42, -0.78, 1.92 + ri * 0.24), (sx * 1.42, -0.54, 1.92 + ri * 0.24), 0.016, 0.016, segs=8)
    for zi in range(5):
        add_bevel_box(bm_hull, (0.0, -1.09, 2.14 + zi * 0.15), (0.76, 0.06, 0.075), rot=(0.25, 0.0, 0.0), bevel=0.008, segs=1)
    # Windshield wiper bar across the front armored canopy glass
    add_cyl(bm_hull, (0.04, 0.72, 2.92), (0.34, 0.78, 2.54), 0.012, 0.010, segs=8)

    hull_obj = bmesh_to_object(bm_hull, "mech_torso_hull")
    hull_obj.parent = pelvis_obj

    # 3. Tinted Polycarbonate Armored Canopy Glass + Twin Floodlight Emissive Lenses
    bm_glass = bmesh.new()
    add_bevel_box(bm_glass, (0.0, 0.54, 2.66), (0.94, 0.42, 0.46), rot=(-0.22, 0.0, 0.0),
                  bevel=0.048, taper_top=(0.82, 0.72), segs=3)
    glass_obj = bmesh_to_object(bm_glass, "mech_cockpit_canopy")
    glass_obj.parent = hull_obj

    bm_lights = bmesh.new()
    for sx in (-0.36, 0.36):
        add_bevel_box(bm_lights, (sx, 0.64, 3.14), (0.19, 0.04, 0.11), bevel=0.008, segs=2)
    # Amber rear hazard strobe
    add_ellipsoid_mesh(bm_lights, (0.0, -0.82, 3.04), (0.055, 0.055, 0.070), u_segs=12, v_segs=10)
    lights_obj = bmesh_to_object(bm_lights, "mech_floodlights")
    lights_obj.parent = hull_obj

    # 4. Articulated Legs & Weapon/Tool Arms
    leg_l, chrome_l = build_hydraulic_leg(+1)
    leg_r, chrome_r = build_hydraulic_leg(-1)
    leg_l.parent = pelvis_obj
    leg_r.parent = pelvis_obj

    arm_l, arm_r = build_mech_arms()
    arm_l.parent = hull_obj
    arm_r.parent = hull_obj

    # Bake 1024x1024 Cycles PBR atlases
    hull_shader = make_mech_paint_shader(
        "proc_mech_hull",
        paint_rgb=(0.24, 0.28, 0.22),
        stripe_rgb=(0.80, 0.34, 0.05),
        steel_rgb=(0.17, 0.18, 0.20),
        metallic=0.64,
        rough=0.46,
        stripe_z_min=2.02,
        stripe_z_max=2.38,
    )
    leg_shader = make_mech_paint_shader(
        "proc_mech_legs",
        paint_rgb=(0.21, 0.24, 0.22),
        stripe_rgb=(0.82, 0.38, 0.06),
        steel_rgb=(0.14, 0.15, 0.17),
        metallic=0.72,
        rough=0.40,
        stripe_z_min=0.90,
        stripe_z_max=1.18,
    )
    bake_atlas_pbr_maps([hull_obj, arm_l, arm_r], hull_shader, "union_mech_hull_pbr", img_size=1024, metallic_val=0.64)
    bake_atlas_pbr_maps([pelvis_obj, leg_l, leg_r], leg_shader, "union_mech_legs_pbr", img_size=1024, metallic_val=0.72)

    chrome_mat = make_glossy_detail_mat("mech_hydraulic_chrome", (0.78, 0.82, 0.86, 1.0), roughness=0.14, metallic=0.96)
    chrome_l.data.materials.append(chrome_mat)
    chrome_r.data.materials.append(chrome_mat)

    glass_mat = make_glossy_detail_mat("mech_canopy_glass", (0.08, 0.18, 0.24, 1.0), roughness=0.07, metallic=0.25)
    glass_obj.data.materials.append(glass_mat)

    light_mat = make_glossy_detail_mat(
        "mech_floodlight_glow", (1.0, 0.94, 0.80, 1.0), roughness=0.10,
        emit_rgb=(1.0, 0.92, 0.74), emit_strength=6.5,
    )
    lights_obj.data.materials.append(light_mat)

    all_meshes = [pelvis_obj, hull_obj, glass_obj, lights_obj, leg_l, leg_r, chrome_l, chrome_r, arm_l, arm_r]
    ground_and_export_glb(root, all_meshes, out_path, tag="build_union_mech_glb")


if __name__ == "__main__":
    out = parse_output_path("assets/models/robots/union_mech.glb")
    build_union_mech(out)
