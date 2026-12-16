# Architecture

This document describes the structure of the Alcedo Studio source tree and the rules that keep it.
[AGENTS.md](../../AGENTS.md) gives the summary; this document is the full text.

Contents:

- [Product](#product)
- [Source layout](#source-layout)
- [Dependency direction](#dependency-direction)
- [Edit pipeline and render](#edit-pipeline-and-render)
- [GPU backend](#gpu-backend)
- [Library and storage](#library-and-storage)
- [Application services](#application-services)
- [UI](#ui)
- [Platform notes](#platform-notes)
- [Related documents](#related-documents)

## Product

**Alcedo Studio** is a RAW photo editor and digital asset management (DAM) system written in
C++20. Image processing runs on Vulkan (Windows, Linux, and macOS through MoltenVK). The library
("Sleeve") is a virtual file system in a DuckDB project file (`.alcd`). The whole UI is Qt 6 QML /
Qt Quick with C++ backends.

## Source layout

First-party code is in `alcedo_studio/`:

| Path | Content |
| --- | --- |
| `alcedo_studio/src/<module>/` | Sources of a module |
| `alcedo_studio/src/include/<module>/` | Public headers of the module (`ALCEDO_INCLUDE_ROOT`) |
| `alcedo_studio/tests/<module>/` | Tests of the module; shared test helpers are in `tests/support/` |
| `alcedo_studio/deprecated/` | Archived code that is not built. Do not restore code from it into the build. |
| `alcedo_studio/src/third_party/`, `alcedo_studio/third_party/` | Third-party code and submodules |

The modules of `alcedo_studio/src/`, in the build order of `alcedo_studio/src/CMakeLists.txt`
(a module can use the modules above it):

| Module | Content |
| --- | --- |
| `concurrency/` | Thread pool |
| `utils/` | Shared utilities |
| `color/` | Color encoding catalog |
| `nn/` | Model weight reader (safetensors) |
| `vulkan/` | `VulkanContext`, device selection and capabilities, the shader module registry, the compute pipeline cache, shared shaders |
| `image/` | `Image`, `ImageBuffer`, metadata, DCP / DNG / ICC profile readers |
| `decoders/` | Metadata and thumbnail decoders, the decoder scheduler, and the RAW processor (`decoders/processor/`) with its GPU operators and neural network kernels |
| `edit/` | The edit pipeline: see [Edit pipeline and render](#edit-pipeline-and-render) |
| `sleeve/` | The library file system: `FileSystem`, `SleeveFile`, `SleeveFolder`, `SleeveManager`, the node cache, the path resolver, filters, and `Storage` |
| `storage/` | The project database: `Database`, `StorageSession`, the stores (`store/`), the mappers (`mapper/`, on `mapper/duckorm/`), the query compilers (`query/`), and `ImagePoolManager` |
| `io/` | Image file input and output: the image loader and writer, EXIF, export ICC profiles, Ultra HDR |
| `sidecar_client/` | Client of the AI sidecar process |
| `app/` | Application services: see [Application services](#application-services) |
| `automation/` | Automation protocol, client, and session file (used by `alcedo-cli`) |
| `ui/` | `alcedo_main` (the application), `editor_rhi` (the editor viewport), `edit_viewer` (frame sink interfaces), `alcedo_cli`, `alcedo_studio_test_host` |
| `tools/` | `alcedo-gpu-check` and the Vulkan pipeline probe |

## Dependency direction

- A module depends on the modules below it in the build order: `ui/` uses `app/`; `app/` uses
  `edit/`, `sleeve/`, `storage/`, `image/`, and `io/`; these use `vulkan/`, `utils/`, and
  `concurrency/`.
- Do not add an include from a lower module to a higher one. The existing reverse includes are
  the frame sink interfaces of `ui/edit_viewer/` that `edit/` uses, and a small number of
  `ui/alcedo_main` helper headers that `app/` uses. Do not add to them.
- The UI reaches the library, the project database, import, export, and the edit history through
  the services of `app/`. Put a new operation of the UI into a service of `app/`; do not add new
  direct use of `sleeve/` or `storage/` to UI code. The editor UI uses the document, parameter, and
  frame types of `edit/` directly.
- Code outside `storage/` reaches the database only through the stores of `Storage`. See
  [Library and storage](#library-and-storage).

## Edit pipeline and render

All image processing uses 32-bit float values per channel.

| Part of `edit/` | Content |
| --- | --- |
| `graph/` | The pipeline document and graph: `PipelineDocument`, `PipelineGraph`, the graph commands, and the node models (Develop, Color Grade, DRT, Film Print, geometry, diffusion filter) |
| `operators/models/` | Parameter models of the adjustments: curves, HLS, color wheels, white balance, sharpen, LUT reference, tone curve presets |
| `runtime/` | The render: graph compiler, execution plan, the executors (grade, local tone, neighbor, DRT post), the result caches, LUT bake, film print and film grain plans |
| `runtime/vulkan/` | The Vulkan passes of the render |
| `pipeline/` | `PipelineExecutor` |
| `history/` | The edit history: a commit graph of immutable commits (`EditCommit`) and Version references (`VersionRef`), with working history, checkpoints, and edit batches |
| `mask/`, `geometry/`, `scope/`, `input/` | Masks, crop and rotate geometry, the scopes (histogram, waveform, vectorscope), and render inputs |

- `PipelineExecutor` renders immutable pipeline graph snapshots. It holds no document; it keeps
  only GPU state. An executor serves one role: the editor render port owns one Interactive
  executor; `ThumbnailService` and `ExportService` own Batch executors.
- The display transform of the output is ALDRT (the default), ACES 2.0, or Film Print, with an
  optional CUBE LUT.
- The render caches the results of the graph nodes, so a parameter change runs only the nodes
  after it.
- GPU kernels are Slang sources (`.slang`) compiled to SPIR-V at build time. Their directories:
  `edit/runtime/vulkan/shader/`, `edit/runtime/lens/vulkan/shader/`, `edit/scope/vulkan_shader/`,
  `decoders/processor/operators/gpu/vulkan_shader/`, `decoders/processor/nn/vulkan_shader/`, and
  `vulkan/shader/` (shared).
- RAW decode: the entry point is `decoders/processor/raw_processor.cpp`; the GPU operators are in
  `decoders/processor/operators/gpu/`. See the skill `raw-processor-module`.

## GPU backend

Vulkan is the only GPU backend (user decisions of 2026-12-06, tracking issue #1408, plan
`docs/roadmap/alcedo_studio/edit/vulkan_only_backend_plan.md`). Windows and Linux render with
Vulkan; macOS renders with Vulkan through MoltenVK (ALDRT phase AL4, #1348). The OpenCL, CUDA,
and Metal compute backends are archived in `alcedo_studio/deprecated/` (#1414, #1415, #1416). The
Metal display interop of the Vulkan editor on macOS (metal-cpp) stays.

### Rules

- A GPU operator has a Vulkan implementation only. Do not add a Metal, CUDA, or OpenCL
  implementation, and do not restore code from `alcedo_studio/deprecated/` into the build.
- No start tries a second backend, and no start override or candidate chain exists. Do not add
  one. No command line option or stored setting selects a backend.
- The only authorized render retry: a Vulkan render that fails out of device memory releases the
  GPU caches of its renderer and runs one more time with the same request (#1301). Its second
  failure reports the real error.
- `AcceleratorBackendPreference::TestDefault` (formerly `Auto`) is not application logic: it is
  the value of an executor or a service that a test creates without a backend (Vulkan when its
  context starts). The application always passes the backend of the start. It is to be removed
  (#488); do not build new code or tests on it.
- A test that renders a default document (ALDRT) uses `test::kDefaultDocumentRenderBackend`
  (Vulkan) from `tests/support/default_document_render_backend.hpp`. A test that needs another
  display transform method renders a document from
  `test::CreateDefaultPipelineDocumentWithMethod`
  (`tests/support/default_document_with_method.hpp`).
- A Vulkan test does not compare its result with another backend or with stored values (user
  decision 2026-12-06): it checks the size, the finite values, the range, and the invariants of
  the operation (`tests/edit/runtime/vulkan_pass_test_support.hpp`).
- Do not open an issue for a defect of the archived CUDA, OpenCL, or Metal backends.

### Build

- The build has the one backend option `ALCEDO_ENABLE_VULKAN` (ON on each platform). The options
  `ALCEDO_ENABLE_CUDA`, `ALCEDO_ENABLE_OPENCL`, `ALCEDO_ENABLE_METAL`, and
  `ALCEDO_BUILD_CUDA_DLLS` and the definitions `HAVE_CUDA`, `HAVE_OPENCL`, and `HAVE_METAL` are
  removed.
- `VulkanContext` is a DLL on Windows and a static library elsewhere.
- The package checks fail when a package holds a file of the archived backends.

### Start and error report

- A start uses Vulkan, the one backend value (#1409, #1417): `EditorBackend` is gone, and
  `AcceleratorBackendPreference`, `GpuBackendKind`, and the scope `GpuBackend` name Vulkan and an
  empty value only. The start removes the stored `gpu/acceleratorBackend` of older versions
  (`RemoveRetiredBackendChoice`).
- A start that fails (the Vulkan start check, the Vulkan context, the Qt Quick device of the
  window) reports the real error with the log file and the link to the last release with the
  CUDA, OpenCL, and Metal backends, and ends with a nonzero exit code. The headless host returns
  the error record to its caller.
- A backend error record opens the backend error dialog (#1299): the error, the log file, a
  Previous Release button that opens the release page of the last release with the three
  backends, and Quit. No action of the dialog starts another backend.
- The Vulkan start check (#1302) runs in a child process before each Vulkan start that has no saved
  pass for its GPU driver and application version: `alcedo-gpu-check --vulkan`. A crash, the 30 s
  time limit, or a failed test ends the start with the record `start_check_failed`; a failure
  stores nothing, so the next start runs the check again.
- No start records a Vulkan session or reads the end of the last one (#1410): a driver crash
  after a passed start check gives the same start again on Vulkan. The start check and the error
  record are the reports of a GPU failure. The GUI start and the headless host remove the stored
  `gpu/vulkanSessionMarker/*` keys of older versions (`RemoveRetiredVulkanSessionKeys`).

## Library and storage

- A project is one DuckDB file (`.alcd`). `Database` owns the DuckDB database and its lock.
- `Storage` (`sleeve/storage.hpp`) holds the stores of one project database (elements, folder
  entries, images, source files, mounts, semantic data, AI data, maintenance). Code outside
  `storage/` reaches the database only through these stores, through `Storage::OpenSession`, and
  through `Maintenance`. The connection and the database lock stay inside `storage/`;
  `scripts/check_storage_boundary.py` rejects code outside `storage/` that reads them.
- `StorageSession` is one connection held under the database lock, with the commit graph store
  and the mask asset store on it. Keep a session only for one operation: other threads wait for
  the database lock while it lives. Keep no reference to its stores after it ends.
- A write that changes rows of more than one store in one transaction is a `StorageSession`
  operation on the session connection, for example `InsertImageRoots` and `WriteLibrarySync`.
  `SleeveServiceImpl` writes each sync with `WriteLibrarySync`: the element rows and the new
  Image rows that its files bind commit together, and a removed file takes the Image rows that
  no other file binds.
- The stores write and read rows through the mappers of `storage/mapper/`, which use
  `storage/mapper/duckorm/`.
- The library file system (`sleeve/`) has file and folder elements (`SleeveFile`, `SleeveFolder`)
  with reference counts; one file can be in more than one folder. `ImagePoolManager` and
  `ImagePoolService` hold the loaded images.

## Application services

The services of `app/` (headers in `include/app/`) are the API of the application logic. The main
services:

| Area | Services |
| --- | --- |
| Project and library | `ProjectService`, `SleeveService`, `SleeveFilterService`, `AlbumBrowseService`, `MountService`, `ImagePoolService` |
| Import and export | `ImportService`, `ExportService`, `ThumbnailService` |
| Editor | `EditorSessionService`, `PipelineMgmtService` |
| Assets | `LutLibraryService`, `PresetLibraryService`, the AI model package services |
| Application | `UpdateService` |

## UI

| Path under `ui/` | Content |
| --- | --- |
| `alcedo_main/` | The application entry point and the QML / Qt Quick shell |
| `alcedo_main/qml/` | Library browser, editor workspace, adjustment panels, version and history views, scopes, dialogs |
| `alcedo_main/album_backend/` | C++ models and controllers that QML uses for library and editor operations |
| `alcedo_main/DESIGN.md` | The visual identity: colors, spacing, type, icons |
| `editor_rhi/` | `EditorViewportItem` and the render integration of the Qt Quick editor viewport |

For QML work, read the skill `alcedo-qml-ui`.

## Platform notes

- **Vulkan 1.3**: the application needs a Vulkan 1.3 device. On macOS it uses MoltenVK, and Qt
  Quick shows the Vulkan frames with Metal through metal-cpp. The last release with the CUDA,
  OpenCL, and Metal backends is the build constant `kLastMultiBackendReleaseUrl`
  (`alcedo_version.hpp`).
- **SIMD**: the MSVC build uses `/arch:AVX` (debug) and `/arch:AVX2` (release).
- **Packages**: Windows packages come from vcpkg; macOS packages come from Homebrew.

## Related documents

| Document | Content |
| --- | --- |
| [build_and_test.md](build_and_test.md) | Build commands, test rules, and the development environment |
| [code_style.md](code_style.md) | Code style, data-update rules, and terminology |
| [docs/build_from_source.md](../build_from_source.md) | The build guide for each platform |
| [docs/mounted_folders.md](../mounted_folders.md) | Mounted folders |
| [docs/lut-package-system.md](../lut-package-system.md) | LUT packages |
| [docs/dng_color_profiles.md](../dng_color_profiles.md) | DNG and DCP color profiles |
| [docs/ai_denoise.md](../ai_denoise.md) | AI Denoise |
| [docs/update-system.md](../update-system.md) | The update system |
| `docs/roadmap/alcedo_studio/` | Plans of each area, with the decisions and the completion records of their phases |
