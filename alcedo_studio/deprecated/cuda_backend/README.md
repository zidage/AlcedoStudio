# CUDA backend (archived)

This directory keeps the CUDA backend, its pairing with the Qt Quick Direct3D 11 display, its
tests, and its tools, kept for reference only. The CUDA backend rendered the Develop pipeline on
Windows with NVIDIA GPUs, ran the CUDA DemosaicNet (the Neural Engine demosaic) with CUTLASS
convolutions, and displayed the frames through CUDA/Direct3D 11 texture interop. It was deprecated
from VK19 of #1036 and was built OFF by default from #1413.

Vulkan is the only GPU backend from the plan `docs/roadmap/alcedo_studio/edit/vulkan_only_backend_plan.md`
(tracking issue #1408). Phase VO8 (#1415) archives the CUDA backend; it replaces phase VK23 of
#1036. The release page of the last release with the CUDA backend is the build constant
`kLastMultiBackendReleaseUrl`.

- The files are not built, installed, or packaged. No CMake target, source list, install rule, or
  test registration refers to this directory. The CMake files of `src/cuda/` and `tests/cuda/` are
  `CMakeLists.archived.txt`, so that no CMake scan reads them.
- The files below `src/` and `tests/` keep their original paths relative to `alcedo_studio/`, for
  example `alcedo_studio/src/cuda/prng.cu` is now
  `alcedo_studio/deprecated/cuda_backend/src/cuda/prng.cu`. The files below `repository/` keep
  their paths relative to the repository root, for example `scripts/verify_windows_cuda_modules.ps1`
  is now `alcedo_studio/deprecated/cuda_backend/repository/scripts/verify_windows_cuda_modules.ps1`.
  They moved with `git mv`, so `git log --follow` shows their history. Only the two
  `CMakeLists.txt` files changed their names.
- The CUTLASS submodule (`alcedo_studio/src/third_party/cutlass`) was removed. The CUDA
  convolutions of `src/cuda/nn/cutlass_conv2d.cu` need it again to build.
- The last revision that builds them is `1abf20dd7` (`fix/grpc-subtree-root-settings-1427`,
  2026-12-06) with `-DALCEDO_ENABLE_CUDA=ON` and the CUDA Toolkit 12.8. The last revision that
  built them by default on Windows is `53950c68d`.
- These were removed from the files that remain; `git show 1abf20dd7` has them:
  - the `HAVE_CUDA` and `__CUDACC__` branches;
  - the options `ALCEDO_ENABLE_CUDA`, `ALCEDO_BUILD_CUDA_DLLS`, and
    `ALCEDO_ENABLE_CUDA_IMAGE_GEOMETRY_OPS_TEST`, the CUDA toolkit setup of the root
    `CMakeLists.txt`, and the macro `def_cuda_library`;
  - the install of `cudart64_*.dll` and `cuda-runtime-modules.txt`;
  - the CUDA/Direct3D 11 lease adapter (`CudaD3D11LeaseAdapter`), the CUDA adapter discovery
    before the first window, the `cuda_signal_*` fields of `FrameWriteMapping`, and the CUDA
    fixture fill of `EditorRhiHarness`;
  - the CUDA driver requirement check and its notice in Settings (`CudaDriverRequirements`).
- The values `EditorBackend::Cuda`, `AcceleratorBackendPreference::CUDA`, `GpuBackendKind::CUDA`,
  the scope `GpuBackend::Cuda`, and the lease and frame values `LeaseNativeHandleKind::D3D11Texture2D`,
  `LeaseWritableResourceKind::CudaArray`, `FrameMemoryDomain::CudaDevice`, and
  `FrameWriteTargetType::CudaArray` stay until phase VO10 (#1417). A start on CUDA reports that
  the backend was removed. The queue and sink tests of the editor viewport use the lease values as
  stand-in kinds, because a Vulkan lease needs a real Vulkan target.
- The backend-neutral tests that were built only with CUDA stay in the tree:
  `import_pipeline_document_test.cpp` (target `ImportPipelineDocumentTest`), and
  `transient_buffer_arena_test.cpp` and `develop_camera_profile_import_test.cpp` (in
  `GpuDagRawInputTest`).
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/cuda/`, `src/include/cuda/` | `CudaUtils`: the CUDA neural network primitives (convolution with CUTLASS, transposed convolution, layout, structural operators), the safetensors loader on the device, the slab backend, and the PRNG |
| `src/edit/runtime/cuda/`, `src/include/edit/runtime/cuda/` | `EditRuntimeCuda`: the renderer, the render device, the plan executor, the Develop, camera color, Color Grade, neighbor grade, Local Tone, DRT, film, mask, AI Mask coverage, raster, and diffusion filter passes, and the frame presenter |
| `src/edit/runtime/lens/cuda/`, `src/include/edit/runtime/lens/cuda/` | The CUDA lens calibration and geometry operators |
| `src/decoders/processor/operators/gpu/cuda_*`, `src/include/decoders/processor/operators/gpu/cuda_*`, `src/include/decoders/processor/cuda_tile_jobs.hpp` | The CUDA RAW operators (white balance, RCD, X-Trans, highlight reconstruction, color space, DNG warp) and the DemosaicNet entry |
| `src/decoders/processor/nn/demosaicnet_*`, `src/include/decoders/processor/nn/demosaicnet_*` | `DemosaicNet` and `CudaDemosaicNetEntry`: the Bayer and X-Trans modules, the preprocess, the weight cache, and the profiler. `demosaicnet_specs.hpp` and `demosaicnet_preprocess_common.hpp` stay: Vulkan and Metal use them |
| `src/edit/scope/cuda_scope_analyzer.cu`, `src/include/edit/scope/detail/scope_cuda_shared.cuh` | The CUDA scope analyzer |
| `src/ui/editor_rhi/cuda_adapter_discovery.cpp`, `src/include/ui/editor_rhi/cuda_adapter_discovery.hpp`, `src/include/ui/edit_viewer/d3d_cuda_interop_utils.hpp` | The CUDA adapter discovery and the CUDA/Direct3D 11 interop helpers |
| `src/utils/cuda/`, `src/include/utils/cuda/` | `CudaDriverRequirements`: the NVIDIA driver version check |
| `tests/cuda/`, `tests/ml_ops/*.cu`, `tests/ml_ops/cuda_tile_jobs_test.cpp`, `tests/ml_ops/safetensors_test.cpp` | `CudaPrngTest` and `MlOpsTest` |
| `tests/edit/runtime/cuda_*`, `tests/edit/runtime/graph_image_cache_test.cpp`, `parameter_arena_test.cpp`, `texture_lease_test.cpp`, `transient_and_cache_test.cpp`, `tests/edit/pipeline/pipeline_document_render_test.cpp` | The CUDA render tests (`GpuDagCuda*Test`, `PipelineDocumentRenderTest`) |
| `tests/raw/cuda_*`, `tests/color/color_encoding_cuda_test.cu`, `tests/app/editor_geometry_overlay_pipeline_test.cpp`, `tests/ui/d3d_cuda_interop_utils_test.cpp`, `tests/utils/cuda_driver_requirements_test.cpp` | The CUDA RAW, color encoding, geometry overlay, interop, and driver check tests |
| `tests/resources/expected_parameters/drt/cuda_*`, `tests/resources/expected_pixels/cuda_neighbor_grade/` | The expected DRT parameter blocks and neighbor grade pixels of the CUDA tests |
| `repository/scripts/verify_windows_cuda_modules.ps1` | The package check of the CUDA DLLs that `cuda-runtime-modules.txt` named |

## Files removed for the licence migration

The files of this archive that held code from GPL-3.0 sources (the RCD demosaic, the opposed
highlight reconstruction, AMaZE, and OpenDRT) are removed and are not distributed any more. A table
row above can name a removed file. The record of the removed files and of their purpose is
[`../license_migration/README.md`](../license_migration/README.md).
