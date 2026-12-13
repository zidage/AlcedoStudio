# Vulkan session marker (archived)

This directory keeps the Vulkan session marker of #1303 and its test, kept for reference only. A GUI
start on Vulkan wrote the marker under `gpu/vulkanSessionMarker/` before it created the Vulkan
context; the first composed editor frame, or exit code 0 of a session that opened no photo, removed
it. A start that found the marker of the same GPU driver and application version reported the record
`previous_session_crashed` and, before #1409, started on the fallback backend.

Vulkan is the only start backend from #1409, and #1410 (phase VO2 of
`docs/roadmap/alcedo_studio/edit/vulkan_only_backend_plan.md`, tracking issue #1408) removes the
marker: a driver crash after a passed start check gives the same start again on Vulkan. The start
check and the error record are the reports that remain. The GUI start and the headless host remove
the stored `gpu/vulkanSessionMarker/*` keys of older versions (`RemoveRetiredVulkanSessionKeys` in
`ui/editor_rhi/gpu_driver_identity.cpp`).

- The files are not built, installed, or packaged. No CMake target, source list, or test
  registration refers to this directory.
- The files keep their original paths relative to `alcedo_studio/`, for example
  `alcedo_studio/src/ui/editor_rhi/vulkan_session_marker.cpp` is now
  `alcedo_studio/deprecated/vulkan_session_marker/src/ui/editor_rhi/vulkan_session_marker.cpp`.
  They moved with `git mv` and no content change, so `git log --follow` shows their history.
  The last revision that built them is `e9a04bd` (`feature/vulkan-one-start-1409`, 2026-12-06).
- The editor display events that served the marker (`NoteEditorPhotoOpened`,
  `NoteEditorFrameShown`, `SetEditorFrameShownHandler` in `ui/editor_rhi/editor_backend.cpp`, and
  the first-frame check of `EditorViewportItem` on `QQuickWindow::frameSwapped`) and the error
  category `previous_session_crashed` were removed with it; `git show e9a04bd` has them.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/include/ui/editor_rhi/vulkan_session_marker.hpp` | The storage of the marker, its rule at the start, the record detail, and its log line |
| `src/ui/editor_rhi/vulkan_session_marker.cpp` | Their implementation |
| `tests/ui/vulkan_session_marker_test.cpp` | The rule, the storage, the first frame, the clean exit, and the log line (`VulkanSessionMarkerTest`) |
