# SPDX-License-Identifier: AGPL-3.0-only
"""
Phase 3 Poly Haven CC0 Subterranean / Industrial / Cave Dungeon-Only Prop Kit
Importer, Blender Decimator, Texture Compressor (<=512px EXIF-free, <=350KB/GLB),
and THIRD_PARTY_CC0_POLYHAVEN.md Attribution Generator.

EXPLICIT SCOPE BOUNDARY:
  Fetches ONLY subterranean, rock/cave, industrial pipe/electrical, military
  stash, lighting, and tactical gear CC0 GLBs from the curated manifest (NO city
  facades, NO urban buildings, NO overworld maps).

Usage:
  python3 tools/import_polyhaven_dungeon_pack.py \
      --manifest /home/user/.gemini/antigravity/brain/4671f3e9-07cf-4c7a-9bbe-b49cb8861854/scratch/polyhaven_curated_manifest.json \
      --out-dir assets/models/dungeon_props \
      --attribution THIRD_PARTY_CC0_POLYHAVEN.md
"""

import argparse
import concurrent.futures
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unicodedata
import urllib.request
from pathlib import Path
from PIL import Image

# Curated node-name keep filters for multi-variation Poly Haven kit scenes so each
# exported GLB is a clean, game-ready dungeon prop (no floating exploded spare parts
# or duplicate alternate variants).
HERO_NODE_KEEP_PREFIXES = {
    "flood_lights": ["flood_lights_standing_double_a_"],
    "industrial_caged_sconce": ["industrial_caged_sconce_a"],
    "service_pistol": [
        "service_pistol_pistol_a",
        "service_pistol_slide_a",
        "service_pistol_hammer_a",
        "service_pistol_trigger_a",
        "service_pistol_magazine_loaded",
        "service_pistol_bullet",
    ],
    "modular_chainlink_fence": [
        "modular_chainlink_fence",
        "modular_chainlink_fence_door_",
    ],
    "modular_airduct_circular_01": [
        "modular_airduct_circular_triple",
        "modular_airduct_circular_double",
        "modular_airduct_circular_fan",
        "modular_airduct_circular_brace",
    ],
    "modular_airduct_rectangular_01": [
        "modular_airduct_rectangular_01_tripple_01",
        "modular_airduct_rectangular_01_double_01",
        "modular_airduct_rectangular_01_bend_01",
        "modular_airduct_rectangular_01_vent_01",
        "modular_airduct_rectangular_01_brace_01",
    ],
    "modular_pipes": [
        "pipe_200cm_metal",
        "pipe_100cm_metal",
        "pipe_chamber_large_metal",
        "pipe_valve_large_metal",
        "pipe_junction_t_metal",
        "pipe_turn_long_metal",
        "pipe_support_double_metal",
    ],
    "modular_industrial_pipes_01": [
        "modular_industrial_pipes_01_pipe01",
        "modular_industrial_pipes_01_pipe02",
        "modular_industrial_pipes_01_pipe03",
        "modular_industrial_pipes_01_pipe04",
        "modular_industrial_pipes_01_pipe06",
        "modular_industrial_pipes_01_pipe08",
    ],
    "modular_electric_cables": [
        "cable_switch",
        "cable_box_4way",
        "cable_plug_4x",
        "cable_straight_long",
        "cable_turn_long",
    ],
}

USER_AGENT = "BaunatalZoneShooter-CC0-DungeonKit/1.0 (+https://github.com/progressiveengine-org/shooter)"

