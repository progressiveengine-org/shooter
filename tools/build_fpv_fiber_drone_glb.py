# SPDX-License-Identifier: AGPL-3.0-only
"""
Sculpts and Cycles-PBR-bakes assets/models/robots/fpv_fiber_drone.glb
(Baunatal Union DIY birch-plywood & aluminum FPV fiber-optic scout quadrotor:
beveled X-frame, 4 brushless motor bells with articulated 3-blade propellers,
strapped 6S LiPo battery with XT60 cables, belly optical-fiber spool & payout
nozzle, tilted analog FPV camera lens in aluminum roll cage).

Usage:
  blender --background --python tools/build_fpv_fiber_drone_glb.py -- assets/models/robots/fpv_fiber_drone.glb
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
    add_feather_blade,
    bake_atlas_pbr_maps,
    bmesh_to_object,
    create_empty,
    ground_and_export_glb,
    make_glossy_detail_mat,
    parse_output_path,
    reset_scene,
)


def make_plywood_aluminum_shader(name):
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

    # Wood grain wave along X/Y for CNC birch plywood plates
    wave = nt.nodes.new("ShaderNodeTexWave")
    wave.wave_type = "RINGS"
    wave.rings_direction = "Z"
    wave.inputs["Scale"].default_value = 18.0
    wave.inputs["Distortion"].default_value = 3.2
    wave.inputs["Detail"].default_value = 6.0
    nt.links.new(geom.outputs["Position"], wave.inputs["Vector"])

    n_metal = nt.nodes.new("ShaderNodeTexNoise")
    n_metal.inputs["Scale"].default_value = 36.0
    n_metal.inputs["Detail"].default_value = 8.0
    nt.links.new(geom.outputs["Position"], n_metal.inputs["Vector"])

    wood_ramp = nt.nodes.new("ShaderNodeValToRGB")
    wood_ramp.color_ramp.elements[0].position = 0.25
    wood_ramp.color_ramp.elements[0].color = (0.42, 0.28, 0.15, 1.0)
    wood_ramp.color_ramp.elements[1].position = 0.78
    wood_ramp.color_ramp.elements[1].color = (0.72, 0.56, 0.36, 1.0)
    nt.links.new(wave.outputs["Fac"], wood_ramp.inputs["Fac"])

    # Height mask: upper battery/cage/motors get dark charcoal/aluminum look
    z_mask = nt.nodes.new("ShaderNodeMapRange")
    z_mask.inputs["From Min"].default_value = 0.135
    z_mask.inputs["From Max"].default_value = 0.158
    z_mask.clamp = True
    nt.links.new(sep.outputs["Z"], z_mask.inputs["Value"])

    mix_col = nt.nodes.new("ShaderNodeMix")
    mix_col.data_type = "RGBA"
    mix_col.inputs[7].default_value = (0.14, 0.16, 0.19, 1.0)
    nt.links.new(z_mask.outputs["Result"], mix_col.inputs["Factor"])
    nt.links.new(wood_ramp.outputs["Color"], mix_col.inputs[6])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 4
    ao.inputs["Distance"].default_value = 0.08
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.42
    nt.links.new(mix_col.outputs[2], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    bsdf.inputs["Metallic"].default_value = 0.32
    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.2
    r_map.inputs["From Max"].default_value = 0.8
    r_map.inputs["To Min"].default_value = 0.34
    r_map.inputs["To Max"].default_value = 0.74
    r_map.clamp = True
    nt.links.new(n_metal.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])

    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.28
    bump.inputs["Distance"].default_value = 0.005
    nt.links.new(wave.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    return mat


def make_fiber_spool_shader(name):
    mat = bpy.data.materials.new(name)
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
    wave.inputs["Scale"].default_value = 85.0
    wave.inputs["Distortion"].default_value = 0.2
    nt.links.new(geom.outputs["Position"], wave.inputs["Vector"])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.2
    ramp.color_ramp.elements[0].color = (0.48, 0.34, 0.09, 1.0)
    ramp.color_ramp.elements[1].position = 0.8
    ramp.color_ramp.elements[1].color = (0.86, 0.68, 0.26, 1.0)
    nt.links.new(wave.outputs["Fac"], ramp.inputs["Fac"])
    nt.links.new(ramp.outputs["Color"], bsdf.inputs["Base Color"])

    bsdf.inputs["Roughness"].default_value = 0.26
    bsdf.inputs["Metallic"].default_value = 0.22
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.45
    bump.inputs["Distance"].default_value = 0.003
    nt.links.new(wave.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    return mat


def build_propeller(name, hub_pos):
    bm = bmesh.new()
    hx, hy, hz = hub_pos
    # Spin nut + central hub
    add_curved_tube(bm, [(hx, hy, hz - 0.006), (hx, hy, hz + 0.016)], [0.016, 0.009], segs=16)
    # 3 aerodynamic pitched blades
    for i in range(3):
        ang = (2.0 * math.pi * i) / 3.0
        add_feather_blade(
            bm,
            (hx, hy, hz + 0.004),
            length=0.118,
            width=0.026,
            thickness=0.0045,
            rot=(0.06, 0.28, ang),
            arch=0.007,
            segs=8,
        )
    obj = bmesh_to_object(bm, name, subdiv_levels=1, pivot_offset=hub_pos)
    obj.location = Vector(hub_pos)
    return obj


def build_fpv_fiber_drone(out_path: str):
    reset_scene(samples=4)
    root = create_empty("fpv_fiber_drone_root")

    # 1. Plywood + Aluminum X-Frame, Flight Stack, Motor Bells, Battery & Landing Skids
    bm_frame = bmesh.new()
    # Lower and upper birch-plywood chassis decks
    add_bevel_box(bm_frame, (0.0, 0.0, 0.112), (0.115, 0.225, 0.008), bevel=0.003, segs=2)
    add_bevel_box(bm_frame, (0.0, -0.005, 0.156), (0.095, 0.195, 0.006), bevel=0.0025, segs=2)
    # 6 anodized aluminum standoffs between decks
    for sx in (-0.038, 0.038):
        for sy in (-0.082, 0.0, 0.082):
            add_curved_tube(bm_frame, [(sx, sy, 0.114), (sx, sy, 0.156)], [0.0055, 0.0055], segs=10)

    # Central flight-controller PCB stack + capacitor + ESC board
    add_bevel_box(bm_frame, (0.0, -0.005, 0.128), (0.056, 0.056, 0.014), bevel=0.002, segs=2)
    add_bevel_box(bm_frame, (0.0, -0.005, 0.143), (0.052, 0.052, 0.010), bevel=0.002, segs=2)
    add_curved_tube(bm_frame, [(0.0, -0.070, 0.132), (0.0, -0.105, 0.132)], [0.009, 0.009], segs=12)

    # 4 Diagonal CNC arms (plywood-aluminum sandwich) + brushless motors + phase wires
    motor_coords = [
        ("prop_fl", -0.185, 0.185),
        ("prop_fr", 0.185, 0.185),
        ("prop_rl", -0.185, -0.185),
        ("prop_rr", 0.185, -0.185),
    ]
    for _, mx, my in motor_coords:
        ang = math.atan2(my, mx) - math.pi * 0.5
        arm_len = math.hypot(mx, my)
        # Main flat arm beam + stiffening aluminum rib
        add_bevel_box(bm_frame, (mx * 0.5, my * 0.5, 0.114), (0.026, arm_len, 0.009),
                      rot=(0.0, 0.0, ang), bevel=0.003, segs=2)
        add_bevel_box(bm_frame, (mx * 0.52, my * 0.52, 0.106), (0.012, arm_len * 0.85, 0.008),
                      rot=(0.0, 0.0, ang), bevel=0.002, segs=1)
        # Motor mount pad, copper stator winding ring & ventilated brushless bell
        add_curved_tube(bm_frame, [(mx, my, 0.108), (mx, my, 0.122)], [0.025, 0.025], segs=20)
        add_curved_tube(bm_frame, [(mx, my, 0.122), (mx, my, 0.132)], [0.021, 0.021], segs=18, ridge_amp=0.06, ridge_freq=6.0)
        add_curved_tube(bm_frame, [(mx, my, 0.132), (mx, my, 0.154)], [0.023, 0.021], segs=20)
        # 4 motor mounting screw heads around each pad
        for si in range(4):
            ang_s = (math.pi * 0.5) * si + 0.4
            add_ellipsoid_mesh(bm_frame, (mx + math.cos(ang_s) * 0.017, my + math.sin(ang_s) * 0.017, 0.106),
                               (0.0032, 0.0032, 0.0025), u_segs=6, v_segs=5)
        # 3 zip-tied motor wires running inward to ESC
        for wi in (-1, 0, 1):
            off = wi * 0.006
            add_curved_tube(
                bm_frame,
                [
                    (mx * 0.86 + off, my * 0.86, 0.122),
                    (mx * 0.50 + off, my * 0.50, 0.124),
                    (mx * 0.18 + off, my * 0.18, 0.126),
                ],
                [0.0024, 0.0024, 0.0024],
                segs=6,
            )
        # Lightweight landing skid foot under each motor
        add_curved_tube(
            bm_frame,
            [(mx * 0.92, my * 0.92, 0.106), (mx * 0.98, my * 0.98, 0.045), (mx * 0.96, my * 0.96, 0.004)],
            [0.007, 0.006, 0.008],
            segs=8,
        )

    # Top-mounted 6S LiPo battery brick + dual Velcro straps + XT60 pigtail cables
    add_bevel_box(bm_frame, (0.0, -0.015, 0.186), (0.064, 0.128, 0.052), bevel=0.007, segs=3)
    for sy in (-0.045, 0.018):
        add_bevel_box(bm_frame, (0.0, sy, 0.186), (0.070, 0.018, 0.058), bevel=0.003, segs=2)
    add_curved_tube(
        bm_frame,
        [(0.014, -0.078, 0.188), (0.036, -0.108, 0.172), (0.022, -0.112, 0.140), (0.008, -0.088, 0.134)],
        [0.0042, 0.0042, 0.0042, 0.0042],
        segs=8,
    )
    add_curved_tube(
        bm_frame,
        [(-0.014, -0.078, 0.188), (-0.034, -0.106, 0.172), (-0.020, -0.110, 0.140), (-0.008, -0.088, 0.134)],
        [0.0042, 0.0042, 0.0042, 0.0042],
        segs=8,
    )

    # Front aluminum FPV camera roll-cage & ribbed analog focus-ring lens housing
    for sx in (-0.036, 0.036):
        add_bevel_box(bm_frame, (sx, 0.102, 0.142), (0.007, 0.044, 0.056), rot=(-0.22, 0.0, 0.0), bevel=0.002, segs=2)
    add_bevel_box(bm_frame, (0.0, 0.104, 0.138), (0.046, 0.034, 0.042), rot=(0.32, 0.0, 0.0), bevel=0.005, segs=2)
    add_curved_tube(bm_frame, [(0.0, 0.114, 0.142), (0.0, 0.146, 0.153)], [0.016, 0.018], segs=20, ridge_amp=0.08, ridge_freq=5.0)
    # Rear backup short stubby telemetry dipole + fiber-optic strain-relief collar
    add_curved_tube(bm_frame, [(0.0, -0.095, 0.156), (0.0, -0.128, 0.195)], [0.004, 0.003], segs=8)
    add_ellipsoid_mesh(bm_frame, (0.0, -0.132, 0.200), (0.011, 0.011, 0.013), u_segs=10, v_segs=8)

    # Belly spool cradle brackets + rear payout funnel ring
    for sy in (-0.075, 0.065):
        add_bevel_box(bm_frame, (0.0, sy, 0.095), (0.088, 0.010, 0.036), bevel=0.002, segs=2)
    add_curved_tube(bm_frame, [(0.0, -0.088, 0.056), (0.0, -0.135, 0.046)], [0.022, 0.009], segs=16)

    frame_obj = bmesh_to_object(bm_frame, "drone_frame_chassis")
    frame_obj.parent = root

    # 2. Belly Cylindrical Optical-Fiber Spool (wound fine amber-gold fiber coil)
    bm_spool = bmesh.new()
    add_curved_tube(bm_spool, [(0.0, 0.068, 0.056), (0.0, -0.082, 0.056)], [0.038, 0.038], segs=24, ridge_amp=0.03, ridge_freq=22.0)
    # Protective clear-shell rim flanges
    add_curved_tube(bm_spool, [(0.0, 0.066, 0.056), (0.0, 0.074, 0.056)], [0.044, 0.044], segs=24)
    add_curved_tube(bm_spool, [(0.0, -0.086, 0.056), (0.0, -0.078, 0.056)], [0.044, 0.044], segs=24)
    # Trailing taut optical fiber filament exiting rear payout nozzle
    add_curved_tube(bm_spool, [(0.0, -0.132, 0.046), (0.006, -0.21, 0.034), (0.0, -0.29, 0.020)],
                    [0.0022, 0.0018, 0.0014], segs=8)
    spool_obj = bmesh_to_object(bm_spool, "drone_fiber_spool")
    spool_obj.parent = root

    # 3. 4 Articulated 3-Blade Propellers
    prop_objs = []
    for pname, mx, my in motor_coords:
        pobj = build_propeller(pname, (mx, my, 0.154))
        pobj.parent = root
        prop_objs.append(pobj)

    # 4. Analog FPV Glass Lens & Telemetry LEDs
    bm_lens = bmesh.new()
    add_ellipsoid_mesh(bm_lens, (0.0, 0.148, 0.154), (0.015, 0.008, 0.015), rot=(0.32, 0.0, 0.0), u_segs=16, v_segs=12)
    lens_obj = bmesh_to_object(bm_lens, "drone_analog_lens")
    lens_obj.parent = root

    bm_leds = bmesh.new()
    add_ellipsoid_mesh(bm_leds, (-0.028, -0.095, 0.142), (0.006, 0.006, 0.006), u_segs=10, v_segs=8)
    add_ellipsoid_mesh(bm_leds, (0.028, -0.095, 0.142), (0.006, 0.006, 0.006), u_segs=10, v_segs=8)
    leds_obj = bmesh_to_object(bm_leds, "drone_status_leds")
    leds_obj.parent = root

    # Bake PBR maps
    frame_shader = make_plywood_aluminum_shader("proc_drone_frame")
    spool_shader = make_fiber_spool_shader("proc_drone_spool")
    bake_atlas_pbr_maps([frame_obj] + prop_objs, frame_shader, "drone_frame_pbr", img_size=1024, metallic_val=0.32)
    bake_atlas_pbr_maps([spool_obj], spool_shader, "drone_fiber_spool_pbr", img_size=512, metallic_val=0.22)

    lens_mat = make_glossy_detail_mat("drone_lens_glass", (0.05, 0.12, 0.22, 1.0), roughness=0.05, metallic=0.15)
    lens_obj.data.materials.append(lens_mat)

    led_mat = make_glossy_detail_mat(
        "drone_led_green", (0.15, 1.0, 0.35, 1.0), roughness=0.12,
        emit_rgb=(0.15, 1.0, 0.35), emit_strength=5.0,
    )
    leds_obj.data.materials.append(led_mat)

    all_meshes = [frame_obj, spool_obj, lens_obj, leds_obj] + prop_objs
    ground_and_export_glb(root, all_meshes, out_path, tag="build_fpv_fiber_drone_glb")


if __name__ == "__main__":
    out = parse_output_path("assets/models/robots/fpv_fiber_drone.glb")
    build_fpv_fiber_drone(out)
