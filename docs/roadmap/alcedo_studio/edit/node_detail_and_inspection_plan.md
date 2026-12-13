<!-- SPDX-License-Identifier: Apache-2.0 -->

# Local Sharpen, Clarity and detail inspection

Draft for discussion, 2026-12-12. Source audit at 5726b830b on main.
[Issue 1327](https://github.com/zidage/AlcedoStudio/issues/1327) describes the original controls.
This standalone plan extends that scope. See the [Vulkan plan](vulkan_only_backend_plan.md)
and the [editor render plan](../ui/editor_render_path_simplification_plan.md).
Phases 1–3 have implementation evidence for Sharpen
([#1492](https://github.com/zidage/AlcedoStudio/issues/1492), 2026-12-12), phase 4 for Clarity
([#1493](https://github.com/zidage/AlcedoStudio/issues/1493), 2026-12-12), phase 5 for the
catalog ([#1494](https://github.com/zidage/AlcedoStudio/issues/1494), 2026-12-12) and the sliders
([#1495](https://github.com/zidage/AlcedoStudio/issues/1495), 2026-12-12). Phases 6–7 have none.

## GitHub work order

The section numbers below identify design topics. Follow the GitHub dependencies for delivery.

1. [#1488](https://github.com/zidage/AlcedoStudio/issues/1488) delivers the ROI pane with
   existing operators. Start with [scheduling](https://github.com/zidage/AlcedoStudio/issues/1489),
   then implement the [Inspect card](https://github.com/zidage/AlcedoStudio/issues/1490).
2. [#1491](https://github.com/zidage/AlcedoStudio/issues/1491) covers phases 1–4, including
   [Sharpen](https://github.com/zidage/AlcedoStudio/issues/1492) and
   [Clarity](https://github.com/zidage/AlcedoStudio/issues/1493).
3. [#1327](https://github.com/zidage/AlcedoStudio/issues/1327) covers the
   [catalog](https://github.com/zidage/AlcedoStudio/issues/1494) and
   [sliders](https://github.com/zidage/AlcedoStudio/issues/1495) in phase 5.

## Product requirements

Give each Color Grade its own Sharpen and Clarity adjustments. Let the user sharpen the eyes
in one masked node and soften the skin in another. Keep both adjustments available without a
mask. Preserve old edits, including history and saved parameter values. Image appearance can
change. Show the final image at native resolution in a second viewport even when the main
view fits the whole photograph. Reuse the Navigator design and code.

The sections below propose the controls, defaults, algorithms and storage choices for review.
Color Grade includes primary and added grades. A mask defines coverage. It does not process
RGB. Do not add image adjustments to mask, input or output utility nodes.

## Current code

Paths below start at alcedo_studio/src unless specified.

- edit/graph/adjustment_ownership.cpp assigns 13 types to Color Grade. OwnerOfAdjustment
  returns one owner per type. DRT/Post owns Clarity, Sharpen, Halation and Film Grain.
  include/edit/runtime/drt_post_executor.hpp runs display processing before post effects.
  Film Print still runs both detail effects. Moving old values to each grade would repeat them.
- edit/operators/models/sharpen_model.cpp accepts radius 0.1 to 64. In
  edit/runtime/adjustment_runtime.cpp the Gaussian support ends at ceil(3 sigma), with a
  limit of 15 pixels for Sharpen and 60 for Clarity. Clarity uses sigma 15 at full size.
  edit/runtime/vulkan/shader/primary_grade_neighbor.slang adds an RGB residual.
  Sharpen uses a hard threshold. Clarity reduces gain at strong differences and tonal extremes.
  app/editor_panel_projection.cpp exposes Sharpen amount as offset. The write parser also
  accepts amount, radius and threshold. EditorPostProcessPanel.qml shows two amount sliders.
- edit/runtime/grade_schedule.cpp can schedule neighborhood work. The loop in
  include/edit/runtime/grade_executor.hpp preserves the incoming scene for the final mix.
  include/edit/runtime/local_tone_executor.hpp builds scalar pyramids after Basic Tone.
  Those samples describe a different input from the proposed detail stage.
- ui/alcedo_main/qml/EditorInspectNavigatorBody.qml maps points through imageRect.
  ui/alcedo_main/album_backend/editor_navigator_item.cpp paints a scope overview.
  app/editor_render_coordinator.cpp has one pending slot per quality.
  renderer/pipeline_scheduler.cpp accepts an explicit region for DETAIL_ROI_PREVIEW
  with FULL decode. It can return QualityBase when the region covers the image.

## Research and proposed processing

[Lecca et al., 2025](https://doi.org/10.1109/ACCESS.2025.3617230) compare a Prewitt gradient
with local Retinex contrast to adapt sharpening. Test that edge cue against gradient alone.
Their Laplacian comparison does not establish noise performance on processed RAW images.
[Aubry et al., 2014](https://people.csail.mit.edu/hasinoff/pubs/AubryEtAl14-lapfilters.pdf)
interpolate remapped pyramid coefficients. [Zhang et al., 2026 issue](https://pubmed.ncbi.nlm.nih.gov/41091610/)
use distinct weights across frequency bands and refine details with local Laplacian filters.
Borrow the scale separation. Do not assume their trained network's speed or image quality.
The following design is a new combination. Test it before accepting the parameter curves.

| Control | Proposed range and default | Visible effect |
| --- | --- | --- |
| Sharpen amount | -100 to 100, 0 | Reduce or increase fine contrast |
| Radius | 0.1 to 64 source pixels, 3 | Choose the width of the feature |
| Threshold | 0 to 1, 0 | Exclude weak brightness differences |
| Detail | 0 to 100, 50 | Increase the contribution of the finest band |
| Edge masking | 0 to 100, 0 | Confine the change to coherent edges |
| Clarity amount | -100 to 100, 0 | Soften or emphasize relief |
| Scale | 4 to 128 source pixels, 15 | Select the size of the relief |
| Midtone emphasis | 0 to 100, 100 | Concentrate the effect around middle gray |
| Edge protection | 0 to 100, 75 | Reduce bright and dark rims at strong boundaries |

1. Run Clarity then Sharpen at the head of each grade. Follow with Basic Tone, Local Tone
   and Color. Use the actual grade working space and its luminance coefficients. Use FP32.
   For positive luminance Y, measure log2(max(Y, epsilon) / 0.18) in stops.
   Keep nonpositive centers unchanged. Fade gain near black. Keep signed RGB channels.
   Apply a bounded positive luminance ratio to RGB. Preserve alpha and values above white.
2. For Clarity, build a Fast Local Laplacian pyramid of that signal. Interpolate between
   adjacent octaves around Scale. Remap small and medium differences with a signed gain.
   Return smoothly to unit slope and zero correction for large differences. Edge protection
   sets the transition. Leave the finest residual and coarsest base unchanged. Blend uniform
   weighting with a bell centered at zero stops. Apply that weight to the correction.
3. For Sharpen, subtract two successive low-pass levels from their finer inputs.
   Use Radius and half Radius for the two scales. Use a direct separable Gaussian with a
   support of ceil(3 sigma), up to 256 pixels. It gives regions the same result as the full
   render without pyramid alignment. Blend the two residuals with Detail. Use a smooth onset above Threshold in normalized
   luminance difference. Compare local gradient direction agreement with relative contrast
   to reduce gain on isolated noise. Edge masking blends that weight with one.
   Limit positive corrections with local extrema. Bound negative gain so that it can remove
   detail without reversing edge polarity. Negative Sharpen must work on skin with masking off.
4. Scale distances once from full edit coordinates. Track the true input extent of every
   reduction, expansion, gradient and reconstruction. Trace required rectangles backward
   through consecutive grades and post effects. Align pyramid origins to the full image.
   Use the same remap sample grid across regions. Crop only after all dependent reads.
   Extend at physical image boundaries only. Keep grain coordinates in full image space.
5. Keep the two scene work images. When A holds the grade input, keep A intact.
   Write Clarity to B. Finish all spatial reads of B into temporary scalar planes before
   Sharpen reads and updates the same pixel in B. Insert Vulkan read/write dependencies.
   Use the existing final mix once with weight = grade mix times mask coverage.
   Read neighbors across the mask edge. Do not multiply the input by the mask.
   Reuse transient storage after its last read. Do not allocate a third full RGB work image.
   Measure peak scalar storage separately. A single 24 MP FP32 plane costs about 96 MB.
6. Preserve the DRT/Post controls for global output. Use the same algorithms with the
   display encoding's luminance mapping and threshold units. Do not apply scene middle gray
   directly to encoded output. Keep zero amounts as exact bypasses in both locations.

## Implementation phases

| Phase | Estimated changed lines | Reason for separation |
| --- | --- | --- |
| 1 | 900–1500 | Document identity and history |
| 2 | 850–1500 | Grade execution and region geometry |
| 3 | 850–1500 | Signed Sharpen and its measurements |
| 4 | 1000–1650 | Clarity reconstruction and memory |
| 5 | 950–1550 | Parameter editing and transfer |
| 6 | 850–1500 | Independent presentation and scheduling |
| 7 | 700–1250 | Navigator reuse and product verification |

Estimates include tests, resources, build files and documentation. Read AGENTS.md and the
applicable skills again before implementation. Split any phase at risk of exceeding 2000 lines.
Use the commands and record format below for each phase. Keep unfinished work off release builds.

### 1. Preserve old documents

1. Add distinct grade type IDs for both adjustments in builtin_type_ids.hpp and
   adjustment_catalog.cpp. Share parameter implementations with the post types.
   Extend adjustment_ownership.cpp and ColorGradeNodeModel creation and validation.
2. Keep old post IDs, instance keys, order, amount/offset aliases and the clarity number
   under its existing key. Add optional sibling fields. Accept the old 13-type grade
   during load. Supply neutral grade controls with deterministic instance names before
   validation. Keep old serialized history readable in pipeline_edit_json.cpp.
   Omit absent default additions when round-tripping unchanged legacy records.
3. Load checkpoint → resolve owner and instance → replay edits → save and reopen.
   Reject duplicate types, invalid owners and malformed fields before replacing the document.
   Leave the original file and active version intact. Do not write on open.

- [ ] PipelineDocumentCheckpointTest and PipelineEditBatchTest reopen old multi-grade edits,
      undo and redo across the first local edit, and reject invalid records without mutation.
      Confirm one global application even with no visible grade. Record 1 below, Sharpen only.

Record 1, Sharpen, 2026-12-12, commit 9f1424849 on feature/grade-sharpen-document:
18 files, 574 lines added and 141 removed.

- Implemented: type `alcedo.adjustment.grade_sharpen` with `GradeSharpenModel`, which
  shares `BasicSharpenModel` with the post type. Grade Sharpen takes −100 to 100; DRT/Post
  Sharpen keeps 0 to 100. Both models gain `detail` (default 50) and `edge_masking`
  (default 0). ToJson writes each new field only when it differs from its default, so old
  Sharpen JSON keeps its bytes. Color Grade has 14 types. Load supplies a neutral
  `{node}.grade_sharpen` before validation. Save omits it while it is neutral and keeps its
  deterministic ID, so the JSON of an unchanged old grade and its root ID stay the same.
  Load rejects two Grade Sharpen entries and a Grade Sharpen ID that another type holds.
  The editor write parser accepts `detail` and `edge_masking`. Look transfer lists Grade
  Sharpen with its amount.
- Omitted: the grade Clarity type moves to phase 4 with
  [#1493](https://github.com/zidage/AlcedoStudio/issues/1493). There is no checkpoint test
  of undo and redo across the first Grade Sharpen edit in a multi-grade history.
- Tests: GpuDagModelGraphTest has 7 new cases in grade_sharpen_document_test.cpp: the
  supplied neutral entry, unchanged grade JSON, a round trip of a signed amount and the new
  fields, both rejections, unchanged old Sharpen JSON, and the amount range of each owner.
- Results at 5e3537e72: GpuDagModelGraphTest passed. PipelineDocumentCheckpointTest,
  PipelineEditBatchTest, GpuDagGeometryTest and AdjustmentTransferCatalogTest ran 89 tests:
  85 passed. The 4 failures are the `Existing*Root*` cases of
  [#553](https://github.com/zidage/AlcedoStudio/issues/553), which also fail on main.

### 2. Schedule local work

1. After 1, add a detail group before Basic Tone in graph_compiler.cpp and grade_schedule.cpp.
   Bind each instance by node ID. Preserve curve histogram and HLS sampling positions when
   detail changes their input, including grades without Local Tone. Invalidate dependent
   Local Tone results when upstream detail changes.
2. Implement the rectangle rules above in render geometry planning. Pass full coordinates
   to grade_executor.hpp and the Vulkan dispatch. Preserve A through the last mix.
   Skip hidden and zero-mix grades. Do not dispatch disabled controls.
3. Compile → schedule → bind source and destination → mix once → publish. On a missing
   binding or an invalid extent, stop the frame and return the error to the caller.

- [ ] VulkanPrimaryGradeTest checks ordered work, distinct node bindings, odd-size bounds,
      zero coverage, half coverage and zero mix. Repeat with both kernels after 4. Record 2 below.

Record 2, Sharpen, 2026-12-12, commit 2c6c1a99c on feature/grade-sharpen-schedule:
18 files, 882 lines added and 79 removed.

- Implemented: the compile group Detail runs Grade Sharpen as the first neighborhood
  operation of its grade, before Basic Tone. A grade with Sharpen at 0, a hidden grade and a
  grade with mix 0 run no detail pass. When Sharpen is the only operation and the grade
  mixes, a separate mix pass applies grade mix times mask coverage once. The curve input
  histogram and the HLS sample read the sharpened image before the mix in grades without
  Local Tone.
- Region renders: `PadRenderGeometry` widens the render grid of a region by the sum of the
  supports of the grade neighborhood operations and the DRT/Post effects. The margin rounds
  up to a power of two of at least 8 pixels, so small changes of the support keep the grid.
  The padding stops at the edges of edit space. The execution plan keeps `output_geometry` and
  `output_region`. Present, mask coverage and download crop that region from the padded
  result.
- Tests: VulkanGradeSharpenTest (5 cases): Sharpen runs first; zero mix and hidden grades
  run no detail pass; mask and mix apply the change once; the curve histogram counts the
  sharpened image; a region of 50 × 34 at (61, 47) equals the full 192 × 128 render
  within 1e-5. GpuDagGeometryTest checks the padded grid and the edge stop. The
  grade_schedule and point sample tests check the schedule and the HLS sample.
- Omitted: two grades with distinct Grade Sharpen bindings in one Vulkan render, and half
  coverage at an odd size. Clarity repeats these checks in phase 4.

### 3. Implement signed Sharpen

1. After 2, extend adjustment_runtime.cpp, vulkan_neighbor_dispatch.cpp and the Slang
   entries in edit/CMakeLists.txt. Share scalar analysis and reconstruction between owners.
2. Read luminance → compute two bands and weights → limit gain → compose. Fail the frame
   on invalid parameters or scratch allocation failure. Release transient allocations.
3. Measure edge slope, overshoot, flat-patch noise and chroma drift separately. Use a
   slanted step, noisy ramp, woven pattern and saturated boundaries at multiple exposures.

- [ ] VulkanNeighborhoodTest checks shape, finite range, equal neutral channels, increasing
      edge slope on a soft step, decreasing texture variance for negative amount and less
      noise amplification with masking. Verify actual response above radius 15. Record 3 below.

Record 3, 2026-12-12, commit 5e3537e72 on feature/grade-sharpen-kernel:
14 files, 1312 lines added and 104 removed.

- Kernels: sharpen.slang has two entries. `sharpen_blur_h` writes, per pixel, the row sums of
  both Gaussian levels and the row minimum and maximum as two binary16 values (12 bytes).
  `sharpen_apply` finishes the vertical sums in an 8 × 8 tile, reads only its own source
  pixel and can write in place. The separable neighborhood kernels keep Clarity and
  Halation and reject Sharpen.
- Signal: Grade Sharpen reads AP1 luminance Y of the decoded ACEScc input as
  log2(max(Y, 2^−16) / 0.18). DRT/Post Sharpen reads BT.709 luma of the display-encoded
  image. The threshold unit is one sixth of a stop in the grade and one code value unit
  in DRT/Post.
- Bands: fine L − G(sigma/2), coarse G(sigma/2) − G(sigma). Detail d weights them by
  min(1, 2d) and min(1, 2 − 2d). The threshold onset is smoothstep(T, 2T, |D|).
- Edge masking: the weight is the coherence of the structure tensor of the fine level over
  3 × 3 pixels, times smoothstep(0.004, 0.02) of the local contrast. Edge masking blends this
  weight with one.
- Limits: a positive change stops softly at the local extrema over ceil(sigma) pixels plus
  a quarter of the local range. The grade change fades over −12 to −9 stops. Grade
  Sharpen multiplies linear AP1 by exp2 of the change, clamped to ±4 stops, and encodes
  again. DRT/Post Sharpen adds the change to all three channels. A change of 0 returns the
  input bit for bit.
- Support: ceil(3 sigma) up to 256 pixels, after the render scale. Region padding adds a
  2 pixel apron. Peak scratch is 12 bytes per pixel: about 288 MB at 24 MP and 540 MB at
  45 MP. It comes from the transient buffer arena and is free after the apply pass.
- Errors: a support outside 1 to 256, a sigma that is not positive and finite, and a
  behavior other than Sharpen fail before a command.
- Tests: VulkanNeighborhoodTest compares the Vulkan result with a double-precision host
  evaluation for display and grade cases, amount −60, radius 20 (support 60) and radius 64
  (support 192). GpuDagRawInputTest checks the packed signal, detail, edge masking and
  support, and that NeighborExecutor sends Sharpen to its own kernels.

Measurements on an RTX 3080 Laptop GPU, Vulkan 1.4.341, debug build, grade Sharpen:

| Image | Settings | Result |
| --- | --- | --- |
| Soft step, −1 to +1 stop, erf width 2.5 px | amount 100, radius 2 | Slope 0.445 → 0.593 stops/px, overshoot 0.047 stops; unsharp mask at the same slope (k 1.01) 0.095 stops |
| Flat texture ±0.1 stop beside a hard step | amount −100, radius 2 | Texture SD 0.058 → 0.008 stops; no rising pair of the step falls |
| Flat noise ±0.05 stop and a soft step | amount 100, radius 1.5 | Noise SD 0.029 → 0.045 with masking 0, 0.029 with masking 100; edge slope 0.72 → 1.007 and 1.007 |
| Red to green boundary, neutral step with noise | amount 100, detail 70 | Luminance change up to 32 %; chromaticity drift 7.2e−7; R, G and B of neutrals equal |
| Sine, period 80 px, ±0.5 stop | amount 100 | Amplitude 0.500 → 0.507 at radius 4, 0.608 at radius 20 |
| Noise ±0.15 stop | amount 100, radius 1 | SD gain 1.46 at 0 stops, 1.06 at −11.5 stops, 1.00 with threshold 0.1 |

The unsharp mask is L + k (L − G(2)) on the same luminance row, which is the old Sharpen
filter. The test raises k until it reaches the slope of the new kernel.

- Omitted: a slanted step, a woven pattern, more exposures, hair and skin photographs, and
  release timing. No manual check in alcedo_main.
- Commands: `cmd /c scripts\msvc_env.cmd --build build/debug --parallel 4 --target
  VulkanNeighborhoodTest VulkanGradeSharpenTest VulkanDrtTest GpuDagModelGraphTest
  GpuDagRawInputTest VulkanPrimaryGradeTest VulkanPipelinePointSampleTest`, exit 0.
  `ctest --test-dir build/debug -j 1 -R` with those targets: VulkanNeighborhoodTest and
  VulkanGradeSharpenTest 19 of 19 passed; GpuDagRawInputTest (runtime, executor, compiler and
  schedule suites), VulkanPrimaryGradeTest, VulkanPipelinePointSampleTest, VulkanDrtTest and
  GpuDagModelGraphTest 393 of 393 passed. None skipped.

### 4. Implement Clarity

1. After 3, extract reusable reduction and expansion functions from local_tone.slang.
   Keep detail remapping separate from Shadows and Highlights. Use transient planes from
   the Vulkan workspace. Reuse adjacent remap samples as the sampling interval advances.
2. Build → remap → reconstruct → compose → run Sharpen. Report allocation or dispatch
   errors without presenting a partial result. Preserve the existing device-memory rule.

- [ ] VulkanNeighborhoodTest and VulkanPrimaryGradeTest verify signed mid-band contrast,
      constant fields, alpha, edge protection, HDR values and finite dark pixels.
      Compare a live Vulkan full render and its matching region on odd origins and borders.
      Check two masked grades, Film Print and normal display output. Record 4 below.

Record 4, 2026-12-12, commits 6f0e44de4 on feature/clarity-pyramid and 7ba1fc685
on feature/grade-clarity: 49 files, 2715 lines added and 453 removed (PRs #1505 and #1506).

- Model: `BasicClarityModel<Traits>` serves the DRT/Post Clarity and the type
  `alcedo.adjustment.grade_clarity`. Amount −100 to 100 stays under the key `clarity`. Scale
  (4 to 128 source pixels, 15), Midtone emphasis (0 to 100, 100) and Edge protection (0 to 100,
  75) are written only away from their defaults, so old Clarity JSON keeps its bytes. Color
  Grade has 15 types; load supplies a neutral `{node}.grade_clarity`, and save leaves it out
  while it is neutral. Detail runs Grade Clarity, then Grade Sharpen, each a neighborhood stage
  of its own. Look transfer lists Grade Clarity.
- Band: Scale s gives the continuous Laplacian level λ = log4(3 s² + 1) − 1 of the 5-tap
  binomial pyramid (the band whose coarse end has Gaussian sigma s), clamped to 0 to 6. Levels
  ⌊λ⌋ and ⌊λ⌋ + 1 get the gain with weights min(1, 2 (1 − t)) and min(1, 2 t), t = λ − ⌊λ⌋.
  The finer levels and the base stay unchanged.
- Remap: f(d) = g d exp(−d² / 2σr²) with σr = 0.5 × 2^(5 (1 − p)) stops (0.5 at 100, 1.19 at
  75, 16 at 0). The gain g is the amount, times 1.5 when positive; the slope of L + f stays
  above 0.33, so no edge reverses. Reference values are 0.5 σr apart (0.3 to 2 stops) on
  −8 to 8 stops with full midtone emphasis, else −14 to 10. The display signal uses −0.1 to 1.1
  code values with one code value as 6 stops, as the Sharpen threshold does.
- Weight: the correction of a band level is multiplied by 1 − m + m exp(−(G − c)² / 2w²) of
  its Gaussian value G (c = 0 stops or 0.5 code value, w = 2.5 stops) and, for the scene, by
  smoothstep(−12, −9, G) stops. The apply pass multiplies linear AP1 by exp2 of the change,
  clamped to ±4 stops; a pixel without positive luminance stays as it is. DRT/Post Clarity adds
  the change to the three encoded channels.
- Changed from the plan: one remap pyramid at a time, whose band Laplacians are added with the
  tent weight of the reference value, instead of two adjacent remap pyramids. Each pixel gets
  the same two-sample interpolation, with one pyramid less in memory.
- Kernels: `clarity.slang` (signal, remap down, accumulate, expand, apply). The pyramids reuse
  `local_tone_pyr_down` and `local_tone_collapse`; the reduce and expand move to
  `pyramid.slangh`, shared with `local_tone.slang`. DRT/Post Clarity uses the same kernels;
  `primary_grade_neighbor` keeps only Halation.
- Memory: about 8 bytes for each pixel (12 when the band is level 0): 192 MB at 24 MP, 360 MB at
  45 MP. The planes are free after the apply pass (a packed arena rewinds; an exact arena waits
  and frees), so Grade Sharpen reuses them and the peak of a Grade is the larger of the two.
- Regions: the support is 2^(band + 4) render pixels. `PadRenderGeometry` moves the origin of a
  padded region onto multiples of 2^(band + 2) render pixels from the edge of EditSpace, so its
  levels fall on those of the full render.
- Errors: a scale that is not positive and finite or a behavior other than Clarity fail before
  a command; a failed plane allocation or a missing mask fails the frame.
- Tests: VulkanNeighborhoodTest compares the Vulkan result with a double-precision host
  evaluation (largest difference 1.8e−7) for display and scene signals, bands 0 to 3, a small
  image, mix and mask. GpuDagRawInputTest checks the plan and the dispatch to the Clarity
  kernels; GpuDagGeometryTest the aligned padding; GpuDagModelGraphTest the document.
  VulkanGradeDetailTest (renamed from VulkanGradeSharpenTest) checks two Detail passes, mask and
  mix applied once, two consecutive masked Grades, and region renders at (201, 147) and at the
  image edge (3, 341) with Grade Clarity, Grade Sharpen and DRT/Post Clarity that equal the full
  512 × 384 render within 1e−5.

Measurements on an RTX 3080 Laptop GPU, Vulkan, debug build, Grade Clarity at Scale 15:

| Image | Settings | Result |
| --- | --- | --- |
| Sine, period 32 px, ±0.25 stop, texel noise ±0.05 stop | amount 100 | Amplitude 0.245 → 0.332 stops; texel noise SD 0.0275 → 0.0276 |
| The same, old unsharp form L + k (L − G(15)) at the same amplitude | k 0.37 | Texel noise SD 0.0377 |
| Step −2 to +2 stops | amount 100 | Overshoot 0.044 stops, no texel moves by 0.05 stop; unsharp form at k 0.37: 0.72 stops, 54 texels |
| Ramp ±1 stop with the sine and noise | amount −100, emphasis 0 | Amplitude 0.170 → 0.111; texel noise unchanged; period means move by 0.014 stops at most |
| Dark branch, 4 px, 4 stops below the sky | amount 100, Scale 15 | Sky rim 0.250 (protection 0), 0.062 (75), 0.016 (100) stops |
| Saturated red and green, HDR +6 to +12 stops, −12.5 stops, constant fields at −13, 0 and 7 stops | amount 100, Scale 8 | Chromaticity drift 1.0e−6; neutrals equal; constant fields change below 1e−5; finite |

Time for one Clarity, median of 5, wall time with recording and the wait for the device:

| Image | Scale 15, protection 75 | Scale 15, protection 100 | Scale 128, protection 75 |
| --- | --- | --- | --- |
| 2048 × 1365 | 4.2 ms (28 samples) | 7.8 ms (55) | 5.4 ms |
| 6000 × 4000 | 20.6 ms | 34.9 ms | 18.2 ms |
| 8256 × 5504 | 30.9 ms | 53.0 ms | 32.5 ms |

Record 4, continued, 2026-12-12, commit e63eba582 on feature/clarity-pyramid (PR #1505): faster
passes with the same result. GPU timestamps of the first version put most of the time in the
remap passes: one pyramid for each reference value, a full-resolution level 1 written and read
again, and 6 to 7 dispatches with a barrier for each value.

- One pass evaluates four reference values as the channels of RGBA32F planes. The sample count
  rounds up to a multiple of 4 (55 becomes 56 at Edge protection 100).
- `clarity_remap_down` remaps each signal texel once into shared memory and filters it to level 1
  and level 2 in the same workgroup of 8 × 8 level-2 texels. Level 1 goes to memory only for
  bands 0 and 1. `clarity_accumulate` handles both band levels in one dispatch.
- `clarity_range` finds the lowest and the highest Gaussian value of the band level. A pass whose
  four values no texel reaches does nothing, and its accumulate adds 0, so the result equals the
  evaluation of every value. A host comparison at band 2 on an image within about half a stop of
  middle gray, with six of seven passes skipped, passes.
- Rejected after measurement: a remap that starts two levels below the band. It doubled the sky
  rim beside a 4 px branch at Edge protection 75 (0.062 to 0.124 stops).
- Memory: about 8 bytes for each pixel, 12 at band 1 and 16 at band 0.

Wall time of one Grade Clarity at Scale 15, median of 11, Edge protection 75 / 100, before and
after, in the same harness:

| Image | Before | After |
| --- | --- | --- |
| 2048 px preview of a 24 MP image, −6 to +3 stops | 4.3 / 7.7 ms | 2.1 / 3.0 ms |
| The same, −9 to +9 stops (no pass skipped) | 4.2 / 7.0 ms | 2.7 / 3.8 ms |
| The same, within 0.7 stops of middle gray | 4.0 / 7.9 ms | 1.5 / 2.2 ms |
| 2048 px preview of a 45 MP image (band 1), −6 to +3 stops | 4.5 / 7.7 ms | 2.3 / 3.2 ms |
| 6000 × 4000, −6 to +3 stops | 20.7 / 32.5 ms | 14.6 / 18.7 ms |
| 8256 × 5504, −6 to +3 stops | 31.1 / 53.9 ms | 24.2 / 34.5 ms |

At the 2048 px preview about 1 ms of each value is the submission and the wait of the test; GPU
time there is 1.4 ms (−6 to +3 stops, protection 75), of which the signal, the range and the
apply take 0.4 ms. At 24 MP the remap pass still takes most of the GPU time (about 1.3 ms for each
pass that runs). The results of VulkanNeighborhoodTest stay the same (overshoot 0.044 stops, rims
0.250 / 0.061 / 0.017 stops). VulkanNeighborhoodTest, VulkanGradeDetailTest, GpuDagRawInputTest,
GpuDagVulkanWorkspaceTest, VulkanDrtTest, VulkanPipelinePointSampleTest and
VulkanPrimaryGradeTest: 410 of 410 passed, FilmGrainPlanLabTest.LabValuesAreConfigured skipped as
on the base.

- Omitted: photographs of backlit branches and skin, a Vulkan render of DRT/Post Clarity under
  Film Print and under an HDR display encoding, release timing, the latency of the editor with
  one and three Grades, and a manual check in alcedo_main.
- Commands: `cmd /c scripts\msvc_env.cmd --build build/debug --parallel 4 --target
  GpuDagModelGraphTest GpuDagRawInputTest GpuDagGeometryTest VulkanNeighborhoodTest
  VulkanGradeDetailTest VulkanPrimaryGradeTest VulkanLocalToneTest VulkanDrtTest
  VulkanPipelinePointSampleTest GpuDagVulkanWorkspaceTest EditorPanelProjectionTest
  EditorAdjustmentContextTest EditorPipelineCommandServiceTest AdjustmentTransferCatalogTest
  PipelineMapperTest`, exit 0. `ctest --test-dir build/debug -j 1 -R` with those targets:
  830 passed, 1 skipped (FilmGrainPlanLabTest.LabValuesAreConfigured, as on the base), 1 failed
  (GpuDagGraphCompiler.StoredAdjustmentOrderDoesNotChangeCompiledGradeOrder, whose expected
  indices still had the 14-type order). After the fix and a rebuild of GpuDagRawInputTest,
  `-R GpuDagGraphCompiler`: 42 of 42 passed.

### 5. Edit the selected node

1. After 4, extend app/editor_parameter_catalog.cpp, editor_parameter_write_parse.cpp,
   editor_parameter_write.cpp, editor_panel_projection.cpp and adjustment_transfer_catalog.cpp.
   Route partial updates by owner and instance. Retain untouched fields.
2. Share a proposed EditorDetailControls.qml between the selected grade and the global
   post panel. Label the scope. Use AdjustmentSlider, appTheme and both translations.
   Load the selected node without emitting edits. Group a drag into one history operation.
3. Slider → catalog → command → model → projection. On rejection restore values from the
   selected owner. Do not redirect to the primary grade or commit a failed change.

- [ ] EditorParameterCatalogTest, EditorAdjustmentPipelineTest and AdjustmentTransferServiceTest
      check bounds, reset, copy, paste, old aliases and independent edits across two nodes.
      Check undo and redo after switching nodes. Record 5 below, catalog only.

Record 5, catalog, 2026-12-12, commit 422f76d89 on feature/grade-detail-catalog (#1494):
22 files, 1457 lines added and 180 removed.

- Changed from the plan: one scalar field for each value instead of one field for each
  adjustment, as the ALDRT values do. The DRT/Post fields are `clarity`, `clarity_scale`,
  `clarity_midtone_emphasis`, `clarity_edge_protection`, `sharpen`, `sharpen_radius`,
  `sharpen_threshold`, `sharpen_detail` and `sharpen_edge_masking`; the Color Grade fields are the
  same nine with the prefix `grade_`. Each slider then uses the existing scalar model, its drag
  grouping and its reset, and each value has its own history row. `editor.set sharpen <n>` and
  `clarity <n>` keep their scalar form. kEditorDetailFields in app/editor_detail_fields.hpp is
  the single source of the keys, owners, Model keys, ranges and labels.
- Catalog: the DRT/Post values are on panel `post`, the Grade values on panel `detail`. The UI
  value is the Model value. The ranges are the clamp ranges of the Models; only the Sharpen
  amount differs by owner (0 to 100 for DRT/Post, −100 to 100 for a Grade).
- Write: a field write is the update of its adjustment (ClarityUpdate, new in the write variant,
  or SharpenUpdate) or the scalar of its slider. The values it does not give stay. A value
  outside the range, an unknown key, two aliases of one value, an empty write, a Model of the
  other adjustment and a target of the other owner are rejected before any Model changes.
  `offset`, the `sharpen` wrapper and `value` still write.
- History: a complete value reads a value that the Model omits at its default as that default.
  Before this change, undo of an edit of detail, edge masking, scale, midtone emphasis or edge
  protection kept the edited value, because the stored side had no key for it.
- Owner: CompleteSelectedNodeParameterTarget gives a Grade field the selected grade and a DRT/Post
  field the DRT node from any Color Grade or DRT selection. A Develop or DRT selection has no
  Grade field. The panel write path does not redirect to the primary grade; the automation path
  keeps its rule for Grade fields (the selected grade, else the primary grade).
- Projection: each field is `{"<Model key>": value}`. The DRT/Post Sharpen amount was the nested
  `sharpen.offset`; it is `amount` now, and the history row of Sharpen, which read
  `sharpen.offset` and showed no value, reads `amount`.
- Omitted: a build of alcedo_main. The sliders are in the record below.
- Tests: EditorDetailFieldsTest (9 cases, named for the plan's EditorAdjustmentPipelineTest and
  AdjustmentTransferServiceTest checks): ranges and defaults of all 18 fields with the
  rejection of one step outside, independent edits of two grades, DRT/Post writes from a grade
  selection, projection after switching nodes, rejected writes without mutation, old keys,
  reset to the unedited JSON, undo and redo of five edits across three nodes, paste of every
  value, and the document of build abdb000c8 opened, edited and reopened. EditorParameterCatalogTest,
  EditorPanelProjectionTest, EditorAdjustmentModelTest and EditorHistoryCommitPresentationTest
  follow the new forms.
- Commands: `cmd /c scripts\msvc_env.cmd --build build/debug --parallel 4 --target
  EditorDetailFieldsTest EditorParameterCatalogTest EditorPanelProjectionTest
  EditorPipelineCommandServiceTest EditorAdjustmentContextTest EditorAdjustmentPipelineTest
  PipelineHistoryApplierTest DocumentTransferTest AdjustmentTransferCatalogTest
  EditorAiDenoiseSwitchTest PresetFileTest GpuDagModelGraphTest EditorAdjustmentModelTest
  EditorNodeSelectionLayoutTest EditorSessionHistoryPortTest`, exit 0. `ctest --test-dir
  build/debug -j 1 -R` with those suites: 744 discovered, 741 passed, 1 skipped
  (PresetFileTest.SymbolicLinkPresetIsRefused), 2 failed that also fail without this change:
  EditorSessionHistoryPortTest.CheckoutAndPasteHashesAreUnchanged
  ([#555](https://github.com/zidage/AlcedoStudio/issues/555)) and
  DocumentTransferTest.TransferPackageCarriesOnlyOwnedDevelopKeysAndNoCaches
  ([#554](https://github.com/zidage/AlcedoStudio/issues/554)).
- Defect found: undo of a paste that replaces the default grade puts the grade after the DRT node
  in the node list ([#1507](https://github.com/zidage/AlcedoStudio/issues/1507)). The paste test
  compares the nodes by id.

Record 5, sliders, 2026-12-12, commit d5713180b on feature/grade-detail-sliders
([#1495](https://github.com/zidage/AlcedoStudio/issues/1495)): 9 files, 688 lines added and 118 removed (PR #1510).

- Controls: EditorDetailControls.qml has two sections, Clarity (Amount, Scale, Midtone Emphasis,
  Edge Protection) and Sharpen (Amount, Radius, Threshold, Detail, Edge Masking). Each slider is
  an EditorAdjustmentValueModel of one field of record 5: its range, default and step come from
  the catalog, and AdjustmentSlider gives the drag grouping, the keyboard and typed input, and
  the reset. Scale and Radius show "px". The Post Processing page shows the controls for the
  DRT/Post finish in place of its Detail section; the Detail page shows them for the selected
  Color Grade below Actual Pixels, and now scrolls.
- Owner: the header of each section names the owner that the sliders change: the name of the
  selected Color Grade, "Whole Image" on the Post Processing page, or "No Color Grade". With a
  Develop or DRT selection the grade sliders are off and show their defaults: the snapshot can
  still hold the values of the grade selected before. The page reads the kind and the name from
  EditorNodeController.
- Load: the stack loads the Detail page with the other pages. A load sets the values through the
  property setters and submits nothing. A value that the snapshot lacks shows its default.
- Ranges: the sliders keep the clamp ranges of the Models. Records 3 and 4 measured Radius up to
  64 (support 192) and Scale up to 128, so no range changed.
- Translations: Chinese labels in alcedo_main_zh_CN.ts (context EditorDetailControls, "No Color
  Grade", "Whole Image"); lrelease 2266 finished.
- Tests: EditorAdjustmentSnapshotQmlTest (3 new cases): both owners load their own fields without
  a submit, with the grade Sharpen Amount from −100 and the DRT/Post one from 0; a drag of
  `grade_sharpen_radius` is one settled write; with a DRT selection the grade sliders are off at
  their defaults, and a Color Grade selection loads its values without a submit. The last case
  fails when the page ignores the node kind. EditorDetailInspectorTest (1 new case, production
  editor path, Vulkan): a drag of Grade Sharpen to −30 adds one history commit, writes the
  `amount` of the selected grade, reaches the view with its last value, and keeps the region;
  a DRT selection afterwards adds no commit and keeps the region.
- Omitted: a build of alcedo_main and a manual check in it; the layout was checked on offscreen
  captures of both pages in the test harness.
- Commands: `cmd /c scripts\msvc_env.cmd --build build/debug --parallel 4 --target
  EditorAdjustmentSnapshotQmlTest EditorDetailInspectorTest EditorAdjustmentHeaderQmlTest
  EditorDisplayTransformSnapshotQmlTest EditorGeometryPanelQmlTest EditorLookPanelInteractionTest`
  and the qmlcachegen objects of the four changed QML files, exit 0. `ctest --test-dir build/debug
  -j 1 -R` with those suites: 115 discovered, 114 passed, 1 failed that also fails
  with the QML files of the base.
- Defect found: EditorDisplayTransformSnapshotQmlTest.WheelAndTouchpadScrollReachTheLastControlInBothMethods
  fails also without this change ([#1509](https://github.com/zidage/AlcedoStudio/issues/1509)).

### 6. Render an independent detail region

1. Start with existing operators. Register a separate PresentationSinkId in PresentationRegistry. Keep the main
   target primary. Share the current document and prepared input. Extend EditorRenderCoordinator
   to replace pending detail requests only for the same target. Exercise main detail, then
   inspector detail before the worker starts. Both must survive. Alternate waiting targets
   during continuous edits so that interactive requests cannot starve the inspector.
2. Send an explicit view_region through editor_session_render_scheduler_port.cpp to
   pipeline_scheduler.cpp. Bind the leased sink for that task. Present a standalone
   DetailPatch without requiring a main base frame. Accept a full small image in this
   target. Keep main scopes, histogram, samples, comparison and navigation independent.
3. Show, edit, move, resize or change image → request native pixels → present to that
   target only. Always submit the final edit. Do not poll an unchanged view. Clear on
   image change. On close, remove pending work and release leases before destroying the sink.
   On failure show the error in the card. Never magnify an overview in its place.

- [ ] EditorRenderCoordinatorTest, EditorSessionRenderSchedulerPortTest, PresentationRegistryTest
      and ViewportPhotoSlotsTest verify two pending targets, rapid edits, close in flight,
      image switch, failure isolation and a patch without a base. Record 6 pending.

### 7. Reuse Navigator

1. After 6, add a Detail card to EditorInspectCards.qml and EditorInspectCard.qml.
   Extract the well, normalized point conversion, rectangle and drag handling from
   EditorInspectNavigatorBody.qml. Reuse EditorNavigatorItem for the overview only.
   Bind the detail image to a separate EditorViewportItem. Update the VI catalog.
2. Start at the visible image center at 100%. One edited pixel occupies one physical
   screen pixel. Use device pixel ratio. Offer 200% by displaying each pixel twice per axis.
   Drag the detail image to pan. A locate control temporarily directs Navigator clicks
   and box drags to the detail region. Keep ordinary Navigator actions on the main view.
   Keep the region fixed through slider edits and node changes. Clamp it to the crop.
3. Card → region owner → request in 6 → display final processed pixels. Suspend when hidden
   or when no working image is available. Restore on show. Disable picking without valid
   geometry. Provide keyboard pan, zoom, accessible names and visible focus.

- [ ] EditorSessionRenderControllerTest and manual checks cover fit view, main zoom, crop,
      rotation, high DPI, small photos, comparison and switching images. Inspect eyes,
      skin, foliage and backlit branches at native size. Record 7 pending.

## Verification and completion

Use a portrait with two disjoint masks. Apply Sharpen +40 to the eyes and -30 to the skin.
Toggle each grade separately. Check the change at the grade output before downstream
neighborhood effects. Pixels outside coverage must equal the grade input. A 50% mask with
50% mix must apply one quarter of the total grade change. Repeat with overlapping masks.
The second grade must read the first grade's result. Repeat with negative Clarity alone.

For the research comparison, capture the original build's measurements before changing
the kernels. Match edge slope for Sharpen and mid-band contrast for Clarity. Measure rim
width, overshoot, noise standard deviation and color drift at matched strength. Reject
a tuning that gains apparent detail by increasing noise or introducing a visible rim.
Use runtime measurements and visual review. Do not store reference pixels in Vulkan tests.

Use the named targets of each phase and their direct callers. Replace the variables below
with the phase target array and its joined test expression. Check discovery before running.

```powershell
# Example for phase 6. Add the direct callers for the actual change.
$targets = @('EditorRenderCoordinatorTest', 'EditorSessionRenderSchedulerPortTest',
             'PresentationRegistryTest', 'ViewportPhotoSlotsTest')
cmd /c scripts\msvc_env.cmd --preset win_debug
cmd /c scripts\msvc_env.cmd --build build/debug --parallel 4 --target $targets
$pattern = $targets -join '|'
ctest --test-dir build/debug -N -R $pattern
ctest --test-dir build/debug -j 1 -R $pattern --output-on-failure
```

Build alcedo_main for manual checks. Use win_release for timing. Record GPU, dimensions,
peak bytes, median and p95 edit-to-display latency for both views with one and three
active grades on 24 and 45 MP photos. Measure with the card open and closed. Report
Vulkan results by platform. Do not infer macOS or Linux results from Windows.
Use build/tmp/issue_1327/ for temporary evidence. Remove it after recording results.

For each pending record enter date, revision, actual diff, changed modules, implemented
and omitted behavior, success and error paths, commands, exit codes, discovered, passed,
failed and skipped counts, manual results, performance, evidence location and defects.
Record unavailable checks separately. Revise this draft before changing the proposed
storage rules or adding a full color work image.
