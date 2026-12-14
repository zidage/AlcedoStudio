# Vulkan start override (archived)

This directory keeps the Vulkan start override of #1300 and its tests, kept for reference only.
"Use <backend> and Restart" of the backend error dialog wrote the override under
`gpu/vulkanStartOverride/`, and the starts without `--editor-backend` then used the fallback backend
of Settings (OpenCL or CUDA on Windows, Metal on macOS) until the GPU driver or the application
version changed, or until "Try Vulkan Again" in Settings > Acceleration. The failed Vulkan start
check (#1302) and the Vulkan session marker (#1303) wrote the same override.

Vulkan is the only start backend from #1409 (phase VO1 of
`docs/roadmap/alcedo_studio/edit/vulkan_only_backend_plan.md`, tracking issue #1408). A start that
fails reports the error, the log file, and the link to the last release with the CUDA, OpenCL, and
Metal backends, and ends. The start removes the stored `gpu/vulkanStartOverride/*` keys of older
versions (`RemoveRetiredVulkanStartOverride` in `ui/editor_rhi/gpu_driver_identity.cpp`).

- The files are not built, installed, or packaged. No CMake target, source list, test
  registration, QML type registration, or QML file refers to this directory.
- The files keep their original paths relative to `alcedo_studio/`, for example
  `alcedo_studio/src/ui/editor_rhi/editor_backend_start_override.cpp` is now
  `alcedo_studio/deprecated/vulkan_start_override/src/ui/editor_rhi/editor_backend_start_override.cpp`.
  They moved with `git mv` and no content change, so `git log --follow` shows their history.
  The last revision that built them is `0314e91` (main, 2026-12-06).
- `CurrentGpuDriverIdentity` and `CurrentApplicationVersion` stay in the build: the saved pass of
  the start check and the session marker use them. They moved to
  `src/ui/editor_rhi/gpu_driver_identity.cpp`.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/include/ui/editor_rhi/editor_backend_start_override.hpp` | The storage of the override, its resolution at the start, and its log line |
| `src/ui/editor_rhi/editor_backend_start_override.cpp` | Their implementation, and the DXGI driver identity |
| `src/include/ui/alcedo_main/album_backend/backend_start_service.hpp` | `BackendStartService` (`appModules.backendStart`): "Use <backend> and Restart", the restart after the close, and "Try Vulkan Again" |
| `src/ui/alcedo_main/album_backend/backend_start_service.cpp` | Its implementation and the arguments of the restarted process |
| `tests/ui/editor_backend_start_override_test.cpp` | The start rule with an override, its storage, and its end (`EditorBackendStartOverrideTest`) |
| `tests/ui/backend_start_service_test.cpp` | The override of the shown record, Try Vulkan Again, and the restart arguments (`BackendStartServiceTest`) |