# Strict curated subterranean / industrial / cave / tactical gear whitelist.
DUNGEON_ONLY_ASSET_IDS = [
    # Cave / Rift granite & basalt formations
    "rock_face_01",
    "rock_face_02",
    "mountainside",
    "boulder_01",
    "moon_rock_01",
    "moon_rock_02",
    "moon_rock_03",
    "moon_rock_04",
    "moon_rock_05",
    "moon_rock_06",
    "moon_rock_07",
    "rock_07",
    "rock_09",
    # Subterranean industrial infrastructure & utilities
    "modular_industrial_pipes_01",
    "modular_pipes",
    "modular_airduct_rectangular_01",
    "modular_airduct_circular_01",
    "modular_electric_cables",
    "overhead_crane",
    "power_box_01",
    "utility_box_01",
    "utility_box_02",
    "portable_generator",
    # Industrial lighting fixtures
    "flood_lights",
    "caged_hanging_light",
    "hanging_industrial_lamp",
    "industrial_caged_sconce",
    # Barricades, containment & drums
    "concrete_road_barrier",
    "concrete_road_barrier_02",
    "modular_chainlink_fence",
    "Barrel_01",
    "Barrel_02",
    "barrel_03",
    "propane_tank",
    "barrel_stove",
    # Loot caches, ladders & tactical expedition gear
    "ammo_box",
    "old_military_crate",
    "medical_box",
    "metal_jerrycan",
    "worn_metal_rack",
    "wooden_ladder",
    "old_gas_mask",
    "bolt_action_rifle_7_62",
    "service_pistol",
    "vintage_radio_transceiver",
    "metal_detector",
    "pocket_watch",
    "vintage_pocket_watch",
]

