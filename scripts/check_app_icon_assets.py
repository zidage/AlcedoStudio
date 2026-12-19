#!/usr/bin/env python3
#  Copyright 2026 Yurun Zi
#  SPDX-License-Identifier: Apache-2.0
"""Check the AltRaw Porcelain app icon package that the build and the packages use.

The package (altraw/src/config/ICON/AltRaw-Porcelain, see its README.md) is made by hand: the 16 to
32 px images are drawn for their size, and the Classic macOS images have their own margin and
shadow. No script makes these files from one master image. This check finds a package whose
platform files no longer agree:

- Every PNG/AltRaw-N.png is an N x N 8-bit RGBA PNG.
- Windows/AltRaw.ico has the 16 to 128 px frames as 32-bit DIBs and the 256 px frame as a PNG,
  each with the pixels of PNG/AltRaw-N.png (the Qt window icon uses those PNGs).
- macOS/Classic/AltRaw.icns has the ten iconset images byte for byte, and the iconset and the
  AppIcon.appiconset hold the same files.
- macOS/26/AltRaw.icon/icon.json names only layer images that exist, and every image is named.

Uses only the Python standard library, so it runs in every CI job. Exit status 1 on a problem.
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
import zlib
from pathlib import Path

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
# Sizes the build reads: Qt RCC (16 to 256), the AppImage (16 to 512).
PNG_SIZES = (16, 20, 24, 28, 30, 32, 36, 40, 44, 48, 50, 60, 64, 72, 80, 96, 128, 192, 256, 512,
             1024)
ICO_DIB_SIZES = (16, 20, 24, 28, 30, 32, 36, 40, 44, 48, 50, 60, 64, 72, 80, 96, 128)
ICO_PNG_SIZES = (256,)
# ICNS chunk type -> iconset file with the same image.
ICNS_CHUNKS = {
    b"icp4": "icon_16x16.png",
    b"icp5": "icon_32x32.png",
    b"ic11": "icon_16x16@2x.png",
    b"ic12": "icon_32x32@2x.png",
    b"ic07": "icon_128x128.png",
    b"ic13": "icon_128x128@2x.png",
    b"ic08": "icon_256x256.png",
    b"ic14": "icon_256x256@2x.png",
    b"ic09": "icon_512x512.png",
    b"ic10": "icon_512x512@2x.png",
}


class Problems:
    def __init__(self) -> None:
        self.items: list[str] = []

    def add(self, text: str) -> None:
        self.items.append(text)


def png_header(data: bytes) -> tuple[int, int, int, int, int]:
    if data[:8] != PNG_SIGNATURE or data[12:16] != b"IHDR":
        raise ValueError("not a PNG")
    width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", data[16:29])
    return width, height, depth, color, interlace


def png_rgba(data: bytes) -> tuple[int, int, bytes]:
    """Decode an 8-bit RGBA, non-interlaced PNG into rows of RGBA bytes, top row first."""
    width, height, depth, color, interlace = png_header(data)
    if depth != 8 or color != 6 or interlace != 0:
        raise ValueError(f"PNG is not 8-bit RGBA without interlace (depth {depth}, type {color})")
    offset = 8
    compressed = bytearray()
    while offset < len(data):
        length = struct.unpack(">I", data[offset:offset + 4])[0]
        kind = data[offset + 4:offset + 8]
        if kind == b"IDAT":
            compressed += data[offset + 8:offset + 8 + length]
        offset += 12 + length
    raw = zlib.decompress(bytes(compressed))
    stride = width * 4
    out = bytearray(stride * height)
    previous = bytearray(stride)
    pos = 0
    for y in range(height):
        kind = raw[pos]
        line = bytearray(raw[pos + 1:pos + 1 + stride])
        pos += 1 + stride
        for x in range(stride):
            left = line[x - 4] if x >= 4 else 0
            up = previous[x]
            up_left = previous[x - 4] if x >= 4 else 0
            if kind == 1:
                line[x] = (line[x] + left) & 0xFF
            elif kind == 2:
                line[x] = (line[x] + up) & 0xFF
            elif kind == 3:
                line[x] = (line[x] + ((left + up) >> 1)) & 0xFF
            elif kind == 4:
                p = left + up - up_left
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - up_left)
                pred = left if pa <= pb and pa <= pc else (up if pb <= pc else up_left)
                line[x] = (line[x] + pred) & 0xFF
            elif kind != 0:
                raise ValueError(f"unknown PNG filter {kind}")
        out[y * stride:(y + 1) * stride] = line
        previous = line
    return width, height, bytes(out)


def dib_rgba(blob: bytes, size: int) -> bytes:
    """Read the colour bitmap of a 32-bit ICO DIB frame as RGBA rows, top row first."""
    header_size, width, height, _, bpp = struct.unpack_from("<IiiHH", blob, 0)
    if width != size or height != 2 * size or bpp != 32:
        raise ValueError(f"DIB is {width}x{height // 2} at {bpp} bpp")
    stride = size * 4
    pixels = blob[header_size:header_size + stride * size]
    rows = []
    for y in range(size - 1, -1, -1):
        row = pixels[y * stride:(y + 1) * stride]
        rgba = bytearray(stride)
        rgba[0::4] = row[2::4]
        rgba[1::4] = row[1::4]
        rgba[2::4] = row[0::4]
        rgba[3::4] = row[3::4]
        rows.append(bytes(rgba))
    return b"".join(rows)


def check_pngs(package: Path, problems: Problems) -> dict[int, bytes]:
    pixels: dict[int, bytes] = {}
    for size in PNG_SIZES:
        path = package / "PNG" / f"AltRaw-{size}.png"
        if not path.is_file():
            problems.add(f"missing {path}")
            continue
        try:
            width, height, rgba = png_rgba(path.read_bytes())
        except ValueError as error:
            problems.add(f"{path}: {error}")
            continue
        if (width, height) != (size, size):
            problems.add(f"{path} is {width}x{height}")
            continue
        if size <= 256:
            pixels[size] = rgba
    return pixels


def check_ico(package: Path, pixels: dict[int, bytes], problems: Problems) -> None:
    path = package / "Windows" / "AltRaw.ico"
    data = path.read_bytes()
    reserved, kind, count = struct.unpack_from("<HHH", data, 0)
    if reserved != 0 or kind != 1:
        problems.add(f"{path} is not an ICO")
        return
    seen = []
    for index in range(count):
        width, height, _, _, _, _, length, offset = struct.unpack_from("<BBBBHHII", data,
                                                                        6 + 16 * index)
        size = width or 256
        if (height or 256) != size:
            problems.add(f"{path}: frame {index} is not square")
            continue
        seen.append(size)
        blob = data[offset:offset + length]
        try:
            if blob[:8] == PNG_SIGNATURE:
                if size not in ICO_PNG_SIZES:
                    problems.add(f"{path}: the {size} px frame is a PNG; Windows expects a DIB")
                _, _, rgba = png_rgba(blob)
            else:
                if size not in ICO_DIB_SIZES:
                    problems.add(f"{path}: the {size} px frame is a DIB; expected a PNG")
                rgba = dib_rgba(blob, size)
        except ValueError as error:
            problems.add(f"{path}: frame {size} px: {error}")
            continue
        if size in pixels and rgba != pixels[size]:
            problems.add(f"{path}: the {size} px frame differs from PNG/AltRaw-{size}.png")
    expected = sorted(ICO_DIB_SIZES + ICO_PNG_SIZES)
    if sorted(seen) != expected:
        problems.add(f"{path} has frames {sorted(seen)}, expected {expected}")


def check_icns(package: Path, problems: Problems) -> None:
    classic = package / "macOS" / "Classic"
    iconset = classic / "AltRaw.iconset"
    appiconset = classic / "Assets.xcassets" / "AppIcon.appiconset"
    path = classic / "AltRaw.icns"
    data = path.read_bytes()
    if data[:4] != b"icns" or struct.unpack(">I", data[4:8])[0] != len(data):
        problems.add(f"{path} is not an ICNS")
        return
    chunks: dict[bytes, bytes] = {}
    offset = 8
    while offset < len(data):
        kind = data[offset:offset + 4]
        length = struct.unpack(">I", data[offset + 4:offset + 8])[0]
        chunks[kind] = data[offset + 8:offset + length]
        offset += length
    for kind, name in ICNS_CHUNKS.items():
        image = iconset / name
        if kind not in chunks:
            problems.add(f"{path} has no {kind.decode()} chunk ({name})")
        elif not image.is_file():
            problems.add(f"missing {image}")
        elif chunks[kind] != image.read_bytes():
            problems.add(f"{path}: chunk {kind.decode()} differs from {image}")
    extra = sorted(k.decode() for k in chunks if k not in ICNS_CHUNKS and k != b"TOC ")
    if extra:
        problems.add(f"{path} has unexpected chunks {extra}")

    contents = json.loads((appiconset / "Contents.json").read_text(encoding="utf-8"))
    listed = sorted(entry["filename"] for entry in contents["images"])
    if listed != sorted(ICNS_CHUNKS.values()):
        problems.add(f"{appiconset}/Contents.json lists {listed}")
    for name in ICNS_CHUNKS.values():
        a, b = iconset / name, appiconset / name
        if not b.is_file() or (a.is_file() and a.read_bytes() != b.read_bytes()):
            problems.add(f"{b} differs from {a}")


def check_icon_composer(package: Path, problems: Problems) -> None:
    icon = package / "macOS" / "26" / "AltRaw.icon"
    document = json.loads((icon / "icon.json").read_text(encoding="utf-8"))
    named = {layer["image-name"] for group in document.get("groups", [])
             for layer in group.get("layers", []) if "image-name" in layer}
    present = {p.name for p in (icon / "Assets").iterdir() if p.is_file()}
    for name in sorted(named - present):
        problems.add(f"{icon}/icon.json names {name}, which is not in Assets")
    for name in sorted(present - named):
        problems.add(f"{icon}/Assets/{name} is not a layer of icon.json")
    if not named:
        problems.add(f"{icon}/icon.json has no layers")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "package", nargs="?", type=Path,
        default=Path(__file__).resolve().parent.parent / "altraw/src/config/ICON/AltRaw-Porcelain")
    args = parser.parse_args(argv)
    problems = Problems()
    pixels = check_pngs(args.package, problems)
    check_ico(args.package, pixels, problems)
    check_icns(args.package, problems)
    check_icon_composer(args.package, problems)
    if problems.items:
        print("App icon package check failed:", file=sys.stderr)
        for item in problems.items:
            print(f"  {item}", file=sys.stderr)
        return 1
    print(f"App icon package OK: {args.package}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
