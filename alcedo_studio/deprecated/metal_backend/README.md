# Metal compute backend (archived)

This directory keeps the Metal compute backend, its tests, and its tools, kept for reference
only. The Metal backend rendered the Develop pipeline on macOS with metallib kernels, ran the
DemosaicNet (the Neural Engine demosaic) through MPSGraph, and gave the editor its frames and Mask
coverage as Metal textures. It was deprecated when macOS moved to Vulkan through MoltenVK (ALDRT
phase AL4, #1348) and was built OFF by default from #1413.

Vulkan is the only GPU backend from the plan `docs/roadmap/alcedo_studio/edit/vulkan_only_backend_plan.md`
(tracking issue #1408). Phase VO9 (#1416) archives the Metal compute backend. The release page of
the last release with the Metal backend is the build constant `kLastMultiBackendReleaseUrl`.

- The files are not built, installed, or packaged. No CMake target, source list, install rule, or
  test registration refers to this directory. The CMake file of `src/metal/` is
  `CMakeLists.archived.txt`, so that no CMake scan reads it.
- The files below `src/` and `tests/` keep their original paths relative to `alcedo_studio/`, for
  example `alcedo_studio/src/edit/runtime/metal/metal_backend.mm` is now
  `alcedo_studio/deprecated/metal_backend/src/edit/runtime/metal/metal_backend.mm`. They moved
  with `git mv`, so `git log --follow` shows their history. Only the `CMakeLists.txt` of
  `src/metal/` changed its name.
- The last revision that builds them is `b0342f9ef` (`fix/macos-vulkan-ci-tests-1432`,
  2026-12-07) with `-DALCEDO_ENABLE_METAL=ON` on macOS. The last revision that built them by
  default on macOS is `53950c68d`.
- These were removed from the files that remain; `git show b0342f9ef` has them:
  - the `HAVE_METAL` branches;
  - the option `ALCEDO_ENABLE_METAL`, the metallib rules (`alcedo_add_metal_library`), the targets
    `MetalContext`, `MetalImage`, `MetalUtils`, `MetalGeometryUtils`, `MetalDemosaicNet`,
    `MetalDemosaicNetEntry`, `EditRuntimeMetal`, and `RawProcessorOp` (it held only the Metal RAW
    encode), and the metallib copy of `alcedo_main`;
  - the `--metal` check of `alcedo-gpu-check`;
  - the metallib install of the bundle. The install removes a `Contents/Resources/metallib` folder
    that a build-tree bundle of an earlier Metal build kept, and
    `scripts/verify_macos_install_tree.sh` fails on a metallib in the bundle;
  - the CI check `NoLegacyMetalMetallibIsPackaged`;
  - the Metal frame and Mask coverage sinks (`SubmitMetalFrame`, `SubmitMetalCoverage`), the
    Metal scope analyzer, the Metal fixture fill of `EditorRhiHarness`, and the stub
    `metal_backend_host.cpp` that let builds without Metal instantiate `Renderer<MetalBackend>`.
- The Metal display interop of the Vulkan editor on macOS stays: Qt Quick renders with Metal and
  samples the Vulkan frame images as Metal textures (`vulkan_metal_lease_adapter.cpp`, metal-cpp
  in `src/third_party/`, phase VO5, #1412).
- The values `EditorBackend::Metal`, `AcceleratorBackendPreference::Metal`, and
  `GpuBackendKind::Metal`, and the zero-copy import path of `DirectFrameSink` that keys on
  `EditorBackend::Metal` (`ImportedGpuFrame`), stay until phase VO10 (#1417). A start on Metal
  reports that the backend was removed.
- The AI Denoise render test (`AiDenoiseRenderTest`) ran its model cases on Metal only; they run
  on Vulkan now. The graph compiler case that compared two capability versions uses two plain
  version numbers instead of the Metal one.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/metal/`, `src/include/metal/` | `MetalContext`, the compute pipeline cache, the metallib rules, and the Metal conversion and geometry utilities with their shaders |
| `src/image/metal_image.cpp`, `src/include/image/metal_image.hpp` | `MetalImage`, the Metal form of `GpuImageWrapper` |
| `src/edit/runtime/metal/`, `src/include/edit/runtime/metal/` | `EditRuntimeMetal`: the backend, the renderer, the Develop, camera color, Color Grade, Local Tone, mask, AI Mask coverage, DRT, DisplayToAp1, film print, film grain, and diffusion filter passes, the frame presenter, and their shaders |
| `src/edit/runtime/lens/metal/`, `src/include/edit/runtime/lens/metal/` | The Metal lens calibration operator and its shader |
| `src/decoders/processor/operators/gpu/metal_encode.cpp`, `metal_shader/`, `src/include/decoders/processor/operators/gpu/metal_encode.hpp` | The Metal RAW operators (linearization, RCD, X-Trans, highlight reconstruction, color space, DemosaicNet IO) |
| `src/decoders/processor/nn/metal_demosaicnet_*`, `src/include/decoders/processor/nn/metal_demosaicnet_*` | The MPSGraph DemosaicNet modules, the model cache, and the tile IO |
| `src/edit/scope/metal_scope_analyzer.cpp`, `metal_shader/`, `src/include/edit/scope/detail/scope_metal_shared.hpp` | The Metal scope analyzer |
| `tests/edit/runtime/metal_*`, `renderer_metal_instantiate_test.cpp`, `dag_raw_dump_main.cpp` | The Metal render tests (`GpuDagMetal*Test`), the template instantiation check, and the `DagRawDump` tool |
| `tests/raw/metal_*`, `tests/image/image_buffer_metal_test.cpp`, `tests/metal/`, `tests/ml_ops/metal_*` | The Metal RAW operator, image buffer, utility, packaged library, and DemosaicNet tests |
| `tests/resources/expected_parameters/drt/metal_*`, `tests/resources/expected_pixels/metal_neural_develop/` | The expected DRT parameter blocks and DemosaicNet pixels of the Metal tests |

## Files removed for the licence migration

The files of this archive that held code from GPL-3.0 sources (the RCD demosaic, the opposed
highlight reconstruction, AMaZE, and OpenDRT) are removed and are not distributed any more. A table
row above can name a removed file. The record of the removed files and of their purpose is
[`../license_migration/README.md`](../license_migration/README.md).