BLENDER_OPTIMIZE_SCRIPT = r"""
import math, os, sys, bpy
from mathutils import Vector

argv = sys.argv
args = argv[argv.index("--") + 1:]
in_gltf = os.path.abspath(args[0])
out_glb = os.path.abspath(args[1])
max_tris = int(args[2])
max_tex = int(args[3])
jpeg_q = int(args[4])
keep_spec = args[5] if len(args) > 5 else ""
asset_tag = args[6] if len(args) > 6 else ""

bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=in_gltf)
bpy.context.view_layer.update()

# Optional node filtering for multi-variant kit scenes (removes exploded/duplicate clutter)
if keep_spec:
    tokens = [t for t in keep_spec.split("|") if t]
    for o in list(bpy.context.scene.objects):
        if o.type != "MESH":
            continue
        oname = o.name
        matched = False
        for tok in tokens:
            if tok.startswith("_"):
                if oname.endswith(tok):
                    matched = True
            elif tok.endswith("_"):
                if oname.startswith(tok):
                    matched = True
            else:
                if oname == tok or oname.startswith(tok + "."):
                    matched = True
        if not matched:
            bpy.data.objects.remove(o, do_unlink=True)
    bpy.context.view_layer.update()

# Snap selected modular kit pieces into cohesive, ready-to-place bunker assemblies!
def obj_center_world(o):
    mw = o.matrix_world
    pts = [mw @ v.co for v in o.data.vertices]
    mn = Vector((min(p.x for p in pts), min(p.y for p in pts), min(p.z for p in pts)))
    mx = Vector((max(p.x for p in pts), max(p.y for p in pts), max(p.z for p in pts)))
    return (mn + mx) * 0.5, mn, mx

def move_obj_center_to(o, target):
    if o is None:
        return
    c, _, _ = obj_center_world(o)
    o.location += Vector(target) - c
    bpy.context.view_layer.update()

def find_mesh_by_prefix(prefix):
    for o in bpy.context.scene.objects:
        if o.type == "MESH" and (o.name == prefix or o.name.startswith(prefix + ".")):
            return o
    return None

if asset_tag == "modular_chainlink_fence":
    # Snap single crisp wire fence panel flush to left side of security gate frame (no black double-panel)
    panel = find_mesh_by_prefix("modular_chainlink_fence")
    frame = find_mesh_by_prefix("modular_chainlink_fence_door_frame")
    if panel is not None and frame is not None:
        _, f_mn, f_mx = obj_center_world(frame)
        p_c, p_mn, p_mx = obj_center_world(panel)
        p_w = p_mx.x - p_mn.x
        target_x = f_mn.x - p_w * 0.5 + 0.04
        panel.location.x += target_x - p_c.x
        bpy.context.view_layer.update()
elif asset_tag == "modular_airduct_circular_01":
    move_obj_center_to(find_mesh_by_prefix("modular_airduct_circular_triple"), (0.0, -0.46, 0.27))
    move_obj_center_to(find_mesh_by_prefix("modular_airduct_circular_double"), (0.0, 0.70, 0.27))
    move_obj_center_to(find_mesh_by_prefix("modular_airduct_circular_fan"), (0.0, 1.24, 0.27))
    move_obj_center_to(find_mesh_by_prefix("modular_airduct_circular_brace"), (0.0, 0.22, 0.44))
elif asset_tag == "modular_airduct_rectangular_01":
    move_obj_center_to(find_mesh_by_prefix("modular_airduct_rectangular_01_tripple_01"), (0.0, -0.60, 0.26))
    move_obj_center_to(find_mesh_by_prefix("modular_airduct_rectangular_01_double_01"), (0.0, 0.88, 0.26))
    move_obj_center_to(find_mesh_by_prefix("modular_airduct_rectangular_01_bend_01"), (0.0, 1.76, 0.31))
    move_obj_center_to(find_mesh_by_prefix("modular_airduct_rectangular_01_vent_01"), (0.0, -1.52, 0.26))
    move_obj_center_to(find_mesh_by_prefix("modular_airduct_rectangular_01_brace_01"), (0.0, 0.28, 0.50))
elif asset_tag == "modular_pipes":
    move_obj_center_to(find_mesh_by_prefix("pipe_200cm_metal"), (-0.18, 0.0, 1.00))
    move_obj_center_to(find_mesh_by_prefix("pipe_100cm_metal"), (0.18, 0.0, 0.50))
    move_obj_center_to(find_mesh_by_prefix("pipe_chamber_large_metal"), (0.18, 0.0, 1.28))
    move_obj_center_to(find_mesh_by_prefix("pipe_valve_large_metal"), (-0.18, 0.08, 1.15))
    move_obj_center_to(find_mesh_by_prefix("pipe_junction_t_metal"), (0.0, 0.0, 0.96))
    move_obj_center_to(find_mesh_by_prefix("pipe_turn_long_metal"), (0.0, 0.0, 1.88))
    move_obj_center_to(find_mesh_by_prefix("pipe_support_double_metal"), (0.0, -0.05, 0.65))
elif asset_tag == "modular_industrial_pipes_01":
    move_obj_center_to(find_mesh_by_prefix("modular_industrial_pipes_01_pipe02"), (-0.36, 0.0, 0.98))
    move_obj_center_to(find_mesh_by_prefix("modular_industrial_pipes_01_pipe03"), (-0.06, 0.0, 0.66))
    move_obj_center_to(find_mesh_by_prefix("modular_industrial_pipes_01_pipe08"), (-0.06, 0.04, 0.24))
    move_obj_center_to(find_mesh_by_prefix("modular_industrial_pipes_01_pipe01"), (0.28, 0.0, 0.44))
    move_obj_center_to(find_mesh_by_prefix("modular_industrial_pipes_01_pipe06"), (0.28, 0.0, 1.04))
    move_obj_center_to(find_mesh_by_prefix("modular_industrial_pipes_01_pipe04"), (-0.16, 0.0, 1.54))
elif asset_tag == "modular_electric_cables":
    move_obj_center_to(find_mesh_by_prefix("cable_box_4way"), (0.0, 0.0, 0.42))
    move_obj_center_to(find_mesh_by_prefix("cable_switch"), (-0.12, 0.0, 0.46))
    move_obj_center_to(find_mesh_by_prefix("cable_plug_4x"), (0.10, 0.0, 0.42))
    move_obj_center_to(find_mesh_by_prefix("cable_straight_long"), (0.0, 0.0, 0.20))
    move_obj_center_to(find_mesh_by_prefix("cable_turn_long"), (-0.05, 0.0, 0.56))

meshes = [o for o in bpy.context.scene.objects if o.type == "MESH"]
if not meshes:
    print("ERROR: no meshes imported from", in_gltf)
    sys.exit(1)

def compute_bounds(mesh_list):
    min_v = Vector((1e9, 1e9, 1e9))
    max_v = Vector((-1e9, -1e9, -1e9))
    for o in mesh_list:
        mw = o.matrix_world
        for v in o.data.vertices:
            wp = mw @ v.co
            min_v.x, min_v.y, min_v.z = min(min_v.x, wp.x), min(min_v.y, wp.y), min(min_v.z, wp.z)
            max_v.x, max_v.y, max_v.z = max(max_v.x, wp.x), max(max_v.y, wp.y), max(max_v.z, wp.z)
    return min_v, max_v

def count_tris(o):
    return sum(max(0, len(p.vertices) - 2) for p in o.data.polygons)

is_organic_rock = any(k in asset_tag.lower() for k in ("rock", "boulder", "mountain"))
total_tris = sum(count_tris(o) for o in meshes)
if total_tris > max_tris and total_tris > 0:
    ratio = max(0.002, float(max_tris) / float(total_tris))
    for o in meshes:
        otris = count_tris(o)
        if otris < 64:
            continue
        if o.data.users > 1:
            o.data = o.data.copy()
        bpy.ops.object.select_all(action="DESELECT")
        bpy.context.view_layer.objects.active = o
        o.select_set(True)
        # Only weld dense raw photogrammetry rock scans; never weld fine hard-surface metalwork!
        if is_organic_rock and otris > 15000:
            wld = o.modifiers.new("PreWeld", "WELD")
            wld.merge_threshold = 0.0005
            bpy.ops.object.modifier_apply(modifier=wld.name)
        dec = o.modifiers.new("WebGLDecimate", "DECIMATE")
        dec.decimate_type = "COLLAPSE"
        dec.ratio = ratio
        dec.use_collapse_triangulate = True
        if not is_organic_rock:
            dec.delimit = {"UV", "SHARP", "SEAM", "MATERIAL"}
        bpy.ops.object.modifier_apply(modifier=dec.name)
        cur_t = count_tris(o)
        if cur_t > int(max_tris * 1.35):
            dec2 = o.modifiers.new("WebGLDecimate2", "DECIMATE")
            dec2.decimate_type = "COLLAPSE"
            dec2.ratio = max(0.02, float(max_tris) / float(cur_t))
            dec2.use_collapse_triangulate = True
            if not is_organic_rock:
                dec2.delimit = {"UV", "SHARP", "SEAM", "MATERIAL"}
            bpy.ops.object.modifier_apply(modifier=dec2.name)
        o.select_set(False)

# Ground lowest world vertex AFTER decimation to exact Z = 0.000, center X/Y at origin,
# and wrap all meshes under ONE single `prop_root` Empty at (0,0,0) with baked transforms
# so multi-part props never collapse when repositioned by engines or scene scripts!
bpy.context.view_layer.update()
min_v, max_v = compute_bounds(meshes)
roots = [o for o in bpy.context.scene.objects if o.parent is None]
cx = (min_v.x + max_v.x) * 0.5
cy = (min_v.y + max_v.y) * 0.5
shift = Vector((-cx, -cy, -min_v.z))
for r in roots:
    r.location += shift
bpy.context.view_layer.update()

prop_root = bpy.data.objects.new("prop_root", None)
bpy.context.scene.collection.objects.link(prop_root)
prop_root.location = Vector((0.0, 0.0, 0.0))
for o in meshes:
    mw = o.matrix_world.copy()
    o.parent = prop_root
    o.matrix_world = mw
for o in list(bpy.context.scene.objects):
    if o.type == "EMPTY" and o is not prop_root and len(o.children) == 0:
        bpy.data.objects.remove(o, do_unlink=True)
bpy.context.view_layer.update()

# Smooth shading + crisp 38-degree EdgeSplit on industrial hard-surface props (prevents pillowy steel!)
for o in meshes:
    if o.data and len(o.data.polygons) > 0:
        if o.data.users > 1:
            o.data = o.data.copy()
        o.data.polygons.foreach_set("use_smooth", [True] * len(o.data.polygons))
        o.data.update()
        if not is_organic_rock:
            bpy.ops.object.select_all(action="DESELECT")
            bpy.context.view_layer.objects.active = o
            o.select_set(True)
            es = o.modifiers.new("CrispHardEdges", "EDGE_SPLIT")
            es.use_edge_angle = True
            es.split_angle = math.radians(38.0)
            es.use_edge_sharp = True
            bpy.ops.object.modifier_apply(modifier=es.name)
            o.select_set(False)

for img in list(bpy.data.images):
    try:
        w, h = img.size[0], img.size[1]
        if w <= 0 or h <= 0:
            continue
        if w > max_tex or h > max_tex:
            scale = float(max_tex) / float(max(w, h))
            nw = max(16, int(round(w * scale)))
            nh = max(16, int(round(h * scale)))
            img.scale(nw, nh)
        img.pack()
    except Exception:
        pass

final_tris = sum(count_tris(o) for o in meshes)
os.makedirs(os.path.dirname(out_glb), exist_ok=True)
bpy.ops.object.select_all(action="SELECT")
bpy.ops.export_scene.gltf(
    filepath=out_glb,
    export_format="GLB",
    use_selection=True,
    export_yup=True,
    export_apply=True,
    export_texcoords=True,
    export_normals=True,
    export_tangents=False,
    export_materials="EXPORT",
    export_image_format="JPEG",
    export_image_quality=jpeg_q,
    export_draco_mesh_compression_enable=False,
)
sz_kb = os.path.getsize(out_glb) / 1024.0
dim = max_v - min_v
print(f"OPT_OK tris={final_tris} kb={sz_kb:.1f} W={dim.x:.2f} D={dim.y:.2f} H={dim.z:.2f}")
"""


