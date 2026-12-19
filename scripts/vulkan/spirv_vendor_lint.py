#!/usr/bin/env python3
#  Copyright 2026 Yurun Zi
#  SPDX-License-Identifier: Apache-2.0
"""Find SPIR-V forms that vendor Vulkan compilers miscompile in the Alcedo kernel modules (#1593).

The vendor Vulkan compilers miscompile some valid SPIR-V. Such a module passes spirv-val and
renders correctly on the GPUs of the developers; the defect shows only on the GPU of a user. Each
rule of RULES is one such form. The safe form of a rule is valid on every GPU, so a kernel uses it
everywhere and no kernel has a variant for each driver.

The linter reads the SPIR-V binary directly (no spirv-dis). The build runs it on each module after
spirv-val (alcedo_add_slang_kernels in altraw/src/cmake/AlcedoSlangKernels.cmake): a module
with a finding does not reach the kernel folder and the build stops.

The rule table is RULES below. A new driver defect adds a rule and its check. There is no allow
list: a module that needs a form of a rule gets an entry in the `exceptions` of that rule (module
name -> reason), and its findings of that rule are printed as excepted.

Usage:
  python scripts/vulkan/spirv_vendor_lint.py build/debug/shaders/vulkan
  python scripts/vulkan/spirv_vendor_lint.py build/debug/shaders/vulkan/lmmse_encode_cfa.spv
  python scripts/vulkan/spirv_vendor_lint.py --rules

The build runs it with --quiet, which prints nothing for a module without findings.

Exit status: 0 without findings, 1 with findings, 2 when a path is absent or a file is not a
SPIR-V module.
"""

from __future__ import annotations

import argparse
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path


@dataclass(frozen=True)
class Rule:
    id: str
    title: str
    spirv_form: str
    safe_form: str
    driver: str
    effect: str
    record: str
    evidence: str
    # Module name (the .spv file name without the suffix) -> the reason the module keeps the form.
    exceptions: dict[str, str] = field(default_factory=dict)


RULES: tuple[Rule, ...] = (
    Rule(
        id="V1",
        title="variable index into an array member of a buffer record",
        spirv_form=(
            "an access chain on a PhysicalStorageBuffer pointer with a non-constant index after a "
            "struct member step on the path from the record pointer, in the same access chain or "
            "in the access chain it is based on (`record->array[i]`: slangc writes the member, the "
            "array, and the index as three access chains)"),
        safe_form=(
            "the element address by integer arithmetic, one pointer and one load: "
            "`*((int*)(record + array_offset + index * 4))` (RecordInt, RecordFloat of "
            "raw_utils.slangh)"),
        driver="AMD Adrenalin 26.12.1 Polaris/Vega (31.0.21927.6001, GCN gfx803 to gfx90c)",
        effect="the index is dropped and element 0 is read (a uniform value through v_readfirstlane)",
        record="#1592",
        evidence=(
            "ISA of lmmse_encode_cfa on the RAVEN gfx902 null device: one load of raw_fc[0] at "
            "inst_offset 220 for every sample, no load of pattern->width; v0.3.8 kernels "
            "lmmse_encode_cfa, to_linear_ref_u16_to_f32, xtrans_green, xtrans_rgba"),
    ),
    Rule(
        id="V2",
        title="more than one entry point in a module",
        spirv_form="a module with more than one OpEntryPoint",
        safe_form="one kernel in each module (alcedo_add_slang_kernels runs slangc once for each kernel)",
        driver="AMD Adrenalin Legacy 26.11.x (RDNA1, RDNA2)",
        effect="a buffer read from address zero",
        record="#1519",
        evidence="camera_color_acescc compiled to a load from address zero in a module of two entry "
                 "points, to the correct address in a module of its own (build 3017)",
    ),
    Rule(
        id="V3",
        title="member of a struct member of a buffer record",
        spirv_form=(
            "an access chain on a PhysicalStorageBuffer pointer that takes a member of a struct that "
            "is itself a member of a struct (`params->pattern.width`); the array wrapper struct of "
            "slangc (one array member) does not count as a struct"),
        safe_form=(
            "no record member is a struct: the kernel finds each record by integer address "
            "arithmetic on the uint64_t address, so each field is one access chain on the record "
            "pointer (record rule of raw_utils.slangh)"),
        driver="Intel Iris Xe",
        effect="vkCreateComputePipelines stops with an access violation for every entry point of the module",
        record="VK4 record (raw_utils.slangh)",
        evidence="the RAW kernels of VK4 with `params->pattern.width`",
    ),
    Rule(
        id="V4",
        title="element of an array of structs at a buffer address",
        spirv_form=(
            "an OpPtrAccessChain on a PhysicalStorageBuffer pointer to a struct: an element step "
            "over an array of structs (`((Row*)address)[i]`), before or without a member step"),
        safe_form=(
            "the element address by integer arithmetic and one load or store for each scalar "
            "field: `((uint*)(address + 12 * i))[2]` (LoadRow, StoreRow of sharpen.slang)"),
        driver="Intel Iris Xe (driver 32.0.101.7092)",
        effect=(
            "vkCreateComputePipelines stops with an access violation in igc64.dll (the compiler "
            "reads freed memory)"),
        record="#1614",
        evidence=(
            "sharpen_blur_h and sharpen_apply of v0.3.9 (SharpenRow, 12 bytes); a padded 16-byte "
            "SharpenRow crashes too; the same kernel with three 4-byte word stores compiles"),
    ),
)

