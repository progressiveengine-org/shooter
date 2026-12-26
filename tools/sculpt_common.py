# SPDX-License-Identifier: AGPL-3.0-only
"""
Shared Blender 5.3.1 organic/hard-surface sculpting, anatomical metaball fusion,
Cycles 3-map PBR baking (BaseColor + Tangent Normal + Roughness + optional Emit),
grounding validation, and glTF 2.0 GLB export toolkit.
"""

import math
import os
import sys
import bmesh
import bpy
from mathutils import Euler, Matrix, Vector


def parse_output_path(default_rel_path: str) -> str:
    argv = sys.argv
    if "--" in argv:
        idx = argv.index("--")
        if idx + 1 < len(argv):
            return os.path.abspath(argv[idx + 1])
    return os.path.abspath(default_rel_path)


def reset_scene(samples: int = 16) -> None:
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = samples
    scene.cycles.use_adaptive_sampling = True
    scene.cycles.use_denoising = False
    scene.cycles.max_bounces = 2
    scene.cycles.diffuse_bounces = 1
    scene.cycles.glossy_bounces = 1


def create_empty(name: str, location=(0.0, 0.0, 0.0), parent=None):
    obj = bpy.data.objects.new(name, None)
    bpy.context.collection.objects.link(obj)
    obj.location = Vector(location)
    if parent is not None:
        obj.parent = parent
    return obj


# ---------------------------------------------------------------------------
# Organic Metaball -> Seamless Remeshed Sculpt Builder
# ---------------------------------------------------------------------------