def http_get_json(url: str, timeout: int = 30) -> dict:
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def download_file(url: str, dst: Path, timeout: int = 60) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(req, timeout=timeout) as resp, open(dst, "wb") as out:
        shutil.copyfileobj(resp, out)


def strip_glb_exif_and_repack(glb_path: Path, jpeg_quality: int = 74) -> tuple[int, int]:
    """Re-encode every embedded image in a GLB cleanly with ZERO EXIF metadata."""
    raw = glb_path.read_bytes()
    magic, version, _ = struct.unpack_from("<4sII", raw, 0)
    if magic != b"glTF" or version != 2:
        return 0, len(raw)
    jlen, jtype = struct.unpack_from("<II", raw, 12)
    doc = json.loads(raw[20 : 20 + jlen].decode("utf-8"))
    blen, btype = struct.unpack_from("<II", raw, 20 + jlen)
    bin_buf = raw[28 + jlen : 28 + jlen + blen]

    images = doc.get("images", [])
    if not images:
        return 0, len(raw)

    # Identify bufferViews owned by images so we can replace them cleanly at the end of BIN
    img_bv_indices = {im["bufferView"] for im in images if "bufferView" in im}
    new_bin = bytearray()
    bv_remap = {}
    for idx, bv in enumerate(doc.get("bufferViews", [])):
        if idx in img_bv_indices:
            continue
        off = bv.get("byteOffset", 0)
        ln = bv["byteLength"]
        while len(new_bin) % 4 != 0:
            new_bin.append(0)
        bv_remap[idx] = len(new_bin)
        new_bin.extend(bin_buf[off : off + ln])

    stripped = 0
    for im in images:
        if "bufferView" not in im:
            continue
        bvi = im["bufferView"]
        bv = doc["bufferViews"][bvi]
        off = bv.get("byteOffset", 0)
        ib = bin_buf[off : off + bv["byteLength"]]
        pil = Image.open(io.BytesIO(ib))
        if pil.getexif():
            stripped += 1
        # Check if alpha channel is genuinely used (e.g. chainlink fence opacity mask)
        has_real_alpha = False
        if pil.mode in ("RGBA", "LA") or ("transparency" in pil.info):
            rgba = pil.convert("RGBA")
            extrema = rgba.getextrema()
            if extrema[3][0] < 250:
                has_real_alpha = True
        out_io = io.BytesIO()
        if has_real_alpha:
            clean = Image.frombytes("RGBA", rgba.size, rgba.tobytes())
            clean.save(out_io, format="PNG", optimize=True)
            im["mimeType"] = "image/png"
        else:
            rgb = pil.convert("RGB")
            clean = Image.frombytes("RGB", rgb.size, rgb.tobytes())
            clean.save(out_io, format="JPEG", quality=jpeg_quality, optimize=True)
            im["mimeType"] = "image/jpeg"
        new_bytes = out_io.getvalue()
        while len(new_bin) % 4 != 0:
            new_bin.append(0)
        bv["byteOffset"] = len(new_bin)
        bv["byteLength"] = len(new_bytes)
        new_bin.extend(new_bytes)

    for idx, new_off in bv_remap.items():
        doc["bufferViews"][idx]["byteOffset"] = new_off
    while len(new_bin) % 4 != 0:
        new_bin.append(0)
    doc["buffers"][0]["byteLength"] = len(new_bin)

    json_bytes = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_len = 12 + 8 + len(json_bytes) + 8 + len(new_bin)
    out = bytearray()
    out.extend(struct.pack("<4sII", b"glTF", 2, total_len))
    out.extend(struct.pack("<II", len(json_bytes), 0x4E4F534A))
    out.extend(json_bytes)
    out.extend(struct.pack("<II", len(new_bin), 0x004E4942))
    out.extend(new_bin)
    glb_path.write_bytes(bytes(out))
    return stripped, len(out)


