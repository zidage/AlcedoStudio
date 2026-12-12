# Vulkan as the only GPU backend: retirement of CUDA, OpenCL, and Metal compute

- Date: 2026-12-06
- Status: complete except VO3 (#488). Stack #1422 merged in `1220b69b1` on 2026-12-07.
- Tracking issue: #1408
- Parent plan: [vulkan_compute_backend_plan.md](vulkan_compute_backend_plan.md) (#1036). This plan
  replaces its phases VK22 and VK23 and adds the Metal part.
- Related plans: [aldrt_display_transform_plan.md](aldrt_display_transform_plan.md) (#1343),
  [gpu_dag_final_removal_phase_plan.md](gpu_dag_final_removal_phase_plan.md) (the archive rules).
- Source revision of the audit: `13ce71ea5`. The audit read source and build files. It ran no build
  and no test.

## 1. Background

### 1.1 How the application got four backends

| Backend | Platform | Display pairing | Role before this plan |
| --- | --- | --- | --- |
| CUDA | Windows, NVIDIA | Qt Quick on Direct3D 11 | First GPU backend. Deprecated since VK19 (2026-11-29). |
| Metal | macOS | Qt Quick on Metal | macOS product backend until ALDRT phase AL4 (2026-12-04), then the start fallback of Vulkan. |
| OpenCL | Windows, Linux | Qt Quick on OpenGL | Second Windows backend and the first Linux port (PR #87). Start fallback of Vulkan since VK19. |
| Vulkan | Windows, macOS (MoltenVK), Linux | Qt Quick on Vulkan; Qt Quick on Metal on macOS | Default on Windows from VK19, on macOS from AL4, on Linux from #1336. |

Each GPU operator had up to four implementations: a `.cu` file, a `.metal` shader, a `.cl` source,
and a `.slang` kernel. Each backend also had its own display pairing, its own tests, and its own
package files.

### 1.2 Why the three backends leave now

- Vulkan is the most complete backend. ALDRT, the default display transform, and the LMMSE
  demosaic exist on Vulkan only. A default document fails on CUDA, OpenCL, and Metal with
  `ALDRT is not implemented on <backend>.`, so the fallback backends can show only documents with
  an older display transform.
- One operator change costs four implementations and four comparison runs. The project rule since
  2026-11-28 asks for the Vulkan implementation only, so the other three fall behind with each new
  operator.
- The start fallback added a large amount of start code: a candidate chain, a start override, a
  session marker, a second process start for the OpenGL attribute, and the Settings controls for
  them. This code exists only to reach a backend that renders an older feature set.
- The build carries the CUDA toolkit, the CUTLASS submodule, the OpenCL loader, the metallib rules,
  and three sets of package checks. The Windows debug build and the installer both get smaller
  without them.

### 1.3 User decisions of 2026-12-06

1. The build compiles Vulkan only. CUDA, OpenCL, and Metal compute leave the build.
2. A start uses Vulkan. A Vulkan start that fails ends with an error. The error text sends the
   user to the last release that has the three backends. The start chain of #1284 and #1300 to
   #1303 that starts another backend is removed.
3. The Vulkan start check in a child process (#1302) stays. Its failure ends the start with the
   error dialog.
4. The Vulkan tests stop the comparison with a second backend. The user judges image correctness by
   eye; a tolerance of 1e-4 or 1e-5 against another backend is outside the test scope.
5. Removed code goes to `alcedo_studio/deprecated/` as whole files (project rule for legacy code).

These decisions replace the paragraph "GPU backends" of `AGENTS.md` where it authorizes a start
fallback. Phase VO1 rewrites that paragraph.

## 2. Target state

- One backend value. `EditorBackend`, `AcceleratorBackendPreference`, `GpuBackendKind`, and the
  scope `GpuBackend` each name Vulkan (and `None` where a type needs an empty value).
- One start path: start check (when no pass is saved for this GPU driver and application version),
  Vulkan context, Qt Quick device, window. Each failure opens the backend error dialog with the
  real error, the log path, and the link to the last release with the three backends. Then the
  process ends.
- Kept from #1298 to #1304: the error record, the backend error dialog, the start check, and the
  one render retry after an out-of-device-memory error.
- macOS keeps the Metal display interop: Qt Quick renders with Metal on the `MTLDevice` that
  MoltenVK exports, and metal-cpp gives the command queue. This is display code of the Vulkan
  backend. It builds on Apple with Vulkan and needs no Metal compute target.
- AI Denoise (ONNX Runtime with DirectML or Core ML) and the Rust sidecar (AI masks, semantic
  search) keep their providers. They are independent of the render backend.
- Tests name Vulkan explicitly. A test asserts invariants of the Vulkan result.

## 3. Current source audit

| Area | Current owner and path | Current behavior | Required change |
| --- | --- | --- | --- |
| Start choice | `ui/editor_rhi/editor_backend.{hpp,cpp}` | `ChooseEditorBackendForStart`, `VulkanFallbackBackend`, `OtherFallbackBackend`, `EditorBackendStartCandidates`, `StartFirstEditorBackend`, `ALCEDO_EDITOR_BACKEND_START_FAILURES` | One Vulkan start; the chain is removed (VO1). |
| Start override | `ui/editor_rhi/editor_backend_start_override.cpp`, `album_backend/backend_start_service.cpp`, `BackendErrorDialog.qml`, `SettingDialog.qml` | "Use <backend> and Restart" writes `gpu/vulkanStartOverride/*`; Settings shows "Fallback backend" and "Try Vulkan Again" | Removed (VO1). The dialog keeps the error, the log path, and the release link. |
| Session marker | `ui/editor_rhi/vulkan_session_marker.cpp` | A marker of a Vulkan session without a clean exit moves the next start to the fallback backend | Removed (VO2). |
| Start check | `ui/editor_rhi/vulkan_start_check.cpp`, `tools/gpu_kernel_check.cpp` | `VulkanStartCheckApplies` is true for a Vulkan start that has a fallback backend; a failure writes the override | Applies to each Vulkan start; a failure ends the start with the dialog (VO1). |
| GUI and headless start | `ui/alcedo_main/main.cpp` (about lines 304 to 580), `automation/headless_host.cpp` (about lines 368 to 415) | Both walk the candidate list | Both call the one start path (VO1, VO2). |
| Default backend of tests | `edit/pipeline/pipeline_accelerator.cpp`, `pipeline_executor.hpp`, `pipeline_service.hpp` | `TestDefault` resolves to OpenCL, CUDA, or Metal and never to Vulkan; it is the default of `PipelineExecutor` and `PipelineMgmtService` | #488: remove `TestDefault`; tests name Vulkan (VO3). |
| Vulkan test registration | `tests/edit/CMakeLists.txt` (about lines 210 to 613), `tests/raw/CMakeLists.txt`, `tests/vulkan/CMakeLists.txt` | 18 targets compare Vulkan with OpenCL, Metal, or CUDA; one block requires Vulkan and a second backend and also holds `VulkanExportTest`, `VulkanBackendErrorTest`, `VulkanScopeProbeTest`, and three benchmarks | Each Vulkan target requires Vulkan only; the comparison code is removed (VO4). |
| macOS display | `ui/editor_rhi/editor_startup.cpp`, `vulkan_metal_lease_adapter.cpp`, `ui/editor_rhi/CMakeLists.txt`, root `CMakeLists.txt` (`ALCEDO_VULKAN_EDITOR_ENABLED`) | The Vulkan editor on macOS compiles only with `HAVE_METAL` | A separate condition: Apple and Vulkan (VO5). |
| Worker threads on macOS | `concurrency/thread_pool.cpp` | An `NS::AutoreleasePool` around each task, only with `HAVE_METAL` | The pool follows `__APPLE__` (VO5). |
| Build options | root `CMakeLists.txt`, `CMakePresets.json` | CUDA and OpenCL default ON on Windows, Metal ON on Apple; presets `linux_opencl_debug` and `macos_arm_metal_ci` | Defaults OFF, then the options are removed with each archive (VO6 to VO9). |
| `VulkanContext` link form | `vulkan/CMakeLists.txt` | A DLL only with `ALCEDO_BUILD_CUDA_DLLS` and CUDA | One fixed form that gives one singleton in the process (VO6). |
| Package checks | `scripts/verify_windows_install_tree.ps1`, `verify_windows_cuda_modules.ps1`, `package_windows.ps1`, `package_macos.sh`, `verify_macos_install_tree.sh` | Require `editruntimecuda.dll`, `cudart64_*.dll`, the OpenCL sources, and the metallib files | Require the Vulkan kernels and `alcedo-gpu-check --vulkan` (VO6). |
| OpenCL backend | `src/opencl/`, `include/opencl/`, `EditRuntimeOpenCl`, OpenCL RAW operators, `OpenClNn`, OpenGL lease adapter, Linux host upload | Compiled with `HAVE_OPENCL` | Archive (VO7). |
| CUDA backend | `src/cuda/`, `EditRuntimeCuda`, CUDA RAW operators, `DemosaicNet`, `cuda_adapter_discovery.cpp`, Direct3D 11 lease adapter, CUTLASS submodule | Compiled with `HAVE_CUDA` | Archive (VO8). |
| Metal compute backend | `src/metal/` (metallib rules, `MetalImage`, `MetalUtils`), `EditRuntimeMetal`, Metal RAW operators, MPSGraph DemosaicNet, Metal frame and mask sinks | Compiled with `HAVE_METAL` | Archive (VO9). The display interop of VO5 stays. |
| Backend values and Settings | the four enums, `--editor-backend`, `gpu/acceleratorBackend`, `project_module.cpp`, `SettingDialog.qml` | A backend list with `(Deprecated)` entries and a `CPU` entry | One value; Acceleration shows the Vulkan device (VO10). |

Counts of the audit: 120 source files outside the tests and 44 test files contain `HAVE_CUDA`,
`HAVE_OPENCL`, or `HAVE_METAL`. The single-backend test files are about 30 for CUDA in `tests/edit`
plus 17 elsewhere, 17 for OpenCL in `tests/edit` plus 8 elsewhere, and 19 for Metal in `tests/edit`
plus 9 elsewhere.

## 4. Order of the phases and its reasons

The order keeps `main` buildable and releasable after each phase.

1. The start chain leaves first (VO1, VO2). It is product behavior, it is independent of the build
   options, and it removes the last product caller of the three backends.
2. The tests move to Vulkan (VO3, VO4). With the three options OFF, `TestDefault` gives no backend
   and the Vulkan test block is empty, so these phases come before the build switch.
3. macOS gets its display condition (VO5). With `ALCEDO_ENABLE_METAL` OFF and the current
   condition, the Vulkan start on macOS reports "requires macOS (with Metal)".
4. The options go OFF while the code stays in the tree (VO6). One release ships in this state. A
   build problem then has a one-line return path.
5. The archives follow, one backend for each phase (VO7, VO8, VO9), then the values and the
   Settings page (VO10), then the documents and the old issues (VO11).

## 5. Phases

| Phase | Issue | Content | Depends on | Estimate (changed lines; file moves excluded) | Status |
| --- | --- | --- | --- | --- | --- |
| VO1 | #1409 | One Vulkan start: remove the candidate chain and the start override; a failed start check ends the start | none | 1600 to 2000, mostly removal | complete (PR #1420) |
| VO2 | #1410 | Remove the Vulkan session marker | VO1 | 600 to 800, removal | complete (PR #1421) |
| VO3 | #488 | Remove `AcceleratorBackendPreference::TestDefault`; tests name Vulkan | none | 800 to 1400 | open (#488); the stack keeps `TestDefault` as a Vulkan alias |
| VO4 | #1411 | Vulkan tests without a second backend; Vulkan targets require Vulkan only | none | 1200 to 1800 | complete (PR #1423) |
| VO5 | #1412 | macOS: the Metal display interop of the Vulkan editor builds without `HAVE_METAL` | none | 200 to 400 | complete (PR #1424) |
| VO6 | #1413 | Options OFF by default, presets, CI, package checks, `VulkanContext` link form | VO1 to VO5 | 500 to 900 | complete (PR #1426) |
| VO7 | #1414 | Archive OpenCL and the OpenGL pairing | VO6 | 1000 to 1600 | complete (PR #1429, gRPC fix PR #1430) |
| VO8 | #1415 | Archive CUDA and the Direct3D 11 pairing | VO6 | 1200 to 1800 | complete (PR #1431, macOS CI fix PR #1433) |
| VO9 | #1416 | Archive Metal compute | VO6 | 1000 to 1600 | complete (PR #1434) |
| VO10 | #1417 | One backend value; Settings > Acceleration shows the Vulkan device | VO7 to VO9 | 800 to 1400 | complete (PR #1436) |
| VO11 | #1418 | Documents, `AGENTS.md`, skills, and the issues of the three backends | VO10 | 400 to 800 | complete (PR #1439) |

An archive phase that passes 2000 changed lines splits by module: runtime passes, RAW operators,
display pairing, tests.

### VO1: one Vulkan start

- Remove `VulkanFallbackBackend`, `OtherFallbackBackend`, `EditorBackendStartCandidates`,
  `StartFirstEditorBackend`, `OtherBackendForSession`, `RecordVulkanFallback`, the failure encoding
  for `ALCEDO_EDITOR_BACKEND_START_FAILURES`, and `StartAgainOnTheNextBackend` in `main.cpp`.
- Remove the start override: `editor_backend_start_override.cpp`, `BackendStartService`,
  `EditorBackendSource::StartOverride`, the dialog action "Use <backend> and Restart", and the
  Settings rows "Fallback backend" and "Try Vulkan Again".
- `VulkanStartCheckApplies` is true for each start on Vulkan. A failed check gives the error record
  `start_check_failed`; the GUI start shows the dialog and ends, and the headless host returns the
  record to its caller.
- The backend error dialog shows the error text, the log path, and one link: the release page of
  the last release with the three backends. The link is a build constant next to the application
  version.
- The start deletes the stored keys `gpu/vulkanStartOverride/*` of older versions.
- `--editor-backend` keeps its tokens in this phase; a token other than `vulkan` starts that backend
  with its own error and without a second attempt. VO10 removes the flag.
- Rewrite the paragraph "GPU backends" of `AGENTS.md`: Vulkan only, a failed start reports the
  error, the out-of-device-memory retry stays the one render retry.
- Tests: `editor_rhi_backend_types_test.cpp` asserts the one start choice;
  `vulkan_start_check_test.cpp` asserts that a failed check gives the record and no stored
  override. `backend_start_service_test.cpp` and `editor_backend_start_override_test.cpp` leave.
- Exit criteria: a search of `alcedo_studio/src` for `Fallback`, `StartOverride`, and
  `START_FAILURES` finds no start code; a start with
  `ALCEDO_VULKAN_START_CHECK_TEST_FAULT=wrong_image` shows the dialog and exits with a nonzero code.

### VO2: remove the Vulkan session marker

- Remove `vulkan_session_marker.{hpp,cpp}`, the marker code of `main.cpp`, `NoteEditorPhotoOpened`,
  `NoteEditorFrameShown`, `SetEditorFrameShownHandler`, the category `previous_session_crashed`,
  and `vulkan_session_marker_test.cpp`.
- The start deletes the stored marker keys of older versions.
- Effect for the user: a driver crash after a passed start check gives the same start again on
  Vulkan. The start check and the error record are the two reports that remain.
- Exit criteria: a search for `SessionMarker` finds no source.

### VO3: remove `TestDefault` (#488)

- `PipelineExecutor` and `PipelineMgmtService` take the backend as a required argument.
- `ExportService`, `ThumbnailService`, and `SemanticInputImageService` take the backend from
  `PipelineService`; the branch for a null service reports an error.
- Tests use `test::kDefaultDocumentRenderBackend` (Vulkan).
- Exit criteria: the enum has no `TestDefault`; the tests of `tests/app` and `tests/edit/pipeline`
  that created an executor without a backend pass on Vulkan.

### VO4: Vulkan tests without a second backend

- Remove `vulkan_reference_backend_support.hpp`, `vulkan_opencl_comparison.hpp`,
  `vulkan_raw_operators_test_support.hpp` comparison parts, the options
  `ALCEDO_VULKAN_NEURAL_CUDA_REFERENCE` and `ALCEDO_VULKAN_FILM_PRINT_CUDA_REFERENCE`, and each
  assertion that reads a second backend.
- Keep the assertions on the Vulkan result alone: image size and format, finite values, value
  range, neutral input gives neutral output, identity parameters give the input, and the error
  texts. A test case whose only assertion is the comparison is removed.
- Each Vulkan target of `tests/edit`, `tests/raw`, and `tests/vulkan` has the condition
  `ALCEDO_VULKAN_ENABLED`.
- Exit criteria: a configure with CUDA, OpenCL, and Metal OFF creates `VulkanExportTest`,
  `VulkanBackendErrorTest`, `VulkanScopeProbeTest`, and the other Vulkan targets, and they pass.

### VO5: macOS display interop without `HAVE_METAL`

- The condition of the macOS Vulkan editor code is `__APPLE__` and `HAVE_VULKAN`
  (`editor_startup.cpp`, `editor_startup.hpp`, `vulkan_metal_lease_adapter.cpp`,
  `vulkan_lease_adapter.cpp`). `ALCEDO_VULKAN_EDITOR_ENABLED` is ON for Apple with Vulkan.
- `EditorRhiViewport`, `EditorRhiBackendTypes`, and `EditorRhiHarnessLib` link `alcedo::metal_cpp`
  on Apple with Vulkan. The metal-cpp submodule check follows the same condition.
- The autorelease pool of `thread_pool.cpp` follows `__APPLE__`.
- Exit criteria on the Mac: a configure of `macos_debug` with `-DALCEDO_ENABLE_METAL=OFF` builds
  `alcedo_main`; `alcedo-gpu-check --vulkan` passes; the user confirms a photo in the editor.

### VO6: options OFF

- Root `CMakeLists.txt`: the three defaults are OFF on each platform. The presets state the values
  explicitly. Remove `linux_opencl_debug`. Rename `macos_arm_metal_ci` to `macos_arm_vulkan_ci`
  and give its test preset a label that the Vulkan tests have.
- `VulkanContext` gets one link form for each platform, chosen so that the executable and
  `EditPipeline` share one singleton.
- Package scripts check the Vulkan kernel folder and run `alcedo-gpu-check --vulkan`; the CUDA,
  OpenCL, and metallib checks leave.
- `.github/workflows/cpp-ci.yml` uses the renamed preset.
- Exit criteria: `win_debug`, `win_release`, `macos_debug`, `macos_release`, and `linux_release`
  configure and build with the three options OFF; the Windows installer holds no `cudart64_*.dll`,
  no `EditRuntimeCuda.dll`, and no `opencl` folder; the macOS package holds no metallib.

### VO7, VO8, VO9: the archives

Each archive phase has the same form:

1. `git mv` the whole files of the backend to `alcedo_studio/deprecated/<backend>_backend/` with
   their relative paths and a `README.md` (date, last revision that built them, this plan).
2. Remove the backend branches from the files that stay (`#ifdef HAVE_<BACKEND>` blocks, `switch`
   cases, CMake blocks, install rules).
3. Remove the build option and the compile definition.
4. Move the single-backend tests and their expected-parameter files with the backend.

| Phase | Whole files | Pairing and extras |
| --- | --- | --- |
| VO7 OpenCL | `src/opencl/`, `include/opencl/`, `EditRuntimeOpenCl`, OpenCL RAW operators, `OpenClNn`, `OpenClDemosaicNet`, `opencl_image.cpp`, `tests/opencl/`, `opencl_*_test.cpp` | OpenGL lease adapter, `OpenClGlSharingBootstrap`, `Qt::AA_ShareOpenGLContexts`, Linux host upload, `alcedo_install_opencl_sources`, `scripts/amd_opencl/ocl_probe.cpp` and `amd_opencl_check.py`, `docs/linux-port-audit.md` |
| VO8 CUDA | `src/cuda/`, `EditRuntimeCuda`, CUDA RAW operators, `DemosaicNet`, `CudaDemosaicNetEntry`, `tests/cuda/`, `cuda_*_test.cpp`, `tests/ml_ops/*.cu` | `cuda_adapter_discovery.cpp`, Direct3D 11 lease adapter, `d3d_cuda_interop_utils.hpp`, `def_cuda_library`, `ALCEDO_BUILD_CUDA_DLLS`, `cuda-runtime-modules.txt`, `verify_windows_cuda_modules.ps1`, the CUTLASS submodule, `CudaDriverRequirements` |
| VO9 Metal compute | `src/metal/` except what VO5 keeps, `EditRuntimeMetal`, Metal RAW operators, `MetalDemosaicNet*`, `tests/metal/`, `metal_*_test.*` | `SubmitMetalFrame`, `ConsumeMetal`, `alcedo_install_metal_runtime_libs`, the metallib copy of `alcedo_main`, the `raw-processor-module` skill section of `AGENTS.md` |

Exit criteria of each: a search of `alcedo_studio/src` and `alcedo_studio/tests` for the compile
definition of the backend finds nothing; `DeprecatedLegacyArchiveIsOutsideCompileGraph` passes; the
product presets build.

### VO10: one backend value

- `EditorBackend`, `AcceleratorBackendPreference`, `GpuBackendKind`, and scope `GpuBackend` lose
  the CUDA, OpenCL, Metal, and CPU values. A type with one remaining value is removed where its
  callers need no value.
- Remove `--editor-backend` from `alcedo_main` and `alcedo-cli`, and the read of
  `gpu/acceleratorBackend`. The start deletes the stored key.
- Settings > Acceleration shows the Vulkan device name, the driver version, and the start check
  state. The backend combo box leaves.
- Exit criteria: a stored `gpu/acceleratorBackend=opencl` of an older version gives a normal Vulkan
  start.

### VO11: documents and issues

- `README.md`, `README.zh-CN.md`, `docs/build_from_source.md`, `docs/ai_denoise.md`, `AGENTS.md`
  (project overview, build section, architecture, key technical notes, skills), and the master
  plan status of VK22 and VK23.
- Close as not planned, with a link to this plan, the issues that describe only an archived
  backend: #285, #496, #497, #559, #649, #650, #825, #829, #869, #972, #973, #1081, #1201, #1235,
  #1249. Read #290, #870, #905, and #993 again and keep the part that applies to Vulkan.

## 6. Risks

| Risk | Effect | Answer |
| --- | --- | --- |
| A GPU with no Vulkan 1.3 driver (risk R6 of the parent plan) | The application ends at the start with the error dialog | The dialog links the last release with the three backends. The user accepted this on 2026-12-06. |
| A driver crash after a passed start check | Each start crashes again; the session marker that detected it is gone | The error record and the log remain. A report from users reopens the question. |
| MoltenVK on worker threads without an autorelease pool | Objective-C objects of MoltenVK accumulate | VO5 keeps the pool on Apple. |
| Two `VulkanContext` singletons after the link form change | Two devices in one process | VO6 fixes the link form and checks the address of the singleton from the executable and from `EditPipeline`. |
| Tests lose the numeric comparison | A numeric regression of a kernel passes the tests | Accepted by the user. Visual review of the editor is the check. |

## 7. Names, options, and stored keys

| Name | Kind | Meaning | State after this plan | Phase |
| --- | --- | --- | --- | --- |
| `ALCEDO_ENABLE_CUDA` / `HAVE_CUDA` | build option / compile definition | Compiles the CUDA backend | removed | VO6 (OFF), VO8 |
| `ALCEDO_ENABLE_OPENCL` / `HAVE_OPENCL` | build option / compile definition | Compiles the OpenCL backend | removed | VO6 (OFF), VO7 |
| `ALCEDO_ENABLE_METAL` / `HAVE_METAL` | build option / compile definition | Compiles the Metal compute backend and, today, the macOS Vulkan display | removed | VO5, VO6 (OFF), VO9 |
| `ALCEDO_ENABLE_VULKAN` / `HAVE_VULKAN` | build option / compile definition | Compiles the Vulkan backend | kept, ON on each platform | VO6 |
| `ALCEDO_BUILD_CUDA_DLLS` | build option | Builds the CUDA targets, `VulkanContext`, and `OpenClContext` as DLLs | removed | VO6, VO8 |
| `ALCEDO_VULKAN_EDITOR_ENABLED` | CMake variable | The Vulkan editor display builds on this platform | ON with Vulkan | VO5 |
| `--editor-backend` | command line flag | Names the backend of one start | removed | VO10 |
| `gpu/acceleratorBackend` | stored setting | The backend of Settings > Acceleration | deleted at the start | VO10 |
| `gpu/vulkanStartOverride/*` | stored setting | The start override of "Use <backend> and Restart" | deleted at the start | VO1 |
| `gpu/vulkanStartCheck/*` | stored setting | A passed start check for a GPU driver and application version | kept | none |
| Vulkan session marker keys | stored setting | A Vulkan session that has not shown its first frame | deleted at the start | VO2 |
| `ALCEDO_EDITOR_BACKEND_START_FAILURES` | environment variable | Carries start failures to the next process of one start | removed | VO1 |
| `ALCEDO_VULKAN_START_CHECK_TEST_FAULT` | environment variable | Test faults of the start check: `crash`, `hang`, `wrong_image` | kept | none |
| `AcceleratorBackendPreference::TestDefault` | enum value | Backend of an executor that a test creates without a backend | removed | VO3 |