class OrganicSculptBuilder:
    """
    Fuses dozens of anatomical metaball ellipses, capsules, and negative carving
    spheres into one continuous organic mesh (zero seams, zero boxy joints),
    then applies voxel remesh, smooth shading, optional organic relief, and
    clean decimation into the target WebGL triangle budget.
    """

    def __init__(self, name: str, resolution: float = 0.014, threshold: float = 0.6):
        self.name = name
        self.mball = bpy.data.metaballs.new(name + "_mb")
        self.mball.resolution = resolution
        self.mball.render_resolution = resolution
        self.mball.threshold = threshold
        self.obj = bpy.data.objects.new(name, self.mball)
        bpy.context.collection.objects.link(self.obj)

    def add_ball(self, pos, radius: float, stiffness: float = 2.0, negative: bool = False):
        el = self.mball.elements.new(type="BALL")
        el.co = Vector(pos)
        # Compensate Blender's metaball isosurface falloff (0.574x at threshold=0.6, stiffness=2.0)
        # so requested anatomical radii match true 1:1 sculpted world dimensions.
        cal = 1.18 if negative else 1.54
        el.radius = max(0.004, float(radius) * cal)
        el.stiffness = stiffness
        el.use_negative = negative
        return el

    def add_ellipsoid(self, pos, size_xyz, rot=(0.0, 0.0, 0.0), stiffness: float = 2.0, negative: bool = False):
        el = self.mball.elements.new(type="ELLIPSOID")
        el.co = Vector(pos)
        sx, sy, sz = size_xyz
        cal = 1.18 if negative else 1.52
        el.radius = 1.0
        el.size_x = max(0.004, float(sx) * cal)
        el.size_y = max(0.004, float(sy) * cal)
        el.size_z = max(0.004, float(sz) * cal)
        el.rotation = Euler(rot, "XYZ").to_quaternion()
        el.stiffness = stiffness
        el.use_negative = negative
        return el

    def add_capsule(self, p0, p1, r0: float, r1=None, steps: int = 0, stiffness: float = 2.0,
                    aspect_x: float = 1.0, aspect_z: float = 1.0, negative: bool = False):
        """Adds either a tapered chain of smooth ellipsoids or a uniform metaball capsule."""
        a = Vector(p0)
        b = Vector(p1)
        if r1 is None or abs(r0 - r1) < 1e-4 and aspect_x == 1.0 and aspect_z == 1.0 and steps == 0:
            mid = (a + b) * 0.5
            diff = b - a
            length = diff.length
            if length < 1e-5:
                return self.add_ball(mid, r0, stiffness=stiffness, negative=negative)
            cal = 1.16 if negative else 1.48
            el = self.mball.elements.new(type="CAPSULE")
            el.co = mid
            el.radius = max(0.004, float(r0) * cal)
            el.size_x = length * 0.5
            # Metaball CAPSULE runs along local X axis.
            quat = Vector((1.0, 0.0, 0.0)).rotation_difference(diff.normalized())
            el.rotation = quat
            el.stiffness = stiffness
            el.use_negative = negative
            return el

        r1_val = r0 if r1 is None else float(r1)
        dist = (b - a).length
        count = max(steps, max(3, int(dist / max(0.008, min(r0, r1_val) * 0.65)) + 1))
        diff = b - a
        quat = Vector((0.0, 1.0, 0.0)).rotation_difference(diff.normalized()) if dist > 1e-5 else Euler((0, 0, 0)).to_quaternion()
        cal = 1.15 if negative else 1.38
        for i in range(count):
            t = i / max(1, count - 1)
            pos = a.lerp(b, t)
            r = (r0 + (r1_val - r0) * t) * cal
            el = self.mball.elements.new(type="ELLIPSOID")
            el.co = pos
            el.radius = 1.0
            el.size_x = max(0.004, r * aspect_x)
            el.size_y = max(0.004, r * 1.05)
            el.size_z = max(0.004, r * aspect_z)
            el.rotation = quat
            el.stiffness = stiffness
            el.use_negative = negative
        return None

    def add_spine_chain(self, pts, radii, aspect_x=1.0, aspect_z=1.0, stiffness=2.0):
        """Smoothly lofts a continuous metaball spine through control points."""
        for i in range(len(pts) - 1):
            ax = aspect_x[i] if isinstance(aspect_x, (list, tuple)) else aspect_x
            az = aspect_z[i] if isinstance(aspect_z, (list, tuple)) else aspect_z
            self.add_capsule(pts[i], pts[i + 1], radii[i], radii[i + 1],
                             stiffness=stiffness, aspect_x=ax, aspect_z=az)

    def add_mirrored_ball(self, pos, radius: float, stiffness: float = 2.0, negative: bool = False):
        x, y, z = pos
        self.add_ball((x, y, z), radius, stiffness=stiffness, negative=negative)
        if abs(x) > 1e-5:
            self.add_ball((-x, y, z), radius, stiffness=stiffness, negative=negative)

    def add_mirrored_ellipsoid(self, pos, size_xyz, rot=(0.0, 0.0, 0.0), stiffness: float = 2.0, negative: bool = False):
        x, y, z = pos
        rx, ry, rz = rot
        self.add_ellipsoid((x, y, z), size_xyz, (rx, ry, rz), stiffness=stiffness, negative=negative)
        if abs(x) > 1e-5:
            self.add_ellipsoid((-x, y, z), size_xyz, (rx, -ry, -rz), stiffness=stiffness, negative=negative)

    def add_mirrored_capsule(self, p0, p1, r0: float, r1=None, stiffness: float = 2.0,
                             aspect_x: float = 1.0, aspect_z: float = 1.0, negative: bool = False):
        self.add_capsule(p0, p1, r0, r1, stiffness=stiffness, aspect_x=aspect_x, aspect_z=aspect_z, negative=negative)
        mp0 = (-p0[0], p0[1], p0[2])
        mp1 = (-p1[0], p1[1], p1[2])
        self.add_capsule(mp0, mp1, r0, r1, stiffness=stiffness, aspect_x=aspect_x, aspect_z=aspect_z, negative=negative)

    def build_mesh(self, target_tris: int = 7000, smooth_iters: int = 3,
                   smooth_factor: float = 0.45, voxel_size: float = 0.0,
                   fur_displace_strength: float = 0.0, fur_noise_scale: float = 0.045,
                   pivot_offset=(0.0, 0.0, 0.0)) -> bpy.types.Object:
        bpy.ops.object.select_all(action="DESELECT")
        bpy.context.view_layer.objects.active = self.obj
        self.obj.select_set(True)
        bpy.ops.object.convert(target="MESH")
        obj = bpy.context.active_object
        obj.name = self.name

        if voxel_size > 1e-4:
            rm = obj.modifiers.new("Remesh", "REMESH")
            rm.mode = "VOXEL"
            rm.voxel_size = voxel_size
            rm.use_smooth_shade = True
            bpy.ops.object.modifier_apply(modifier=rm.name)

        if smooth_iters > 0:
            sm = obj.modifiers.new("Smooth", "SMOOTH")
            sm.factor = smooth_factor
            sm.iterations = smooth_iters
            bpy.ops.object.modifier_apply(modifier=sm.name)

        if abs(fur_displace_strength) > 1e-5:
            tex = bpy.data.textures.new(self.name + "_fur_disp", type="CLOUDS")
            tex.noise_scale = fur_noise_scale
            tex.noise_depth = 3
            disp = obj.modifiers.new("FurDisplace", "DISPLACE")
            disp.texture = tex
            disp.strength = fur_displace_strength
            disp.mid_level = 0.5
            bpy.ops.object.modifier_apply(modifier=disp.name)

        cur_tris = count_mesh_tris(obj)
        if target_tris > 0 and cur_tris > target_tris * 1.06:
            dec = obj.modifiers.new("Decimate", "DECIMATE")
            dec.decimate_type = "COLLAPSE"
            dec.ratio = max(0.05, min(1.0, float(target_tris) / float(cur_tris)))
            dec.use_collapse_triangulate = True
            bpy.ops.object.modifier_apply(modifier=dec.name)

        # Shift mesh vertices relative to pivot_offset so object origin sits cleanly at pivot.
        px, py, pz = pivot_offset
        if abs(px) > 1e-6 or abs(py) > 1e-6 or abs(pz) > 1e-6:
            shift = Vector((-px, -py, -pz))
            for v in obj.data.vertices:
                v.co += shift
            obj.data.update()

        set_smooth(obj)
        obj.select_set(False)
        return obj


# ---------------------------------------------------------------------------
# BMesh Organic & Hard-Surface Detail Primitives
# ---------------------------------------------------------------------------

def _append_sub(bm, sub):
    bmesh.ops.recalc_face_normals(sub, faces=sub.faces)
    tmp = bpy.data.meshes.new("_tmp_sc")
    sub.to_mesh(tmp)
    sub.free()
    bm.from_mesh(tmp)
    bpy.data.meshes.remove(tmp)