RULES_BY_ID = {rule.id: rule for rule in RULES}

SPIRV_MAGIC = 0x07230203

# Opcodes (SPIR-V 1.6 unified grammar).
OP_NAME = 5
OP_MEMBER_NAME = 6
OP_ENTRY_POINT = 15
OP_TYPE_VECTOR = 23
OP_TYPE_MATRIX = 24
OP_TYPE_ARRAY = 28
OP_TYPE_RUNTIME_ARRAY = 29
OP_TYPE_STRUCT = 30
OP_TYPE_POINTER = 32
OP_CONSTANT = 43
OP_CONSTANT_NULL = 46
OP_FUNCTION = 54
OP_FUNCTION_END = 56
OP_FUNCTION_CALL = 57
OP_ACCESS_CHAIN = 65
OP_IN_BOUNDS_ACCESS_CHAIN = 66
OP_PTR_ACCESS_CHAIN = 67
OP_IN_BOUNDS_PTR_ACCESS_CHAIN = 70
OP_COPY_OBJECT = 83

ACCESS_CHAINS = {
    OP_ACCESS_CHAIN: "OpAccessChain",
    OP_IN_BOUNDS_ACCESS_CHAIN: "OpInBoundsAccessChain",
    OP_PTR_ACCESS_CHAIN: "OpPtrAccessChain",
    OP_IN_BOUNDS_PTR_ACCESS_CHAIN: "OpInBoundsPtrAccessChain",
}
PTR_ACCESS_CHAINS = {OP_PTR_ACCESS_CHAIN, OP_IN_BOUNDS_PTR_ACCESS_CHAIN}
# Instructions whose operands start with <result type> <result id>, the ones that make the pointers
# an access chain can be based on. The type of another result is not needed.
TYPED_RESULTS = {
    1,    # OpUndef
    55,   # OpFunctionParameter
    OP_FUNCTION_CALL,
    59,   # OpVariable
    61,   # OpLoad
    *ACCESS_CHAINS,
    81,   # OpCompositeExtract
    OP_COPY_OBJECT,
    120,  # OpConvertUToPtr
    124,  # OpBitcast
    169,  # OpSelect
    245,  # OpPhi
}

STORAGE_CLASS_PHYSICAL_STORAGE_BUFFER = 5349


class SpirvError(Exception):
    pass


@dataclass
class Chain:
    opcode: int
    result: int
    result_type: int
    base: int
    indices: list[int]
    function: int | None


@dataclass
class Step:
    kind: str  # "element", "member", "wrapper", "index", "component"
    index: int  # the index id
    constant: bool
    label: str


