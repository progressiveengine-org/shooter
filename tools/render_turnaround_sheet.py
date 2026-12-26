# SPDX-License-Identifier: AGPL-3.0-only
"""
Universal 4-angle Blender 5.3.1 Cycles studio turnaround renderer for QA inspection
of any exported GLB model (Front 3/4, Side Profile, Rear 3/4, Close-up Head/Hero).

Usage:
  blender --background --python tools/render_turnaround_sheet.py -- <model.glb> <out_sheet.png> [title]
"""

import json
import math
import os
import struct
import subprocess
import sys
import tempfile
import bpy
from mathutils import Vector


def inspect_glb_stats(glb_path: str) -> dict:
    data = open(glb_path, "rb").read()
    magic, version, length = struct.unpack_from("<4sII", data, 0)
    chunk_len, chunk_type = struct.unpack_from("<II", data, 12)
    j = json.loads(data[20:20 + chunk_len].decode("utf-8"))
    images = j.get("images", [])
    mats = j.get("materials", [])
    has_norm = any("normalTexture" in m for m in mats)
    has_mr = any("metallicRoughnessTexture" in m.get("pbrMetallicRoughness", {}) for m in mats)
    has_bc = any("baseColorTexture" in m.get("pbrMetallicRoughness", {}) for m in mats)
    return {
        "kb": len(data) / 1024.0,
        "images": len(images),
        "materials": len(mats),
        "has_bc": has_bc,
        "has_norm": has_norm,
        "has_mr": has_mr,
    }