def add_curved_tube(bm, pts, radii, segs: int = 10, cap_start: bool = True, cap_end: bool = True,
                    aspect_x: float = 1.0, aspect_y: float = 1.0, ridge_amp: float = 0.0, ridge_freq: float = 0.0):
    """Smooth curved anatomical horn, antler, tusk, tail, feather quill, or hydraulic hose."""
    n_pts = len(pts)
    if n_pts < 2:
        return
    vecs = [Vector(p) for p in pts]
    sub = bmesh.new()
    rings = []
    for i, pt in enumerate(vecs):
        if i == 0:
            tang = (vecs[1] - vecs[0]).normalized()
        elif i == n_pts - 1:
            tang = (vecs[-1] - vecs[-2]).normalized()
        else:
            tang = (vecs[i + 1] - vecs[i - 1]).normalized()
        if tang.length < 1e-6:
            tang = Vector((0.0, 0.0, 1.0))
        ref = Vector((1.0, 0.0, 0.0)) if abs(tang.x) < 0.85 else Vector((0.0, 1.0, 0.0))
        x_dir = ref.cross(tang).normalized()
        y_dir = tang.cross(x_dir).normalized()
        r = max(0.0015, float(radii[i]))
        if ridge_amp > 0.0 and ridge_freq > 0.0:
            t = i / max(1, n_pts - 1)
            r *= 1.0 + ridge_amp * math.sin(t * ridge_freq * 2.0 * math.pi)
        ring = []
        for j in range(segs):
            ang = (2.0 * math.pi * j) / segs
            pos = pt + (x_dir * (math.cos(ang) * aspect_x) + y_dir * (math.sin(ang) * aspect_y)) * r
            ring.append(sub.verts.new(pos))
        rings.append(ring)
    for i in range(n_pts - 1):
        ra = rings[i]
        rb = rings[i + 1]
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))
    if cap_start:
        v0 = sub.verts.new(vecs[0] - (vecs[1] - vecs[0]).normalized() * (radii[0] * 0.25))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((v0, rings[0][jn], rings[0][j]))
    if cap_end:
        v1 = sub.verts.new(vecs[-1] + (vecs[-1] - vecs[-2]).normalized() * (radii[-1] * 0.45))
        for j in range(segs):
            jn = (j + 1) % segs
            sub.faces.new((rings[-1][j], rings[-1][jn], v1))
    _append_sub(bm, sub)


def add_ellipsoid_mesh(bm, center, radii_xyz, rot=(0.0, 0.0, 0.0), u_segs: int = 14, v_segs: int = 10):
    sub = bmesh.new()
    bmesh.ops.create_uvsphere(sub, u_segments=u_segs, v_segments=v_segs, radius=1.0)
    rx, ry, rz = radii_xyz
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    for v in sub.verts:
        p = Vector((v.co.x * rx, v.co.y * ry, v.co.z * rz))
        v.co = (rm @ p) + c
    _append_sub(bm, sub)


def add_bevel_box(bm, center, size, rot=(0.0, 0.0, 0.0), bevel: float = 0.008,
                  taper_top=(1.0, 1.0), taper_bot=(1.0, 1.0), segs: int = 2):
    sub = bmesh.new()
    bmesh.ops.create_cube(sub, size=1.0)
    sx, sy, sz = size
    for v in sub.verts:
        tx, ty = taper_top if v.co.z > 0.0 else taper_bot
        v.co = Vector((v.co.x * sx * tx, v.co.y * sy * ty, v.co.z * sz))
    if bevel > 1e-4 and segs > 0:
        bmesh.ops.bevel(
            sub, geom=list(sub.edges),
            offset=min(bevel, min(sx, sy, sz) * 0.34),
            offset_type="OFFSET", segments=segs, profile=0.55,
            affect="EDGES", clamp_overlap=True,
        )
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(center)
    for v in sub.verts:
        v.co = (rm @ v.co) + c
    _append_sub(bm, sub)


def add_feather_blade(bm, base_pos, length: float, width: float, thickness: float,
                      rot=(0.0, 0.0, 0.0), arch: float = 0.04, segs: int = 6):
    """Creates a smooth arched 3D feather vane (rounded tip, central quill thickness)."""
    sub = bmesh.new()
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(base_pos)
    rings = []
    for i in range(segs + 1):
        t = i / segs
        y = t * length
        z_curve = arch * math.sin(t * math.pi)
        w = width * math.sin(max(0.08, min(0.96, t)) * math.pi) ** 0.65
        if i == 0:
            w = width * 0.25
        elif i == segs:
            w = width * 0.14
        th = thickness * (1.0 - 0.55 * t)
        pts = [
            Vector((-w * 0.5, y, z_curve)),
            Vector((0.0, y, z_curve + th * 0.5)),
            Vector((w * 0.5, y, z_curve)),
            Vector((0.0, y, z_curve - th * 0.5)),
        ]
        ring = [sub.verts.new((rm @ p) + c) for p in pts]
        rings.append(ring)
    for i in range(segs):
        ra, rb = rings[i], rings[i + 1]
        for j in range(4):
            jn = (j + 1) % 4
            sub.faces.new((ra[j], ra[jn], rb[jn], rb[j]))
    sub.faces.new(list(reversed(rings[0])))
    sub.faces.new(rings[-1])
    _append_sub(bm, sub)


