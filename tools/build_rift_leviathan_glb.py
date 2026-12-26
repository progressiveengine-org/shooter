# SPDX-License-Identifier: AGPL-3.0-only
"""
Blender 5.3.1 organic + hard-surface sculptor and Cycles 3-map PBR baker for
the flagship Deep Rift Raid Boss: `RIFT-LEVIATHAN`
(`assets/models/mobs/rift_leviathan.glb`).

Pass-2 Museum-Grade Kaiju Raid Boss (~3.8 m tall, ~4.6 m broad, <=45k tris):
  - Inspired directly by `concept_dungeon_floor5_tungsten_arena.jpg`:
  - Lean, menacing sinewy apex musculature armored in dark gunmetal-obsidian
    scorched basalt-tungsten overlapping carapace plates & curved dorsal spines,
  - Razor-thin glowing magenta-cyan antimatter fissures cutting across dark
    armor (90%+ blackened metallic rock, ZERO Dalmatian pattern!),
  - Towering horned predatory skull jutting forward with wide gaping fanged
    jaws, glowing violet-cyan plasma maw, and 6 piercing magenta eyes,
  - Blazing magenta-cyan dorsal reactor vents + open sternum antimatter core
    (`weakpoint_glow`),
  - Massive articulated slamming forelimbs (`limb_l`/`limb_r`) with triple
    wrecking claws + secondary thoracic grappling limbs + rear anchor legs.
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
    add_bevel_box,
    add_curved_tube,
    add_ellipsoid_mesh,
    bake_atlas_pbr_maps,
    bmesh_to_object,
    create_empty,
    ground_and_export_glb,
    make_glossy_detail_mat,
    parse_output_path,
    reset_scene,
)


def make_leviathan_carapace_shader():
    """Dark scorched basalt-tungsten biomech carapace with razor-thin magenta-cyan veins."""
    mat = bpy.data.materials.new("leviathan_carapace_proc")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = 3.2
    nt.links.new(geom.outputs["Position"], vor.inputs["Vector"])

    n_rock = nt.nodes.new("ShaderNodeTexNoise")
    n_rock.inputs["Scale"].default_value = 12.0
    n_rock.inputs["Detail"].default_value = 10.0
    n_rock.inputs["Roughness"].default_value = 0.72
    nt.links.new(geom.outputs["Position"], n_rock.inputs["Vector"])

    n_mask = nt.nodes.new("ShaderNodeTexNoise")
    n_mask.inputs["Scale"].default_value = 1.9
    n_mask.inputs["Detail"].default_value = 4.0
    nt.links.new(geom.outputs["Position"], n_mask.inputs["Vector"])

    # Dark scorched gunmetal-obsidian tungsten carapace (90% dark menacing metal/stone)
    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.22
    ramp.color_ramp.elements[0].color = (0.036, 0.040, 0.052, 1.0)
    e1 = ramp.color_ramp.elements.new(0.58)
    e1.color = (0.105, 0.115, 0.135, 1.0)
    ramp.color_ramp.elements[2].position = 0.88
    ramp.color_ramp.elements[2].color = (0.21, 0.20, 0.22, 1.0)
    nt.links.new(n_rock.outputs["Fac"], ramp.inputs["Fac"])

    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 4
    ao.inputs["Distance"].default_value = 0.55
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.58
    nt.links.new(ramp.outputs["Color"], ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.2
    r_map.inputs["From Max"].default_value = 0.8
    r_map.inputs["To Min"].default_value = 0.26
    r_map.inputs["To Max"].default_value = 0.72
    r_map.clamp = True
    nt.links.new(n_rock.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.62

    mix_h = nt.nodes.new("ShaderNodeMath")
    mix_h.operation = "MULTIPLY_ADD"
    mix_h.inputs[1].default_value = 0.75
    nt.links.new(vor.outputs["Distance"], mix_h.inputs[0])
    nt.links.new(n_rock.outputs["Fac"], mix_h.inputs[2])
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.68
    bump.inputs["Distance"].default_value = 0.036
    nt.links.new(mix_h.outputs["Value"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])

    # Razor-thin glowing magenta-cyan antimatter cracks (masked cleanly so armor stays dark!)
    em_ramp = nt.nodes.new("ShaderNodeValToRGB")
    em_ramp.color_ramp.elements[0].position = 0.0
    em_ramp.color_ramp.elements[0].color = (0.95, 0.14, 0.80, 1.0)
    e_em = em_ramp.color_ramp.elements.new(0.018)
    e_em.color = (0.10, 0.78, 1.0, 1.0)
    em_ramp.color_ramp.elements[2].position = 0.038
    em_ramp.color_ramp.elements[2].color = (0.0, 0.0, 0.0, 1.0)
    nt.links.new(vor.outputs["Distance"], em_ramp.inputs["Fac"])

    mask_rng = nt.nodes.new("ShaderNodeMapRange")
    mask_rng.inputs["From Min"].default_value = 0.44
    mask_rng.inputs["From Max"].default_value = 0.68
    mask_rng.clamp = True
    nt.links.new(n_mask.outputs["Fac"], mask_rng.inputs["Value"])

    mul_em = nt.nodes.new("ShaderNodeMix")
    mul_em.data_type = "RGBA"
    mul_em.blend_type = "MULTIPLY"
    mul_em.inputs["Factor"].default_value = 1.0
    nt.links.new(em_ramp.outputs["Color"], mul_em.inputs[6])
    nt.links.new(mask_rng.outputs["Result"], mul_em.inputs[7])
    nt.links.new(mul_em.outputs[2], bsdf.inputs["Emission Color"])
    bsdf.inputs["Emission Strength"].default_value = 2.4
    return mat


def build_leviathan_body():
    """Lean muscular hunched kaiju trunk + proud extended neck & skull + heavy tungsten armor plates."""
    sb = OrganicSculptBuilder("leviathan_body_mesh", resolution=0.042)
    # Calibrated lean apex-predator anatomy (zero bloated balloon!)
    sb.add_spine_chain(
        [
            (0.0, -1.45, 1.15),   # armored pelvis
            (0.0, -0.78, 1.48),   # sinewy waist
            (0.0, -0.05, 1.98),   # vaulted predator ribcage
            (0.0, 0.58,  2.42),   # towering shoulder yoke
            (0.0, 1.28,  2.52),   # powerful extended neck!
            (0.0, 1.88,  2.54),   # predatory armored kaiju skull!
        ],
        [0.34, 0.42, 0.58, 0.62, 0.40, 0.34],
        aspect_x=[0.95, 1.00, 1.15, 1.22, 0.96, 0.92],
        aspect_z=[0.90, 0.95, 1.04, 1.08, 0.92, 0.86],
    )
    # Sculpted muscular deltoid shoulder blocks & hip haunches
    sb.add_mirrored_ellipsoid((0.76, 0.54, 2.30), (0.34, 0.42, 0.38))
    sb.add_mirrored_ellipsoid((0.58, -1.08, 1.20), (0.30, 0.38, 0.34))
    # Armored sweeping counter-balance tail
    sb.add_spine_chain(
        [(0.0, -1.55, 1.08), (0.0, -2.35, 0.85), (0.0, -3.15, 0.95), (0.0, -3.75, 1.28)],
        [0.28, 0.22, 0.14, 0.06],
    )
    # Carve gaping oral cavern + recessed open sternum core cavity
    sb.add_ellipsoid((0.0, 2.18, 2.38), (0.28, 0.36, 0.22), negative=True)
    sb.add_ellipsoid((0.0, 0.78, 1.85), (0.26, 0.22, 0.30), negative=True)

    body_obj = sb.build_mesh(
        target_tris=7200, smooth_iters=2, voxel_size=0.042,
        fur_displace_strength=0.024, fur_noise_scale=0.14,
    )

    # BOLD overlapping scorched basalt-tungsten carapace plates, jagged dorsal spines & horned skull!
    bm = bmesh.new()
    # 7 towering jagged dorsal carapace plates + swept dorsal horns along the entire spine!
    for idx in range(7):
        t = idx / 6.0
        y = -1.40 + t * 2.85
        z = 1.56 + 1.48 * math.sin(t * math.pi * 0.72)
        w = 0.66 + 0.68 * math.sin(t * math.pi)
        add_bevel_box(bm, (0.0, y, z), (w, 0.56, 0.24), rot=(-0.28 + 0.42 * t, 0.0, 0.0),
                      bevel=0.032, taper_top=(0.70, 0.78), segs=2)
        # Tall jagged central dorsal crest horn!
        add_curved_tube(
            bm,
            [(0.0, y, z + 0.08), (0.0, y - 0.18, z + 0.46), (0.0, y - 0.38, z + 0.76)],
            [0.14, 0.085, 0.020], segs=7,
        )
        # Armored ribbed tungsten heat-sink vent housings framing each glowing dorsal reactor vent!
        for side in (-1.0, 1.0):
            add_bevel_box(bm, (side * (w * 0.44), y + 0.04, z - 0.14), (0.24, 0.30, 0.24),
                          rot=(-0.15, side * 0.42, 0.0), bevel=0.022, segs=1)
            add_curved_tube(
                bm,
                [(side * (w * 0.48), y, z + 0.04),
                 (side * (w * 0.66), y - 0.16, z + 0.36),
                 (side * (w * 0.78), y - 0.34, z + 0.60)],
                [0.11, 0.068, 0.018], segs=7,
            )

    # Articulated overlapping cervical neck armor plates bridging shoulders to horned skull!
    for ni in range(3):
        ny = 1.05 + ni * 0.30
        nz = 2.68 + ni * 0.05
        add_bevel_box(bm, (0.0, ny, nz), (0.72 - ni * 0.08, 0.34, 0.20),
                      rot=(0.14, 0.0, 0.0), bevel=0.026, taper_top=(0.76, 0.80), segs=2)
    # Jagged interlocking tungsten sternum rib-claws caging the recessed magenta chest core!
    for ci in range(4):
        cz = 1.60 + ci * 0.15
        for side in (-1.0, 1.0):
            add_curved_tube(
                bm,
                [(side * 0.44, 0.68, cz), (side * 0.28, 0.98, cz + 0.04), (side * 0.07, 1.02, cz - 0.01)],
                [0.068, 0.050, 0.022], segs=7,
            )

    # Horned armored kaiju skull crest, upper jaw snout, and gaping hinged lower jaw!
    add_bevel_box(bm, (0.0, 2.08, 2.74), (0.68, 0.92, 0.28), rot=(0.18, 0.0, 0.0),
                  bevel=0.036, taper_top=(0.72, 0.76), segs=2)
    add_bevel_box(bm, (0.0, 2.38, 2.58), (0.52, 0.64, 0.22), rot=(0.24, 0.0, 0.0),
                  bevel=0.028, taper_top=(0.68, 0.72), segs=2)
    # Heavy gaping lower jaw hinged wide open
    add_bevel_box(bm, (0.0, 2.18, 2.06), (0.48, 0.76, 0.18), rot=(-0.36, 0.0, 0.0),
                  bevel=0.026, taper_bot=(0.68, 0.75), segs=2)
    # Swept skull crown horns + split cheek mandibles + 10 dagger fangs!
    for side in (-1.0, 1.0):
        add_curved_tube(
            bm,
            [(side * 0.28, 1.90, 2.82), (side * 0.56, 1.52, 3.16), (side * 0.72, 1.08, 3.42)],
            [0.12, 0.075, 0.018], segs=8,
        )
        add_curved_tube(
            bm,
            [(side * 0.32, 2.06, 2.48), (side * 0.48, 2.54, 2.36), (side * 0.28, 2.82, 2.22)],
            [0.11, 0.078, 0.022], segs=8,
        )
        # Upper & lower razor fangs inside gaping maw
        for fi in range(5):
            fy = 2.08 + fi * 0.13
            fx = side * (0.24 - fi * 0.022)
            add_curved_tube(bm, [(fx, fy, 2.50), (fx * 0.92, fy + 0.03, 2.32)], [0.028, 0.006], segs=6)
            add_curved_tube(bm, [(fx * 0.88, fy - 0.02, 2.06), (fx * 0.85, fy + 0.02, 2.22)], [0.026, 0.006], segs=6)
        # Secondary lower thoracic mantis-like grappling limbs
        add_curved_tube(
            bm,
            [(side * 0.52, 0.24, 1.52), (side * 1.12, 0.68, 1.24), (side * 0.94, 1.38, 1.08)],
            [0.12, 0.085, 0.030], segs=8,
        )
        # Armored shoulder pauldrons & ribcage plates flanking the glowing chest core
        add_bevel_box(bm, (side * 0.92, 0.54, 2.52), (0.58, 0.72, 0.36),
                      rot=(0.15, side * 0.38, -side * 0.15), bevel=0.032, segs=2)
        for ri in range(3):
            add_curved_tube(
                bm,
                [(side * 0.66, 0.12 + ri * 0.18, 1.60 + ri * 0.20),
                 (side * 0.42, 0.62 + ri * 0.12, 1.62 + ri * 0.18),
                 (side * 0.26, 0.82 + ri * 0.08, 1.66 + ri * 0.16)],
                [0.08, 0.068, 0.045], segs=7,
            )

    # Tail wrecking-mace basalt spikes
    for ti in range(3):
        ty = -2.85 - ti * 0.36
        tz = 0.96 + ti * 0.14
        for side in (-1.0, 1.0):
            add_curved_tube(bm, [(side * 0.10, ty, tz), (side * 0.46, ty - 0.28, tz + 0.22)], [0.068, 0.014], segs=6)

    armor_obj = bmesh_to_object(bm, "leviathan_carapace_plates", subdiv_levels=0)
    return body_obj, armor_obj


def build_leviathan_forelimb(name: str, side: float, pivot):
    """Massive articulated slamming forelimb with armored tungsten gauntlet & triple wrecking claws."""
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.036)
    sh = Vector((px, py, pz))
    el = Vector((px + side * 0.54, py - 0.14, 1.48))
    wr = Vector((px + side * 0.38, py + 0.52, 0.58))
    kn = Vector((px + side * 0.36, py + 0.72, 0.22))
    sb.add_spine_chain([sh, el, wr, kn], [0.28, 0.24, 0.28, 0.26], aspect_x=1.05, aspect_z=1.0)
    limb_obj = sb.build_mesh(
        target_tris=3200, smooth_iters=2, voxel_size=0.034,
        fur_displace_strength=0.018, fur_noise_scale=0.12,
        pivot_offset=pivot,
    )

    bm = bmesh.new()
    # Heavy ribbed tungsten forearm crusher shield, biomech tendon cable & swept elbow horn
    add_bevel_box(bm, el.lerp(wr, 0.5) + Vector((side * 0.24, 0.14, 0.0)),
                  (0.32, 0.58, 0.86), rot=(0.28, side * 0.22, 0.0), bevel=0.028, segs=2)
    add_curved_tube(bm, [sh + Vector((side * 0.12, 0.16, -0.10)),
                         el + Vector((side * 0.34, 0.18, 0.04)),
                         wr + Vector((side * 0.22, 0.10, 0.18))], [0.055, 0.048, 0.040], segs=7)
    add_curved_tube(bm, [el + Vector((side * 0.18, -0.14, 0.12)),
                         el + Vector((side * 0.52, -0.68, 0.46))], [0.12, 0.022], segs=7)
    # 3 colossal ground-slamming wrecking claws grounded cleanly at Z = 0.000!
    for cx_off, cy_off in [(-0.22, 0.12), (0.0, 0.26), (0.22, 0.12)]:
        c0 = kn + Vector((cx_off, cy_off, 0.06))
        c1 = kn + Vector((cx_off * 1.18, cy_off + 0.32, -0.09))
        c2 = kn + Vector((cx_off * 1.24, cy_off + 0.52, -0.20))
        add_curved_tube(bm, [c0, c1, c2], [0.095, 0.068, 0.018], segs=7)
    armor_obj = bmesh_to_object(bm, name + "_armor", subdiv_levels=1, pivot_offset=pivot)
    return limb_obj, armor_obj


def build_leviathan_hindleg(name: str, side: float, pivot):
    px, py, pz = pivot
    sb = OrganicSculptBuilder(name, resolution=0.036)
    hip = Vector((px, py, pz))
    kn = Vector((px + side * 0.16, py + 0.26, 0.74))
    hk = Vector((px + side * 0.14, py - 0.18, 0.36))
    ft = Vector((px + side * 0.14, py + 0.08, 0.14))
    sb.add_spine_chain([hip, kn, hk, ft], [0.26, 0.21, 0.18, 0.22])
    for tx, ty in [(-0.14, 0.16), (0.0, 0.24), (0.14, 0.16)]:
        sb.add_ellipsoid((ft.x + tx, ft.y + ty, 0.09), (0.070, 0.12, 0.070))
    return sb.build_mesh(target_tris=2200, smooth_iters=2, voxel_size=0.034, pivot_offset=pivot)


def build_leviathan_weakpoints(core_pivot):
    """Dual-tone glowing magenta core/eyes/maw + electric cyan dorsal reactor vents."""
    bm_mag = bmesh.new()
    # Recessed exposed sternum antimatter-scar core nestled behind jagged sternum rib-claws
    add_ellipsoid_mesh(bm_mag, core_pivot + Vector((0.0, 0.02, 0.02)), (0.24, 0.14, 0.26), u_segs=16, v_segs=12)
    # Glowing plasma throat inside the gaping jaws!
    add_ellipsoid_mesh(bm_mag, (0.0, 2.20, 2.34), (0.17, 0.18, 0.11), u_segs=14, v_segs=10)
    # 6 fierce glowing hunter eyes arrayed prominently across the armored skull brow
    for ex, ey, ez, er in [
        (-0.22, 2.46, 2.68, 0.055), (0.22, 2.46, 2.68, 0.055),
        (-0.34, 2.32, 2.74, 0.044), (0.34, 2.32, 2.74, 0.044),
        (-0.42, 2.16, 2.78, 0.036), (0.42, 2.16, 2.78, 0.036),
    ]:
        add_ellipsoid_mesh(bm_mag, (ex, ey, ez), (er, er, er), u_segs=10, v_segs=8)
    wp_mag = bmesh_to_object(bm_mag, "leviathan_weakpoint_core", subdiv_levels=1, pivot_offset=core_pivot)

    bm_cyan = bmesh.new()
    # 5 pairs of dorsal glowing electric-cyan reactor vents framed cleanly inside heat-sink housings
    for idx in range(5):
        t = idx / 4.0
        y = -0.82 + t * 1.65
        z = 2.15 + 0.65 * math.sin(t * math.pi)
        for side in (-1.0, 1.0):
            add_ellipsoid_mesh(bm_cyan, (side * 0.45, y, z), (0.13, 0.16, 0.14), u_segs=10, v_segs=8)
    wp_cyan = bmesh_to_object(bm_cyan, "leviathan_dorsal_vents", subdiv_levels=1, pivot_offset=core_pivot)
    return wp_mag, wp_cyan


def main():
    out_path = parse_output_path("assets/models/mobs/rift_leviathan.glb")
    reset_scene(samples=16)

    mob_body = create_empty("mob_body", (0.0, 0.0, 0.0))
    sh_l = (-1.02, 0.56, 2.26)
    sh_r = (1.02, 0.56, 2.26)
    hip_l = (-0.64, -1.06, 1.18)
    hip_r = (0.64, -1.06, 1.18)
    core_p = Vector((0.0, 0.72, 1.85))

    limb_l = create_empty("limb_l", sh_l, parent=mob_body)
    limb_r = create_empty("limb_r", sh_r, parent=mob_body)
    leg_rl = create_empty("leg_rl", hip_l, parent=mob_body)
    leg_rr = create_empty("leg_rr", hip_r, parent=mob_body)
    weakpoint_glow = create_empty("weakpoint_glow", core_p, parent=mob_body)

    body_obj, armor_obj = build_leviathan_body()
    arm_l, arm_l_a = build_leviathan_forelimb("leviathan_arm_l", -1.0, sh_l)
    arm_r, arm_r_a = build_leviathan_forelimb("leviathan_arm_r", 1.0, sh_r)
    leg_l = build_leviathan_hindleg("leviathan_leg_l", -1.0, hip_l)
    leg_r = build_leviathan_hindleg("leviathan_leg_r", 1.0, hip_r)
    wp_mag, wp_cyan = build_leviathan_weakpoints(core_p)

    body_obj.parent = mob_body
    armor_obj.parent = mob_body
    arm_l.parent = limb_l
    arm_l_a.parent = limb_l
    arm_r.parent = limb_r
    arm_r_a.parent = limb_r
    leg_l.parent = leg_rl
    leg_r.parent = leg_rr
    wp_mag.parent = weakpoint_glow
    wp_cyan.parent = weakpoint_glow
    bpy.context.view_layer.update()

    cara_proc = make_leviathan_carapace_shader()
    bake_atlas_pbr_maps(
        [body_obj, armor_obj, arm_l, arm_l_a, arm_r, arm_r_a, leg_l, leg_r],
        cara_proc, "leviathan_carapace_mat", img_size=1024,
        metallic_val=0.62, bake_normal=True, bake_roughness=True,
        bake_emit=True, emit_strength=2.2,
    )
    wp_mat = make_glossy_detail_mat(
        "leviathan_weakpoint_glow_mat",
        (0.95, 0.03, 0.45, 1.0),
        roughness=0.10,
        metallic=0.12,
        emit_rgb=(0.98, 0.03, 0.48),
        emit_strength=2.9,
    )
    wp_mag.data.materials.append(wp_mat)

    cyan_mat = make_glossy_detail_mat(
        "leviathan_dorsal_cyan_glow_mat",
        (0.03, 0.78, 1.0, 1.0),
        roughness=0.10,
        metallic=0.12,
        emit_rgb=(0.04, 0.85, 1.0),
        emit_strength=3.2,
    )
    wp_cyan.data.materials.append(cyan_mat)

    all_objs = [body_obj, armor_obj, arm_l, arm_l_a, arm_r, arm_r_a, leg_l, leg_r, wp_mag, wp_cyan]
    ground_and_export_glb(mob_body, all_objs, out_path, tag="build_rift_leviathan_glb")


if __name__ == "__main__":
    main()