@dataclass
class Finding:
    module: str
    rule: Rule
    entry_points: list[str]
    instruction: str
    detail: str

    @property
    def excepted(self) -> bool:
        return self.module in self.rule.exceptions


def _string(words: list[int]) -> str:
    raw = struct.pack(f"<{len(words)}I", *words)
    return raw.split(b"\0", 1)[0].decode("utf-8", "replace")


class Module:
    def __init__(self, name: str, data: bytes) -> None:
        self.name = name
        if len(data) < 20 or len(data) % 4:
            raise SpirvError("not a SPIR-V module (size)")
        magic = struct.unpack_from("<I", data)[0]
        if magic == SPIRV_MAGIC:
            order = "<"
        elif magic == int.from_bytes(SPIRV_MAGIC.to_bytes(4, "little"), "big"):
            order = ">"
        else:
            raise SpirvError("not a SPIR-V module (magic number)")
        words = list(struct.unpack(f"{order}{len(data) // 4}I", data))

        self.names: dict[int, str] = {}
        self.member_names: dict[tuple[int, int], str] = {}
        self.entry_points: dict[int, str] = {}
        self.types: dict[int, tuple[int, list[int]]] = {}
        self.constants: dict[int, int] = {}
        self.result_types: dict[int, int] = {}
        self.chains: dict[int, Chain] = {}
        self.copies: dict[int, int] = {}
        self.callers: dict[int, set[int]] = {}

        function: int | None = None
        position = 5
        while position < len(words):
            word = words[position]
            count, opcode = word >> 16, word & 0xFFFF
            if count == 0 or position + count > len(words):
                raise SpirvError(f"instruction at word {position} runs past the end of the module")
            operands = words[position + 1:position + count]
            position += count

            if opcode == OP_NAME:
                self.names[operands[0]] = _string(operands[1:])
            elif opcode == OP_MEMBER_NAME:
                self.member_names[(operands[0], operands[1])] = _string(operands[2:])
            elif opcode == OP_ENTRY_POINT:
                self.entry_points[operands[1]] = _string(operands[2:])
            elif opcode in (OP_TYPE_VECTOR, OP_TYPE_MATRIX, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY,
                            OP_TYPE_STRUCT, OP_TYPE_POINTER):
                self.types[operands[0]] = (opcode, operands[1:])
            elif opcode == OP_CONSTANT:
                self.constants[operands[1]] = operands[2]
            elif opcode == OP_CONSTANT_NULL:
                self.constants[operands[1]] = 0
            elif opcode == OP_FUNCTION:
                function = operands[1]
            elif opcode == OP_FUNCTION_END:
                function = None
            if opcode in TYPED_RESULTS and len(operands) >= 2:
                self.result_types[operands[1]] = operands[0]
            if opcode in ACCESS_CHAINS:
                self.chains[operands[1]] = Chain(opcode, operands[1], operands[0], operands[2],
                                                 list(operands[3:]), function)
            elif opcode == OP_COPY_OBJECT:
                self.copies[operands[1]] = operands[2]
            elif opcode == OP_FUNCTION_CALL and function is not None:
                self.callers.setdefault(operands[2], set()).add(function)
        self._paths: dict[int, tuple[list[Step], int | None]] = {}

    # Types ---------------------------------------------------------------------------------------

    def _pointee(self, pointer_type: int | None) -> tuple[int | None, int | None]:
        """(storage class, pointee type) of a pointer type."""
        entry = self.types.get(pointer_type) if pointer_type is not None else None
        if not entry or entry[0] != OP_TYPE_POINTER:
            return None, None
        return entry[1][0], entry[1][1]

    def is_physical_storage_buffer_pointer(self, value: int) -> bool:
        return self._pointee(self.result_types.get(value))[0] == STORAGE_CLASS_PHYSICAL_STORAGE_BUFFER

    def _is_array_wrapper(self, type_id: int) -> bool:
        """slangc wraps an array member in a struct of one member, `_Array_<layout>_<type><n>`."""
        entry = self.types.get(type_id)
        if not entry or entry[0] != OP_TYPE_STRUCT or len(entry[1]) != 1:
            return False
        member = self.types.get(entry[1][0])
        return bool(member) and member[0] in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY)

    def _type_name(self, type_id: int | None) -> str:
        if type_id is None:
            return "?"
        return self.names.get(type_id, f"%{type_id}")

    def _value_name(self, value: int) -> str:
        if value in self.constants:
            return str(self.constants[value])
        name = self.names.get(value)
        return f"%{value}" + (f"({name})" if name else "")

    # Access chain paths --------------------------------------------------------------------------

    def _resolve(self, value: int) -> int:
        seen = set()
        while value in self.copies and value not in seen:
            seen.add(value)
            value = self.copies[value]
        return value

    def path(self, chain: Chain) -> tuple[list[Step], int | None]:
        """Steps from the record pointer to the result of the chain, and the record type."""
        cached = self._paths.get(chain.result)
        if cached is not None:
            return cached
        base = self._resolve(chain.base)
        base_chain = self.chains.get(base)
        if base_chain is not None and self.is_physical_storage_buffer_pointer(base):
            steps, root_type = self.path(base_chain)
            steps = list(steps)
        else:
            steps, root_type = [], self._pointee(self.result_types.get(base))[1]
        current = self._pointee(self.result_types.get(base))[1]
        indices = chain.indices
        if chain.opcode in PTR_ACCESS_CHAINS and indices:
            element = indices[0]
            steps.append(Step("element", element, element in self.constants,
                              f"[{self._value_name(element)}]"))
            indices = indices[1:]
        for index in indices:
            entry = self.types.get(current) if current is not None else None
            constant = index in self.constants
            if entry and entry[0] == OP_TYPE_STRUCT and constant:
                member = self.constants[index]
                kind = "wrapper" if self._is_array_wrapper(current) else "member"
                name = self.member_names.get((current, member), str(member))
                steps.append(Step(kind, index, True, f".{name}"))
                current = entry[1][member] if member < len(entry[1]) else None
            elif entry and entry[0] in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY):
                steps.append(Step("index", index, constant, f"[{self._value_name(index)}]"))
                current = entry[1][0]
            elif entry and entry[0] in (OP_TYPE_VECTOR, OP_TYPE_MATRIX):
                steps.append(Step("component", index, constant, f"[{self._value_name(index)}]"))
                current = entry[1][0]
            else:
                steps.append(Step("index", index, constant, f"[{self._value_name(index)}]"))
                current = None
        self._paths[chain.result] = (steps, root_type)
        return steps, root_type

    # Findings ------------------------------------------------------------------------------------

    def _entry_points_of(self, function: int | None) -> list[str]:
        if function is None:
            return sorted(self.entry_points.values())
        reached, pending, names = set(), [function], []
        while pending:
            current = pending.pop()
            if current in reached:
                continue
            reached.add(current)
            if current in self.entry_points:
                names.append(self.entry_points[current])
            pending.extend(self.callers.get(current, ()))
        return sorted(names) or sorted(self.entry_points.values())

    def _instruction(self, chain: Chain) -> str:
        operands = " ".join(f"%{value}" for value in [chain.base, *chain.indices])
        return f"%{chain.result} = {ACCESS_CHAINS[chain.opcode]} {operands}"

    def findings(self) -> list[Finding]:
        found: list[Finding] = []
        if len(self.entry_points) > 1:
            found.append(Finding(self.name, RULES_BY_ID["V2"], sorted(self.entry_points.values()),
                                 f"{len(self.entry_points)} OpEntryPoint",
                                 "entry points " + ", ".join(sorted(self.entry_points.values()))))
        for chain in self.chains.values():
            if not self.is_physical_storage_buffer_pointer(chain.result):
                continue
            # V4: an element step over structs; the element type is the pointee of the base.
            if chain.opcode in PTR_ACCESS_CHAINS:
                base = self._resolve(chain.base)
                storage, element = self._pointee(self.result_types.get(base))
                entry = self.types.get(element) if element is not None else None
                if storage == STORAGE_CLASS_PHYSICAL_STORAGE_BUFFER and entry and entry[0] == OP_TYPE_STRUCT:
                    found.append(Finding(self.name, RULES_BY_ID["V4"], self._entry_points_of(chain.function),
                                         self._instruction(chain),
                                         f"{self._type_name(element)}[{self._value_name(chain.indices[0])}]"))
            steps, root_type = self.path(chain)
            own = len(chain.indices)
            first_own = len(steps) - own
            text = self._type_name(root_type) + "->" + "".join(step.label for step in steps).lstrip(".")
            # V1: a variable index of this chain after a struct member step of the path.
            for position in range(first_own, len(steps)):
                step = steps[position]
                if step.constant or step.kind not in ("index", "element"):
                    continue
                if any(earlier.kind in ("member", "wrapper") for earlier in steps[:position]):
                    found.append(Finding(self.name, RULES_BY_ID["V1"], self._entry_points_of(chain.function),
                                         self._instruction(chain), text))
                    break
            # V3: a member of a struct that is a member of a struct; checked at the chain that takes
            # the inner member.
            for position in range(max(first_own, 1), len(steps)):
                inner, outer = steps[position], steps[position - 1]
                if inner.kind == "member" and outer.kind == "member":
                    found.append(Finding(self.name, RULES_BY_ID["V3"], self._entry_points_of(chain.function),
                                         self._instruction(chain), text))
                    break
        return found


