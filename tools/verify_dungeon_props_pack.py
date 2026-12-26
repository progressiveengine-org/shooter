# SPDX-License-Identifier: AGPL-3.0-only
"""
Automated binary, EXIF, texture-budget, normal, UV, single-root, and scope-boundary
verifier for the Phase 3 Poly Haven CC0 Dungeon-Only Prop Kit (`assets/models/dungeon_props/`).

Usage:
  python3 tools/verify_dungeon_props_pack.py
"""

import io
import json
import struct
import sys
from pathlib import Path

EXPECTED_COUNT = 48
MAX_BYTES = 350 * 1024
MAX_TEX_DIM = 512
FORBIDDEN_SUBSTRINGS = ("facade", "apartment", "city_block", "skyscraper")


def inspect_png_size_and_exif(blob: bytes) -> tuple[int, int, bool]:
    # PNG signature + IHDR chunk (width, height at bytes 16..24) + check for eXIf chunk
    if len(blob) < 24 or blob[:8] != b"\x89PNG\r\n\x1a\n":
        return 0, 0, False
    w, h = struct.unpack_from(">II", blob, 16)
    has_exif = b"eXIf" in blob
    return w, h, has_exif


def inspect_jpeg_size_and_exif(blob: bytes) -> tuple[int, int, bool]:
    if len(blob) < 4 or blob[:2] != b"\xff\xd8":
        return 0, 0, False
    i = 2
    w, h = 0, 0
    has_exif = False
    n = len(blob)
    while i + 4 <= n:
        if blob[i] != 0xFF:
            i += 1
            continue
        while i < n and blob[i] == 0xFF:
            i += 1
        if i >= n:
            break
        marker = blob[i]
        i += 1
        if marker in (0xD8, 0xD9, 0x01) or (0xD0 <= marker <= 0xD7):
            continue
        if i + 2 > n:
            break
        seg_len = struct.unpack_from(">H", blob, i)[0]
        if seg_len < 2 or i + seg_len > n:
            break
        seg = blob[i + 2 : i + seg_len]
        if marker == 0xE1 and seg.startswith(b"Exif\x00\x00"):
            has_exif = True
        if marker in (0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7, 0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF):
            if len(seg) >= 5:
                h, w = struct.unpack_from(">HH", seg, 1)
        i += seg_len
    return w, h, has_exif


def main() -> int:
    repo = Path(__file__).resolve().parent.parent
    props_dir = repo / "assets" / "models" / "dungeon_props"
    attr_md = repo / "THIRD_PARTY_CC0_POLYHAVEN.md"

    if not props_dir.is_dir():
        print(f"FAIL: missing directory {props_dir}")
        return 1
    if not attr_md.is_file() or attr_md.stat().st_size < 2048:
        print(f"FAIL: missing or empty attribution file {attr_md}")
        return 1

    glbs = sorted(props_dir.glob("*.glb"))
    if len(glbs) != EXPECTED_COUNT:
        print(f"FAIL: expected {EXPECTED_COUNT} dungeon prop GLBs, found {len(glbs)}")
        return 1

    fails = 0
    total_bytes = 0
    max_kb = 0.0
    for p in glbs:
        lname = p.name.lower()
        for bad in FORBIDDEN_SUBSTRINGS:
            if bad in lname:
                print(f"FAIL: forbidden scope asset {p.name}")
                fails += 1
        raw = p.read_bytes()
        sz = len(raw)
        total_bytes += sz
        max_kb = max(max_kb, sz / 1024.0)
        if sz == 0 or sz > MAX_BYTES:
            print(f"FAIL: {p.name} size={sz} exceeds {MAX_BYTES} bytes")
            fails += 1
            continue
        magic, ver, length = struct.unpack_from("<4sII", raw, 0)
        if magic != b"glTF" or ver != 2 or length > len(raw):
            print(f"FAIL: {p.name} invalid glTF 2.0 header")
            fails += 1
            continue
        jlen, jtype = struct.unpack_from("<II", raw, 12)
        doc = json.loads(raw[20 : 20 + jlen].decode("utf-8"))
        blen, btype = struct.unpack_from("<II", raw, 20 + jlen)
        bin_buf = raw[28 + jlen : 28 + jlen + blen]

        scenes = doc.get("scenes", [])
        if not scenes or len(scenes[0].get("nodes", [])) != 1:
            print(f"FAIL: {p.name} must have exactly 1 unified scene root")
            fails += 1
        for m in doc.get("meshes", []):
            for pr in m.get("primitives", []):
                attrs = pr.get("attributes", {})
                if "NORMAL" not in attrs or "TEXCOORD_0" not in attrs:
                    print(f"FAIL: {p.name} primitive missing NORMAL or TEXCOORD_0")
                    fails += 1
                    break
        for im in doc.get("images", []):
            bv = doc["bufferViews"][im["bufferView"]]
            off = bv.get("byteOffset", 0)
            blob = bin_buf[off : off + bv["byteLength"]]
            mime = im.get("mimeType", "")
            if mime == "image/png" or blob[:8] == b"\x89PNG\r\n\x1a\n":
                w, h, exif = inspect_png_size_and_exif(blob)
            else:
                w, h, exif = inspect_jpeg_size_and_exif(blob)
            if w <= 0 or h <= 0 or w > MAX_TEX_DIM or h > MAX_TEX_DIM:
                print(f"FAIL: {p.name} image dim {w}x{h} outside 1..{MAX_TEX_DIM}")
                fails += 1
            if exif:
                print(f"FAIL: {p.name} contains EXIF metadata")
                fails += 1

    print(
        f"[verify_dungeon_props_pack] count={len(glbs)} total={total_bytes/1024/1024:.2f}MiB "
        f"max={max_kb:.1f}KiB fails={fails}"
    )
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
