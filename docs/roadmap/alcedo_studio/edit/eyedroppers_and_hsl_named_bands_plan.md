# Eyedroppers and Named HSL Bands Plan

Date: 2026-12-09

Status: EY1 complete (2026-12-09). EY2, EY4, and EY5 implemented (2026-12-09), application checks open. EY3 planned. #1465 (band formula) implemented (2026-12-09), application check open.

Tracking issue: [#1323](https://github.com/zidage/AlcedoStudio/issues/1323). Items: EY1
[#1457](https://github.com/zidage/AlcedoStudio/issues/1457), EY2
[#1458](https://github.com/zidage/AlcedoStudio/issues/1458), EY3
[#1459](https://github.com/zidage/AlcedoStudio/issues/1459), EY4
[#1460](https://github.com/zidage/AlcedoStudio/issues/1460), EY5
[#1461](https://github.com/zidage/AlcedoStudio/issues/1461).

Source revision of the audit: `9430e63ae` (`main`).

Related plans:

- [tone_curve_editor_plan.md](tone_curve_editor_plan.md): the curve input histogram (TC3) is the
  model of the pipeline point sample of this plan. This plan depends on it and does not change it.
- [color_wheel_tonal_lgg_plan.md](color_wheel_tonal_lgg_plan.md): the compatibility rule for the
  stored JSON of an operator Model (root id, history values). This plan obeys the same rule.
- [vulkan_only_backend_plan.md](vulkan_only_backend_plan.md): Vulkan is the only backend. Issue
  #1323 names four kernels; only the Vulkan kernel exists now.

Before work on a phase starts, read `AGENTS.md`, this plan, the phase issue, and the skills that
apply (`alcedo-qml-ui` for EY2, EY3, EY4, and EY5; `alcedo-msvc-cmake` for builds) again. The rules
can change after this plan.

## 1. Decision record

Users of 0.3.7 asked for three items (#1323):

- A white balance eyedropper: a click on a neutral point of the photograph sets Temperature and
  Tint.
- An HSL eyedropper: a click on a color of the photograph selects its HSL band.
- An Orange band in HSL.

User correction of 2026-12-09: **the HSL eyedropper belongs to the Color Grade node that holds the
HSL adjustment.** The eyedropper reads the image at the HSL input of that node, and it selects a
band of that node. It does not read the final display frame, and it does not read another node.

Decisions of this plan (made during plan creation, with the reason):

1. **Sample position.** An eyedropper reads the pipeline value that its adjustment reads, at the
   clicked point. The display frame of the color probe (#1388) is after the display transform, so
   it cannot give these values.
2. **Three eyedroppers, one tool.** The editor has two white balance adjustments: the RAW white
   balance of the Develop node (Temperature and Tint of `EditorWhiteBalanceSection.qml`) and the
   CAT02 white balance of each Color Grade (Look page). A raster photograph has only the second
   one. Each of the two gets an eyedropper, and the HSL section gets the third. The Color Grade
   white balance eyedropper obeys the same node rule as the HSL eyedropper.
3. **Orange band: eight named bands.** The HSL kernel measures hue on ACEScc AP1 values, and the
   panel draws the swatch of a band as the display color `hsl(center, 1, 0.5)`. The two scales
   are different (section 3.4). The current 45 degree band already holds orange colors, but its
   swatch is amber, and no band holds yellow. The new layout has eight bands with names: Red,
   Orange, Yellow, Green, Aqua, Blue, Purple, and Magenta. The band count stays 8.
4. **The band centers are document data.** `hue_bins` is already in the stored HLS JSON, and the
   kernel already reads the centers from the packed parameters. A stored HLS keeps its centers.
   The kernel, the parameter packing, and the JSON shape do not change. Issue #1323 expected a
   kernel change and a migration; the audit shows that neither is necessary.
5. **Old documents.** An HLS with a stored adjustment keeps the old layout (eight bands 45 degrees
   apart) and renders the same pixels. The panel shows it with its eight old swatches. An HLS of
   the old layout that has no adjustment shows the named bands, and its first edit stores the
   named layout. Its stored bytes do not change before that edit.

Rejected, do not reintroduce:

- A ninth band between 0 and 45 degrees. It changes the kernel loop, the packing, every list of
  eight values in the catalog, and the stored arrays, and it still leaves the swatch colors wrong.
- A conversion of stored adjustments from the old layout to the named layout. It changes the
  render of an existing document.
- A read of the display frame for an eyedropper.

## 2. Product design

### 2.1 Eyedropper tool

```text
RAW Decode page                         Look page (selected Color Grade)
+-----------------------------------+   +-----------------------------------+
| White Balance              [ / ]  |   | White Balance              [ / ]  |
| As Shot | Custom                  |   | Temperature ----o------           |
| Temperature ----o------           |   | Tint        ------o----           |
| Tint        ------o----           |   +-----------------------------------+
+-----------------------------------+   | Selective Color                   |
                                        | Orange                            |
                                        | (o)(o)(o)(o)(o)(o)(o)(o)   [ / ]  |
                                        | Hue Shift   ------o----           |
                                        +-----------------------------------+
[ / ] = eyedropper button (IconActionButton, checkable)
```

- Each of the three sections has one eyedropper button. The button is an `IconActionButton` with a
  pipette SVG. It has no text. Its tooltip is the tool name.
- A click on the button arms the tool. A second click, the Escape key, or the arming of another
  tool disarms it. Only one eyedropper is armed at a time.
- While a tool is armed, the pointer over the photograph is a cross cursor, and the left button
  belongs to the tool. The middle button, the wheel, and the pinch still pan and zoom.
- A click on the photograph samples a square of 5 x 5 pixels of the full-frame preview at that
  point and applies the result. The tool stays armed, so the user can try more points.
- The tool disarms when: the photograph changes, the selected node changes (Color Grade tools),
  its section is no longer visible, the crop tool or a mask tool takes the left button, or a
  comparison is shown.
- The button is disabled when its adjustment cannot be edited (`canEdit` false), during a
  comparison, and, for the Color Grade tools, when the node is hidden (a hidden Color Grade is not
  in the execution plan).
- Shortcut: `W` arms and disarms the white balance eyedropper of the visible page (action
  `editor.whiteBalanceEyedropper`, registered in the shortcut registry). EY2 checks the registry
  for a conflict and records the result.
- The color probe continues to show its live sample while a tool is armed.

### 2.2 Result of each tool

| Tool | Owner of the result | Sample position | Result |
| --- | --- | --- | --- |
| RAW white balance | Develop node | Camera RGB before the camera color matrix (`geometry:scene_source`) | Mode Custom, Temperature and Tint that make the sample neutral. One history entry. |
| Color Grade white balance | The selected Color Grade | Input of that Color Grade (ACEScc AP1, before its CAT02) | Temperature and Tint of that node that make the sample neutral. One history entry. |
| HSL | The selected Color Grade | Input of the HLS adjustment of that Color Grade (after its Basic Tone, Local Laplacian, and Curve) | Selects the band with the largest kernel weight for the sample hue. No document change, no history entry. |

The input of a Color Grade includes the output of each earlier Color Grade with its mask and mix.
The sample of a node ignores the mask of that node: the mask only scales the final mix.

### 2.3 Failure behavior

- A sample with a channel that is not finite, or a camera RGB sample with a channel at or below
  zero, gives no result. The document and the panel do not change. The tool stays armed. The log
  gets one line with the tool, the point, and the reason.
- An HSL sample with no chroma (the kernel limit `1e-6`) selects no band.
- A white balance result outside the slider ranges is limited to the ranges by the existing
  parameter write (2000 to 15000 K, Tint -150 to 150).
- A render failure gives no sample. The render reports its error on the existing path.
- No tool reads a different stage or a different node when its sample is not available.

### 2.4 Named HSL bands

| Band | Swatch (display hue) | Center (kernel hue) | Default width |
| --- | ---: | ---: | ---: |
| Red | 0 | 10 | 80 |
| Orange | 30 | 40 | 30 |
| Yellow | 60 | 61 | 34 |
| Green | 120 | 95 | 89 |
| Aqua | 180 | 184 | 89 |
| Blue | 240 | 246 | 62 |
| Purple | 270 | 268 | 22 |
| Magenta | 300 | 290 | 80 |

The default widths are the widths of #1465 (the larger distance to a neighbor band). EY4 had the
smaller distance, at most 45 (30, 21, 21, 34, 45, 22, 22, 22), for the weighted mean.

User decision of 2026-12-09 (mock approved): every color of the section is the Rec.709 color of
an ACEScc AP1 kernel hue, so that the colors agree with the colors that the eyedropper samples and
the kernel changes. A "display hue" is the hue of the sRGB color hsl(display hue, 0.6, 0.5); a
band shows the display color whose kernel hue is its center. The section has more than the usual
eight swatches and three sliders:

- The label above the hue map shows the band name for the named layout. For the old layout it
  shows the center in degrees, as now.
- A hue map (x: display hue from 330 to 330 degrees) shows the share of each band in the
  adjustment (the formula of the kernel; the active band filled in its color), the input colors,
  and the colors after every adjustment of the node. A press selects the band with the largest
  share at that hue; a drag of the two width marks of the active band (its reach on each side;
  the weight 0.5 for the weighted mean, #1465) sets its Hue Smoothness. A pointer readout shows
  the display hue before and after the adjustments.
- Each swatch shows the band color in its top half and the same color after the adjustments in
  its bottom half. The swatches of an old layout also show their true colors (the old band at 45
  is orange, not amber).
- The rails of the Hue Shift, Lightness, and Chroma sliders show the band color after the kernel
  adjustment for each slider value, with the other adjustments of the node.
- The four sliders and their ranges do not change. Hue Smoothness resets to the named width of
  the band (45 for the old layout).
- The band names are translatable. Add the Simplified Chinese strings to the `.ts` file by hand.
- Visual rules: DESIGN.md, "Selective Color section".

## 3. Current source audit

Paths are relative to `alcedo_studio/src/` unless they start with `tests/` or `docs/`.

### 3.1 Viewport input and the color probe

| Area | Current owner and path | Current behavior | Required change |
| --- | --- | --- | --- |
| Pointer routing | `ui/alcedo_main/qml/EditorWorkspace.qml` (`viewportPointer`, `beginMaskOrPan`) | A press goes to the AI Mask tool, the mask creation adapter, or `editorInteraction`. Each tool has an `ownsLeftButton` flag. | Add the eyedropper tool to this routing. |
| Image UV | `EditorInteractionController::itemPointToImageUv`, `isItemPointInsideImage` (`ui/editor_rhi/editor_interaction_controller.cpp`) | Maps an item point to UV over the displayed photograph (cropped and rotated). | Use as is. |
| Color probe | `EditorColorProbeModel`, `EditorScopeController::SetProbePoints`, `edit/scope/vulkan_scope_analyzer.cpp` | Reads the staged final display frame (`AnalysisDomain::DisplayEncoded`, clamped to 0..1). | None. It is not the source of an eyedropper. |
| Shortcuts | `ui/alcedo_main/shortcut_registration.cpp`, `Main.qml` | P, Shift+P, Alt+P for the probe. | Add `editor.whiteBalanceEyedropper`. |

No eyedropper and no point picker exist in the source.

### 3.2 Pipeline values and the existing tap

| Area | Current owner and path | Current behavior | Required change |
| --- | --- | --- | --- |
| Stage order | `edit/runtime/graph_compiler.cpp`, `include/edit/runtime/plan_executor.hpp` | Sensor passes write `develop:sensor_linear`. GeometryResample writes `geometry:scene_source` (camera RGB, RGBA32F, render geometry). CameraToAp1 or DisplayToAp1 writes `develop:image` (ACEScc AP1). The Color Grades run in backbone order on the frame-local scene work images. | Read `geometry:scene_source` and the scene binding of a Color Grade at one point. |
| Color Grade order | `edit/graph/adjustment_ownership.cpp` (`ColorGradeCompileOrder`) | CAT02 white balance, Exposure, Contrast, Whites, Blacks, Shadows, Highlights, Curve, HLS, Saturation, Vibrance, Color Wheel, LMT. | None. |
| Curve input histogram | `include/edit/runtime/curve_input_histogram.hpp`, `GradeExecutor::Execute`, `RecordCurveInputHistogram`, kernel `primary_grade_curve_input_histogram` (`edit/runtime/vulkan/shader/primary_grade.slang`) | A render request names a Color Grade (`grade_id`). `PlanExecutor` gives the record to the grade pass of that node. The pass evaluates the Basic Tone slots on the input, or reads the Local Laplacian output before the mix. | The point sample uses the same position logic and adds the Curve slot for the HLS input. |
| Request transport | `EditorSessionService::ShowCurveInputHistogram`, `renderer/pipeline_scheduler.cpp` (lines 139 to 143 and 187), `editor_session_render_scheduler_port.cpp` | Only a full-frame interactive render and a Quality Base render carry the request. A comparison render drops it. | The point sample uses the same rule. |
| Host read | `DownloadBufferRange` on a workspace value | The histogram counts are read after the render. | The point sample reads four floats the same way. |
| ExactRelease | `plan_executor.hpp` (lines 235 to 240) | Releases `geometry:scene_source` after CameraToAp1. | The Develop sample records before that release. |

### 3.3 White balance

| Area | Current owner and path | Current behavior | Required change |
| --- | --- | --- | --- |
| RAW white balance math | `edit/graph/develop_color_transform.cpp` | `ResolveDevelopColorTransform` builds one camera RGB to AP1 matrix. `SolveAsShotWhiteXY` (file-local) solves the white of a camera neutral with a mired scan and a bisection; it reads the neutral from the profile (`ResolveAsShotCameraNeutral`). | Make the solve available for a given camera neutral. |
| RAW white balance write | `EditorColorTempModel` (`editor_color_temp_model.cpp`), `DevelopColorTemperatureUpdate`, `DevelopNodeModel::ApplyColorTemperatureUpdate` | `editCct` and `editTint` send one interactive write and one settled write. A raster document refuses the write. The section is hidden for a raster photograph. | Add one operation that writes both values. |
| Color Grade white balance | `Cat02WhiteBalanceModel`, `BuildAp1Cat02WhiteBalanceMatrix(cct, tint)`, `EditorGradeWhiteBalanceModel` | CAT02 in linear AP1 from the white of (Temperature, Tint) to the AP1 white. | Add one operation that writes both values. |
| White to values | `WhiteBalanceXyToTemperatureTint` (Ohno solve) | Converts an xy chromaticity to Temperature and Tint. | Use as is. |

### 3.4 HSL

| Area | Current owner and path | Current behavior | Required change |
| --- | --- | --- | --- |
| Model | `include/edit/operators/models/hls_model.hpp`, `edit/operators/models/hls_model.cpp` | `HlsPayload` stores `hue_bins` (0, 45, ... 315), `hls_adj_table`, and `h_range_table` (45 each). `ToJson` writes all keys. `IsDefault` is true when every adjustment is zero. | New default layout; layout functions. |
| Packing | `edit/runtime/adjustment_runtime.cpp` (`MakeGradeRuntimeParams`) | `values[0..7]` = `hue_bins`, `values[8..31]` = adjustments, `values[32..39]` = widths. | None. |
| Kernel | `ApplyHls` in `primary_grade.slang` | Hexcone hue of the ACEScc AP1 RGB. Weight of band i = `exp2(-d^2 / max(width_i, 1)^2)`. The adjustment is the weighted mean. | None. Correct the comment in `EditorLookPanel.qml` that names removed kernels. |
| Panel constants | `ui/alcedo_main/editor_support/modules/hls_math.hpp` (`kCandidateHues`), `hls.cpp` (`CandidateColor`) | The swatch of a band is `hsl(center, 1, 0.5)`. `ClosestCandidateHueIndex` reads the fixed list. | The panel reads the bands of the node. |
| Panel model | `EditorHlsModel` (`editor_hls_model.cpp`) | `currentHlsWrite` writes all eight bands with `kCandidateHues`. `loadFromTables` selects the band nearest to `target_hls`. `selectHueIndex` does not submit. | Carry the bands of the node. |
| Projection | `app/editor_panel_projection.cpp` (`ReadHls`), `editor_panel_presentation.cpp` | Gives the adjustment table, the widths, and the target. | Add the bands. |
| Catalog | `app/editor_parameter_catalog.cpp` (lines 1056 to 1210) | UI value `hue` must be one of the eight fixed values. `HlsUiToModel` writes `hue_bins` from `kCandidateHues`. | The UI value carries the bands. |
| Write parse | `app/editor_parameter_write_parse.cpp` (`ParseHlsUpdate`) | Accepts `hue_bins` with exactly eight values. | None. |

Measured relation of the two hue scales (plan creation, sRGB color `hsl(h, s, l)` converted to
ACEScc AP1, hue of the kernel formula; the value depends a little on saturation and lightness):

| Display hue | 0 | 30 | 45 | 60 | 90 | 120 | 180 | 240 | 270 | 300 | 330 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Kernel hue (s 0.5, l 0.5) | 11 | 40 | 52 | 61 | 78 | 92 | 184 | 247 | 269 | 290 | 323 |
| Kernel hue (s 0.3, l 0.6) | 7 | 39 | 52 | 62 | 80 | 98 | 184 | 244 | 265 | 287 | 321 |

Result: the old band at 45 holds orange (display hue 36), the old band at 90 holds green (display
hue 115), and no old band holds yellow (kernel hue 61). The old swatches show amber and chartreuse
for these two bands.

### 3.5 Stored JSON rule

`ComputeRootId` hashes the serialized document, and `TryDecodeRootState` compares it after a
decode. A history replay compares the stored before value with the current Model JSON byte for
byte. A loaded HLS must therefore write the bytes that it read until a real edit changes it.

Tests with stored HLS JSON: `tests/edit/history/pipeline_document_checkpoint_test.cpp` with the
files of `tests/edit/history/expected_serialized/`, and
`tests/resources/compat/raw_project_abdb000c8.json`. Some files hold the HLS defaults of an older
version; the curve test loads the stored HLS parameters before the comparison (#553).

## 4. Target architecture

### 4.1 Pipeline point sample (runtime)

A pipeline point sample is the mean value of a 5 x 5 pixel square of one pipeline value, read by
one render. It is presentation state of one render request, like `CurveInputHistogramRequest`. It
is not part of the document, the plan, or a result key. It changes no photo pixel, no cache entry,
and no history entry.

Proposed file `include/edit/runtime/pipeline_point_sample.hpp`:

```cpp
enum class PipelineSampleStage { DevelopCameraRgb, GradeInput, GradeHlsInput };

struct PipelinePointSample {            // result
  PipelineSampleStage  stage;
  NodeId               grade_id;        // empty for DevelopCameraRgb
  float                u, v;            // the requested point
  std::array<float, 3> rgb;             // mean of the square, in the encoding of the stage
};

class IPipelinePointSampleSink {        // receiver, called on the render thread
  virtual void PublishPipelinePointSample(PipelinePointSample sample) = 0;
  virtual void PublishPipelinePointSampleFailure(PipelineSampleStage, NodeId, std::string) = 0;
};

struct PipelinePointSampleRequest {     // one render request
  PipelineSampleStage stage;
  NodeId              grade_id;
  float               u, v;             // UV over the edit frame, 0..1
  std::shared_ptr<IPipelinePointSampleSink> sink;
};

struct PipelinePointSampleRecord {      // one render; owner: the render call
  PipelineSampleStage stage;
  NodeId              grade_id;
  float               u, v;
  bool                recorded = false;
};
```

| Stage | Value | Encoding | Position in the render |
| --- | --- | --- | --- |
| `DevelopCameraRgb` | `plan.geometry_output` | Linear camera RGB | In `PlanExecutor::Execute`, after the geometry value is valid and before the ExactRelease release. Also when the Develop results are valid and their passes do not run. |
| `GradeInput` | The scene binding of the Color Grade | ACEScc AP1 | In `GradeExecutor::Execute` before the first stage, with no slot. |
| `GradeHlsInput` | The curve input of the Color Grade, then the Curve slot | ACEScc AP1 | With no Local Laplacian stage: the input with the Basic Tone slots and the Curve slot. With the stage: its output before the mix, with the Curve slot. Same branch as `histogram_after_local_tone`. |

- Kernel (proposed, in `primary_grade.slang`): `primary_grade_point_sample`. It evaluates the given
  slot offsets on the 25 pixels of the square, like `primary_grade_curve_input_histogram` does on
  its grid, and writes the mean RGB and the pixel count to a workspace value buffer
  (`PipelinePointSampleId(node_id)`). A pixel outside the image is not counted. With no slot it
  writes the mean of the stored values, so the same kernel reads `geometry:scene_source`.
- The pixel of the point is `floor(u * width)`, `floor(v * height)` of the sampled value, limited
  to the image. All three values have the render geometry of the edit frame.
- The grade pass also records for a Color Grade whose schedule is an alias of its input, as the
  histogram does.
- The renderer reads the buffer after the render (`DownloadBufferRange`) and calls the sink. When
  the record is not `recorded` (the node is not in the plan), the renderer calls the failure
  function with the reason.
- Transport: `PipelineTask::RenderDesc` gets `pipeline_point_sample_`. The scheduler attaches it
  to a full-frame interactive render only, by the rule of the curve input histogram. A comparison
  render drops it.

No consistency mechanism is added. The request holds the point and the node, and the result
repeats them; the receiver compares them with its current state (4.2).

### 4.2 Owners

| Owner | Input | Output | Changes | Reads only | Lifetime |
| --- | --- | --- | --- | --- | --- |
| `GradeExecutor` / `PlanExecutor` | Record of one render | Workspace value buffer | The buffer | Scene images, parameter arena | One render |
| `EditorSessionService::SamplePipelinePoint` (proposed) | Stage, node, UV, sink | One render command (`EditorRenderReason::PipelinePointSampleRequested`) | The pending sample request of the render state; cleared when the render takes it | Document | Session |
| `EditorEyedropperController` (proposed, `album_backend`) | Armed tool, click UV | Signals `whiteBalanceSampled`, `hlsSampled`; property `ownsLeftButton` | Its armed tool and its pending request | Selected node id of the projected field | Editor session controller |
| `EditorColorTempModel`, `EditorGradeWhiteBalanceModel` | Temperature and Tint | One interactive write and one settled write through the existing submitter | Their document field through the write path | | Panel |
| `EditorHlsModel` | Band index | `activeHueIndex` | Panel selection | Bands of the node | Panel |

The sink of the controller forwards the result to the GUI thread with a queued call. The
controller applies a result only when its armed tool, its requested point, and, for a Color Grade
tool, the selected node still equal the values of the result. This is a comparison of identities
that the request already holds. The executable interleaving: the user clicks, then selects another
node before the render of the click completes; without the comparison the band of the first node
is selected in the panel of the second node.

### 4.3 Call chains

RAW white balance, success:

```text
EditorWorkspace.qml viewportPointer press (eyedropper.ownsLeftButton)
  -> editorInteraction.itemPointToImageUv
  -> EditorEyedropperController::sampleAt(u, v)
  -> EditorSessionService::SamplePipelinePoint(DevelopCameraRgb, {}, u, v, sink)
  -> scheduler: full-frame interactive render with the request
  -> PlanExecutor::Execute: primary_grade_point_sample on geometry:scene_source
  -> renderer: DownloadBufferRange -> sink.PublishPipelinePointSample (render thread)
  -> queued to the GUI thread -> EditorEyedropperController::applySample
  -> EditorSessionService::SolveDevelopWhiteBalanceForCameraNeutral(rgb) (reads the Develop node)
  -> EditorColorTempModel::applyTemperatureAndTint(cct, tint)
  -> submitNow(DevelopColorTemperatureUpdate{custom, cct, tint}, interactive), then settled
  -> history entry, render, snapshot -> panel
```

HSL, success:

```text
press -> sampleAt(u, v) -> SamplePipelinePoint(GradeHlsInput, hls node id, u, v, sink)
  -> GradeExecutor::Execute of that node: point sample with the Basic Tone and Curve slots
  -> sink -> GUI thread -> applySample: node id equals the node of the projected hls field
  -> HlsHueDegrees(rgb) -> HlsDominantBandIndex(hue, centers, widths of the node)
  -> EditorHlsModel::selectHueIndex(index)
```

Failure:

```text
sample not usable (not finite, channel <= 0, no chroma, node not in the plan, solve has no root)
  -> EditorEyedropperController logs tool, point, and reason; emits sampleRejected(reason)
  -> no model operation; the document, the history, and the panel selection keep their state
  -> the tool stays armed
```

### 4.4 White balance solves

- RAW: neutral = `rgb / rgb.g`. `SolveDevelopWhiteBalanceForCameraNeutral(payload, neutral)`
  (proposed, `develop_color_transform.hpp`) runs the scan and the bisection of
  `SolveAsShotWhiteXY` on the given neutral, with the effective profile (DCP, AnalogBalance,
  CameraCalibration) of `ResolveDevelopColorTransform`. `SolveAsShotWhiteXY` becomes a call of the
  same function with the neutral of the profile, so the two paths have one implementation. It
  returns Temperature and Tint, or no value when the scan finds no root.
- Color Grade: decode the ACEScc sample to linear AP1, convert to XYZ, take xy, and call
  `WhiteBalanceXyToTemperatureTint`. `BuildAp1Cat02WhiteBalanceMatrix` of the result maps that
  white to the AP1 white, so the sample becomes neutral (test of the existing invariant:
  `tests/edit/graph/develop_color_transform_test.cpp`, "neutralises the selected illuminant").

### 4.5 HSL bands of a node

Proposed additions to `hls_model.hpp` (Qt-free, one owner for the layouts):

```cpp
inline constexpr std::array<float, 8> kHlsUniformBandHues = {0, 45, 90, 135, 180, 225, 270, 315};
inline constexpr std::array<float, 8> kHlsNamedBandHues   = {10, 40, 61, 95, 184, 246, 268, 290};
inline constexpr std::array<float, 8> kHlsNamedBandWidths = {30, 21, 21, 34, 45, 22, 22, 22};

enum class HlsBandLayout { Named, Uniform };

struct HlsPanelBands {                  // what the panel shows and writes for one HLS
  HlsBandLayout        layout;
  std::array<float, 8> centers;
  std::array<float, 8> widths;
};

auto HlsPanelBandsOf(const HlsPayload&) -> HlsPanelBands;
auto HlsHueDegrees(float r, float g, float b) -> std::optional<float>;   // kernel formula
auto HlsDominantBandIndex(float hue, std::span<const float, 8> centers,
                          std::span<const float, 8> widths) -> int;      // largest kernel weight
```

Rules:

- A new `HlsPayload` has the named centers and the named widths.
- `HlsPanelBandsOf` returns `Named` with the stored widths when `hue_bins` equals the named
  centers. It returns `Named` with the named widths when the HLS is an unchanged HLS of the old
  layout: uniform centers, every adjustment zero, and every width 45. Otherwise it returns
  `Uniform` with the stored centers and widths.
- An unchanged HLS of the old layout keeps its stored bytes until a write. The first panel write
  carries the named centers and widths, so the write changes the layout and the value in one
  history entry. The before value of that entry is the stored old JSON.
- `Reset All` of the HSL section writes the named layout.
- The default width of a named band is its smaller distance to a neighbor band, limited to 45.
- `HlsHueDegrees` is the hexcone formula of `ApplyHls` and returns no value at or below the chroma
  limit `1e-6`. A test compares it with the kernel through the render of an HLS that changes one
  band only (5.4).

## 5. Phases

| Phase | Result | Main modules | Dependency | Expected diff | Status |
| --- | --- | --- | --- | ---: | --- |
| EY1 | Pipeline point sample of the three stages | Grade executor, plan executor, Vulkan grade kernels, scheduler, session service | None | 1100 to 1500 | complete |
| EY2 | Eyedropper tool and RAW white balance eyedropper | Develop color transform, eyedropper controller, viewport input, RAW Decode page | EY1 | 900 to 1300 | implemented; application check open |
| EY3 | Color Grade white balance eyedropper | Eyedropper controller, Look page | EY2 | 350 to 550 | planned |
| EY4 | Named HSL bands with Orange | HLS model, catalog, projection, HLS panel model, Look page | None | 1100 to 1600 | implemented; application check open |
| EY5 | HSL eyedropper of the Color Grade node | HLS model functions, eyedropper controller, Look page | EY2, EY4 | 350 to 600 | implemented; application check open |

Each phase is one pull request. EY2, EY3, and EY5 stack on their dependencies. EY4 opens from
`main`. Each phase issue is a sub-issue of #1323.

### EY1: pipeline point sample

**Objective and deliverables.** A render can read the mean of a 5 x 5 square of
`geometry:scene_source`, of the input of a named Color Grade, and of the HLS input of a named
Color Grade. A test reads known values.

**Modules, files, and APIs.**

- Proposed `include/edit/runtime/pipeline_point_sample.hpp`: the types of 4.1,
  `PipelinePointSampleId`, `ReadPipelinePointSample(Device&, node_id)`.
- `include/edit/runtime/grade_executor.hpp`: `Execute` takes an optional
  `PipelinePointSampleRecord*`. Proposed `RecordPipelinePointSample(device, grade, source,
  offsets, record)`. Proposed `CurveCommandOffset` beside `BasicToneCommandOffsets`.
- `include/edit/runtime/plan_executor.hpp`: `Execute` takes the record, gives it to the grade pass
  of `record->grade_id`, and records `DevelopCameraRgb` itself.
- `edit/runtime/vulkan/shader/primary_grade.slang`, `include/vulkan/vulkan_primary_grade_kernels.hpp`,
  the Vulkan grade ops: kernel `primary_grade_point_sample` and `Ops::DispatchPointSample`.
- `include/renderer/pipeline_task.hpp`, `renderer/pipeline_scheduler.cpp`,
  `renderer/.../renderer.inl.hpp`: transport and the read after the render.
- `app/editor_session_service.cpp`, the render scheduler port, the render intent:
  `SamplePipelinePoint`, `EditorRenderReason::PipelinePointSampleRequested`.

**Data rules and invariants.**

- A render with a record writes the same photo pixels and the same result keys as a render with
  no record.
- The Local Laplacian branch writes its unmixed output when a `GradeHlsInput` record is present,
  and a separate pass mixes, as for the histogram. A render with both a histogram request and a
  sample request records both.
- The pending request belongs to one render. The render state clears it when a render takes it.
  A second click before that replaces it.

**Implementation steps.**

1. Add the types and the workspace value id.
2. Add the kernel. Reuse the slot evaluation of `primary_grade_curve_input_histogram`. Output:
   four floats (sum of R, G, B and the pixel count); the host divides.
3. Rename the local `histogram_after_local_tone` logic to a name that covers both records, and
   record the sample at the three positions of 4.1.
4. Record `DevelopCameraRgb` in `PlanExecutor::Execute` before the ExactRelease release.
5. Add the transport and the read. The renderer calls the sink once for each request: the sample
   or the failure with its reason.
6. Add `EditorSessionService::SamplePipelinePoint` on the command queue of the session, like
   `ShowCurveInputHistogram`, and the render reason.
7. Confirm in the application that the sample render does not replace a sharper frame of a
   zoomed viewport with the full-frame preview for longer than one settle. Record the result.

**Primary failure chain.** Node not in the plan: `recorded` stays false, the renderer calls
`PublishPipelinePointSampleFailure(stage, grade_id, "the Color Grade is not in the execution
plan")`. A throw of the render: the existing render error path; the sink gets the failure.

**Tests and evidence** (proposed `tests/edit/runtime/vulkan_pipeline_point_sample_test.cpp`):

- `GradeInputSampleEqualsMeanOfDevelopImageSquare`: a document with one Color Grade; the sample
  equals the mean of the downloaded `develop:image` square within 1e-4.
- `GradeHlsInputSampleFollowsExposureAndCurveAndIgnoresSaturation`: Exposure +1 and a Curve
  change the sample by the expected ACEScc amount; a Saturation change leaves it equal.
- `GradeHlsInputSampleReadsLocalLaplacianOutputBeforeMix`: with Shadows active and mix 0.5, the
  sample equals the sample of the same node with mix 1.
- `SecondGradeSampleIncludesFirstGradeOutput`: an Exposure of the first node moves the
  `GradeInput` sample of the second node.
- `DevelopCameraRgbSampleIgnoresTemperatureAndTint`: two renders with different Temperature give
  the same sample.
- `SampleRequestLeavesPhotoPixelsAndResultKeysEqual`.
- `SampleOfGradeMissingFromPlanReportsFailure`.
- `SquareAtImageCornerCountsOnlyInsidePixels`.

**Build and run commands.**

```text
Set-Location D:\Projects\pu-erh_lab
cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target VulkanPipelinePointSampleTest VulkanPrimaryGradeTest
ctest --test-dir build/debug -j 1 -R "VulkanPipelinePointSample|VulkanPrimaryGrade|CurveInputHistogram" --output-on-failure
```

**Exit criteria.**

- [x] The eight tests pass on Vulkan.
- [x] The curve input histogram tests pass with no change of their assertions.
- [x] Step 7 has a recorded result.

**Completion record.**

```text
Phase / date / status: EY1 / 2026-12-09 / complete
Source revision and branch: 6448e45e1 (plan branch docs/eyedropper-hsl-named-bands-plan),
  branch feature/pipeline-point-sample
Actual changed modules: edit/runtime (pipeline_point_sample.hpp, grade_executor.hpp,
  plan_executor.hpp, basic_render_device.hpp, renderer.hpp, renderer.inl.hpp,
  pipeline_apply_request.hpp, gpu_node_pass_stats.hpp), Vulkan grade pass and kernel
  (primary_grade.slang, vulkan_primary_grade_kernels.hpp, vulkan_primary_grade_pass.*,
  vulkan_pass_encoder.hpp, kernel catalog, CMake kernel list), renderer (pipeline_task.hpp,
  pipeline_scheduler.cpp), app (editor_render_intent.hpp, editor_render_coordinator.cpp,
  editor_session_render_controller.*, editor_session_service.*, command queue, action policy),
  album backend (render scheduler port, reason label)
Implemented behavior: 4.1 as planned; the request reaches the renderer through
  EditorSessionService::SamplePipelinePoint, the render intent, RenderDesc, and
  PipelineApplyRequest
Explicitly unimplemented items: none of EY1; the eyedropper tools are EY2, EY3, EY5
```

Decisions taken during the implementation (detail that the plan did not fix, or a change with a
reason):

- **One workspace value.** A render has at most one sample, so the sums are one fixed workspace
  value (`PipelinePointSampleSumsId()`, with the offsets in `PipelinePointSampleOrderId()`), not
  one value per node. `ReadPipelinePointSampleSums(device)` takes no node.
- **One recording function.** The Develop stage needs the same upload and dispatch as a Grade, so
  the Vulkan function `RecordPipelinePointSample(device, source, offsets, record)` records all
  three stages. `PlanExecutor` calls it for `DevelopCameraRgb`; `GradeExecutor` calls it through
  `Ops::RecordPointSample` with the offsets of its position. `CurveCommandOffset` returns the
  Curve slot. The plan's `Ops::DispatchPointSample` is this operation.
- **Result types.** `PipelinePointSample` also carries `pixel_count` (fewer than 25 at an edge).
  The failure is a struct `PipelinePointSampleFailure` with the stage, the node, the point, and
  the reason, so the receiver can compare the point of a failure as it does for a sample.
- **Kernel.** `primary_grade_point_sample` has one workgroup of 32 invocations; invocation `i < 25`
  reads one pixel of the square, and invocation 0 adds the 32 values (a pixel outside the image
  has weight 0). The sum is in float on the device, the division on the host.
- **Parameter order.** `PlanExecutor::Execute` and `BasicRenderDevice::Execute` take the record
  as the last parameter, after `progress`, so no existing caller changes.
- **Failure of a render.** `Renderer::RenderImage` calls the failure function with
  `"the render failed: <error>"` for any throw, after the second try of an out of device memory
  render (`RenderImageWithMemoryRetry`), so a first try that the retry repairs reports nothing.
- **Pending request.** The plan said "the render state clears it when a render takes it". The
  intent that first carries the request can be replaced in its quality slot by a newer intent,
  be cancelled before it runs, or render a viewport region or a Detail patch, which do not sample.
  So the request stays pending in `EditorSessionRenderController` until a render gives it a
  result: every intent of the working document carries it, and its sink
  (`PipelinePointSampleDelivery`) forwards the first result and drops later ones. A delivered
  request is no longer attached. A later request replaces it. A comparison frame and a frame of the
  Geometry panel (uncropped source) do not carry it, and `ResetForNewImage` drops it: its point is
  a point of another frame. `SamplePipelinePoint` refuses a session that does not show a photo.
- **Step 7 (zoomed viewport).** Not checked in the running application (the agent does not drive
  the GUI). Code reading gives the result: `EditorViewportRenderer::hasVisibleDetailPatch` hides
  a Detail patch whose request id is older than the selected full frame
  (`detail-older-than-primary`), and only a view change routes a new `DetailRefresh`. A presented
  sample render would therefore replace the sharper frame of a zoomed view until the next pan or
  zoom. Response of section 8 implemented: the intent of `PipelinePointSampleRequested` has
  `present_frame = false`; `RenderDesc::present_frame_` gives the render no frame sink and no Mask
  coverage probe, so it presents nothing while the sample and the curve input histogram still
  reach their sinks. When such an intent replaces a presenting intent in its quality slot, the
  coordinator sets `present_frame` again, so a settled edit is never left unpresented. The curve
  input histogram (`CurveInputHistogramRequested`) and the Mask coverage probe
  (`MaskCoverageProbeChanged`) have the same Quality render and keep their behavior.

Primary success call chain:

```text
EditorSessionService::SamplePipelinePoint(stage, grade_id, u, v, sink)   (owner command queue)
  -> EditorSessionRenderController::SetPipelinePointSampleRequest(PipelinePointSampleDelivery)
  -> RouteViewChange(PipelinePointSampleRequested) -> MakeRenderIntent (request, present_frame=false)
  -> EditorRenderCoordinator::Submit -> port MakeEditorRenderDesc (pipeline_point_sample_,
     present_frame_) -> PipelineTask::MakeApplyRequest (whole frame only)
  -> Renderer::RenderImage -> RenderImageOnce: PipelinePointSampleRecord::Of(request)
  -> PlanExecutor::Execute: DevelopCameraRgb -> RecordPipelinePointSample(geometry:scene_source)
     or the grade pass of grade_id -> GradeExecutor::Execute -> Ops::RecordPointSample
     (GradeInput: no slot; GradeHlsInput: Basic Tone + Curve, or Curve on the unmixed Local
     Laplacian output)
  -> publish_point_sample: ReadPipelinePointSampleSums -> PipelinePointSampleFromSums
  -> PipelinePointSampleDelivery::PublishPipelinePointSample (first result) -> receiver
```

Primary failure chain:

```text
grade_id not in the plan (missing or hidden Color Grade)
  -> record.recorded stays false -> PublishPipelinePointSampleFailure(
     kPipelinePointSampleGradeNotInPlan) after the frame
render throws (encode, present, download, invalid request)
  -> RenderImage catch -> PublishPipelinePointSampleFailure("the render failed: ...") -> rethrow
     to the existing render error path
invalid request (no sink, point outside [0, 1] or not finite, stage and grade id disagree,
  no open photo) -> SamplePipelinePoint returns Rejected; no render, no sink call
```

Tests (`build/debug`, Debug, Vulkan on the development machine):

| Plan name / criterion | Binary | Result |
| --- | --- | --- |
| `GradeInputSampleEqualsMeanOfDevelopImageSquare` | VulkanPipelinePointSampleTest | PASS |
| `GradeHlsInputSampleFollowsExposureAndCurveAndIgnoresSaturation` | VulkanPipelinePointSampleTest | PASS |
| `GradeHlsInputSampleReadsLocalLaplacianOutputBeforeMix` (also: the separate mix keeps the photo pixels) | VulkanPipelinePointSampleTest | PASS |
| `SecondGradeSampleIncludesFirstGradeOutput` | VulkanPipelinePointSampleTest | PASS |
| `DevelopCameraRgbSampleIgnoresTemperatureAndTint` | VulkanPipelinePointSampleTest | PASS |
| `SampleRequestLeavesPhotoPixelsAndResultKeysEqual` (same display pixels and same cache work as a render without a sample) | VulkanPipelinePointSampleTest | PASS |
| `SampleOfGradeMissingFromPlanReportsFailure` (missing and hidden Grade; plan level) | VulkanPipelinePointSampleTest | PASS |
| `SquareAtImageCornerCountsOnlyInsidePixels` | VulkanPipelinePointSampleTest | PASS |
| `PointPixelIsFloorOfUvTimesSizeLimitedToTheImage`, `SumsWithoutPixelsGiveNoSample` | VulkanPipelinePointSampleTest | PASS |
| `InteractiveRenderGivesThePipelinePointSampleToItsSink` (three stages, missing Grade failure, render throw failure; linear DNG) | ExecutorSnapshotRenderTest | PASS |
| `PipelinePointSampleRidesOnlyOnRendersOfTheWholeFrame` (and no frame sink without `present_frame_`) | PipelineFrameSinkTest | PASS |
| `SampleOnlyIntentPresentsWhenItReplacesAPresentingIntent` | EditorRenderCoordinatorTest | PASS |
| `EditorPipelinePointSampleTest.*` (6: routed Quality render, pending until delivered, failure once, replacement, image switch, refusals) | EditorMaskCoveragePreviewTest | PASS |
| Curve input histogram tests, unchanged assertions (`CurveInputHistogramCountsTheGradeInputOnTheCurveAxis`, `MixAndMaskRenderFiniteValuesAndTheHistogramReadsTheUnmixedStage`, `InteractiveRenderGivesTheCurveInputHistogramToItsSink`, `EditorCurveInputHistogramTest.*`) | VulkanPrimaryGradeTest, VulkanLocalToneTest, ExecutorSnapshotRenderTest, EditorMaskCoveragePreviewTest | PASS |

Commands (PowerShell, vcpkg debug `bin` on `PATH`):

```text
cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target VulkanPipelinePointSampleTest VulkanPrimaryGradeTest VulkanLocalToneTest PipelineFrameSinkTest EditorRenderCoordinatorTest EditorMaskCoveragePreviewTest ExecutorSnapshotRenderTest alcedo_main   (exit 0)
ctest --test-dir build/debug -j 1 -R "VulkanPipelinePointSample|PipelinePointSamplePixel|VulkanPrimaryGrade|VulkanLocalTone" --output-on-failure   (exit 0: 27/27 passed)
ctest --test-dir build/debug -j 1 -R "PipelineFrameSinkTest|EditorRenderCoordinatorTest|EditorMaskCoveragePreviewTest|ExecutorSnapshotRenderTest\.InteractiveRenderGivesThe" --output-on-failure   (exit 0: 92/92 passed)
```

The full test suite was not run (repository rule). The changed lines were formatted with
`git clang-format` after the test runs; the format changed whitespace and the order of two
includes only, and the targets were not built again after it.

Changed lines: about 1790 added and 50 removed, of which about 900 are tests. Largest touched
files: `editor_session_service.cpp` (4157 lines before this phase's 45; no split in this phase),
`editor_session_render_controller.cpp` (905), `renderer.inl.hpp` (625).

Remaining defects or unavailable platforms: macOS (MoltenVK) not run.

### EY2: eyedropper tool and RAW white balance eyedropper

**Objective and deliverables.** The White Balance section of the RAW Decode page has an eyedropper.
A click on the photograph sets Custom, Temperature, and Tint so that the point is neutral.

**Modules, files, and APIs.**

- `include/edit/graph/develop_color_transform.hpp`, `.cpp`:
  `SolveDevelopWhiteBalanceForCameraNeutral(const DevelopPayload&, std::array<double, 3> neutral)
  -> std::optional<WhiteBalanceTemperatureTint>`. `SolveAsShotWhiteXY` calls the shared solve.
- `EditorSessionService`: `SolveDevelopWhiteBalanceForCameraNeutral(rgb)` reads the Develop node of
  the working document and calls the function. It refuses a raster document with the existing
  error text of the white balance write.
- Proposed `EditorEyedropperController`
  (`include/ui/alcedo_main/album_backend/editor_eyedropper_controller.hpp`, `.cpp`), exposed as
  `editorSession.eyedropper`: property `activeTool` (enum `None`, `DevelopWhiteBalance`,
  `GradeWhiteBalance`, `GradeHsl`), property `ownsLeftButton`, invokables `arm(tool)`, `disarm()`,
  `sampleAt(u, v)`, signals `developWhiteBalanceSolved(cct, tint)`, `sampleRejected(reason)`.
- `EditorColorTempModel`: invokable `applyTemperatureAndTint(cct, tint)`: sets Custom and both
  values, then one interactive write and one settled write (the sequence of `editCct`).
- `EditorWorkspace.qml`: `beginMaskOrPan` gives the left press to the eyedropper when it owns the
  left button; `viewportPanDrag.acceptedButtons` and the double tap obey the flag as for a mask;
  the hover cursor is `Qt.CrossCursor`; the Escape key disarms.
- `EditorWhiteBalanceSection.qml`: the button; `Connections` from the controller signal to the
  model. Proposed icon `eyedropper.svg` with the toolbar SVG rules of `alcedo-qml-ui`.
- `shortcut_registration.cpp`, `Main.qml`: `editor.whiteBalanceEyedropper` on `W`.

**Data rules and invariants.**

- The controller holds no copy of the document. It holds the armed tool and the pending point.
- One click gives at most one history entry.
- The disarm conditions of 2.1 are connections to existing signals (photograph change, node
  selection, panel page, crop and mask tool flags, comparison state).

**Implementation steps.**

1. Add the shared solve and its tests. Confirm that the As Shot tests give the same values.
2. Add the controller with the `DevelopWhiteBalance` tool, its sink, and the comparison of 4.2.
3. Reject a sample with a channel that is not finite or is at or below zero.
4. Add `applyTemperatureAndTint` and its test.
5. Add the pointer routing, the cursor, the Escape key, and the disarm connections.
6. Add the button, the icon, and the shortcut. Add the tooltip strings to the `.ts` file by hand.
7. Check in the application with a RAW file that has a grey card or a known neutral: the point
   reads equal R, G, and B in the color probe (ALDRT, no other edit) after the click.

**Tests and evidence.**

- `tests/edit/graph/develop_color_transform_test.cpp`:
  `SolveForAsShotNeutralEqualsAsShotTemperatureAndTint`;
  `SolvedWhiteBalanceMapsTheSampledCameraRgbToEqualAp1Channels` (the neutral times the resolved
  `camera_to_ap1` has equal channels within 1e-3, for a dual-illuminant profile and a DCP);
  `SolveReturnsNoValueForNeutralWithoutRoot`.
- `tests/ui/editor_look_model_test.cpp`:
  `ApplyTemperatureAndTintSwitchesToCustomAndSettlesOnce`.
- Proposed `tests/ui/editor_eyedropper_controller_test.cpp` (fake sample service):
  `ArmedToolOwnsLeftButtonAndDisarmReleasesIt`; `SampleForAnotherPointIsNotApplied`;
  `SampleWithNonPositiveChannelIsRejectedAndKeepsTheModel`;
  `PhotographChangeDisarmsTheTool`.
- Pointer delivery in the offscreen QML harness is not reliable (`AGENTS.md`); step 7 is the
  manual check of the QML routing.

**Exit criteria.**

- [x] The named tests pass.
- [ ] Step 7 has a recorded result with the file name of the test photograph left out (sample RAW
      files are not public).
- [ ] Undo after a click restores the earlier mode, Temperature, and Tint in one step.

**Completion record.**

```text
Phase / date / status: EY2 / 2026-12-09 / implemented; the application check (step 7, Undo)
  is open
Source revision and branch: d9299fb68 (EY1, branch feature/pipeline-point-sample),
  branch feature/raw-white-balance-eyedropper
Actual changed modules: edit/graph (develop_color_transform, develop_node_model: the raster
  refusal text as kRasterRawWhiteBalanceError), app (IEditorSessionBackend::
  SolveDevelopWhiteBalanceForCameraNeutral), album backend (new EditorEyedropperController,
  EditorColorTempModel, EditorSessionController, QML type registration), shortcut registry,
  QML (EditorWhiteBalanceSection, EditorWorkspace, IconActionButton, Main), icon
  panel_icons/eyedropper.svg and resource.qrc, zh_CN catalog, DESIGN.md (icon approval,
  Eyedropper section)
Implemented behavior: as planned, with these choices:
  - The shared solve: SolveDevelopWhiteBalanceForCameraNeutral(payload, neutral) runs
    ResolveDevelopColorTransform in As Shot mode with the neutral in place of the as-shot
    neutral of the profile; SolveDevelopAsShotWhiteBalance runs the same function with the
    neutral of the profile. So both have the scan and bisection of SolveAsShotWhiteXY and the
    effective profile (DCP, AnalogBalance, CameraCalibration). "No root" is read as "no CCT of
    the scan gives a valid white": a white outside the ranges gives the nearest values of the
    scan, limited to the ranges (2.3), as As Shot does. A channel that is not finite or not
    positive gives no value (the as-shot path would use cam_mul instead).
  - The solve is a non-virtual function of IEditorSessionBackend that reads pipeline_document()
    (the document the GUI reads), so it runs on the GUI thread and test fakes inherit it.
  - Availability: each section calls setToolAvailable(tool, shown && editable && no
    comparison); an armed tool that becomes unavailable disarms. This covers the other page,
    a raster photograph (section hidden), canEdit false, and a comparison. The controller
    disarms on a change of photograph (SetImageIdentity from the scope controller's
    ImageIdentityChanged); the workspace disarms it when the crop tool or a mask tool takes
    the left button. Escape is a workspace Shortcut while armed.
  - W: command editor.whiteBalanceEyedropper (workspace.editor); registry check: no scope had W
    (ShortcutRegistryTest.WhiteBalanceEyedropperTakesW). It calls toggleWhiteBalance(), which
    arms the white balance tool of the shown page (RAW now; Color Grade in EY3).
  - The click samples the press point at release; a drag does not pan; a point outside the
    photograph requests nothing. IconActionButton got toolTipCommandId for the key caps of
    the tooltip (other buttons unchanged).
  - A sample that is not usable logs one Info line (alcedo.editor: tool, point, reason) and
    emits sampleRejected; nothing is shown.
Explicitly unimplemented items: GradeWhiteBalance and GradeHsl are enum values that arm()
  refuses (EY3, EY5).
Primary success call chain:
  EditorWorkspace.qml viewportPointer press (eyedropperOwnsLeftButton) -> release:
  editorInteraction.itemPointToImageUv -> EditorEyedropperController::sampleAt (pending
  point) -> EditorSessionService::SamplePipelinePoint(DevelopCameraRgb) -> EY1 render ->
  Mailbox::PublishPipelinePointSample (render thread) -> queued Accept (tool, stage, point
  equal the pending request) -> ApplyDevelopWhiteBalance: neutral = rgb / g ->
  IEditorSessionBackend::SolveDevelopWhiteBalanceForCameraNeutral -> signal
  developWhiteBalanceSolved -> EditorWhiteBalanceSection Connections ->
  EditorColorTempModel::applyTemperatureAndTint -> interactive write, settled write
  (DevelopColorTemperatureUpdate{custom, cct, tint}) -> one history entry
Primary failure and restore call chain:
  channel not finite or <= 0, solve without value, raster document, render failure
  (PublishPipelinePointSampleFailure), refused request -> Reject: log line, sampleRejected;
  no model call; the tool stays armed. A later click, a disarm, or a photograph change drops
  the pending point, so a late result is not applied. Undo: the one history entry restores
  mode, Temperature, and Tint (application check open).
Build and test commands with exit codes (PowerShell, vcpkg debug bin on PATH):
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target
    GpuDagModelGraphTest EditorEyedropperControllerTest EditorLookModelTest
    ShortcutRegistryTest alcedo_main   (exit 0)
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target
    SimplifiedChineseCatalogTest EditorRawDecodePanelQmlTest EditorOverlayInteractionTest
    EditorSessionControllerPhase5ATest   (exit 0)
  ctest --test-dir build/debug -j 1 -R "EditorEyedropperControllerTest|ShortcutRegistryTest|
    EditorLookModelTest|GpuDagModelGraphTest\.GradeCat02"   (exit 0: 59/59)
  ctest --test-dir build/debug -j 1 -R "GpuDagModelGraphTest\.GpuDagModelGraph\.(Solve|
    DevelopColorTransform|BindDevelop|RawWhiteBalance|XyzToCamera|BindRgb|DefaultPipeline|
    BindImported)"   (exit 0: 24/24)
  ctest --test-dir build/debug -j 1 -R "SimplifiedChineseCatalogTest|
    EditorRawDecodePanelQmlTest|EditorOverlayInteractionTest|
    EditorSessionControllerPhase5ATest"   (exit 8: 115/116)
Discovered / passed / failed / skipped counts: 199 / 198 / 1 / 0. The failure is
  SimplifiedChineseCatalogTest.CatalogContainsTheAuditedTargetContextAndMessageCounts, open
  issue #1380 (AdjustmentTransferDialog 8 vs 7, CollectionsPanel 39 vs 36, before this
  phase); this phase adds one message and raises the audited White Balance count to 6 and
  the total to 332, so the catalog total is 336 and the test reports the same two contexts.
Named tests: SolveForAsShotNeutralEqualsAsShotTemperatureAndTint,
  SolvedWhiteBalanceMapsTheSampledCameraRgbToEqualAp1Channels (camera RGB of known whites at
  3200, 5000, and 7500 K under the dual-illuminant profile and a DCP: the solve returns the
  white within 1 K and 0.1 tint, and the AP1 channels are equal within 1e-3),
  SolveReturnsNoValueForNeutralWithoutRoot, ApplyTemperatureAndTintSwitchesToCustomAndSettlesOnce,
  ArmedToolOwnsLeftButtonAndDisarmReleasesIt, SampleForAnotherPointIsNotApplied,
  SampleWithNonPositiveChannelIsRejectedAndKeepsTheModel, PhotographChangeDisarmsTheTool,
  ClickSamplesTheCameraRgbAndAppliesTheSolvedWhite, ClickOutsideThePhotographRequestsNothing:
  PASS
Manual verification: not done; the agent does not drive the GUI. Step 7 and the Undo check
  need the user in the application.
Evidence path: build/tmp/eyedropper_ey2/ (removed after the phase)
Remaining defects or unavailable platforms: macOS (MoltenVK) not run; issue #1380.
Changed lines: about 1280 added and 20 removed, of which about 440 are tests.
```

### EY3: Color Grade white balance eyedropper

**Objective and deliverables.** The White Balance section of the Look page has an eyedropper. It
samples the input of the selected Color Grade and sets the Temperature and Tint of that node. It
works for RAW and raster photographs.

**Modules, files, and APIs.**

- `EditorEyedropperController`: tool `GradeWhiteBalance`; the node is the `source.node_id` of the
  projected `grade_white_balance` field (the source of `SyncCurveHistogramGrade`); signal
  `gradeWhiteBalanceSolved(cct, tint)`.
- Proposed `SolveGradeWhiteBalanceForAp1Sample(std::array<float, 3> acescc_rgb)
  -> std::optional<WhiteBalanceTemperatureTint>` beside `BuildAp1Cat02WhiteBalanceMatrix`.
- `EditorGradeWhiteBalanceModel`: `applyTemperatureAndTint(cct, tint)`.
- `EditorLookPanel.qml`: the button of the section. `W` arms this tool when the Look page is the
  visible page.

**Data rules.** The result applies only when the selected node equals the node of the request.
A change of the selected node disarms the tool.

**Tests and evidence.**

- `develop_color_transform_test.cpp`:
  `GradeSolveOfIlluminantSampleGivesMatrixThatNeutralisesIt` (the CAT02 matrix of the result maps
  the decoded sample to equal channels within 1e-3);
  `GradeSolveOfNeutralSampleGivesTheIdentityValues`.
- `editor_eyedropper_controller_test.cpp`:
  `GradeSampleOfAnotherNodeIsNotApplied`; `NodeSelectionChangeDisarmsGradeTool`.
- Manual check: a document with two Color Grades; the eyedropper on the second node changes only
  the second node, and a strong tint of the first node is corrected by one click.

**Exit criteria.**

- [ ] The named tests pass.
- [ ] The manual check has a recorded result for a RAW file and a JPEG file.

**Completion record.** Empty.

### EY4: named HSL bands with Orange

**Objective and deliverables.** A new HLS has the eight named bands of 2.4. The panel shows names
and swatches that agree with the colors that each band changes. An existing document renders the
same pixels and keeps its root id and its history.

**Modules, files, and APIs.**

- `hls_model.hpp`, `.cpp`: the constants and `HlsPanelBandsOf` of 4.5; the defaults of
  `HlsPayload`.
- `hls_math.hpp`, `.cpp`, `hls.hpp`, `.cpp`: remove `kCandidateHues` and
  `ClosestCandidateHueIndex`; add the display hue and the name key of each named band; the color
  of a band of the uniform layout stays `hsl(center, 1, 0.5)`.
- `include/app/editor_panel_projection.hpp`, `editor_panel_projection.cpp`,
  `editor_panel_presentation.cpp`: `EditorPanelHlsValue` and its presentation carry
  `HlsPanelBands`.
- `EditorHlsModel`: `loadFromTables` takes the layout, centers, and widths; `hueSwatches` becomes
  a property with a change signal; new read-only property `bandName`; `currentHlsWrite` and
  `buildParamsJson` write the centers that the model holds; `resetAllProfiles` writes the named
  layout.
- `app/editor_parameter_catalog.cpp`: the UI value gets `bands` (list of eight centers).
  `HlsModelToUi` fills it from `HlsPanelBandsOf`. `HlsUiToModel` writes `hue_bins` from it.
  `HlsValidate` requires `bands` to equal the named or the uniform centers, and `hue` to be one of
  `bands`. The range of `hue` becomes 0 to 360. The error text names the allowed values of the
  layout of the value.
- `EditorLookPanel.qml`: the label, the swatch colors, and the slider gradients of 2.4. Replace
  the comment that names removed kernels.
- `docs/roadmap/alcedo_studio/automation/cli_mcp_automation_plan.md` (AU9b): the `hls` UI value.
  The command reference of `alcedo-cli` in the `alcedo-skills` repository: a separate pull
  request there.

**Data rules and invariants.**

- `HlsModel::LoadJson` followed by `ToJson` returns the stored bytes for every stored HLS.
- The kernel, `MakeGradeRuntimeParams`, `ParseHlsUpdate`, and the JSON keys do not change.
- An automation client that reads the UI value and writes it back keeps the layout. A write of
  `hue: 45` to a named HLS fails with the error text of the catalog.
- Paste and presets copy the stored HLS JSON, so they carry the layout of their source.

**Implementation steps.**

1. Run `PipelineDocumentCheckpointTest` and `ProjectCompatibilityTest` on the clean branch and
   record the result. Open an issue for a failure that exists before the change.
2. Add the constants, `HlsPanelBandsOf`, and the new defaults.
3. Update the stored expected files that hold the document of the current defaults
   (`pipeline_root.json`, `pipeline_checkpoint.json`, `pipeline_document_multi_grade.json`, and
   the others that the test builds from `CreateDefaultPipelineDocument`). For a file that holds
   the HLS of an earlier version, load the stored HLS parameters before the comparison, as the
   curve test does (#553). Keep `raw_project_abdb000c8.json` unchanged: it is the proof that an
   old project loads.
4. Change the projection, the panel model, and the catalog.
5. Change the QML. Add the band names to the `.ts` file by hand.
6. Render a hue sweep (the display hues 0 to 345 in steps of 15, s 0.5, l 0.5) with one band at a
   time set to Chroma -100. Record which display hues each band changes. Adjust a center or a
   width only when a band does not hold its swatch color; record the final table in this plan.
   The values of 2.4 are planning values until this step.
7. Search the first-party source for `kCandidateHues`, `45.0`, and "eight" texts of the HLS code,
   and correct each match.

**Tests and evidence.**

- Proposed `tests/edit/operators/hls_model_test.cpp`:
  `NewHlsHasNamedCentersAndWidths`;
  `StoredUniformHlsWithAdjustmentKeepsBytesAndUniformPanelBands`;
  `UnchangedUniformHlsKeepsBytesAndShowsNamedPanelBands`;
  `UniformHlsWithChangedWidthShowsUniformPanelBands`.
- `tests/edit/runtime/adjustment_runtime_test.cpp`: `PackedHlsCentersEqualStoredHueBins` for a
  named and a uniform HLS.
- `tests/edit/runtime/vulkan_primary_grade_test.cpp`:
  `OrangeBandChangesOrangePatchAndLeavesBluePatch` (Chroma -100 on Orange lowers the chroma of an
  orange ACEScc patch and changes a blue patch by less than 1e-3);
  `StoredUniformHlsRendersEqualBeforeAndAfterReload`.
- `tests/app/editor_parameter_catalog_test.cpp`: `HlsUiValueCarriesBandsOfTheModel`;
  `HlsWriteWithHueOutsideBandsIsRejected`; `HlsUiRoundTripKeepsUniformLayout`; update
  `HlsUiScaleMatchesModuleConstant`.
- `tests/ui/editor_look_model_test.cpp`: `FirstEditOfUnchangedUniformHlsWritesNamedLayout`;
  `EditOfAdjustedUniformHlsKeepsUniformCenters`; `ResetAllWritesNamedLayout`.
- `tests/edit/history/pipeline_document_checkpoint_test.cpp`,
  `tests/app/project_compatibility_test.cpp`: pass with the rules of step 3.
- `tests/edit/history/editor_document_history_test.cpp`:
  `UndoOfFirstHlsEditRestoresStoredUniformJson`.

**Exit criteria.**

- [ ] The named tests pass.
- [ ] An existing project with an HSL edit opens, shows its eight old bands, and has the same
      root id. Recorded with the test name or the manual result.
- [ ] The table of step 6 is in the completion record.

**Completion record.**

```text
Phase / date / status: EY4 / 2026-12-09 / implemented. Manual check in the application: open (the
  user records it).
Source revision and branch: plan branch docs/eyedropper-hsl-named-bands-plan (6448e45e1);
  branch feature/hsl-named-bands. EY4 needs no code of EY1 to EY3.
Actual changed modules: HlsModel (named and uniform constants, HlsPanelBandsOf, HlsHueDegrees,
  HlsBandWeight, HlsDominantBandIndex, PanelBands, new defaults); new hls_band_display (display
  hue <-> kernel hue, ApplyHlsToAcescc, display colors); hls_math (kCandidateHues,
  ClosestCandidateHueIndex, and kDefaultHueRange removed; hue map positions); hls (DisplayQColor
  replaces CandidateColor); EditorPanelHlsValue and its presentation (bands); EditorParameterCatalog
  hls entry (bands); EditorHlsModel (bands of the node, swatches, hue map, rails, map position
  functions); EditorLookPanel.qml, new EditorHlsHueMap.qml and EditorHlsRailGradient.qml; AppTheme
  tokens hlsHueMapCurveHeight, hlsHueMapStripHeight, hlsHueMapShareFillOpacity, hlsSwatchSize;
  DESIGN.md "Selective Color section"; zh_CN catalog; tests; the expected serialized files
  pipeline_document_multi_grade.json, pipeline_root.json, pipeline_checkpoint.json.
Implemented behavior:
  - A new HLS stores the named bands of 2.4 (centers 10, 40, 61, 95, 184, 246, 268, 290; widths
    30, 21, 21, 34, 45, 22, 22, 22), target 10, h_range 30.
  - A stored HLS keeps its bytes (LoadJson then ToJson). The panel shows the stored bands of an
    HLS with an adjustment or a changed width (degrees as labels), and the named bands for an
    unchanged HLS of the old layout. The first panel write of that HLS stores the named layout in
    one history entry; its undo restores the stored bytes.
  - Every color of the section is a Rec.709 color of a kernel hue (user decision of 2026-12-09,
    section 2.4): swatches (top half the band color, bottom half the color after the
    adjustments), the hue map (band shares, input strip, output strip, width marks, pointer
    readout), and the slider rails (the kernel result for each slider value).
  - The catalog UI value has `bands`; `hue` is one of the bands; a write of hue 45 to a named HLS
    fails with "hls.hue must be one of: 10, 40, 61, 95, 184, 246, 268, 290". Reset All writes the
    named layout. Hue Smoothness resets to the named width of the band (45 for the old layout).
Changes from the phase text (decided during the work):
  - The user decision of 2026-12-09 replaces "the color of a band of the uniform layout stays
    hsl(center, 1, 0.5)": the old bands also show their true display colors (the band at 45 is
    orange).
  - The approved mock adds the hue map and the split swatches; the rails use the kernel formula
    instead of hsl() colors. This needs a host copy of the kernel formula (ApplyHlsToAcescc) for
    display only; the render runs the kernel. OrangeBandChangesOrangePatchAndLeavesBluePatch and
    the host tests of hls_model_test.cpp check the two agree in direction.
  - HlsHueDegrees and HlsDominantBandIndex (planned for EY5) are in EY4: a press on the hue map
    selects the dominant band. EY5 uses them as they are.
  - The band names are qsTr strings of EditorLookPanel.qml (hlsBandNames), not a model property
    bandName: the names then translate in the QML context like the other labels.
  - hls_model_test.cpp is in tests/edit/graph/ (target GpuDagModelGraphTest, with the other Model
    tests), not tests/edit/operators/.
  - The Existing*Root* tests of PipelineDocumentCheckpointTest load the stored HLS params of their
    root through one helper (LoadStoredHlsParams), as the curve test did.
Step 6 (hue sweep, display hues 0 to 345 step 15 at s 0.5 l 0.5, Chroma -100 on one band at a
  time; values: chroma reduction in percent; computed with the kernel formula):
  | Display hue | Red | Orange | Yellow | Green | Aqua | Blue | Purple | Magenta | Most |
  | 0   | 32 | 10 | 1  | 1  | 0  | 0  | 0  | 0  | Red     |
  | 15  | 20 | 19 | 4  | 2  | 0  | 0  | 0  | 0  | Red     |
  | 30  | 11 | 21 | 11 | 4  | 0  | 0  | 0  | 0  | Orange  |
  | 45  | 6  | 16 | 18 | 7  | 0  | 0  | 0  | 0  | Yellow  |
  | 60  | 3  | 11 | 21 | 11 | 0  | 0  | 0  | 0  | Yellow  |
  | 75  | 2  | 6  | 21 | 17 | 0  | 0  | 0  | 0  | Yellow  |
  | 90  | 1  | 3  | 18 | 23 | 1  | 0  | 0  | 0  | Green   |
  | 120 | 0  | 1  | 8  | 32 | 2  | 0  | 0  | 0  | Green   |
  | 150 | 0  | 0  | 0  | 26 | 18 | 0  | 0  | 0  | Green   |
  | 180 | 0  | 0  | 0  | 0  | 39 | 0  | 0  | 0  | Aqua    |
  | 210 | 0  | 0  | 0  | 0  | 28 | 15 | 1  | 0  | Aqua    |
  | 240 | 0  | 0  | 0  | 0  | 7  | 24 | 14 | 2  | Blue    |
  | 270 | 0  | 0  | 0  | 0  | 2  | 11 | 22 | 12 | Purple  |
  | 300 | 0  | 0  | 0  | 0  | 1  | 2  | 14 | 28 | Magenta |
  | 330 | 21 | 0  | 0  | 0  | 0  | 0  | 2  | 23 | Magenta |
  | 345 | 39 | 1  | 0  | 0  | 0  | 0  | 0  | 1  | Red     |
  Each band changes its own display hue the most, so the centers and widths of 2.4 stay. The
  values also show #1465: a band applies about half of its value at its center.
Primary success call chain: EditorLookPanel.loadHlsFromSnapshot -> EditorParameterCatalog
  uiValue("hls") (HlsModelToUi -> HlsPanelBandsOf) -> EditorHlsModel::loadFromTables(bands, ...)
  -> slider drag -> currentHlsWrite (hue_bins = the bands of the model) -> submit ->
  HlsModel::ApplyUpdate -> MakeGradeRuntimeParams (values[0..7] = hue_bins) -> ApplyHls.
Primary failure and restore call chain: ToModelJson("hls", {"hue": 45}) on a named HLS ->
  HlsValidate -> nullopt with the band list -> nothing written. Undo of the first write of an
  unchanged old HLS -> the stored JSON bytes
  (EditorDocumentHistoryTest.UndoOfFirstHlsEditRestoresStoredUniformJson).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build build\debug --target GpuDagModelGraphTest
    EditorParameterCatalogTest EditorLookModelTest EditorAdjustmentSnapshotQmlTest
    GpuDagRawInputTest VulkanPrimaryGradeTest EditorSessionHistoryPortTest
    PipelineDocumentCheckpointTest ProjectCompatibilityTest --parallel 4 -> 0
  ctest --test-dir build/debug -j 1 -R "<the suites below>" -> see the counts
Discovered / passed / failed / skipped counts: GpuDagModelGraphTest Hls* 17/17 (17 new),
  EditorParameterCatalogTest 60/60 (3 new), EditorLookModelTest 30/30 (6 new),
  EditorAdjustmentSnapshotQmlTest 11/11, GpuDagAdjustmentRuntime 17/17 (1 new),
  EditorDocumentHistoryTest 44/44 (1 new), VulkanPrimaryGradeTest 11/11 (2 new),
  ProjectCompatibilityTest 8/8, PipelineDocumentCheckpointTest 21/25. Step 1 on the clean branch:
  PipelineDocumentCheckpointTest 18/25 (#553), ProjectCompatibilityTest 8/8. The 4 that still fail
  are the Existing*Root* tests with only the differences of #553 (import saturation 1.15 of
  #1368, film_print auto keys); the HLS differences are gone (comment on #553).
Manual verification: an offscreen capture of EditorLookPanel.qml (default, edited, and old
  layout) by the agent; the hue map, the split swatches, and the rails show as approved. The check
  in the application (a project with an HSL edit of an older version opens with its eight old
  bands and the same root id) is the user's.
Evidence path: build/tmp/ey4/ (removed after the phase).
Remaining defects or unavailable platforms: #1465 (a band applies about half of its value at its
  center; kernel behavior of every version). #1466 (the alcedo-cli reference in alcedo-skills).
  macOS runs only in CI.
```

### EY5: HSL eyedropper of the Color Grade node

**Objective and deliverables.** The Selective Color section has an eyedropper. A click on the
photograph selects the band of the selected Color Grade that has the largest kernel weight for the
color at the HLS input of that node.

**Modules, files, and APIs.**

- `hls_model.hpp`, `.cpp`: `HlsHueDegrees`, `HlsDominantBandIndex` (4.5).
- `EditorEyedropperController`: tool `GradeHsl`; stage `GradeHlsInput`; the node is the
  `source.node_id` of the projected `hls` field; signal `hlsBandSampled(index)`. The controller
  reads the centers and widths from `EditorHlsModel` (the bands that the panel shows).
- `EditorLookPanel.qml`: the button at the end of the swatch row; `Connections` to
  `hlsModel.selectHueIndex`.

**Data rules and invariants.**

- The eyedropper changes the panel selection only. It sends no write and adds no history entry.
  The next slider edit writes `target_hls` as now.
- The result applies only when the selected node equals the node of the request.
- A sample with no chroma selects no band (2.3).

**Tests and evidence.**

- `hls_model_test.cpp`: `HueOfAcesccPatchEqualsKernelHexconeHue` (reference values of the
  formula for the six sectors and the wrap at 360); `AchromaticSampleHasNoHue`;
  `DominantBandUsesWidthsNotOnlyDistance` (a hue between two bands with different widths selects
  the band with the larger weight); `DominantBandOfUniformLayoutEqualsNearestCenter`.
- `vulkan_primary_grade_test.cpp`: `EyedropperBandOfPatchIsTheBandThatChangesThePatchMost` (for
  an orange, a green, and a blue patch: the band from `HlsDominantBandIndex` with Chroma -100
  changes the patch more than each other band does). This ties the host formula to the kernel.
- `editor_eyedropper_controller_test.cpp`: `HslSampleSelectsBandWithoutWrite`;
  `HslSampleOfAnotherNodeIsNotApplied`; `AchromaticHslSampleKeepsSelection`.
- Manual check: a document with two Color Grades, where the first node shifts the hue of skin
  strongly. The eyedropper of the second node on the skin selects the band of the shifted color.
  The eyedropper of the first node on the same point selects Orange.

**Exit criteria.**

- [x] The named tests pass.
- [ ] The manual check has a recorded result.

**Completion record.**

```text
Phase / date / status: EY5 / 2026-12-09 / implemented; the manual check is open
Source revision and branch: d10a9dbd7 (EY2) with 2e2b382cc (EY4) merged,
  branch feature/hsl-eyedropper
Actual changed modules: album backend (EditorEyedropperController, EditorHlsModel,
  EditorSessionController), QML (EditorLookPanel), zh_CN catalog, DESIGN.md (Eyedropper
  section)
Implemented behavior: as planned, with these choices:
  - The stored HLS does not change. The eyedropper picks one of the eight candidate bands
    that the panel shows (HlsPanelBandsOf: the named bands, or the stored centers of an
    older HLS with adjustments); it adds no band and moves no center.
  - The controller emits gradeHslHueSampled(kernel hue) instead of hlsBandSampled(index):
    EditorHlsModel is a QML instance of the Look panel, so the controller cannot read its
    bands. EditorHlsModel::selectBandAtKernelHue runs HlsDominantBandIndex on the centers
    and widths that the model holds (the function of a press on the hue map), so the bands
    have one owner.
  - The node: EditorSessionController::SyncEyedropperGrade gives the controller the
    source.node_id of the projected `hls` field at each projection, as the curve histogram
    does. A change of node disarms GradeHsl and drops the pending sample; with no node the
    tool does not arm. A result applies only when its node equals the node of the request
    and the current node.
  - A sample with a channel that is not finite or with no chroma (HlsHueDegrees, limit
    1e-6) is rejected: log line, sampleRejected; the selection stays.
  - The button is in the section header (DESIGN.md, Eyedropper), not at the end of the
    swatch row. No shortcut.
  - A hidden Color Grade: the panel has no hidden state of the node, so the button stays
    enabled; the request fails with "the Color Grade is not in the execution plan" (EY1)
    and is rejected as above.
Explicitly unimplemented items: none.
Primary success call chain:
  EditorWorkspace.qml release (eyedropperOwnsLeftButton) -> itemPointToImageUv ->
  EditorEyedropperController::sampleAt (GradeHsl: stage GradeHlsInput, grade_id = node of
  the `hls` field) -> EditorSessionService::SamplePipelinePoint -> EY1 render ->
  Mailbox -> queued Accept (tool, stage, node, point equal the pending request; node equals
  the current node) -> ApplyGradeHsl: HlsHueDegrees(rgb) -> signal gradeHslHueSampled ->
  EditorLookPanel Connections -> EditorHlsModel::selectBandAtKernelHue ->
  HlsDominantBandIndex(hue, centers, widths) -> setActiveHueIndex (no submit)
Primary failure and restore call chain:
  channel not finite, no chroma, node not in the plan (PublishPipelinePointSampleFailure),
  refused request -> Reject: log line, sampleRejected; selection and document unchanged;
  the tool stays armed. Another node before the result: disarm, result dropped.
Tests: EditorEyedropperControllerTest (9, 3 new: HslSampleSelectsBandWithoutWrite,
  HslSampleOfAnotherNodeIsNotApplied, AchromaticHslSampleKeepsSelection), VulkanPrimaryGradeTest
  (12, new EyedropperBandOfPatchIsTheBandThatChangesThePatchMost: the input sweep has no texel
  at the Green center, so each texel is the one nearest to the center among the texels whose
  dominant band is that band), EditorAdjustmentSnapshotQmlTest (11) pass. The
  hls_model_test.cpp tests of this phase are in EY4.
```

### #1465: band formula of the named bands

**Problem.** The kernel applied the weighted mean of the adjustments of all eight bands. A band
without an edit added its zero to the mean, so an edited band applied about half of its value at
its own center (46 % for Orange).

**User decisions of 2026-12-09.**

- Formula "Reach": Hue Smoothness is the reach of a band. Its weight falls from 1 at its center to
  0 at its reach (1 - smoothstep) and never passes the center of the next band on that side. The
  adjustment is sum(adj_i * w_i) / max(1, sum(w_i)). A band applies its full value at its center
  and nothing at the centers of its neighbors; with the default widths equal edits of all bands
  cover every hue fully. The named default widths become the larger distance to a neighbor band
  (80, 30, 34, 89, 89, 62, 22, 80), so each band reaches the centers of both neighbors.
- Old edits keep their pixels: a new HLS stores `"band_formula": 2`. A stored HLS without the key
  keeps the weighted mean (`band_formula` 1), its bytes, and its root id. An unchanged HLS of the
  older layout gets the Reach formula with the named layout at its first panel write.

**Completion record.**

```text
Phase / date / status: #1465 / 2026-12-09 / implemented. Manual check in the application: open
  (the user records it).
Source revision and branch: 93eef9425 (EY5); branch fix/hsl-band-reach-1465.
Actual changed modules: HlsModel (HlsBandFormula, kHlsStoredBandFormula, band_formula of
  HlsPayload, HlsUpdate, and HlsPanelBands, HlsBandReaches, HlsBandShares; HlsDominantBandIndex
  takes the formula and falls back to the nearest center; HlsBandWeight removed; new named
  widths); MakeGradeRuntimeParams (count = formula; Reach packs the reach toward lower hues in
  values[32..39] and toward higher hues in values[40..47]); ApplyHls in primary_grade.slang;
  ApplyHlsToAcescc; ParseHlsUpdate (band_formula; a write of hue_bins without it is the stored
  formula); EditorParameterCatalog hls entry (band_formula); editor_panel_presentation;
  EditorHlsModel (formula of the node: shares, width marks, dominant band, writes);
  EditorLookPanel.qml; EditorHlsHueMap.qml comment; DESIGN.md; the expected serialized files
  pipeline_root.json, pipeline_checkpoint.json, pipeline_document_multi_grade.json.
Implemented behavior:
  - Reach: a band applies its full value at its center; neighbor centers get 0; with the default
    widths the shares sum to 1 at every hue. A narrower band fades before its neighbor (the hues
    between keep part of their color). A wider band stops at the neighbor center.
  - The hue map draws the shares of the formula of the node: the active band peaks at 1 (Reach)
    or near 0.46 (weighted mean of a stored HLS). The width marks sit at the reach on each side;
    for the default Orange band they are at the Red and Yellow centers.
  - Swatches, rails, and the readout use ApplyHlsToAcescc with the formula of the node.
  - A stored HLS without band_formula: LoadJson then ToJson returns its bytes; its panel writes
    band_formula 1; the undo of the first write of an unchanged old HLS restores the bytes (the
    history before value has hue_bins and no band_formula, so its write sets the weighted mean).
Primary success call chain: EditorLookPanel.loadHlsFromSnapshot -> EditorParameterCatalog
  uiValue("hls") (band_formula of HlsPanelBandsOf) -> EditorHlsModel::loadFromTables(...,
  bandFormula) -> slider drag -> currentHlsWrite (band_formula) -> HlsModel::ApplyUpdate ->
  MakeGradeRuntimeParams (count = 2, HlsBandReaches) -> ApplyHls (Reach branch).
Primary failure and restore call chain: ToModelJson("hls", {band_formula: 1.5}) -> HlsValidate ->
  "hls.band_formula must be 1 or 2", nothing written. Undo of the first write of an old HLS ->
  ParseHlsUpdate(before value without band_formula) -> WeightedMean -> stored bytes.
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build build\debug --target GpuDagModelGraphTest
    GpuDagRawInputTest EditorParameterCatalogTest EditorLookModelTest
    EditorSessionHistoryPortTest VulkanPrimaryGradeTest EditorEyedropperControllerTest
    EditorAdjustmentSnapshotQmlTest PipelineDocumentCheckpointTest ProjectCompatibilityTest
    --parallel 4 -> 0
  ctest --test-dir build/debug -j 1 -R "<the suites below>" -> see the counts
Discovered / passed / failed / skipped counts: HlsModelTest 16/16 (6 new), HlsBandDisplayTest 8/8
  (1 new), GpuDagAdjustmentRuntime 17/17, EditorParameterCatalogTest 62/62 (2 new),
  EditorLookModelTest 32/32 (1 new), EditorDocumentHistoryTest 44/44, VulkanPrimaryGradeTest
  13/13 (1 new: HlsRenderEqualsTheHostFormulaOfBothBandFormulas), EditorEyedropperControllerTest
  9/9, EditorAdjustmentSnapshotQmlTest 11/11, ProjectCompatibilityTest 8/8,
  PipelineDocumentCheckpointTest 21/25: the 4 Existing*Root* tests of #553, with only the
  differences of #553 (no HLS difference), as before this change.
Manual verification: the check in the application (a new photograph: Chroma -100 on Orange
  removes the color of orange; a project with an HSL edit of an older version renders as before)
  is the user's.
Remaining defects or unavailable platforms: macOS runs only in CI.
```

## 6. Cross-phase acceptance matrix

| Behavior | Expected result | Phase |
| --- | --- | --- |
| Click a neutral point with the RAW eyedropper | Custom mode; the point has equal channels; one history entry | EY2 |
| Undo and Redo after an eyedropper click | One step restores and applies mode, Temperature, and Tint | EY2, EY3 |
| RAW eyedropper on a raster photograph | The section is hidden; no tool is available there | EY2 |
| Color Grade eyedropper with two nodes | Only the selected node changes; the sample includes the first node | EY3 |
| HSL eyedropper with two nodes | The band of the selected node, from the HLS input of that node | EY5 |
| Select another node before the sample returns | The result is not applied; the tool is disarmed | EY3, EY5 |
| Sample of a hidden Color Grade | Button disabled; a request reports the failure; no change | EY1, EY3 |
| Click outside the photograph | No request | EY2 |
| Clipped or black point (RAW) | No change; log line | EY2 |
| Grey point (HSL) | Selection kept | EY5 |
| Open a project of 0.3.7 with HSL edits | Same pixels, same root id, eight old bands in the panel, the weighted mean in the hue map | EY4, #1465 |
| Chroma -100 on one band of a new HLS | The center color of the band loses its chroma as with Chroma -100 on every band | #1465 |
| Open a project of 0.3.7 with no HSL edit | Same root id; the panel shows the named bands; the first edit stores them | EY4 |
| New photograph | Named bands with Orange | EY4 |
| Automation read and write of `hls` | The layout of the node is kept | EY4 |
| Zoomed viewport | The sample is the point under the pointer; the view keeps its zoom | EY1, EY2 |

## 7. Build and evidence rules

- Preset `win_debug`, build directory `build/debug`, at most `--parallel 4`, named targets only.
  Run each MSVC command through PowerShell.
- Run the Vulkan tests with `ctest -j 1`. Add the vcpkg debug `bin` directory to `PATH`.
- Do not run the full test suite. Run the named tests and the suites of the direct callers.
- A Vulkan test checks the invariants of the operation. It does not compare with stored pixel
  values.
- Put logs under `build/tmp/eyedropper_<phase>/` and remove them when the phase is complete.
- Record a test that did not run as not run.

## 8. Risks and stop conditions

| Risk | Detection | Response |
| --- | --- | --- |
| The full-frame sample render replaces the sharper frame of a zoomed viewport | EY1 step 7 | Present no frame for a render whose only reason is the sample. Record the change in EY1. |
| The camera RGB of a recovered highlight is not the true color | A click on a clipped area gives a strong cast | This is the correct result for the stored value. Record the observation; do not add a second source. |
| The named centers do not agree with the colors of real photographs | EY4 step 6 | Adjust the constants before the release of EY4. After the release the constants are fixed, because documents store them. |
| A stored expected file fails on the clean branch | EY4 step 1 | Open an issue before the change and keep the failure out of the phase result. |
| `W` is already bound | EY2 registry check | Select a free key and record it. |

Stop and update the plan when: the source audit no longer agrees with the branch, a phase can
pass 2000 changed lines, a stored HLS does not keep its bytes, or a tool needs a value of a stage
that this plan does not name.

## 9. Completion record template

```text
Phase / date / status:
Source revision and branch:
Actual changed modules:
Implemented behavior:
Explicitly unimplemented items:
Primary success call chain:
Primary failure and restore call chain:
Build and test commands with exit codes:
Discovered / passed / failed / skipped counts:
Manual verification:
Evidence path:
Remaining defects or unavailable platforms:
```