def resolve_gltf_download(files_json: dict):
    gltf_section = files_json.get("gltf", {})
    for res in ("1k", "2k", "4k"):
        if res in gltf_section and "gltf" in gltf_section[res]:
            return res, gltf_section[res]["gltf"]
    for res, entry in gltf_section.items():
        if isinstance(entry, dict) and "gltf" in entry:
            return res, entry["gltf"]
    return None, None


def process_one_asset(asset_id: str, out_dir: Path, blender_bin: str, opt_script: Path,
                      max_kb: int = 350, skip_existing: bool = False) -> dict:
    out_glb = out_dir / f"{asset_id.lower()}.glb"
    try:
        info = http_get_json(f"https://api.polyhaven.com/info/{asset_id}")
        if skip_existing and out_glb.is_file():
            kb = out_glb.stat().st_size / 1024.0
            if 1.0 <= kb <= max_kb:
                raw = out_glb.read_bytes()
                jlen, _ = struct.unpack_from("<II", raw, 12)
                doc = json.loads(raw[20 : 20 + jlen].decode("utf-8"))
                blen, _ = struct.unpack_from("<II", raw, 20 + jlen)
                bin_buf = raw[28 + jlen : 28 + jlen + blen]
                measured_tex = 0
                for im in doc.get("images", []):
                    bv = doc["bufferViews"][im["bufferView"]]
                    off = bv.get("byteOffset", 0)
                    pil = Image.open(io.BytesIO(bin_buf[off : off + bv["byteLength"]]))
                    measured_tex = max(measured_tex, pil.size[0], pil.size[1])
                return {
                    "id": asset_id,
                    "file": out_glb.name,
                    "ok": True,
                    "kb": round(kb, 1),
                    "res": "cached",
                    "max_tex": measured_tex or 512,
                    "authors": list(info.get("authors", {}).keys()),
                    "name": info.get("name", asset_id),
                    "log": f"CACHED kb={kb:.1f}",
                }
        files_json = http_get_json(f"https://api.polyhaven.com/files/{asset_id}")
        res, gltf_entry = resolve_gltf_download(files_json)
        if gltf_entry is None:
            return {"id": asset_id, "ok": False, "error": "no gltf entry in Poly Haven API"}

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            main_url = gltf_entry["url"]
            main_rel = Path(main_url.split("/")[-1])
            main_path = td_path / main_rel
            download_file(main_url, main_path)

            # Download all relative bin + texture includes
            includes = gltf_entry.get("include", {})
            for rel_path, meta in includes.items():
                inc_url = meta.get("url")
                if not inc_url:
                    continue
                download_file(inc_url, td_path / rel_path)

            # Adaptive compression loop guaranteeing <= max_kb KiB & <= 512px textures
            keep_spec = "|".join(HERO_NODE_KEEP_PREFIXES.get(asset_id, []))
            attempts = [
                (3400, 512, 74),
                (2600, 512, 68),
                (2200, 384, 66),
                (1500, 384, 58),
                (1100, 256, 54),
                (700, 256, 48),
            ]
            last_log = ""
            last_err = ""
            for max_tris, max_tex, jpeg_q in attempts:
                proc = subprocess.run(
                    [
                        blender_bin, "-t", "2", "--background",
                        "--python", str(opt_script), "--",
                        str(main_path), str(out_glb),
                        str(max_tris), str(max_tex), str(jpeg_q), keep_spec, asset_id,
                    ],
                    capture_output=True,
                    text=True,
                    timeout=180,
                )
                if proc.returncode != 0:
                    last_err = (proc.stderr or proc.stdout or f"rc={proc.returncode}")[-400:]
                for ln in proc.stdout.splitlines():
                    if ln.startswith("OPT_OK"):
                        last_log = ln
                if proc.returncode == 0 and out_glb.is_file():
                    strip_glb_exif_and_repack(out_glb, jpeg_quality=jpeg_q)
                    kb = out_glb.stat().st_size / 1024.0
                    if kb <= max_kb:
                        return {
                            "id": asset_id,
                            "file": out_glb.name,
                            "ok": True,
                            "kb": round(kb, 1),
                            "res": res,
                            "max_tex": max_tex,
                            "authors": list(info.get("authors", {}).keys()),
                            "name": info.get("name", asset_id),
                            "log": last_log,
                        }
            kb = out_glb.stat().st_size / 1024.0 if out_glb.is_file() else 0.0
            return {
                "id": asset_id,
                "file": out_glb.name,
                "ok": out_glb.is_file() and 0.0 < kb <= max_kb,
                "kb": round(kb, 1),
                "res": res,
                "max_tex": attempts[-1][1],
                "authors": list(info.get("authors", {}).keys()),
                "name": info.get("name", asset_id),
                "log": last_log,
                "error": last_err or f"exceeded max_kb ({kb:.1f} > {max_kb})",
            }
    except Exception as exc:
        return {"id": asset_id, "ok": False, "error": str(exc)}


