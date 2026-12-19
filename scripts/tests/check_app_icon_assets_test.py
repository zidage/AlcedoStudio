#!/usr/bin/env python3
#  Copyright 2026 Yurun Zi
#  SPDX-License-Identifier: Apache-2.0
"""Exit status and findings of scripts/check_app_icon_assets.py on copies of the icon package."""

from __future__ import annotations

import contextlib
import io
import shutil
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import check_app_icon_assets  # noqa: E402

PACKAGE = (Path(__file__).resolve().parents[2] / "altraw" / "src" / "config" / "ICON" /
           "AltRaw-Porcelain")


def encode_png(width: int, height: int, rgba: bytes) -> bytes:
    def chunk(kind: bytes, body: bytes) -> bytes:
        return (struct.pack(">I", len(body)) + kind + body +
                struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF))

    stride = width * 4
    raw = b"".join(b"\0" + rgba[y * stride:(y + 1) * stride] for y in range(height))
    return (check_app_icon_assets.PNG_SIGNATURE +
            chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


class CheckAppIconAssetsTest(unittest.TestCase):
    def setUp(self) -> None:
        self._temp = tempfile.TemporaryDirectory()
        self.package = Path(self._temp.name) / "AltRaw-Porcelain"
        shutil.copytree(PACKAGE, self.package,
                        ignore=shutil.ignore_patterns("Source", "MSIX", "Preview.png"))

    def tearDown(self) -> None:
        self._temp.cleanup()

    def run_check(self) -> tuple[int, str]:
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            status = check_app_icon_assets.main([str(self.package)])
        return status, err.getvalue()

    def test_committed_package_passes(self) -> None:
        self.assertEqual(self.run_check(), (0, ""))

    def test_changed_small_png_differs_from_the_ico_frame(self) -> None:
        path = self.package / "PNG" / "AltRaw-16.png"
        width, height, rgba = check_app_icon_assets.png_rgba(path.read_bytes())
        changed = bytearray(rgba)
        changed[0:4] = bytes((255 - changed[0], changed[1], changed[2], 255))
        path.write_bytes(encode_png(width, height, bytes(changed)))
        status, output = self.run_check()
        self.assertEqual(status, 1)
        self.assertIn("the 16 px frame differs from PNG/AltRaw-16.png", output)

    def test_changed_iconset_image_differs_from_the_icns_chunk(self) -> None:
        path = self.package / "macOS" / "Classic" / "AltRaw.iconset" / "icon_128x128.png"
        path.write_bytes(path.read_bytes() + b"\0")
        status, output = self.run_check()
        self.assertEqual(status, 1)
        self.assertIn("chunk ic07 differs", output)
        self.assertIn("AppIcon.appiconset", output)

    def test_layer_missing_from_icon_composer_package(self) -> None:
        (self.package / "macOS" / "26" / "AltRaw.icon" / "Assets" / "Ruby.svg").unlink()
        status, output = self.run_check()
        self.assertEqual(status, 1)
        self.assertIn("names Ruby.svg, which is not in Assets", output)


if __name__ == "__main__":
    unittest.main()
