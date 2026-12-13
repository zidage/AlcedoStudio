# Comparison image provider (archived)

This directory keeps the 8-bit presentation of the editor comparison and its tests, kept for
reference only. The editor comparison rendered its two documents once to host pixels, converted
them to 8-bit SDR, and showed them through the `alcedo-comparison` QML image provider with a
fitted canvas for each side, so the comparison had no zoom and no pan.

The comparison now shows in the photo slots of the editor viewport: side A in slot 0 and side B in
slot 1, rendered at the current view of the interaction controller, with base frames and detail
regions for both sides
([#1326](https://github.com/zidage/AlcedoStudio/issues/1326), step 3).
`EditorComparisonView.qml` draws only the captions and the divider over the viewport.

- The files are not built, installed, or packaged. No CMake target, source list, test
  registration, QML type registration, or QML file refers to this directory.
- The files keep their original paths relative to `alcedo_studio/`, for example
  `alcedo_studio/src/ui/alcedo_main/album_backend/comparison_image_provider.cpp` is now
  `alcedo_studio/deprecated/comparison_image_provider/src/ui/alcedo_main/album_backend/comparison_image_provider.cpp`.
  They moved with `git mv` and no content change, so `git log --follow` shows their history.
- `ConvertRenderedImageForComparison` and `ComparisonPlacementFromGeometry`
  (`comparison_presentation_image.hpp`) stay in the build: the browser previews and the
  `render.preview` automation command use them. Their tests moved to
  `tests/ui/comparison_presentation_image_test.cpp`.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/include/ui/alcedo_main/album_backend/comparison_image_provider.hpp` | `ComparisonImageStore` (the 8-bit pair of one comparison operation, converted to the display destination of the window) and `ComparisonImageProvider`, the `alcedo-comparison` QML image provider |
| `src/ui/alcedo_main/album_backend/comparison_image_provider.cpp` | Their implementation and `PublishComparisonPair` |
| `src/ui/alcedo_main/qml/EditorComparisonCanvas.qml` | One comparison image placed in the full source reference space by its render-to-reference transform |
| `tests/ui/editor_comparison_image_provider_test.cpp` | SDR conversion, pair publication, and provider reads (`EditorComparisonImageProviderTest`) |
| `tests/ui/editor_comparison_geometry_test.cpp` | Source-space placement drawn by the canvas (`EditorComparisonGeometryTest`) |
| `tests/ui/editor_comparison_view_qml_test.cpp` | The provider-based `EditorComparisonView.qml` and the Compare panel (`EditorComparisonViewQmlTest`) |
| `tests/ui/editor_comparison_test_support.hpp` | Rendered-image helpers and an observed provider for the tests above |
