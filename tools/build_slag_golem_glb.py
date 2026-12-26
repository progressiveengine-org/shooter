# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 sculptor and Cycles 3-map PBR baker for the Deep Rift Floor-2
mini-boss: `SLAG-GOLEM` (`assets/models/mobs/slag_golem.glb`).

Pass-2 Museum-Grade Sculpt (~2.65 m tall craggy volcanic basalt-granite titan):
  - Faceted dark scorched basalt-granite boulder clusters fused around a
    tapered glowing furnace waist (NOT a smooth blob!),
  - Distinct jagged volcanic cranium with blazing orange brow visor & magma jaw,
  - Razor-thin incandescent molten-orange Voronoi fault cracks cutting through
    88% dark craggy rock (matching `concept_dungeon_slag_golem_reveal.jpg`),
  - Bold protruding rusted steel I-beams, bent rebar spines, and toothed
    industrial foundry gears visibly fused into shoulders & chest,
  - Craggy boulder fists & planted pillar legs grounded flush at Z = 0.000.
"""

import math
import os
import sys
import bmesh
import bpy
from mathutils import Euler, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sculpt_common import (
    OrganicSculptBuilder,
    add_bevel_box,
    add_curved_tube,
    add_ellipsoid_mesh,
    bake_atlas_pbr_maps,
    bmesh_to_object,
    create_empty,
    ground_and_export_glb,
    make_glossy_detail_mat,
    make_organic_fur_shader,
    parse_output_path,
    reset_scene,
)


def make_slag_granite_shader():
    """Dark craggy scorched basalt-granite with razor-thin glowing molten-orange fissures."""
    mat = bpy.data.materials.new("slag_granite_proc")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 3.8
    nt.links.new(geom.outputs["Position"], vor.inputs["Vector"])

    n_stone = nt.nodes.new("ShaderNodeTexNoise")
    n_stone.inputs["Scale"].default_value = 14.0
    n_stone.inputs["Detail"].default_value = 10.0
    n_stone.inputs["Roughness"].default_value = 0.80
    nt.links.new(geom.outputs["Position"], n_stone.inputs["Vector"])

    n_vein_mask = nt.nodes.new("ShaderNodeTexNoise")
    n_vein_mask.inputs["Scale"].default_value = 2.4
    n_vein_mask.inputs["Detail"].default_value = 4.0
    nt.links.new(geom.outputs["Position"], n_vein_mask.inputs["Vector"])

    # Dark obsidian-charcoal scorched granite rock (88%+ dark stone)
    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.20
    ramp.color_ramp.elements[0].color = (0.032, 0.030, 0.030, 1.0)
    e1 = ramp.color_ramp.elements.new(0.58)
    e1.color = (0.095, 0.090, 0.088, 1.0)
    ramp.color_ramp.elements[2].position = 0.88
    ramp.color_ramp.elements[2].color = (0.20, 0.18, 0.16, 1.0)
    nt.links.new(n_stone.outputs["Fac"], ramp.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 4
    ao.inputs["Distance"].default_value = 0.42
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.60
    nt.links.new(ramp.outputs["Color"], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.2
    r_map.inputs["From Max"].default_value = 0.8
    r_map.inputs["To Min"].default_value = 0.42
    r_map.inputs["To Max"].default_value = 0.90
    r_map.clamp = True
    nt.links.new(n_stone.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.14

    mix_h = nt.nodes.new("ShaderNodeMath")
    mix_h.operation = "MULTIPLY_ADD"
    mix_h.inputs[1].default_value = 0.85
    nt.links.new(vor.outputs["Distance"], mix_h.inputs[0])
    nt.links.new(n_stone.outputs["Fac"], mix_h.inputs[2])
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.78
    bump.inputs["Distance"].default_value = 0.036
    nt.links.new(mix_h.outputs["Value"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])

    # Razor-thin incandescent magma fissures only in the tightest fault edges!
    em_ramp = nt.nodes.new("ShaderNodeValToRGB")
    em_ramp.color_ramp.elements[0].position = 0.0
    em_ramp.color_ramp.elements[0].color = (1.0, 0.58, 0.08, 1.0)
    e_em = em_ramp.color_ramp.elements.new(0.022)
    e_em.color = (0.85, 0.16, 0.02, 1.0)
    em_ramp.color_ramp.elements[2].position = 0.048
    em_ramp.color_ramp.elements[2].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], em_ramp.inputs["Fac"])

    # Mask cracks organically so only active heat-fault clusters glow
    mask_rng = nt.nodes.new("ShaderNodeMapRange")
    mask_rng.inputs["From Min"].default_value = 0.36
    mask_rng.inputs["From Max"].default_value = 0.62
    mask_rng.clamp = True
    nt.links.new(n_vein_mask.outputs["Fac"], mask_rng.inputs["Value"])

    mul_em = nt.nodes.new("ShaderNodeMix")
    mul_em.data_type = "RGBA"
    mul_em.blend_type = "MULTIPLY"
    mul_em.inputs["Factor"].default_value = 1.0
    nt.links.new(em_ramp.outputs["Color"], mul_em.inputs[6])
    nt.links.new(mask_rng.outputs["Result"], mul_em.inputs[7])
    nt.links.new(mul_em.outputs[2], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 3.2
    return mat


def make_rebar_steel_shader():
    return make_organic_fur_shader(
        "slag_rebar_proc",
        primary_rgb=(0.24, 0.13, 0.08),
        belly_rgb=(0.14, 0.11, 0.10),
        dorsal_rgb=(0.38, 0.21, 0.11),
        z_belly=0.2,
        z_dorsal=2.5,
        fur_scale=24.0,
        fur_stretch_y=1.2,
        bump_strength=0.45,
        rough_base=0.46,
        rough_var=0.18,
        ao_darkness=0.52,
        metallic=0.84,
    )


def add_rock_slab(bm, center, size, rot=(0.0, 0.0, 0.0)):
    """Organic jagged volcanic boulder cluster (never a boxy cube!)"""
    sx, sy, sz = size
    # Subdivided icosphere deformed with deterministic faceted volcanic rock noise
    sub = bmesh.new()
    bmesh.ops.create_icosphere(sub, subdivisions=3, radius=0.52)
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    seed = center[0] * 7.3 + center[1] * 13.1 + center[2] * 5.7
    for v in sub.verts:
        nx, ny, nz = v.co.x, v.co.y, v.co.z
        # Multi-frequency angular volcanic crag facet displacement
        crag = (
            1.0
            + 0.20 * math.sin(nx * 5.4 + seed) * math.cos(ny * 4.8 - seed * 0.6)
            + 0.14 * math.cos(nz * 6.2 + ny * 3.9 + seed)
            + 0.08 * math.sin((nx + ny + nz) * 9.5)
        )
        p = Vector((nx * sx * crag, ny * sy * crag, nz * sz * crag))
        v.co = (rm @ p) + c
    bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
    tmp = bpy.data.meshes.new("_tmp_rock")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def add_toothed_gear(bm, center, radius, thickness, rot=(0.0, 0.0, 0.0), teeth=10):
    c = Vector(center)
    rm = Euler(rot, "XYZ").to_matrix()
    # Gear rim cylinder
    p0 = c + rm @ Vector((0.0, -thickness * 0.5, 0.0))
    p1 = c + rm @ Vector((0.0, thickness * 0.5, 0.0))
    add_curved_tube(bm, [p0, p1], [radius * 0.82, radius * 0.82], segs=18)
    for i in range(teeth):
        ang = (2.0 * math.pi * i) / teeth
        local = Vector((math.cos(ang) * radius * 0.92, 0.0, math.sin(ang) * radius * 0.92))
        add_bevel_box(bm, c + (rm @ local), (radius * 0.24, thickness * 0.9, radius * 0.24),
                      rot=rot, bevel=0.008, segs=1)


def build_golem_torso_and_rebar():
    # Leaner muscular volcanic inner torso so craggy rock slabs & head dominate silhouette!
    sb = OrganicSculptBuilder("slag_torso_mesh", resolution=0.030)
    sb.add_spine_chain(
        [(0.0, -0.06, 0.98), (0.0, -0.04, 1.32), (0.0, 0.04, 1.76), (0.0, 0.14, 2.02)],
        [0.28, 0.32, 0.44, 0.32],
        aspect_x=[1.05, 1.05, 1.24, 1.10],
        aspect_z=[0.95, 1.00, 1.05, 0.92],
    )
    # Distinct craggy boulder head jutting forward atop shoulders!
    sb.add_ellipsoid((0.0, 0.28, 2.24), (0.20, 0.22, 0.20))
    # Carve deep glowing chest furnace socket
    sb.add_ellipsoid((0.0, 0.42, 1.68), (0.22, 0.18, 0.24), negative=True)

    torso_obj = sb.build_mesh(
        target_tris=4600, smooth_iters=1, voxel_size=0.028,
        fur_displace_strength=0.048, fur_noise_scale=0.14,
    )

    # Craggy faceted basalt armor boulders framing shoulders, pelvis, chest furnace & volcanic skull!
    bm_rock = bmesh.new()
    rock_specs = [
        # Heavy craggy volcanic pelvis bridge seamlessly uniting hips & waist (zero gap!)
        ((0.0, -0.02, 0.98), (1.02, 0.68, 0.46), (0.04, 0.0, 0.0)),
        ((-0.44, -0.02, 0.94), (0.50, 0.54, 0.46), (0.08, -0.15, 0.12)),
        ((0.44, -0.02, 0.94), (0.50, 0.54, 0.46), (0.08, 0.15, -0.12)),
        # Huge asymmetric jagged volcanic shoulder boulders
        ((-0.68, 0.02, 2.04), (0.64, 0.64, 0.58), (0.18, -0.35, 0.22)),
        ((0.66, -0.02, 1.98), (0.58, 0.58, 0.52), (-0.12, 0.30, -0.18)),
        # Jagged chest slabs framing the recessed blazing furnace core
        ((-0.34, 0.36, 1.80), (0.44, 0.34, 0.46), (0.14, -0.22, 0.28)),
        ((0.34, 0.34, 1.78), (0.44, 0.34, 0.46), (0.14, 0.22, -0.28)),
        ((0.0, 0.28, 1.28), (0.60, 0.46, 0.42), (-0.10, 0.0, 0.0)),
        # Dorsal rock spine plates
        ((0.0, -0.34, 2.08), (0.58, 0.42, 0.48), (-0.32, 0.0, 0.0)),
        ((0.0, -0.36, 1.56), (0.54, 0.40, 0.46), (-0.18, 0.0, 0.0)),
        # Angular volcanic skull brow, cheekbones & heavy jaw!
        ((0.0, 0.34, 2.40), (0.42, 0.42, 0.24), (0.20, 0.0, 0.0)),
        ((-0.18, 0.36, 2.22), (0.18, 0.26, 0.20), (0.0, -0.22, 0.25)),
        ((0.18, 0.36, 2.22), (0.18, 0.26, 0.20), (0.0, 0.22, -0.25)),
        ((0.0, 0.38, 2.06), (0.34, 0.32, 0.16), (-0.15, 0.0, 0.0)),
    ]
    for pos, sz, rot in rock_specs:
        add_rock_slab(bm_rock, pos, sz, rot)
    # Deep recessed molten furnace core + heavy protruding granite chest ribs caging the magma!
    bm_ribs = bmesh.new()
    for ri in range(3):
        rz = 1.50 + ri * 0.16
        for side in (-1.0, 1.0):
            add_curved_tube(
                bm_ribs,
                [(side * 0.36, 0.34, rz), (side * 0.22, 0.52, rz + 0.03), (side * 0.06, 0.54, rz - 0.01)],
                [0.062, 0.048, 0.026], segs=8,
            )
    # Merge ribs right into rock_obj's bmesh before converting
    bmesh.ops.recalc_face_normals(bm_ribs, faces=bm_ribs.faces)
    tmp_r = bpy.data.meshes.new("_tmp_ribs")
    bm_ribs.to_mesh(tmp_r)
    bm_ribs.free()
    bm_rock.from_mesh(tmp_r)
    bpy.data.meshes.remove(tmp_r)

    rock_obj = bmesh_to_object(bm_rock, "slag_crag_boulders", subdiv_levels=0)

    # Bold protruding industrial steel I-beams, furnace cage rebar & toothed foundry gears!
    bm_steel = bmesh.new()
    # 3 bent dark foundry steel cage bars welded across the glowing furnace chest opening
    for bi in (-1, 0, 1):
        bx = bi * 0.11
        add_curved_tube(
            bm_steel,
            [(bx, 0.46, 1.38), (bx * 1.15, 0.56, 1.68), (bx * 0.9, 0.47, 1.96)],
            [0.024, 0.022, 0.020], segs=7, ridge_amp=0.12, ridge_freq=9.0,
        )
    # Two massive diagonal steel I-beams jutting out of both shoulders
    for sx, rx, ry in ((0.46, 0.32, 0.42), (-0.48, 0.26, -0.45)):
        add_bevel_box(bm_steel, (sx, -0.10, 2.42), (0.14, 0.18, 1.25), rot=(rx, ry, 0.12), bevel=0.010, segs=1)
        add_bevel_box(bm_steel, (sx, -0.10, 2.42), (0.24, 0.04, 1.25), rot=(rx, ry, 0.12), bevel=0.006, segs=1)
    # 8 protruding bent rebar rods
    rebar_specs = [
        ((-0.62, -0.06, 2.24), (-1.02, -0.32, 2.74)),
        ((-0.44, -0.18, 2.28), (-0.72, -0.58, 2.80)),
        ((-0.16, -0.28, 2.18), (-0.28, -0.76, 2.62)),
        ((0.18, -0.28, 2.16), (0.30, -0.76, 2.58)),
        ((0.64, -0.04, 2.22), (1.04, -0.28, 2.70)),
        ((-0.72, 0.16, 2.12), (-1.12, 0.28, 2.44)),
        ((0.62, 0.18, 1.72), (0.98, 0.36, 1.92)),
        ((-0.52, 0.24, 1.26), (-0.84, 0.44, 1.14)),
    ]
    for p0, p1 in rebar_specs:
        mid = Vector(p0).lerp(Vector(p1), 0.52) + Vector((0.0, -0.06, 0.09))
        add_curved_tube(bm_steel, [p0, mid, p1], [0.026, 0.022, 0.015], segs=6, ridge_amp=0.14, ridge_freq=10.0)
    # Two asymmetric broken industrial foundry gears embedded into upper-left shoulder & lower-right flank
    add_toothed_gear(bm_steel, (-0.54, 0.28, 2.16), radius=0.21, thickness=0.075, rot=(0.45, -0.52, 0.35), teeth=9)
    add_toothed_gear(bm_steel, (0.44, 0.38, 1.48), radius=0.17, thickness=0.068, rot=(-0.22, 0.48, -0.30), teeth=8)

    rebar_obj = bmesh_to_object(bm_steel, "slag_rebar_steel", subdiv_levels=0)
    return torso_obj, rock_obj, rebar_obj


def build_golem_arm(name: str, side: float, pivot):
    px, py, pz = pivot
    bm = bmesh.new()
    sh = Vector((px, py, pz))
    el = Vector((px + side * 0.24, py - 0.06, 1.26))
    fi = Vector((px + side * 0.22, py + 0.28, 0.62))
    # Craggy faceted boulder upper arm, elbow & colossal rock-crushing fist!
    add_rock_slab(bm, sh.lerp(el, 0.45), (0.42, 0.44, 0.64), (0.12, side * 0.22, 0.10))
    add_rock_slab(bm, el, (0.40, 0.42, 0.38), (-0.18, side * 0.14, 0.0))
    add_rock_slab(bm, el.lerp(fi, 0.52), (0.46, 0.50, 0.68), (0.42, side * 0.10, -side * 0.12))
    add_rock_slab(bm, fi + Vector((0.0, 0.10, -0.06)), (0.52, 0.56, 0.48), (0.18, 0.0, side * 0.15))
    # Thick rock fingers curling into a crushing gauntlet
    for ix in (-0.14, 0.0, 0.14):
        add_rock_slab(bm, fi + Vector((ix, 0.28, -0.20)), (0.14, 0.22, 0.26), (0.35, 0.0, 0.0))
    arm_obj = bmesh_to_object(bm, name, subdiv_levels=0, pivot_offset=pivot)

    bm_m = bmesh.new()
    add_bevel_box(bm_m, el.lerp(fi, 0.60) + Vector((side * 0.24, 0.12, 0.0)),
                  (0.14, 0.24, 0.74), rot=(0.35, side * 0.18, 0.0), bevel=0.012, segs=1)
    metal_obj = bmesh_to_object(bm_m, name + "_girder", subdiv_levels=0, pivot_offset=pivot)
    return arm_obj, metal_obj


def build_golem_leg(name: str, side: float, pivot):
    px, py, pz = pivot
    bm = bmesh.new()
    hip = Vector((px, py, pz))
    kn = Vector((px + side * 0.08, py + 0.10, 0.54))
    ft = Vector((px + side * 0.10, py + 0.08, 0.14))
    add_rock_slab(bm, hip.lerp(kn, 0.48), (0.44, 0.46, 0.56), (-0.12, side * 0.08, 0.0))
    add_rock_slab(bm, kn.lerp(ft, 0.52), (0.40, 0.42, 0.52), (0.08, 0.0, 0.0))
    add_rock_slab(bm, ft + Vector((0.0, 0.08, -0.02)), (0.48, 0.62, 0.24), (0.0, 0.0, 0.0))
    return bmesh_to_object(bm, name, subdiv_levels=0, pivot_offset=pivot)


def build_golem_core(core_p):
    bm = bmesh.new()
    # Irregular craggy volcanic magma core cluster tucked inside chest ribs (never a smooth oval!)
    add_rock_slab(bm, core_p + Vector((0.0, -0.04, 0.0)), (0.38, 0.24, 0.42), (0.15, 0.22, 0.10))
    add_rock_slab(bm, core_p + Vector((-0.08, -0.02, 0.08)), (0.24, 0.18, 0.24), (-0.25, 0.12, 0.35))
    add_rock_slab(bm, core_p + Vector((0.08, -0.02, -0.08)), (0.24, 0.18, 0.24), (0.20, -0.18, -0.20))
    # Fierce glowing magma eye slits + roaring lava furnace maw beneath brow
    for side in (-1.0, 1.0):
        add_ellipsoid_mesh(bm, (side * 0.095, 0.49, 2.26), (0.055, 0.032, 0.022),
                           rot=(0.0, side * 0.24, -side * 0.18), u_segs=10, v_segs=8)
    add_ellipsoid_mesh(bm, (0.0, 0.49, 2.15), (0.120, 0.040, 0.030), u_segs=12, v_segs=8)
    return bmesh_to_object(bm, "slag_furnace_core_glow", subdiv_levels=0, pivot_offset=core_p)


def main():
    out_path = parse_output_path("assets/models/mobs/slag_golem.glb")
    reset_scene(samples=16)

    mob_body = create_empty("mob_body", (0.0, 0.0, 0.0))
    sh_l = (-0.82, 0.04, 1.92)
    sh_r = (0.82, 0.04, 1.92)
    hip_l = (-0.42, -0.04, 0.96)
    hip_r = (0.42, -0.04, 0.96)
    core_p = Vector((0.0, 0.36, 1.68))

    limb_l = create_empty("limb_l", sh_l, parent=mob_body)
    limb_r = create_empty("limb_r", sh_r, parent=mob_body)
    leg_rl = create_empty("leg_rl", hip_l, parent=mob_body)
    leg_rr = create_empty("leg_rr", hip_r, parent=mob_body)
    weakpoint_glow = create_empty("weakpoint_glow", core_p, parent=mob_body)

    torso_obj, rock_obj, rebar_obj = build_golem_torso_and_rebar()
    al, alm = build_golem_arm("slag_arm_l", -1.0, sh_l)
    ar, arm = build_golem_arm("slag_arm_r", 1.0, sh_r)
    ll = build_golem_leg("slag_leg_l", -1.0, hip_l)
    lr = build_golem_leg("slag_leg_r", 1.0, hip_r)
    core_obj = build_golem_core(core_p)

    torso_obj.parent = mob_body
    rock_obj.parent = mob_body
    rebar_obj.parent = mob_body
    al.parent = limb_l
    alm.parent = limb_l
    ar.parent = limb_r
    arm.parent = limb_r
    ll.parent = leg_rl
    lr.parent = leg_rr
    core_obj.parent = weakpoint_glow
    bpy.context.view_layer.update()

    bake_atlas_pbr_maps(
        [torso_obj, rock_obj, al, ar, ll, lr], make_slag_granite_shader(), "slag_granite_mat",
        img_size=1024, metallic_val=0.14, bake_normal=True, bake_roughness=True,
        bake_emit=True, emit_strength=2.6,
    )
    bake_atlas_pbr_maps(
        [rebar_obj, alm, arm], make_rebar_steel_shader(), "slag_rebar_mat",
        img_size=512, metallic_val=0.84, bake_normal=True, bake_roughness=True,
    )
    core_obj.data.materials.append(make_glossy_detail_mat(
        "slag_core_glow_mat", (0.98, 0.12, 0.005, 1.0), roughness=0.22,
        emit_rgb=(1.0, 0.14, 0.005), emit_strength=3.6,
    ))

    all_objs = [torso_obj, rock_obj, rebar_obj, al, alm, ar, arm, ll, lr, core_obj]
    ground_and_export_glb(mob_body, all_objs, out_path, tag="build_slag_golem_glb")


if __name__ == "__main__":
    main()