def add_hollow_ear(bm, base_pos, height: float, width: float, depth: float,
                   rot=(0.0, 0.0, 0.0), tip_round: float = 0.25):
    """Creates an anatomically curved ear pinna with a real concave inner cavity."""
    sub = bmesh.new()
    rm = Euler(rot, "XYZ").to_matrix().to_4x4()
    c = Vector(base_pos)
    rows = 6
    cols = 6
    grid_out = []
    grid_in = []
    for r in range(rows):
        t = r / (rows - 1)
        z = t * height
        w_row = width * (math.sin(min(1.0, (t * 0.85 + 0.15)) * math.pi) ** (0.55 + tip_round * 0.4))
        w_row = max(width * (0.14 + tip_round * 0.22), w_row)
        d_row = depth * (1.0 - 0.55 * t)
        thick = max(0.003, depth * 0.24 * (1.0 - 0.45 * t))
        row_o = []
        row_i = []
        for k in range(cols):
            s = (k / (cols - 1)) * 2.0 - 1.0  # -1..+1
            x = s * w_row * 0.5
            cup = (1.0 - s * s) * d_row
            y_out = -cup - thick
            y_in = -cup * 0.55
            row_o.append(sub.verts.new((rm @ Vector((x, y_out, z))) + c))
            row_i.append(sub.verts.new((rm @ Vector((x, y_in, z))) + c))
        grid_out.append(row_o)
        grid_in.append(row_i)
    for r in range(rows - 1):
        for k in range(cols - 1):
            sub.faces.new((grid_out[r][k], grid_out[r][k + 1], grid_out[r + 1][k + 1], grid_out[r + 1][k]))
            sub.faces.new((grid_in[r][k + 1], grid_in[r][k], grid_in[r + 1][k], grid_in[r + 1][k + 1]))
    # Stitch rim edges cleanly
    for r in range(rows - 1):
        sub.faces.new((grid_out[r][0], grid_out[r + 1][0], grid_in[r + 1][0], grid_in[r][0]))
        sub.faces.new((grid_out[r + 1][-1], grid_out[r][-1], grid_in[r][-1], grid_in[r + 1][-1]))
    for k in range(cols - 1):
        sub.faces.new((grid_out[-1][k], grid_out[-1][k + 1], grid_in[-1][k + 1], grid_in[-1][k]))
        sub.faces.new((grid_out[0][k + 1], grid_out[0][k], grid_in[0][k], grid_in[0][k + 1]))
    _append_sub(bm, sub)


def bmesh_to_object(bm, name: str, subdiv_levels: int = 0, smooth: bool = True,
                    pivot_offset=(0.0, 0.0, 0.0)) -> bpy.types.Object:
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    px, py, pz = pivot_offset
    if abs(px) > 1e-6 or abs(py) > 1e-6 or abs(pz) > 1e-6:
        shift = Vector((-px, -py, -pz))
        for v in bm.verts:
            v.co += shift
    mesh = bpy.data.meshes.new(name + "_mesh")
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.collection.objects.link(obj)
    if subdiv_levels > 0:
        bpy.ops.object.select_all(action="DESELECT")
        bpy.context.view_layer.objects.active = obj
        obj.select_set(True)
        sd = obj.modifiers.new("Subsurf", "SUBSURF")
        sd.levels = subdiv_levels
        sd.render_levels = subdiv_levels
        bpy.ops.object.modifier_apply(modifier=sd.name)
        obj.select_set(False)
    if smooth:
        set_smooth(obj)
    return obj


def set_smooth(obj: bpy.types.Object) -> None:
    if obj.type != "MESH" or not obj.data:
        return
    obj.data.polygons.foreach_set("use_smooth", [True] * len(obj.data.polygons))
    obj.data.update()


def count_mesh_tris(obj: bpy.types.Object) -> int:
    if obj.type != "MESH" or not obj.data:
        return 0
    return sum(max(0, len(p.vertices) - 2) for p in obj.data.polygons)


# ---------------------------------------------------------------------------
# UV Unwrap + Full 3-Map Cycles PBR Baker (BaseColor + Normal + Roughness + Emit)
# ---------------------------------------------------------------------------

def smart_uv_unwrap(obj: bpy.types.Object, angle_limit_deg: float = 66.0, margin: float = 0.025) -> None:
    bpy.ops.object.select_all(action="DESELECT")
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)
    if not obj.data.uv_layers:
        obj.data.uv_layers.new(name="UVMap")
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.smart_project(
        angle_limit=math.radians(angle_limit_deg),
        island_margin=margin,
        correct_aspect=True,
        scale_to_bounds=True,
    )
    bpy.ops.object.mode_set(mode="OBJECT")
    obj.select_set(False)


