# OpenCL backend (archived)

This directory keeps the OpenCL backend, its pairing with the Qt Quick OpenGL display, its tests,
and its tools, kept for reference only. The OpenCL backend rendered the Develop pipeline on
Windows and Linux and displayed the frames through OpenCL/OpenGL texture sharing, or through a
host copy and a QRhi texture upload on Linux GPUs without GL sharing. It was the start fallback
of Vulkan until #1409 and was built OFF by default from #1413.

Vulkan is the only GPU backend from the plan `docs/roadmap/alcedo_studio/edit/vulkan_only_backend_plan.md`
(tracking issue #1408). Phase VO7 (#1414) archives the OpenCL backend; it replaces phase VK22 of
#1036. The release page of the last release with the OpenCL backend is the build constant
`kLastMultiBackendReleaseUrl`.

- The files are not built, installed, or packaged. No CMake target, source list, install rule, or
  test registration refers to this directory. The CMake file of `src/opencl/` is
  `src/opencl/CMakeLists.archived.txt`, so that no CMake scan reads it.
- The files below `src/` and `tests/` keep their original paths relative to `alcedo_studio/`, for
  example `alcedo_studio/src/opencl/opencl_context.cpp` is now
  `alcedo_studio/deprecated/opencl_backend/src/opencl/opencl_context.cpp`. The files below
  `repository/` keep their paths relative to the repository root, for example
  `scripts/amd_opencl/ocl_probe.cpp` is now
  `alcedo_studio/deprecated/opencl_backend/repository/scripts/amd_opencl/ocl_probe.cpp`.
  They moved with `git mv`, so `git log --follow` shows their history. Only
  `src/opencl/CMakeLists.txt` changed its name.
- The last revision that builds them is `5b8db104e` (`feature/vulkan-options-off-1413`,
  2026-12-06) with `-DALCEDO_ENABLE_OPENCL=ON`. The last revision that built them by default on
  Windows is `53950c68d`.
- The `HAVE_OPENCL` branches of the files that stay, the option `ALCEDO_ENABLE_OPENCL`, the
  install rule `alcedo_install_opencl_sources`, the OpenCL/OpenGL lease adapter
  (`OpenClOpenGlLeaseAdapter`, `FinishOpenGlBeforeOpenClSharedTextureReuse`), the OpenGL context
  sharing at the start (`OpenClGlSharingBootstrap`, `Qt::AA_ShareOpenGLContexts`), and the Linux
  host upload of the editor viewport (`DirectFrameSink::SubmitHostFrame`,
  `DrainPendingHostFrames`, `TakePendingHostCoverage`) were removed from the files that remain;
  `git show 5b8db104e` has them.
- The values `EditorBackend::OpenCl`, `AcceleratorBackendPreference::OpenCL`,
  `GpuBackendKind::OpenCL`, and the scope `GpuBackend::OpenCL` stay until phase VO10 (#1417); a
  start on OpenCL reports that the backend was removed.
- The AMD driver check of the Vulkan kernels (`scripts/amd_opencl/amd_vulkan_check.py`) stays. It
  downloads the Adrenalin package itself (`fetch`); before this phase it used
  `amd_opencl_check.py fetch`.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/opencl/`, `src/include/opencl/` | `OpenClContext`, `OpenClRuntime`, the program library, the kernel cache, the program registry, the geometry utilities, the OpenCL neural network primitives (`OpenClNn`), and the shared OpenCL C headers |
| `src/edit/runtime/opencl/`, `src/include/edit/runtime/opencl/` | `EditRuntimeOpenCl`: the renderer, the Develop, Color Grade, Local Tone, DRT, film, mask, AI Mask coverage, and diffusion filter passes, the frame presenter, and their `.cl` programs |
| `src/edit/runtime/lens/opencl/`, `src/include/edit/runtime/lens/opencl/` | The OpenCL lens calibration operators and `lens_calib.cl` |
| `src/decoders/processor/operators/gpu/opencl_*`, `src/include/decoders/processor/operators/gpu/opencl_*` | The OpenCL RAW encode functions, the RAW and DemosaicNet program registrations, and their `.cl` programs (`opencl_shader/`) |
| `src/decoders/processor/nn/opencl_*`, `src/include/decoders/processor/nn/opencl_*` | `OpenClDemosaicNet`: the module, the tiled run, and the weight cache |
| `src/edit/scope/opencl_*`, `src/include/edit/scope/opencl_*`, `src/include/edit/scope/detail/scope_opencl_shared.hpp` | The OpenCL scope analyzer and its programs |
| `src/image/opencl_image.cpp`, `src/include/image/opencl_image.hpp` | `OpenClImage`, the OpenCL storage of `ImageBuffer` |
| `tests/opencl/`, `tests/edit/runtime/opencl_*`, `tests/color/color_encoding_opencl_test.cpp`, `tests/image/image_buffer_opencl_test.cpp`, `tests/raw/opencl_cuda_full_pipeline_benchmark.cpp` | The OpenCL tests and the OpenCL/CUDA pipeline benchmark |
| `tests/resources/expected_parameters/drt/opencl_*` | The expected DRT parameter blocks of the OpenCL DRT tests |
| `repository/scripts/amd_opencl/amd_opencl_check.py`, `ocl_probe.cpp`, `gbk.manifest` | The offline compile check of the OpenCL programs with the AMD Windows driver compiler |
| `repository/scripts/tests/verify_gpu_package_test.ps1` | The check of the packaged OpenCL program sources with `alcedo-gpu-check --opencl` |
| `repository/docs/linux-port-audit.md` | The verification record of the Linux OpenCL port (PR #87) |
| `repository/.agents/skills/opencl-program-registry/SKILL.md` | The agent skill of the OpenCL program registration (archived in phase VO11, #1418) |

## Files removed for the licence migration

The files of this archive that held code from GPL-3.0 sources (the RCD demosaic, the opposed
highlight reconstruction, AMaZE, and OpenDRT) are removed and are not distributed any more. A table
row above can name a removed file. The record of the removed files and of their purpose is
[`../license_migration/README.md`](../license_migration/README.md).
