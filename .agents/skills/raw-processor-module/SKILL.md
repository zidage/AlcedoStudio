---
name: raw-processor-module
description: Use when modifying the RAW Processor module in alcedo or its Vulkan RAW kernels and their CMake wiring.
---

# Raw Processor Module

Use this skill when working under `alcedo_studio/src/decoders/processor/` for RAW decode and
demosaic work.

## Workflow

- Keep RAW pipeline entrypoint changes in
  `alcedo_studio/src/decoders/processor/raw_processor.cpp`.
- Keep RAW GPU operator code under `alcedo_studio/src/decoders/processor/operators/gpu/`.
- A RAW GPU operator has a Vulkan implementation only; the Metal RAW shaders are archived in
  `alcedo_studio/deprecated/metal_backend/` (#1416).

## Rules

- Prefer adding dedicated RAW operator entrypoints instead of putting GPU dispatch directly into
  `raw_processor.cpp`.
- If a RAW operator changes output format or dimensions, update the RAW Processor integration and
  any RAW-stage tests in the same change.