def bake_pbr_maps(obj: bpy.types.Object, proc_mat: bpy.types.Material, final_mat_name: str,
                  img_size: int = 512, metallic_val: float = 0.0,
                  bake_normal: bool = True, bake_roughness: bool = True,
                  bake_emit: bool = False, emit_strength: float = 1.0,
                  alpha_mode: str = "OPAQUE", alpha_val: float = 1.0) -> bpy.types.Material:
    """
    Bakes procedural Cycles shader onto `obj` into embedded UV PBR textures:
      - Base Color (DIFFUSE, sRGB, >= 512x512)
      - Tangent-Space Normal Map (NORMAL, Non-Color, >= 512x512)
      - Roughness Map (ROUGHNESS, Non-Color, >= 512x512)
      - Optional Emission Map (EMIT, sRGB)
    Replaces `obj`'s material with a clean glTF-ready Principled BSDF.
    """
    if not obj.data.uv_layers:
        smart_uv_unwrap(obj)

    obj.data.materials.clear()
    obj.data.materials.append(proc_mat)

    nt = proc_mat.node_tree
    tex_node = nt.nodes.new("ShaderNodeTexImage")
    for n in nt.nodes:
        n.select = False
    tex_node.select = True
    nt.nodes.active = tex_node

    bpy.ops.object.select_all(action="DESELECT")
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)

    bake = bpy.context.scene.render.bake
    bake.margin = 6
    bake.use_pass_direct = False
    bake.use_pass_indirect = False
    bake.use_pass_color = True

    # 1) Base Color (DIFFUSE): 4 samples is noise-free with procedural + local AO
    bpy.context.scene.cycles.samples = 4
    img_alb = bpy.data.images.new(final_mat_name + "_albedo", width=img_size, height=img_size, alpha=False)
    img_alb.colorspace_settings.name = "sRGB"
    tex_node.image = img_alb
    bpy.ops.object.bake(type="DIFFUSE")
    img_alb.pack()

    # 2) Tangent-Space Normal Map (NORMAL): deterministic procedural bump needs only 1 sample!
    bpy.context.scene.cycles.samples = 1
    img_norm = None
    if bake_normal:
        img_norm = bpy.data.images.new(final_mat_name + "_normal", width=img_size, height=img_size, alpha=False)
        img_norm.colorspace_settings.name = "Non-Color"
        tex_node.image = img_norm
        bake.normal_space = "TANGENT"
        bpy.ops.object.bake(type="NORMAL")
        img_norm.pack()

    # 3) Roughness Map (ROUGHNESS): deterministic procedural roughness needs only 1 sample!
    img_rough = None
    if bake_roughness:
        img_rough = bpy.data.images.new(final_mat_name + "_roughness", width=img_size, height=img_size, alpha=False)
        img_rough.colorspace_settings.name = "Non-Color"
        tex_node.image = img_rough
        bpy.ops.object.bake(type="ROUGHNESS")
        img_rough.pack()

    # 4) Optional Emission Map (EMIT)
    img_emit = None
    if bake_emit:
        img_emit = bpy.data.images.new(final_mat_name + "_emit", width=img_size, height=img_size, alpha=False)
        img_emit.colorspace_settings.name = "sRGB"
        tex_node.image = img_emit
        bpy.ops.object.bake(type="EMIT")
        img_emit.pack()

    # Clean up temporary bake target node on procedural shader
    nt.nodes.remove(tex_node)

    # Assemble clean glTF-exportable Principled BSDF material
    final_mat = bpy.data.materials.new(final_mat_name)
    final_mat.use_nodes = True
    fnt = final_mat.node_tree
    fnt.nodes.clear()
    fout = fnt.nodes.new("ShaderNodeOutputMaterial")
    fbsdf = fnt.nodes.new("ShaderNodeBsdfPrincipled")
    fnt.links.new(fbsdf.outputs["BSDF"], fout.inputs["Surface"])

    t_alb = fnt.nodes.new("ShaderNodeTexImage")
    t_alb.image = img_alb
    fnt.links.new(t_alb.outputs["Color"], fbsdf.inputs["Base Color"])

    if img_norm is not None:
        t_n = fnt.nodes.new("ShaderNodeTexImage")
        t_n.image = img_norm
        nmap = fnt.nodes.new("ShaderNodeNormalMap")
        nmap.inputs["Strength"].default_value = 0.85
        fnt.links.new(t_n.outputs["Color"], nmap.inputs["Color"])
        fnt.links.new(nmap.outputs["Normal"], fbsdf.inputs["Normal"])

    if img_rough is not None:
        t_r = fnt.nodes.new("ShaderNodeTexImage")
        t_r.image = img_rough
        fnt.links.new(t_r.outputs["Color"], fbsdf.inputs["Roughness"])
    else:
        fbsdf.inputs["Roughness"].default_value = 0.72

    fbsdf.inputs["Metallic"].default_value = metallic_val
    fbsdf.inputs["Alpha"].default_value = alpha_val
    if alpha_mode == "BLEND":
        final_mat.surface_render_method = "BLENDED" if hasattr(final_mat, "surface_render_method") else "DITHERED"

    if img_emit is not None:
        t_e = fnt.nodes.new("ShaderNodeTexImage")
        t_e.image = img_emit
        fnt.links.new(t_e.outputs["Color"], fbsdf.inputs["Emission Color"])
        fbsdf.inputs["Emission Strength"].default_value = emit_strength
    else:
        fbsdf.inputs["Emission Strength"].default_value = 0.0

    obj.data.materials.clear()
    obj.data.materials.append(final_mat)
    obj.select_set(False)
    return final_mat