def main():
    argv = sys.argv
    args = argv[argv.index("--") + 1:] if "--" in argv else []
    if len(args) < 2:
        print("Usage: blender -b -P render_turnaround_sheet.py -- <model.glb> <out.png> [title]")
        sys.exit(2)
    glb_path = os.path.abspath(args[0])
    out_png = os.path.abspath(args[1])
    title = args[2] if len(args) >= 3 else os.path.basename(glb_path)

    stats = inspect_glb_stats(glb_path)

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = 10
    scene.cycles.use_adaptive_sampling = True
    scene.cycles.use_denoising = True
    scene.cycles.max_bounces = 2
    scene.render.resolution_x = 560
    scene.render.resolution_y = 420
    scene.render.image_settings.file_format = "PNG"
    scene.view_settings.view_transform = "AgX"

    bpy.ops.import_scene.gltf(filepath=glb_path)
    bpy.context.view_layer.update()

    meshes = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    total_tris = sum(sum(max(0, len(p.vertices) - 2) for p in o.data.polygons) for o in meshes)

    min_v = Vector((1e9, 1e9, 1e9))
    max_v = Vector((-1e9, -1e9, -1e9))
    for o in meshes:
        mw = o.matrix_world
        for v in o.data.vertices:
            wp = mw @ v.co
            min_v.x, min_v.y, min_v.z = min(min_v.x, wp.x), min(min_v.y, wp.y), min(min_v.z, wp.z)
            max_v.x, max_v.y, max_v.z = max(max_v.x, wp.x), max(max_v.y, wp.y), max(max_v.z, wp.z)

    center = (min_v + max_v) * 0.5
    size = max_v - min_v
    radius = max(0.35, size.length * 0.55)

    # Dark studio backdrop + grounded shadow catcher floor
    world = bpy.data.worlds.new("StudioWorld")
    scene.world = world
    world.use_nodes = True
    bg = world.node_tree.nodes.get("Background")
    bg.inputs["Color"].default_value = (0.045, 0.055, 0.075, 1.0)
    bg.inputs["Strength"].default_value = 0.75

    bpy.ops.mesh.primitive_plane_add(size=radius * 12.0, location=(center.x, center.y, min_v.z - 0.001))
    floor = bpy.context.active_object
    fmat = bpy.data.materials.new("StudioFloor")
    fmat.use_nodes = True
    fbsdf = fmat.node_tree.nodes.get("Principled BSDF")
    fbsdf.inputs["Base Color"].default_value = (0.06, 0.07, 0.09, 1.0)
    fbsdf.inputs["Roughness"].default_value = 0.78
    floor.data.materials.append(fmat)

    # 3-point neutral studio lighting (key, cool fill, crisp rim)
    def add_area_light(name, loc, target, energy, color, sz):
        ld = bpy.data.lights.new(name, type="AREA")
        ld.energy = energy
        ld.color = color
        ld.size = sz
        lo = bpy.data.objects.new(name, ld)
        bpy.context.collection.objects.link(lo)
        lo.location = loc
        direction = (target - loc).normalized()
        lo.rotation_euler = direction.to_track_quat("-Z", "Y").to_euler()

    add_area_light("Key", center + Vector((radius * 2.2, radius * 2.4, radius * 2.0)), center,
                   energy=110.0 * radius * radius, color=(1.0, 0.96, 0.90), sz=radius * 1.4)
    add_area_light("Fill", center + Vector((-radius * 2.5, radius * 1.6, radius * 1.1)), center,
                   energy=42.0 * radius * radius, color=(0.74, 0.86, 1.0), sz=radius * 1.8)
    add_area_light("Rim", center + Vector((-radius * 0.9, -radius * 2.6, radius * 1.8)), center,
                   energy=85.0 * radius * radius, color=(0.82, 0.92, 1.0), sz=radius * 1.2)

    cam_data = bpy.data.cameras.new("Cam")
    cam_data.lens = 52.0
    cam = bpy.data.objects.new("Cam", cam_data)
    bpy.context.collection.objects.link(cam)
    scene.camera = cam

    # In Blender after glTF import, glTF -Z (front nose) maps back to Blender +Y!
    dist = radius * 2.55
    angles = [
        ("FRONT 3/4", center + Vector((dist * 0.62, dist * 0.78, dist * 0.30)), center),
        ("SIDE PROFILE", center + Vector((dist * 1.02, 0.0, dist * 0.14)), center),
        ("REAR 3/4", center + Vector((-dist * 0.68, -dist * 0.74, dist * 0.36)), center),
        ("HERO CLOSE-UP", center + Vector((-dist * 0.42, dist * 0.64, dist * 0.24)),
         Vector((center.x, max_v.y * 0.38 + center.y * 0.62, center.z + size.z * 0.14))),
    ]

    pbr_flags = f"BC:{'OK' if stats['has_bc'] else 'NO'} NORM:{'OK' if stats['has_norm'] else 'NO'} MR:{'OK' if stats['has_mr'] else 'NO'} imgs:{stats['images']}"
    hdr_line = f"{title}  |  {total_tris:,} tris  |  {stats['kb']:.0f} KiB  |  {pbr_flags}"
    sub_line = f"BBox W={size.x:.2f}m D={size.y:.2f}m H={size.z:.2f}m | Z=[{min_v.z:.3f}, {max_v.z:.3f}] | meshes={len(meshes)}"

    with tempfile.TemporaryDirectory() as td:
        panel_files = []
        for idx, (lbl, cam_pos, target) in enumerate(angles):
            cam.location = cam_pos
            direction = (target - cam_pos).normalized()
            cam.rotation_euler = direction.to_track_quat("-Z", "Y").to_euler()
            p = os.path.join(td, f"v{idx}.png")
            scene.render.filepath = p
            bpy.ops.render.render(write_still=True)
            panel_files.append((lbl, p))

        manifest_path = os.path.join(td, "sheet_meta.json")
        with open(manifest_path, "w", encoding="utf-8") as mf:
            json.dump({
                "out_png": out_png,
                "hdr_line": hdr_line,
                "sub_line": sub_line,
                "panels": panel_files,
            }, mf)

        stitch_code = "\n".join([
            "import json, os, sys",
            "from PIL import Image, ImageDraw, ImageFont",
            "m = json.load(open(sys.argv[1], 'r', encoding='utf-8'))",
            "PW, PH, GAP, HDR = 560, 420, 10, 62",
            "W, H = PW * 2 + GAP * 3, HDR + PH * 2 + GAP * 3",
            "sheet = Image.new('RGB', (W, H), (11, 15, 22))",
            "draw = ImageDraw.Draw(sheet)",
            "def gf(sz, b=True):",
            "    ps = ['/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf', '/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf'] if b else ['/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf', '/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf']",
            "    for p in ps:",
            "        if os.path.isfile(p):",
            "            return ImageFont.truetype(p, sz)",
            "    return ImageFont.load_default()",
            "draw.text((16, 10), m['hdr_line'], font=gf(20, True), fill=(244, 248, 255))",
            "draw.text((16, 38), m['sub_line'], font=gf(13, False), fill=(148, 163, 184))",
            "coords = [(GAP, HDR), (GAP * 2 + PW, HDR), (GAP, HDR + PH + GAP), (GAP * 2 + PW, HDR + PH + GAP)]",
            "fl = gf(14, True)",
            "for (lbl, p), (x, y) in zip(m['panels'], coords):",
            "    im = Image.open(p).convert('RGB')",
            "    sheet.paste(im, (x, y))",
            "    draw.rectangle([(x, y), (x + PW - 1, y + PH - 1)], outline=(52, 66, 88), width=2)",
            "    draw.rectangle([(x + 8, y + 8), (x + 158, y + 32)], fill=(10, 15, 24))",
            "    draw.text((x + 16, y + 12), lbl, font=fl, fill=(226, 232, 240))",
            "os.makedirs(os.path.dirname(m['out_png']), exist_ok=True)",
            "sheet.save(m['out_png'], 'PNG', optimize=True)",
        ])
        py_bin = "/usr/bin/python3" if os.path.isfile("/usr/bin/python3") else "python3"
        subprocess.run([py_bin, "-c", stitch_code, manifest_path], check=True)

    print(f"[turnaround] Saved {out_png} ({total_tris} tris, {stats['kb']:.1f} KiB, {pbr_flags}, Z_min={min_v.z:.3f})")


if __name__ == "__main__":
    main()
