# Legacy EditorRhiHarness viewport (archived)

This directory keeps the harness viewport of `EditorRhiHarness` that wrote a fixture into a shared
texture of the CUDA (Direct3D 11), OpenCL (OpenGL), or Metal display pairing and read it back
through its own QRhi pipeline, kept for reference only. The cases `direct-presentation`,
`resize-churn`, `hide-show`, `minimize-restore`, `renderer-recreation`, `hdr-format-query`, and
`shutdown-queued` of the harness used it.

The CUDA, OpenCL, and Metal backends are archived (#1414, #1415, #1416), and #1417 (phase VO10 of
`docs/roadmap/alcedo_studio/edit/vulkan_only_backend_plan.md`, tracking issue #1408) removes the
backend values of the editor. The viewport had no Vulkan producer, so no start can run its cases.
`EditorRhiHarness` keeps the `production-*` cases, which drive the production `EditorViewportItem`
with the Vulkan lease adapter.

- The files are not built, installed, or packaged. No CMake target, source list, shader list, or
  test registration refers to this directory.
- The files keep their original paths relative to `alcedo_studio/`, for example
  `alcedo_studio/src/ui/editor_rhi/harness_viewport_renderer.cpp` is now
  `alcedo_studio/deprecated/editor_rhi_legacy_harness/src/ui/editor_rhi/harness_viewport_renderer.cpp`.
  They moved with `git mv` and no content change, so `git log --follow` shows their history.
  The last revision that built them is `d337ee6ad` (`feature/metal-backend-archive-1416`,
  2026-12-07).
- The legacy cases of `editor_rhi_harness_main.cpp`, their readback comparison, and the OpenGL HDR
  format probe (`QueryOpenGlHdrFormatSupportDiagnostic` in `ui/editor_rhi/editor_startup.cpp`) were
  removed with it; `git show d337ee6ad` has them.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/include/ui/editor_rhi/harness_viewport_item.hpp` | `HarnessViewportItem`: the QQuickRhiItem of the legacy cases, its fixture, readback, and lifecycle requests |
| `src/ui/editor_rhi/harness_viewport_item.cpp` | Its implementation |
| `src/include/ui/editor_rhi/harness_viewport_renderer.hpp` | `HarnessViewportRenderer`: the shared target, the fixture fill, the QRhi import, and the readback |
| `src/ui/editor_rhi/harness_viewport_renderer.cpp` | Its implementation |
| `src/ui/editor_rhi/shaders/harness_image.vert` | The vertex shader of the harness image |
| `src/ui/editor_rhi/shaders/harness_image.frag` | The fragment shader of the harness image |