def bake_atlas_pbr_maps(objs, proc_mat: bpy.types.Material, final_mat_name: str,
                        img_size: int = 1024, metallic_val: float = 0.0,
                        bake_normal: bool = True, bake_roughness: bool = True,
                        bake_emit: bool = False, emit_strength: float = 1.0,
                        alpha_mode: str = "OPAQUE", alpha_val: float = 1.0) -> bpy.types.Material:
    """
    Packs multiple articulated meshes into ONE shared non-overlapping UV atlas
    (multi-object Edit Mode Smart UV Project) and bakes a single crisp high-res
    (>=512px / 1024px) Cycles PBR set (BaseColor + Normal + Roughness + optional
    Emit). Faster baking, zero seams, tiny WebGL GLB size, shared GPU material!
    """
    objs = [o for o in objs if o is not None and o.type == "MESH"]
    if not objs:
        return None

    bpy.ops.object.select_all(action="DESELECT")
    for o in objs:
        if not o.data.uv_layers:
            o.data.uv_layers.new(name="UVMap")
        o.data.materials.clear()
        o.data.materials.append(proc_mat)
        o.select_set(True)
    bpy.context.view_layer.objects.active = objs[0]

    # Multi-object Edit Mode UV pack so every part owns a disjoint region of the atlas!
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.smart_project(
        angle_limit=math.radians(66.0),
        island_margin=0.018,
        correct_aspect=True,
        scale_to_bounds=True,
    )
    bpy.ops.object.mode_set(mode="OBJECT")

    nt = proc_mat.node_tree
    tex_node = nt.nodes.new("ShaderNodeTexImage")
    for n in nt.nodes:
        n.select = False
    tex_node.select = True
    nt.nodes.active = tex_node

    bake = bpy.context.scene.render.bake
    bake.margin = 6
    bake.use_pass_direct = False
    bake.use_pass_indirect = False
    bake.use_pass_color = True
    bake.use_clear = True

    bpy.context.scene.cycles.samples = 4
    img_alb = bpy.data.images.new(final_mat_name + "_albedo", width=img_size, height=img_size, alpha=False)
    img_alb.colorspace_settings.name = "sRGB"
    tex_node.image = img_alb
    bpy.ops.object.bake(type="DIFFUSE")
    img_alb.pack()

    bpy.context.scene.cycles.samples = 1
    img_norm = None
    if bake_normal:
        img_norm = bpy.data.images.new(final_mat_name + "_normal", width=img_size, height=img_size, alpha=False)
        img_norm.colorspace_settings.name = "Non-Color"
        tex_node.image = img_norm
        bake.normal_space = "TANGENT"
        bpy.ops.object.bake(type="NORMAL")
        img_norm.pack()

    img_rough = None
    if bake_roughness:
        img_rough = bpy.data.images.new(final_mat_name + "_roughness", width=img_size, height=img_size, alpha=False)
        img_rough.colorspace_settings.name = "Non-Color"
        tex_node.image = img_rough
        bpy.ops.object.bake(type="ROUGHNESS")
        img_rough.pack()

    img_emit = None
    if bake_emit:
        img_emit = bpy.data.images.new(final_mat_name + "_emit", width=img_size, height=img_size, alpha=False)
        img_emit.colorspace_settings.name = "sRGB"
        tex_node.image = img_emit
        bpy.ops.object.bake(type="EMIT")
        img_emit.pack()

    nt.nodes.remove(tex_node)

    final_mat = bpy.data.materials.new(final_mat_name)
    final_mat.use_nodes = True
    fnt = final_mat.node_tree
    fnt.nodes.clear()
    fout = fnt.nodes.new("ShaderNodeOutputMaterial")
    fbsdf = fnt.nodes.new("ShaderNodeBsdfPrincipled")
    fnt.links.new(fbsdf.outputs["BSDF"], fout.inputs["Surface"])

    t_alb = fnt.nodes.new("ShaderNodeTexImage")
    t_alb.image = img_alb
    fnt.links.new(t_alb.outputs["Color"], fbsdf.inputs["Base Color"])

    if img_norm is not None:
        t_n = fnt.nodes.new("ShaderNodeTexImage")
        t_n.image = img_norm
        nmap = fnt.nodes.new("ShaderNodeNormalMap")
        nmap.inputs["Strength"].default_value = 0.85
        fnt.links.new(t_n.outputs["Color"], nmap.inputs["Color"])
        fnt.links.new(nmap.outputs["Normal"], fbsdf.inputs["Normal"])

    if img_rough is not None:
        t_r = fnt.nodes.new("ShaderNodeTexImage")
        t_r.image = img_rough
        fnt.links.new(t_r.outputs["Color"], fbsdf.inputs["Roughness"])
    else:
        fbsdf.inputs["Roughness"].default_value = 0.72

    fbsdf.inputs["Metallic"].default_value = metallic_val
    fbsdf.inputs["Alpha"].default_value = alpha_val
    if alpha_mode == "BLEND":
        final_mat.surface_render_method = "BLENDED" if hasattr(final_mat, "surface_render_method") else "DITHERED"

    if img_emit is not None:
        t_e = fnt.nodes.new("ShaderNodeTexImage")
        t_e.image = img_emit
        fnt.links.new(t_e.outputs["Color"], fbsdf.inputs["Emission Color"])
        fbsdf.inputs["Emission Strength"].default_value = emit_strength
    else:
        fbsdf.inputs["Emission Strength"].default_value = 0.0

    for o in objs:
        o.data.materials.clear()
        o.data.materials.append(final_mat)
        o.select_set(False)
    return final_mat