def lint_file(path: Path) -> list[Finding]:
    return Module(path.stem, path.read_bytes()).findings()


def _module_files(paths: list[str]) -> list[Path]:
    files: list[Path] = []
    for raw in paths:
        path = Path(raw)
        if path.is_dir():
            files.extend(sorted(path.glob("*.spv")))
        elif path.is_file():
            files.append(path)
        else:
            raise FileNotFoundError(raw)
    return files


def print_rules(out=None) -> None:
    out = out or sys.stdout
    for rule in RULES:
        print(f"{rule.id}: {rule.title}", file=out)
        print(f"  form:      {rule.spirv_form}", file=out)
        print(f"  safe form: {rule.safe_form}", file=out)
        print(f"  driver:    {rule.driver}: {rule.effect}", file=out)
        print(f"  record:    {rule.record}; {rule.evidence}", file=out)
        for module, reason in sorted(rule.exceptions.items()):
            print(f"  exception: {module}: {reason}", file=out)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="*", help=".spv files, or folders whose .spv files are read")
    parser.add_argument("--rules", action="store_true", help="print the rule table and exit")
    parser.add_argument("--quiet", action="store_true", help="print nothing when no module has a finding")
    args = parser.parse_args(argv)
    if args.rules:
        print_rules()
        return 0
    if not args.paths:
        parser.error("give .spv files or folders, or --rules")
    try:
        files = _module_files(args.paths)
    except FileNotFoundError as missing:
        print(f"spirv_vendor_lint: {missing.args[0]}: no such file or folder", file=sys.stderr)
        return 2

    failed = 0
    excepted = 0
    for path in files:
        try:
            findings = lint_file(path)
        except (SpirvError, OSError) as error:
            print(f"{path}: error: {error}", file=sys.stderr)
            return 2
        for finding in findings:
            rule = finding.rule
            severity = "excepted" if finding.excepted else "error"
            print(f"{path}: {severity} {rule.id}: {rule.title}", file=sys.stderr)
            print(f"    entry point: {', '.join(finding.entry_points)}", file=sys.stderr)
            print(f"    instruction: {finding.instruction}  ({finding.detail})", file=sys.stderr)
            print(f"    driver:      {rule.driver}: {rule.effect}", file=sys.stderr)
            print(f"    safe form:   {rule.safe_form}", file=sys.stderr)
            print(f"    record:      {rule.record}", file=sys.stderr)
            if finding.excepted:
                print(f"    exception:   {rule.exceptions[finding.module]}", file=sys.stderr)
                excepted += 1
            else:
                failed += 1
    summary = f"spirv_vendor_lint: {len(files)} module(s), {failed} finding(s)"
    if excepted:
        summary += f", {excepted} excepted"
    if failed or excepted or not args.quiet:
        print(summary, file=sys.stderr if failed else sys.stdout)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
