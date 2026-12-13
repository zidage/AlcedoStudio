#!/usr/bin/env python3
#  Copyright 2025-2026 Yurun Zi
#  SPDX-License-Identifier: Apache-2.0

"""Check or rewrite the licence header of the first-party source files (#1444).

A first-party file carries this header:

    //  Copyright <years> Yurun Zi
    //  SPDX-License-Identifier: Apache-2.0

(``#`` in place of ``//`` for Python, shell, and CMake files). ``--write`` changes the header of
the GPL-3.0-only period: the identifier becomes ``Apache-2.0`` and the line about the additional
permission under GPLv3 section 7 is removed. ``--check`` reports each file that still has the
old header and exits with 1.

The script reads only the files that Git tracks, and only the first lines of each file. A file
under a ``third_party`` folder keeps the header of its upstream project.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parent.parent
TARGET_DIRS = ("alcedo_studio", "scripts", "rust", "packaging", "tools")
CODE_EXTENSIONS = {
    ".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inc",
    ".m", ".mm", ".metal", ".cl", ".cu", ".cuh",
    ".slang", ".slangh", ".frag", ".vert", ".comp", ".glsl",
    ".qml", ".js", ".py", ".sh", ".cmake", ".rs",
}
# The licence header is at the start of a file; a deeper match is code or text that names it.
HEADER_LINES = 6
OLD_IDENTIFIER = re.compile(rb"^(\s*(?://|#)\s*)SPDX-License-Identifier: GPL-3\.0-only[ \t]*$")
SECTION_7_LINE = re.compile(
    rb"^\s*(?://|#)\s*Additional permission under GPLv3 section 7 applies; "
    rb"see the LICENSE file\.[ \t]*$")
NEW_IDENTIFIER = b"SPDX-License-Identifier: Apache-2.0"


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Check or rewrite the Apache-2.0 licence header of the first-party files.")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--check", action="store_true", help="Report files with the old header.")
    group.add_argument("--write", action="store_true", help="Rewrite the old header in place.")
    return parser.parse_args()


def tracked_files() -> list[Path]:
    result = subprocess.run(["git", "ls-files", "-z", "--", *TARGET_DIRS], cwd=REPO_ROOT,
                            capture_output=True, check=True)
    files = []
    for name in result.stdout.decode("utf-8").split("\0"):
        if not name:
            continue
        path = Path(name)
        if "third_party" in path.parts or path.suffix.lower() not in CODE_EXTENSIONS:
            continue
        files.append(path)
    return sorted(files)


def rewrite_header(data: bytes) -> bytes | None:
    """The file with the Apache-2.0 header, or None when the header needs no change."""
    lines = data.splitlines(keepends=True)
    changed = False
    index = 0
    while index < min(len(lines), HEADER_LINES):
        body = lines[index].rstrip(b"\r\n")
        ending = lines[index][len(body):]
        match = OLD_IDENTIFIER.match(body.lstrip(b"\xef\xbb\xbf"))
        if match:
            bom = b"\xef\xbb\xbf" if body.startswith(b"\xef\xbb\xbf") else b""
            lines[index] = bom + match.group(1) + NEW_IDENTIFIER + ending
            changed = True
        elif SECTION_7_LINE.match(body):
            del lines[index]
            changed = True
            continue
        index += 1
    return b"".join(lines) if changed else None


def main() -> int:
    args = parse_args()
    old_header = []
    for relative in tracked_files():
        path = REPO_ROOT / relative
        new_data = rewrite_header(path.read_bytes())
        if new_data is None:
            continue
        old_header.append(relative)
        if args.write:
            path.write_bytes(new_data)

    verb = "rewrote" if args.write else "old header"
    for relative in old_header:
        print(f"{verb}: {relative.as_posix()}")
    print(f"{len(old_header)} file(s) {'rewritten' if args.write else 'with the old header'}")
    return 1 if args.check and old_header else 0


if __name__ == "__main__":
    sys.exit(main())