def make_organic_fur_shader(
    name: str,
    primary_rgb=(0.30, 0.28, 0.25),
    belly_rgb=(0.68, 0.64, 0.56),
    dorsal_rgb=(0.14, 0.13, 0.12),
    accent_rgb=None,
    z_belly: float = 0.35,
    z_dorsal: float = 0.72,
    fur_scale: float = 32.0,
    fur_stretch_y: float = 4.5,
    bump_strength: float = 0.42,
    rough_base: float = 0.82,
    rough_var: float = 0.14,
    ao_darkness: float = 0.38,
    mud_z_max: float = 0.0,
    mud_rgb=(0.14, 0.10, 0.07),
    metallic: float = 0.0,
    emit_rgb=None,
    emit_z_range=None,
) -> bpy.types.Material:
    """
    Rich 3D anatomical procedural fur/hide shader with:
      - Vertical countershading (pale belly -> grizzled flank -> dark dorsal stripe),
      - Anisotropic directional fur-strand noise + Voronoi clump variation,
      - Real Ambient Occlusion crevice darkening,
      - Optional lower-leg/snout mud splatter,
      - Fine directional Bump normal relief & micro-varied roughness.
    """
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    # World-space coordinates so connected limbs & torso share seamless countershading!
    texcoord = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(geom.outputs["Position"], sep.inputs["Vector"])

    # Anisotropic fur coordinates (stretched along Y / spine direction)
    mapping = nt.nodes.new("ShaderNodeMapping")
    mapping.inputs["Scale"].default_value = (fur_scale, fur_scale / max(0.5, fur_stretch_y), fur_scale)
    nt.links.new(geom.outputs["Position"], mapping.inputs["Vector"])

    n_fine = nt.nodes.new("ShaderNodeTexNoise")
    n_fine.inputs["Scale"].default_value = 1.6
    n_fine.inputs["Detail"].default_value = 10.0
    n_fine.inputs["Roughness"].default_value = 0.68
    nt.links.new(mapping.outputs["Vector"], n_fine.inputs["Vector"])

    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 6.5
    n_macro.inputs["Detail"].default_value = 5.0
    n_macro.inputs["Roughness"].default_value = 0.55
    nt.links.new(geom.outputs["Position"], n_macro.inputs["Vector"])

    # Vertical countershading ramp: belly -> flank -> dorsal
    map_z = nt.nodes.new("ShaderNodeMapRange")
    map_z.inputs["From Min"].default_value = z_belly
    map_z.inputs["From Max"].default_value = z_dorsal
    map_z.clamp = True
    nt.links.new(sep.outputs["Z"], map_z.inputs["Value"])

    # Modulate vertical gradient organically with macro noise so fur transitions aren't flat lines
    mix_z_noise = nt.nodes.new("ShaderNodeMath")
    mix_z_noise.operation = "ADD"
    scale_n = nt.nodes.new("ShaderNodeMath")
    scale_n.operation = "MULTIPLY"
    scale_n.inputs[1].default_value = 0.28
    sub_n = nt.nodes.new("ShaderNodeMath")
    sub_n.operation = "SUBTRACT"
    sub_n.inputs[1].default_value = 0.5
    nt.links.new(n_macro.outputs["Fac"], sub_n.inputs[0])
    nt.links.new(sub_n.outputs["Value"], scale_n.inputs[0])
    nt.links.new(map_z.outputs["Result"], mix_z_noise.inputs[0])
    nt.links.new(scale_n.outputs["Value"], mix_z_noise.inputs[1])

    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.08
    ramp.color_ramp.elements[0].color = (*belly_rgb, 1.0)
    e_mid = ramp.color_ramp.elements.new(0.46)
    e_mid.color = (*primary_rgb, 1.0)
    ramp.color_ramp.elements[2].position = 0.86
    ramp.color_ramp.elements[2].color = (*dorsal_rgb, 1.0)
    nt.links.new(mix_z_noise.outputs["Value"], ramp.inputs["Fac"])

    # Blend grizzled hair-strand highlights/shadows on top
    strand_ramp = nt.nodes.new("ShaderNodeValToRGB")
    strand_ramp.color_ramp.elements[0].position = 0.25
    strand_ramp.color_ramp.elements[0].color = (0.62, 0.60, 0.58, 1.0)
    strand_ramp.color_ramp.elements[1].position = 0.78
    strand_ramp.color_ramp.elements[1].color = (1.26, 1.24, 1.20, 1.0)
    nt.links.new(n_fine.outputs["Fac"], strand_ramp.inputs["Fac"])

    mul_strand = nt.nodes.new("ShaderNodeMix")
    mul_strand.data_type = "RGBA"
    mul_strand.blend_type = "MULTIPLY"
    mul_strand.inputs["Factor"].default_value = 0.72
    nt.links.new(ramp.outputs["Color"], mul_strand.inputs[6])
    nt.links.new(strand_ramp.outputs["Color"], mul_strand.inputs[7])
    cur_color = mul_strand.outputs[2]

    # Optional accent mottle
    if accent_rgb is not None:
        acc_ramp = nt.nodes.new("ShaderNodeValToRGB")
        acc_ramp.color_ramp.elements[0].position = 0.56
        acc_ramp.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
        acc_ramp.color_ramp.elements[1].position = 0.74
        acc_ramp.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
        nt.links.new(n_macro.outputs["Fac"], acc_ramp.inputs["Fac"])
        mix_acc = nt.nodes.new("ShaderNodeMix")
        mix_acc.data_type = "RGBA"
        mix_acc.inputs[7].default_value = (*accent_rgb, 1.0)
        nt.links.new(acc_ramp.outputs["Color"], mix_acc.inputs["Factor"])
        nt.links.new(cur_color, mix_acc.inputs[6])
        cur_color = mix_acc.outputs[2]

    # Optional lower-leg mud/dirt weathering
    if mud_z_max > 0.0:
        mud_rng = nt.nodes.new("ShaderNodeMapRange")
        mud_rng.inputs["From Min"].default_value = mud_z_max
        mud_rng.inputs["From Max"].default_value = 0.0
        mud_rng.clamp = True
        nt.links.new(sep.outputs["Z"], mud_rng.inputs["Value"])
        mix_mud = nt.nodes.new("ShaderNodeMix")
        mix_mud.data_type = "RGBA"
        mix_mud.inputs[7].default_value = (*mud_rgb, 1.0)
        nt.links.new(mud_rng.outputs["Result"], mix_mud.inputs["Factor"])
        nt.links.new(cur_color, mix_mud.inputs[6])
        cur_color = mix_mud.outputs[2]

    # Ambient Occlusion crevice shading baked right into albedo!
    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 4
    ao.inputs["Distance"].default_value = 0.18
    ao.only_local = True
    ao_mix = nt.nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = ao_darkness
    nt.links.new(cur_color, ao_mix.inputs[6])
    nt.links.new(ao.outputs["Color"], ao_mix.inputs[7])
    nt.links.new(ao_mix.outputs[2], bsdf.inputs["Base Color"])

    # Roughness variation from fur/macro noise
    r_map = nt.nodes.new("ShaderNodeMapRange")
    r_map.inputs["From Min"].default_value = 0.25
    r_map.inputs["From Max"].default_value = 0.78
    r_map.inputs["To Min"].default_value = max(0.08, rough_base - rough_var)
    r_map.inputs["To Max"].default_value = min(0.98, rough_base + rough_var)
    r_map.clamp = True
    nt.links.new(n_fine.outputs["Fac"], r_map.inputs["Value"])
    nt.links.new(r_map.outputs["Result"], bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = metallic

    # Multi-scale Bump normal relief
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = bump_strength
    bump.inputs["Distance"].default_value = 0.012
    nt.links.new(n_fine.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])

    if emit_rgb is not None:
        bsdf.inputs["Emission Color"].default_value = (*emit_rgb, 1.0)
        bsdf.inputs["Emission Strength"].default_value = 1.0

    return mat