def write_attribution_md(results: list, md_path: Path) -> None:
    lines = [
        "<!-- SPDX-License-Identifier: AGPL-3.0-only -->",
        "# Third-Party CC0 3D Dungeon Props (Poly Haven)",
        "",
        "All subterranean rock, industrial utility, lighting, barricade, and tactical gear",
        "props in `assets/models/dungeon_props/` were sourced from [Poly Haven](https://polyhaven.com/)",
        "under the **CC0 1.0 Universal (Public Domain Dedication)** license and optimized",
        "via Blender 5.3.1 (`tools/import_polyhaven_dungeon_pack.py`) for WebGL2 / WASM",
        "(EXIF-free <=512px textures, <=350 KiB per GLB, grounded to Z=0).",
        "",
        "| Asset ID | Local GLB | Display Name | Size (KiB) | Max Tex | Poly Haven Authors | License |",
        "| --- | --- | --- | ---: | ---: | --- | --- |",
    ]
    for r in sorted(results, key=lambda x: x["id"].lower()):
        if not r.get("ok"):
            continue
        authors = ", ".join(r.get("authors", []) or ["Poly Haven"])
        # Keep strictly printable ASCII per repository English-Only policy (transliterate diacritics)
        clean_name = unicodedata.normalize("NFKD", r.get("name", r["id"])).encode("ascii", "ignore").decode("ascii")
        clean_auth = unicodedata.normalize("NFKD", authors).encode("ascii", "ignore").decode("ascii")
        lines.append(
            f"| `{r['id']}` | `{r['file']}` | {clean_name} | {r['kb']:.1f} | "
            f"{r['max_tex']}px | {clean_auth} | CC0 1.0 |"
        )
    lines.append("")
    md_path.write_text("\n".join(lines), encoding="utf-8")


