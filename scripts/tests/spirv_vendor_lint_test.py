#!/usr/bin/env python3
#  Copyright 2026 Yurun Zi
#  SPDX-License-Identifier: Apache-2.0
"""Findings and exit status of scripts/vulkan/spirv_vendor_lint.py on the test kernels.

The modules of data/spirv_vendor_lint are slangc builds of record_forms.slang in that folder, so
the test needs no Vulkan SDK.
"""

from __future__ import annotations

import contextlib
import io
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "vulkan"))

import spirv_vendor_lint  # noqa: E402

DATA = Path(__file__).resolve().parent / "data" / "spirv_vendor_lint"


def _rules(name: str) -> list[str]:
    return [finding.rule.id for finding in spirv_vendor_lint.lint_file(DATA / name)]


def _run(*args: str) -> tuple[int, str]:
    out = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
        status = spirv_vendor_lint.main(list(args))
    return status, out.getvalue()


class SpirvVendorLintTest(unittest.TestCase):
    def test_record_array_index_is_v1(self) -> None:
        findings = spirv_vendor_lint.lint_file(DATA / "record_array_index.spv")
        self.assertEqual([finding.rule.id for finding in findings], ["V1"])
        self.assertEqual(findings[0].entry_points, ["record_array_index"])
        self.assertIn("OpAccessChain", findings[0].instruction)
        self.assertIn("colors", findings[0].detail)

    def test_element_address_has_no_finding(self) -> None:
        self.assertEqual(_rules("record_element_address.spv"), [])

    def test_constant_index_has_no_finding(self) -> None:
        self.assertEqual(_rules("record_constant_index.spv"), [])

    def test_two_entry_points_is_v2(self) -> None:
        findings = spirv_vendor_lint.lint_file(DATA / "two_entry_points.spv")
        self.assertEqual([finding.rule.id for finding in findings], ["V2"])
        self.assertEqual(findings[0].entry_points, ["record_constant_index", "record_element_address"])

    def test_nested_struct_member_is_v3(self) -> None:
        findings = spirv_vendor_lint.lint_file(DATA / "nested_record_member.spv")
        self.assertEqual([finding.rule.id for finding in findings], ["V3"])
        self.assertIn("pattern.width", findings[0].detail)

    def test_array_of_structs_element_is_v4(self) -> None:
        findings = spirv_vendor_lint.lint_file(DATA / "row_array_element.spv")
        self.assertEqual(sorted({finding.rule.id for finding in findings}), ["V4"])
        self.assertEqual(findings[0].entry_points, ["row_array_element"])
        self.assertIn("OpPtrAccessChain", findings[0].instruction)
        self.assertIn("Row", findings[0].detail)

    def test_row_words_have_no_finding(self) -> None:
        self.assertEqual(_rules("row_words.spv"), [])

    def test_big_endian_module_has_the_same_findings(self) -> None:
        data = (DATA / "record_array_index.spv").read_bytes()
        words = struct.unpack(f"<{len(data) // 4}I", data)
        swapped = struct.pack(f">{len(words)}I", *words)
        findings = spirv_vendor_lint.Module("record_array_index", swapped).findings()
        self.assertEqual([finding.rule.id for finding in findings], ["V1"])

    def test_folder_with_findings_fails(self) -> None:
        status, output = _run(str(DATA))
        self.assertEqual(status, 1)
        self.assertIn("error V1", output)
        self.assertIn("error V2", output)
        self.assertIn("error V3", output)
        self.assertIn("error V4", output)
        self.assertIn("record:      #1592", output)

    def test_safe_modules_pass(self) -> None:
        status, output = _run(str(DATA / "record_element_address.spv"), str(DATA / "record_constant_index.spv"),
                              str(DATA / "row_words.spv"))
        self.assertEqual(status, 0, output)
        self.assertIn("3 module(s), 0 finding(s)", output)

    def test_rule_exception_lets_the_module_pass(self) -> None:
        rule = spirv_vendor_lint.RULES_BY_ID["V1"]
        rule.exceptions["record_array_index"] = "test reason"
        try:
            status, output = _run(str(DATA / "record_array_index.spv"))
        finally:
            del rule.exceptions["record_array_index"]
        self.assertEqual(status, 0, output)
        self.assertIn("excepted V1", output)
        self.assertIn("test reason", output)

    def test_file_that_is_not_spirv_is_an_error(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "broken.spv"
            path.write_bytes(b"\0" * 24)
            status, output = _run(str(path))
        self.assertEqual(status, 2)
        self.assertIn("magic number", output)

    def test_missing_path_is_an_error(self) -> None:
        status, output = _run(str(DATA / "absent.spv"))
        self.assertEqual(status, 2)
        self.assertIn("no such file", output)

    def test_every_rule_is_complete(self) -> None:
        ids = [rule.id for rule in spirv_vendor_lint.RULES]
        self.assertEqual(len(ids), len(set(ids)))
        for rule in spirv_vendor_lint.RULES:
            for name in ("title", "spirv_form", "safe_form", "driver", "effect", "record", "evidence"):
                self.assertTrue(getattr(rule, name), f"{rule.id}.{name}")
        status, output = _run("--rules")
        self.assertEqual(status, 0)
        for rule_id in ids:
            self.assertIn(f"{rule_id}: ", output)


if __name__ == "__main__":
    unittest.main()