def make_glossy_detail_mat(name: str, base_rgba, roughness: float = 0.18,
                           metallic: float = 0.0, emit_rgb=None, emit_strength: float = 0.0,
                           alpha: float = 1.0) -> bpy.types.Material:
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    bsdf.inputs["Base Color"].default_value = base_rgba
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = metallic
    bsdf.inputs["Alpha"].default_value = alpha
    if emit_rgb is not None and emit_strength > 0.0:
        bsdf.inputs["Emission Color"].default_value = (*emit_rgb, 1.0)
        bsdf.inputs["Emission Strength"].default_value = emit_strength
    return mat


def ground_and_export_glb(root_obj, all_mesh_objs, out_path: str, tag: str = "sculpt",
                          auto_ground: bool = True, expected_max_h: float = 0.0):
    """
    Verifies world bounding box, optionally shifts root_obj so lowest vertex sits
    at Z = 0.000, validates every mesh, prints exact tri/bound metrics, and
    exports a clean glTF 2.0 Y-up GLB with embedded PBR textures.
    """
    bpy.context.view_layer.update()
    min_z = 1e9
    max_z = -1e9
    min_x, max_x = 1e9, -1e9
    min_y, max_y = 1e9, -1e9
    total_tris = 0

    for o in all_mesh_objs:
        o.data.validate(verbose=False)
        tris = count_mesh_tris(o)
        total_tris += tris
        mw = o.matrix_world
        for v in o.data.vertices:
            wp = mw @ v.co
            min_x = min(min_x, wp.x)
            max_x = max(max_x, wp.x)
            min_y = min(min_y, wp.y)
            max_y = max(max_y, wp.y)
            min_z = min(min_z, wp.z)
            max_z = max(max_z, wp.z)

    if auto_ground and abs(min_z) > 1e-4 and min_z < 1e8:
        dz = -min_z
        root_obj.location.z += dz
        bpy.context.view_layer.update()
        min_z += dz
        max_z += dz

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    bpy.ops.object.select_all(action="SELECT")
    bpy.ops.export_scene.gltf(
        filepath=out_path,
        export_format="GLB",
        use_selection=True,
        export_yup=True,
        export_apply=False,
        export_texcoords=True,
        export_normals=True,
        export_tangents=True,
        export_materials="EXPORT",
        export_image_format="JPEG",
        export_image_quality=84,
        export_draco_mesh_compression_enable=False,
    )
    sz = os.path.getsize(out_path)
    print(
        f"[{tag}] Exported {out_path} | tris={total_tris} | size={sz/1024.0:.1f} KiB | "
        f"X=[{min_x:.3f},{max_x:.3f}] Y=[{min_y:.3f},{max_y:.3f}] Z=[{min_z:.3f},{max_z:.3f}] "
        f"(H={max_z-min_z:.3f}m)"
    )
    return total_tris, (min_x, max_x, min_y, max_y, min_z, max_z), sz