def main():
    ap = argparse.ArgumentParser(description="Import & optimize Poly Haven CC0 dungeon-only prop kit.")
    ap.add_argument("--manifest", required=True, help="Path to polyhaven_curated_manifest.json")
    ap.add_argument("--out-dir", default="assets/models/dungeon_props", help="Output GLB directory")
    ap.add_argument("--attribution", default="THIRD_PARTY_CC0_POLYHAVEN.md", help="Attribution markdown file")
    ap.add_argument("--blender", default="/home/user/.local/bin/blender", help="Blender executable")
    ap.add_argument("--workers", type=int, default=3, help="Parallel import workers")
    ap.add_argument("--max-kb", type=int, default=350, help="Max KiB per exported GLB")
    ap.add_argument("--skip-existing", action="store_true", help="Reuse existing <=max-kb GLBs")
    args = ap.parse_args()

    manifest = json.loads(Path(args.manifest).read_text(encoding="utf-8"))
    manifest_ids = set()
    for bucket_name, items in manifest.get("buckets", {}).items():
        if bucket_name == "SKIP":
            continue
        for item in items:
            if isinstance(item, str):
                manifest_ids.add(item)

    # Verify every requested dungeon prop exists in the curated manifest (or warn)
    targets = []
    for aid in DUNGEON_ONLY_ASSET_IDS:
        if aid in manifest_ids:
            targets.append(aid)
        else:
            print(f"[warn] {aid} not in curated manifest; still checking Poly Haven API")
            targets.append(aid)

    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.NamedTemporaryFile("w", suffix="_opt.py", delete=False, encoding="utf-8") as tf:
        tf.write(BLENDER_OPTIMIZE_SCRIPT)
        opt_script = Path(tf.name)

    results = []
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
            futs = {
                ex.submit(
                    process_one_asset, aid, out_dir, args.blender, opt_script, args.max_kb, args.skip_existing
                ): aid
                for aid in targets
            }
            for fut in concurrent.futures.as_completed(futs):
                r = fut.result()
                results.append(r)
                if r.get("ok"):
                    print(f"[OK] {r['id']:32s} -> {r['file']:36s} {r['kb']:6.1f} KiB ({r['log']})", flush=True)
                else:
                    print(f"[FAIL] {r['id']:30s} -> {r.get('error')}", flush=True)
    finally:
        opt_script.unlink(missing_ok=True)

    ok_list = [r for r in results if r.get("ok")]
    fail_list = [r for r in results if not r.get("ok")]
    write_attribution_md(ok_list, Path(args.attribution).resolve())
    total_kb = sum(r["kb"] for r in ok_list)
    print(f"\n[summary] Imported {len(ok_list)}/{len(targets)} dungeon props | total={total_kb/1024.0:.2f} MiB | failures={len(fail_list)}")
    if fail_list:
        for f in fail_list:
            print("  FAILED:", f["id"], f.get("error"))
        sys.exit(1)


if __name__ == "__main__":
    main()
