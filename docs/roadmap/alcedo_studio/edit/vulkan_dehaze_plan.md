# Vulkan Dehaze slider

- Date: 2026-12-08
- Status: DH1 through DH3 complete. DH4 is planned.
- Source audit: `9430e63ae0bd2cc62b881ba82af2e81d42321ddb` (`upstream/main`)
- Parent: [Roadmap](../../roadmap.md#still-planned)
- Dependencies: [Vulkan backend](vulkan_compute_backend_plan.md), [Vulkan-only policy](vulkan_only_backend_plan.md), and [Editor QML design](../../../../alcedo_studio/src/ui/alcedo_main/DESIGN.md).
- Related design: [Diffusion](black_pro_mist_diffusion_plan.md#0-implemented-design-user-decision-2026-09-30) provides a precedent for a scene-linear effect on the Display Transform node. The current Vulkan source defines its behavior.

## Product specification

Add one image-wide Dehaze slider in the editor adjustment stack. Positive values remove the atmospheric veil. Negative values add haze, including on a clear image. Zero is neutral. Clarity controls local midtone contrast and can be used with either direction of Dehaze. Use Lightroom Classic as a reference for the interaction and visual intent. Use the published atmospheric-scattering model for the Alcedo implementation. [Adobe Dehaze](https://helpx.adobe.com/lightroom-classic/desktop/process-and-develop-photos/retouch-photos.html#dehaze) · [He, Sun, and Tang](https://people.csail.mit.edu/kaiming/cvpr09/index.html)

```text
Editor > Post Processing > Detail
  Clarity
  Dehaze
  Sharpen
```

- Use the shared slider, numeric field, theme tokens, and section layout. Put Dehaze after Clarity in the focus order. Keep the existing narrow-panel scrolling behavior.
- Use the accessible label **Dehaze** and Simplified Chinese label **去朦胧**. Accept −100 to +100 with a UI step of one and a default of zero. Use the shared arrow keys, numeric entry, and double-click reset.
- Follow the existing Post Processing availability rules during loading, read-only control, and session changes. Keep the slider available for Film Print and the other supported Display Transform methods.
- Update the preview during a drag. Settle the final value through the normal edit path and record one history step per completed drag. Support reset, Undo, Redo, version checkout, CLI writes, and copy and paste through the existing Display Transform transfer item used by Diffusion.
- Handle Dehaze as an image-wide adjustment across RAW and raster inputs. The scope covers interactive preview, settled preview, detail patches, and export. Existing grade nodes continue to own masks and local adjustments.
- Report render failures through the existing editor and export error paths. Apply the existing one-retry Vulkan rule only for device-memory exhaustion. The retry uses the same request and quality.

## Current source and target ownership

Paths in the source tables are relative to `alcedo_studio/src/`. Paths beginning with `tests/` are relative to `alcedo_studio/`.

| Area | Current source and behavior | Required change |
| --- | --- | --- |
| QML | `ui/alcedo_main/qml/EditorPostProcessPanel.qml` places Clarity directly before Sharpen. `AdjustmentSlider.qml` uses `EditorAdjustmentValueModel` for range, projection, and writes. | Add one model and one slider. Reuse the panel's value restoration and enabled-state operations. Add both translations. |
| Document | `edit/graph/drt_node_model.cpp` owns Diffusion strength in `DrtParamsModel`. `edit/graph/adjustment_ownership.cpp` requires four display-referred post adjustments. | Add one optional scalar to `DrtParamsModel`, with the reference name `dehaze`. The display-referred list continues to describe the operations that follow the display transform. |
| Editor and transfer | `app/editor_adjustment_context.cpp`, `editor_parameter_catalog.cpp`, `editor_panel_projection.cpp`, `editor_parameter_write{,_parse}.cpp`, and `editor_pipeline_command_service.cpp` route Diffusion to the document DRT. `document_transfer_planner.cpp` maps DRT settings to field writes. | Route `dehaze` to DRT parameters, expose its metadata, and record its own history change. Include it in the existing Display Transform transfer item. Add the history label. |
| Render graph | `edit/runtime/graph_compiler.cpp` and `include/edit/runtime/plan_executor.hpp` use Diffusion to decode the final ACEScc grade result to linear AP1 before the Display Transform. Clarity then runs through `vulkan_drt_pass.cpp` and `primary_grade_neighbor.slang`. | Reuse the existing ACEScc decode once. Apply Dehaze to linear AP1 before Diffusion applies its scatter. Give the Dehaze pass its own inputs, output, and timing. |
| GPU lifetime | `edit/runtime/runtime_invalidation.cpp` tracks Diffusion and display dependencies. `result_persistence.hpp` allows selected results through `QualityBase`, including the fixed-size Negative Scan prescan. A settled detail patch follows its base frame. | Retain complete Dehaze analysis in the executor workspace across a base frame and its detail patches. Use result content keys and the existing retention rules. |
| Export and build | `app/export_service.cpp` uses the pipeline executor. `edit/CMakeLists.txt` registers Vulkan pass sources and `vulkan/CMakeLists.txt` registers Slang kernels. | Share the Dehaze pass with export. Register its sources and shaders through the existing Vulkan build. |

### Model and edit flow

Store one finite `float` in the signed UI range in `DrtParamsModel`. Use an owner read `DehazeStrength()` and an update `ApplyDehazeStrength(float)`. The update validates the value before mutation and reports the field in its error. A numerically unchanged value produces no history or invalidation. Keep the DRT field in the post editor section and resolve it to the document DRT for all node selections.

Use `"dehaze": {"strength": 25.0}` in DRT parameters and `{"strength": 25.0}` for the field write. Read zero when the field is absent. Omit the field when it is zero. Verify that old checkpoint and root data keep their canonical bytes and identifiers. Reject malformed, non-finite, and out-of-range persisted or API values before any batch mutation. A transfer of DRT parameters with an absent Dehaze field applies zero, including when the source uses an older package.

### Vulkan render and analysis

Use this render order for every supported request.

```text
Develop and grades -> decode ACEScc to linear AP1 -> Dehaze -> Diffusion
                   -> Display Transform -> Clarity and other post adjustments
                   -> viewport or export
```

1. Build the analysis from a fixed whole-image request for the same source and edit revision. Bind the rotated, uncropped reference frame at a fixed 2048-pixel long edge, capped at native size. Use the same current grade and mask inputs. Exclude invalid rotated padding and fully transparent pixels. Use the existing decode policy for the source. Keep the analysis extent independent of viewport size, zoom, export size, and Dehaze strength.
2. Reuse the existing executor's graph prefix through the final grade for this request. Decode that result to linear AP1 and stop at the analysis input. A cold fit, detail, or export request must be able to obtain this input. Do not let the prefix render request Dehaze, Diffusion, or display output. Use the same prefix and source geometry rules even if the caller already has a full-frame result at another size.
3. Estimate atmospheric light `A` and a transmission map `t` in Vulkan. Use local RGB minima with a radius expressed in reference-frame units. Estimate `A` from the strongest patch minima with a robust average of valid candidates. Use a luminance-guided filter to refine transmission across edges. Use positive RGB proxies in the estimator. Preserve the working RGB values and alpha in the reconstruction.
4. Normalize signed strength `s` to `a = s / 100`. For `a > 0`, use `r = min(0.8, a * confidence * (1 - t))` and `C_out = C + (C - A) * r / (1 - r)`. Clamp the estimated transmission and confidence to `[0, 1]`. Attenuate the correction for bright neutral surfaces and low-confidence sky regions. Make the attenuation continuous to limit halos. Bound the divisors used in the estimator and reconstruction.
5. For `a < 0`, use the forward scattering model. Blend scene RGB toward neutral atmospheric light with veil weight `0.35 * abs(a) * (0.60 + 0.40 * (1 - t))`. Clamp valid-pixel 90th-percentile scene luminance to `[0.18, 0.30]` for the neutral light. This gives clear images a nonzero veil. Keep the reconstruction in scene-linear HDR and preserve alpha.
6. Sample the analysis in reference coordinates with scene guidance at the requested render extent. Include any local sampling margin in the render footprint. Reconstruct all valid requested pixels at the requested resolution and forward invalid pixels. Use FP32 for reconstruction. The fixed analysis size applies to the estimate only. At zero, forward the decoded scene binding and dispatch no Dehaze kernels.

Start with the specified coefficients. The image-quality checks define the permitted tuning. Record the final constants and their test evidence. Use original project code and the published method. Follow the Apache-2.0 contribution rules for source and test inputs.

### Cache and failure rules

- Retain only the GPU transmission and confidence data, small atmospheric-light data, and its reference mapping. These are render results owned by the Vulkan workspace. They are valid for a matching input content key. Release analysis scratch after each build and release cached results through normal workspace eviction.
- Include source identity, develop and upstream grade and mask content, and analysis geometry in the result key. Exclude strength, the view rectangle, output resolution, Diffusion, and the output color space. Bind render output dependencies to the analysis result and strength. A strength edit invalidates Dehaze and its consumers. An input edit invalidates the analysis and its consumers.
- Let a `QualityBase` render retain the analysis result through a focused retention rule. Keep editor and export workspaces independent. Each builds the same estimate from the same input when its own cache is cold.
- Use the existing executor ownership and publish results at the normal successful-work boundary. Use the existing queue and workspace lifetime for analysis and reconstruction. If a GPU operation fails, release the provisional result and propagate the Vulkan error. The viewport can keep its last completed frame under the existing error behavior. The export service does not publish a partial file.

## Implementation phases

Estimates include source, tests, build files, and documentation. Separate GPU math from frame scheduling so failures in each can be reproduced independently. Keep all changes that expose the feature to users in DH3. Read the current `AGENTS.md` and applicable skills before implementation. Use `alcedo-qml-ui` and `alcedo-msvc-cmake` for panel and Windows verification work. Apply the targeted-test and Vulkan-only rules throughout.

| Phase | Result | Depends on | Expected changed lines | Status |
| --- | --- | --- | ---: | --- |
| DH1 | Vulkan estimation and reconstruction with analytic image tests | Vulkan runtime | 800–1,250 | Complete |
| DH2 | Whole-image analysis request, result retention, and region mapping | DH1 | 850–1,500 | Complete |
| DH3 | One project field and a complete editor-to-render path | DH2 | 750–1,500 | Complete with native interaction checks skipped |
| DH4 | Real-image, viewport, performance, and export qualification | DH3 | 350–850 | Planned |

### DH1 — Vulkan estimation and reconstruction

**Deliverable.** Implement the GPU operations and verify them through the Vulkan pass test fixture. Inputs are a linear AP1 view, image coverage, its reference geometry, and a validated strength.

1. Add proposed `edit/runtime/vulkan/vulkan_dehaze_pass.cpp`, its defining header, and `edit/runtime/vulkan/shader/dehaze.slang`. Register the shader group, kernel layouts, and source in the existing Vulkan CMake lists.
2. Encode local minima, candidate reduction, edge-aware refinement, and reconstruction on the current Vulkan recording. Reuse workspace temporary storage. Allocate one-channel analysis images where practical. Use the existing scene bindings for source and output.
3. Add proposed `tests/edit/runtime/vulkan_dehaze_test.cpp` and register `VulkanDehazeTest`. Keep the isolated pass callable from the render tests before the editor field exists.

**Success.** Linear AP1 input → analysis kernels → bounded reconstruction → completed GPU result.

**Failure.** Invalid input or Vulkan failure → pass error → release provisional work through the existing workspace rules.

**Named tests.** `ZeroStrengthForwardsInputWithoutDispatch` checks binding identity and counters. `PositiveStrengthRecoversContrastInHazyPatches` and `NegativeStrengthAddsVeilToClearImage` use the analytic criteria below. `DenseHazeAndHdrStayFinite` checks dimensions, finite values, alpha, and usable highlight headroom.

**Run and completion.** Build and run `VulkanDehazeTest` using the targeted commands below.

- [x] The Vulkan invariants pass, and a zero strength allocates no Dehaze resources.
- [x] The DH1 completion record contains the pass call chain and commands.

#### DH1 completion record (2026-12-08)

**Status.** Complete on `design/vulkan-dehaze` after plan commit `efb24dfd8`.

**Implementation.** `ExecuteVulkanDehaze` records the standalone Vulkan pass. Separable patch
minima and half-stop GPU histograms select the upper 0.1% dark-channel candidates and estimate
the luminance P90. A bounded average estimates atmospheric RGB. A joint bilateral filter
refines the normalized transmission with luminance guidance. The pass reconstructs into the
free scene-work member. Zero forwards the source without analysis, allocation, or dispatch.
Transient textures use the workspace pool.

**Success.** Vulkan scene binding and optional R8 coverage → scene and extent validation →
patch minima → histogram and atmospheric-light reductions → guided transmission →
signed reconstruction → frame-local output binding.

**Failure.** An invalid amount or extent throws before dispatch. The caller cancels the frame
if recording fails. Scratch leases return to the workspace, and the pass does not publish a result.

**Verification.** Windows Debug used shared Qt 6.12, vcpkg, Slang 2025.17.2, and ccache in
the worktree-local `build/debug`. The shared OpenCV package required its installed
`cudart64_12.dll` beside the worktree's test executable. The renderer and tests selected
the RTX 3080 through Vulkan (driver 621.40, Vulkan API 1.4.357). The CMake shader build
validated all nine entry points with `spirv-val`. The system had no Khronos runtime
validation layer.

```powershell
& $sharedBuild -Step Build -Preset win_debug -Parallel 8 -Target VulkanDehazeTest,VulkanComputePipelineCacheTest
$env:ALCEDO_VULKAN_DEVICE = 'RTX 3080'
$dehazeDh1Tests = '^Vulkan(DehazeTest|ComputePipelineCacheTest)\.'
ctest --test-dir build/debug -N -R $dehazeDh1Tests
ctest --test-dir build/debug --output-on-failure --no-tests=error -R $dehazeDh1Tests
```

The final build and CTest run exited with code 0. CTest discovered and passed 22 tests,
including seven Dehaze tests and 15 Vulkan kernel and cache tests. There were zero failures
and zero skips. The direct Dehaze suite also passed all seven tests and recorded these results.

- The hazier patch gained 22.0%, 56.6%, and 118.3% RMS contrast at +25, +50, and +75.
  The clearer patch gained less at each setting.
- The clear image lost 5.7%, 11.5%, and 17.2% contrast at −25, −50, and −75. Its dark
  neutral patch became lighter at each setting.
- The first run found that the +100 HDR fixture dropped one highlight to 0.339 in linear
  AP1. A smooth highlight protection term from scene-linear luminance 1 to 2 raised
  that value to 3.406. The endpoint test also checked finite RGB, preserved alpha, and
  highlight separation.
- The remaining tests verified the zero-cost bypass, step-edge limits, coverage exclusion,
  and rejection before dispatch. The kernel catalog test created pipelines for every
  registered kernel.

The completion record retains the results from the temporary build and test logs. The plan
assigns real-photo review, render latency, zoom, and export measurements to DH4.

### DH2 — Canonical analysis and cache lifetime

**Deliverable.** Route synthetic and real source requests through one independently verifiable analysis input. Use the analysis even when the first request is a detail patch or export.

1. Extend `graph_compiler.cpp`, `execution_plan.hpp`, and `plan_executor.hpp`. Add a focused executor entry for the canonical prefix. Reuse geometry mapping, grade execution, scene decode, and existing frame command ownership.
2. Add the analysis result to `result_content_key.cpp`, `runtime_invalidation.cpp`, and the workspace retention policy in `result_persistence.hpp`. Use the current cache and dirty-field mechanisms. Verify allocation and release on both a cache miss and a failure.
3. Exercise the renderer with explicit analysis and output requests before making the field available to users. Compare cold and warm requests from the same Vulkan renderer. Retain only the analysis result across the settled base-to-detail transition.

**Success.** Frame request → resolve canonical key → read or build analysis → map to output coordinates → reconstruct the requested pixels.

**Failure.** Prefix or analysis failure → frame failure → discard incomplete analysis → next valid request obtains a complete estimate.

**Named tests.** `FirstDetailRequestUsesWholeImageAnalysis` compares the overlapping matched-resolution pixels with a full render. `QualityBaseRetainsAnalysisForDetailPatch` checks the recorded analysis count and key. `StrengthChangesReuseAnalysisAndGradeChangesRebuildIt` changes strength, exposure, masks, and source in separate steps. `FailedAnalysisDoesNotPublishCacheResult` checks cache visibility after an injected failure.

**Run and completion.** Build and run `VulkanDehazeTest`, `GpuDagRawInputTest`, and `VulkanDrtTest`.

- [x] The region and invalidation tests pass, including the cold detail path.
- [x] The DH2 completion record contains the render call chain and analysis build counts.

#### DH2 completion record (2026-12-09)

**Status.** Complete on `design/vulkan-dehaze` after DH1 commit `7d0443813`.

**Implementation.** `GraphCompiler::BindDehaze` accepts an explicit render amount and binds the
rotated, uncropped analysis geometry with a 2048-pixel maximum long edge. The executor runs the
same geometry, color, and grade prefix on a cache miss. It keeps the transmission, luminance
guide, and validity in one GPU image and atmospheric light in one texel. It releases the
temporary prefix images before rendering the output view. The output samples the analysis in
reference coordinates and applies the effect in linear AP1 before Diffusion.

**Success.** Compile the requested view and fixed analysis → reuse Sensor Develop → bind cached
analysis or record the full-scene prefix → sample the analysis at the requested pixel footprint
→ apply Dehaze and Diffusion → run DRT → publish the successful result.

**Failure.** Analysis or downstream render error → cancel the frame → discard unpublished
analysis writes → keep any previously published analysis → rebuild on the next valid request.

**Verification.** Windows Debug, RTX 3080, shared Qt, vcpkg, Slang, and ccache. Slang compilation
and SPIR-V validation passed. The Khronos runtime validation layer was unavailable.

```powershell
& $sharedBuild -Step Build -Preset win_debug -Parallel 8 -Target VulkanDehazeTest,GpuDagRawInputTest,VulkanDrtTest,VulkanComputePipelineCacheTest
$env:ALCEDO_VULKAN_DEVICE = 'RTX 3080'
$dh2Tests = '^(VulkanDehazeTest|VulkanDrtTest|GpuDagRawInputTest|VulkanComputePipelineCacheTest)\.'
ctest --test-dir build/debug -N -R $dh2Tests
ctest --test-dir build/debug --output-on-failure --no-tests=error -R $dh2Tests
ctest --test-dir build/debug --output-on-failure --no-tests=error -R '^VulkanDehazeTest\.'
```

| Suite | Selected | Passed | Failed | Skipped |
| --- | ---: | ---: | ---: | ---: |
| Vulkan Dehaze | 13 | 13 | 0 | 0 |
| Vulkan DRT and Diffusion | 26 | 26 | 0 | 0 |
| Graph and RAW input | 292 | 284 | 0 | 8 |
| Vulkan kernel and pipeline cache | 15 | 15 | 0 | 0 |

The eight skips require optional RAW fixtures or Film Grain lab data. The first grouped run had
one Dehaze failure because the RAW fixture loaded pixels without the imported camera matrices.
The fixture now uses the production metadata importer, and the targeted Dehaze rerun exited
with code 0. The failure-path fixture uses an invalid HDR peak to reach the DRT error after
analysis recording. SDR uses its fixed peak.

- A cold detail render built analysis once. Its overlapping pixels agreed with a full render
  within the `1e-4` relative limit. The measured maximum printed as `0.000000`.
- A settled base frame published both analysis images for the detail patch. Strength, Diffusion,
  crop, and output size or color changes reused the same analysis. Exposure, mask, and source
  changes each caused a rebuild.
- A failed cold render published neither image. A failed render with a changed source kept the
  earlier analysis. The retry with a valid output setting replaced it only after success.
- The Sony ARW used the full decode and imported camera profile. The first export built the
  fixed analysis and ran Sensor Develop once. A second, smaller HDR render reused that analysis.

### DH3 — Project field and editor control

**Deliverable.** Add the field, document persistence, transfer behavior, slider, and production renderer call in one change.

1. Add the owner read and update to `DrtParamsModel`. Add the field to the editor target, catalog, read projection, parser, write operation, history presentation, and transfer catalog. Follow the DRT parameter write path used by Diffusion. Check the matching Mini-Git parameter target and canonical encoding through replay.
2. Bind the current value to the Vulkan path. Reuse the scene decode and wire the processed scene to Diffusion and the DRT. Skip Dehaze analysis and reconstruction at zero. Apply the same path for GUI, headless, and export requests.
3. Insert the shared slider model and control between Clarity and Sharpen in `EditorPostProcessPanel.qml`. Add the English and Simplified Chinese strings. Use the same load, enabled, and edit routing as other fields in the panel.

**Success.** QML or CLI write → editor parameter validation → DRT owner update → history and render scheduling → Vulkan pass → settled frame and projected value.

**Failure.** Invalid edit → parameter error before change or history write. Render failure after a valid edit → current editor error presentation. The stored adjustment can still be reset or undone.

**Named tests.** `DehazeAbsentFromOldProjectReadsZeroAndKeepsCanonicalBytes`, `DehazeRejectsInvalidBatchWithoutChangingAnyField`, `DehazeSurvivesUndoRedoAndVersionCheckout`, and `DisplayTransformTransferCopiesDehazeAndCanResetItToZero`. Confirm the field's range and owner in the catalog and CLI schema. Check UI order, pointer and keyboard behavior, and session changes in the running editor.

**Run and completion.** Build the editor and targeted app and runtime tests below.

- [x] The Dehaze owner, history, and transfer tests pass. A real edit renders in the headless editor and survives project reopen.
- [x] Check QML placement and the shared adjustment model. The user excluded desktop UI checks from this run.

#### DH3 implementation record

`DrtParamsModel` stores Dehaze in slider units and omits it at zero. The DRT parameter target
has a node ID and no adjustment instance ID. The existing Display Transform transfer item
carries Dehaze with Diffusion and applies zero when the source omits Dehaze. The editor catalog
and CLI use the same signed range and identity conversion.

- Editor write: `AdjustmentSlider` → `EditorAdjustmentValueModel` → editor session command →
  `ApplyEditorParameterWrite` → `DrtParamsModel::ApplyDehazeStrength`. Settled writes build a
  `SetParameterChange` with the previous and new strengths. Undo, Redo, and version checkout
  replay that field through the same owner.
- Frame: the shared renderer calls `GraphCompiler::BindFrameGeometry` for every request.
  The binder reads Dehaze from the document. At zero it clears the optional pass request.
  At other values the Vulkan executor reconstructs the scene before Diffusion and the display
  transform. GUI, headless, and export calls use that frame binder.
- Invalid write: the parser checks the original numeric value before narrowing it to float.
  Typed batch validation checks both stored values before applying any change. The CLI
  checks every Dehaze value before starting `editor.batch_set`. Valid CLI edits still
  run in order with one commit per change.

#### DH3 verification

Windows `win_debug` in the Dehaze worktree uses shared Qt 6.12.0, vcpkg, Slang, and ccache.
Vulkan tests ran on the NVIDIA GeForce RTX 3080.

- The core selection ran 739 cases. 730 passed, eight skipped for optional inputs, and one
  failed on stale translation context counts. The catalog rerun passed all 68 cases after updating
  those counts. [Existing translation count issue](https://github.com/zidage/AlcedoStudio/issues/1380)
- All 14 Vulkan Dehaze cases passed. The new frame-binding test renders at zero, applies a
  signed document value to the same compiled plan, and resets the output to the original pixels.
- The projection and history-batch rejection tests passed. The compiled Chinese catalog
  resolves `Dehaze` to `去朦胧`. Qt's QML bytecode compiler accepted the edited panel.
- The editor and CLI built. The build used the shared `protoc` and staged the shared DuckDB and
  OpenCV runtime dependencies in the local debug output.
- The integration selection ran 279 cases. 270 passed, including the Dehaze compatibility,
  Undo, Redo, version checkout, and Display Transform transfer cases. The headless editor
  test rejected a later invalid batch entry before applying the first edit, changed the
  rendered RAW preview, and recovered the stored value after stopping and reopening the
  project. The CLI catalog and shared adjustment model checks also passed.
- A clean build of DH2 at `aab805277` reproduced all nine integration failures. They concern
  stored checkpoint expectations, paste hashes, and an existing transfer key check. No
  additional failures appeared with DH3. [Checkpoint expectations](https://github.com/zidage/AlcedoStudio/issues/553) ·
  [Transfer format key](https://github.com/zidage/AlcedoStudio/issues/554) ·
  [Paste hashes](https://github.com/zidage/AlcedoStudio/issues/555)
- After restoring DH3, a fresh build and all 23 focused Vulkan, parameter, history,
  serialization, transfer, and catalog checks passed.
- The pre-commit rerun passed all 25 selected cases, including the two headless CLI scenarios.
  The QML places the shared controls in Clarity, Dehaze, Sharpen order. Native drag, keyboard,
  and session interaction checks were skipped at the user's request. An earlier editor launch
  reached the Vulkan welcome screen and stalled in the Windows project picker.

### DH4 — Image quality, latency, zoom, and export

**Deliverable.** Record measurements for the criteria below. Keep a reproducible manifest of scenes, render settings, comparison regions, devices, and results.

1. Extend `VulkanDehazeTest` and `VulkanExportTest` with fixed synthetic inputs and independent export execution. Use `ExportServiceTest` for the output-file and failure checks.
2. Run the real-photo quality and zoom matrix. Record the patches and color transforms used to align comparisons. Inspect composite patch boundaries and difficult bright areas at 100%.
3. Use `ALCEDO_PREVIEW_PERF_LOG` and the existing input and frame timestamps in `utils/diagnostics`. Add pass timing and cache-count evidence only where the current records lack it. Use `ExportStageBenchmark` as the export timing entry point.

**Success.** Fixed edit → separate preview and export requests → aligned comparison → recorded measurements against the stated criteria.

**Failure.** A missed criterion → retain the fixture, trace, and measured result → correct the relevant algorithm, mapping, or scheduling → rerun the affected matrix.

**Run and completion.** Run the targeted suite and throughput checks below.

- [x] Windows headless image quality, zoom, export, and render timing checks ran on the
  available hardware and fixtures. The completion record contains the measurements and manifest.
- [ ] Native presentation and the unavailable platform and camera cases below need verification
  before claiming the full acceptance matrix.

#### DH4 completion record (2026-12-09, Windows headless)

**Status.** Implementation and available headless verification complete. Native UI checks were
excluded by request. The full platform and camera matrix remains unverified.

**Branch and revision.** `design/vulkan-dehaze`, based on DH3 commit `bacb5d57c`. The commit
containing this record has the qualified shader, diagnostics, benchmark, and tests.

- Vulkan Dehaze adds a neutral veil with light clamped to `[0.18, 0.30]` in linear AP1.
  Bright backlight previously drove the percentile far above diffuse light, veiling the
  foreground and exaggerating the effect of changing preview resolution. Positive Dehaze keeps
  its RGB airlight estimate and its highlight confidence calculation.
- `Renderer::RenderImageOnce` → `PlanExecutor::PrepareDehazeAnalysis` →
  `RecordVulkanDehazeAnalysis` → `ApplyVulkanDehazeAnalysis` → Diffusion → DRT records
  analysis and reconstruction in separate CPU and GPU intervals. A reused analysis records
  a skipped interval. Instrumented host readback from the interactive renderer uses the same
  GPU timestamp mechanism as the editor's frame sink.
- The zoom test runs whole-frame, Fit, two matched-sampling detail widths, a panned detail
  rectangle, and Fit again for both signs. It replays the same graded scenes against the
  published analysis and reads linear AP1 before the display transform. A separate test
  compares same-backend effects at two render resolutions in SDR display RGB.
- `PipelineMgmtService::PublishCommitted` → `ExportService` → independent Vulkan batch
  renderer → `ImageWriter` → output publication verifies 16-bit TIFF, ICC bytes, and Ultra HDR
  JPEG. The same geometry and output transform are exercised in the editor and batch
  executors. Injected device-memory failure exercises the existing retry and returns the
  render failure without replacing the destination. Removing the fault allows replacement.
  An initial test attempted PQ TIFF and encountered the writer's explicit format rejection.
  The lossless check uses SDR TIFF and the HDR file check uses Ultra HDR JPEG.

**Headless photo manifest.** Inputs are checked-in CI resources under
`alcedo_studio/tests/resources/sample_images/ci_rawfiles`. The original filenames credit Ryan
Breitkreutz and Signature Edits. The checkout did not establish a separate redistribution
license for these samples. Test frames were generated locally.

| Fixture | File identity and content | Bright sky patch at 768 long edge, half-open |
| --- | --- | --- |
| Sony A | `Tag @ryanbreitkreutz - Free files from @signatureeditscoDSC00830.ARW`, SHA-256 `4b195fdcab09a189ada85b5a4c4172e62f1155944c56c91d954672a7929bec4a`, backlit landscape and distant haze | `[566,582) × [200,300)` |
| Sony B | `credit @ryanbreitkreutz _DSC0027.ARW`, SHA-256 `946cb067e5e1c6b6601539eb2620a98e42781b881f9df8e07bdb56fc5d75f287`, mountains, bright sky, and detailed foliage | `[90,350) × [10,70)` |
| Raster | Sony A's neutral 768-pixel SDR PNG imported as a new photo | `[566,582) × [200,300)` |

`alcedo-cli` started an isolated headless project, imported the sources, applied the field with
`editor.set`, and wrote frames with `render.preview`. Use the default ALDRT SDR transform,
no crop adjustment and zero Clarity, at `−100, −75, −50, −25, 0, +25, +50, +75, +100` with
long edge 768, and `−50, 0, +50` with long edge 384. Sony B also used Clarity +30 with Dehaze
0 and +50. There were 38 frames. For each sign subtract the same-resolution zero in normalized
SDR code values, area-average the 768 effect over each aligned 2 × 2 footprint, and take the
largest channel's 95th percentile of the absolute difference. Evaluate the listed sky region
separately.

| Fixture | −50 whole frame / sky | +50 whole frame / sky |
| --- | ---: | ---: |
| Sony A | 0.01078 / 0.00392 | 0.00392 / 0.00490 |
| Sony B | 0.01863 / 0.00196 | 0.00980 / 0.00196 |
| Raster | 0.00392 / 0.00392 | 0.00392 / 0.00392 |

Sony B's −50 whole-frame P95 was 0.09118 before the fix and 0.02059 with a tentative 0.35 cap.
The 0.30 cap keeps the measured P95 under 0.02. Inspection of the resulting −50, 0, and +50
Sony B frames at their output pixel scale showed the change in foreground contrast with
unobtrusive edges at the treeline and sky. The Clarity +30 comparison changed when Dehaze was
added. The synthetic tests include dense haze, HDR neutral edges, and the new backlight
regression.

**Verification commands.** Shared Qt 6.12.0, vcpkg dependencies, and compiler cache were reused
from the Windows checkout. The `win_debug` build targeted `VulkanDehazeTest`,
`VulkanDrtTest`, `VulkanExportTest`, and `ExportServiceTest`. The `win_release` build
targeted `ExportStageBenchmark`. Both configurations built successfully.

```powershell
ctest --test-dir build/debug --output-on-failure --no-tests=error -R 'Dehaze|^VulkanDrtTest\.|^VulkanDiffusionFilterTest\.|^ExportRecipeTest\.'
```

The targeted run discovered and passed all 73 tests in 73.90 seconds, with zero failures
and zero skips. The headless change-and-reopen test passed again after rebuilding
`alcedo_main` and `alcedo_cli` from the final sources. Separate GoogleTest XML runs captured
these pixel measurements.

- The rotated, cropped linear AP1 comparison recorded P99 `2e-6` at both signs. Maximum
  error over the detail regions and separately along their edges was `3e-6` at −50
  and `4e-6` at +50. Synthetic SDR P95 across render scales was 0.000206 at −50
  and 0.007124 at +50.
- Independent editor and cold batch renders differed by less than `5e-7` at both signs
  for ALDRT SDR, ALDRT PQ, and Film Print SDR. All four decoded TIFFs agreed exactly
  in unsigned 16-bit pixel values and matched the ICC bytes. The decoded Ultra HDR files
  had a maximum absolute channel change of 0.153320 between zero and −50.
- The native Vulkan timestamp test observed one analysis interval and two reconstruction
  intervals across a cold and warm pair, with the second analysis marked skipped.

**Timing and resources.** Windows, Ryzen 7 5800X, RTX 3080 10 GiB, driver 621.40, optimized
`win_release`, Vulkan and ALDRT SDR. The benchmark reported 4600 × 3064 (14.1 MP) and
3992 × 5992 (23.9 MP) using full Bayer LMMSE. Fit used a 1600-pixel long edge for the
interactive requests and 4096 for settled requests. Detail used a centered native
1280 × 720 region. Each row used ten activations after dropping both analysis images,
30 warm changes alternating −50/+50, and 30 settled renders. Host completion includes
readback. The benchmark issues one request at a time and counts each completed request.

| Scene and request | Host median / P95 cold (ms) | Host median / P95 warm (ms) | Host median / P95 settled (ms) | GPU analysis median / P95 cold (ms) | GPU apply P95 cold / warm / settled (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Sony A Fit | 41.66 / 79.69 | 10.91 / 19.06 | 115.24 / 132.88 | 2.39 / 2.40 | 0.24 / 0.23 / 1.48 |
| Sony A detail | 23.98 / 45.62 | 5.06 / 9.43 | 5.36 / 9.15 | 2.38 / 2.59 | 0.11 / 0.10 / 0.10 |
| Sony B Fit | 31.25 / 68.42 | 9.51 / 17.27 | 108.76 / 123.24 | 2.42 / 2.78 | 0.23 / 0.23 / 1.14 |
| Sony B detail | 26.90 / 54.62 | 5.07 / 7.87 | 4.96 / 7.36 | 2.41 / 3.62 | 0.10 / 0.10 / 0.10 |

The 280 preview requests completed. There were 40 analysis builds across cold cases and zero
across the 240 warm and settled requests. The existing Vulkan submit fence collects the new
timestamp pairs, with no additional queue submission or wait. Trace allocations scoped to
`DehazeAnalysis` sum to 69.5 MiB of image payload per cold canonical grid. The worst square
grid at 2048 × 2048 is 104.4 MiB rounded up, including the published transmission map, the two
minima images, all reduction images and both 1 × 1 images. These are image payload estimates.
Driver allocator overhead and the independent peak of the entire export process were not measured.

| Native render | Strength 0 time / heap used | Strength +50 time / heap used | Strength −50 time / heap used |
| --- | ---: | ---: | ---: |
| Sony A | 248.8 ms / 1339 MiB | 245.7 ms / 2114 MiB | 231.1 ms / 2297 MiB |
| Sony B | 375.2 ms / 3083 MiB | 388.8 ms / 3858 MiB | 332.0 ms / 4041 MiB |

Export rendering times include decode and readback and exclude encoding. The queried heap
usage is after render and includes memory retained by that process's preview and export
workspaces. The neutral run had no preview workspace. Each active native export built one
analysis, and each neutral export built zero. All native exports completed without Vulkan
device-memory errors.

To repeat, create a tab-separated file with a label and the absolute fixture path per row in
`build/tmp/`. Use `ExportStageBenchmark --list <manifest> --out <csv> --pipeline-cache-folder
<cache> --no-split-render --dehaze 0 --encode-dir <dir>` for neutral exports and repeat with
`--dehaze 50 --editor-photo <Sony A> --dehaze-preview-samples` and
`--dehaze -50 --no-encode --editor-photo <Sony B> --dehaze-preview-samples`. Set
`ALCEDO_PREVIEW_PERF_LOG` to a writable file for named pass records and texture sizes.
The timed phases and counts are printed even without a trace file.

**Unverified.** Native viewport presentation, drag coalescing, release-to-displayed timing,
display refresh, upstream Clarity event timings, native patch transitions and full-size
visual review were outside this headless run. Windows RTX 4060-class hardware, Apple M2
MoltenVK, Linux Vulkan, a confirmed X-Trans fixture, dedicated fog/snow and portrait fixtures,
Lightroom Classic comparison, and 45+ or 100 MP RAW cases were unavailable for qualification.

## Acceptance evidence

### Image quality

| Case | Procedure and required result |
| --- | --- |
| Neutral | Compare the same Vulkan render at strength zero with its Dehaze bypass. Require identical scene binding, no analysis build, no Dehaze dispatch, and identical final pixels. |
| Synthetic positive | Form two textured patches with the same scene contrast and different known haze transmission. Put a valid dense-haze patch in the fixture to supply atmospheric light. At +25, +50, and +75, require monotonic recovery of RMS luminance contrast in the hazier patch. At +50 require at least 15% recovery relative to the input. Require a smaller relative gain in the clearer patch. Use texture away from the patch boundary for these measurements. |
| Synthetic negative | Use clear neutral patches of different luminance. At −25, −50, and −75, require lifted dark neutral values and monotonic contrast reduction. At −50 require at least a 10% decrease in patch contrast. Require a neutral input to stay neutral. |
| Color and boundaries | Use a neutral step edge and an HDR chart with values above 1. At both endpoints require finite output, matching dimensions, and identical alpha. Keep neutral RGB channels within relative `1e-4`. Keep new edge overshoot within 2% of the local step away from valid image borders. Keep usable highlight headroom in the linear result. |
| Real photos | Use recorded Bayer, X-Trans, and raster examples. Cover light mist, layered distant hills, dense fog, bright sky, snow or white buildings, backlight, and a clear portrait or foliage. Review `-75, -25, 0, +25, +50, +75` and both endpoints. At moderate strength require visible haze reduction or addition. Reject distracting halos, sky color shifts, crushed foreground, unstable noise, or false color. Compare Clarity-only and combined settings on at least one hazy scene. |

Use inequalities and render invariants for Vulkan tests. Use Lightroom Classic only for qualitative review on the same input if available. Keep the test corpus license, file identity, and settings in the measurement manifest.

### Zoom and export consistency

| Comparison | Required result |
| --- | --- |
| Fit → 100% → 200% → pan → fit | Use a scene with bright sky and haze outside the initial zoomed region. Repeat at −50 and +50. Require no visible change in haze when the detail patch replaces the base frame. Require the same analysis inputs and reference mapping at all zoom levels. |
| Cold detail and crop or rotation | Start from a cold cache with an off-center request. Repeat with a noncentral crop and rotation. Compare overlapping image points against a whole-frame render at the same sampling. Require no patch seam, no invalid-padding influence, and the same whole-image atmospheric estimate. |
| Matched geometry | Compare same-backend scene-linear results on common reference pixels. Use the same pixel footprint and valid interior pixels. Require per-channel absolute error at most `1e-4 * max(1, abs(reference))` for a matched-sampling render. Record maximum and 99th percentile. Include a separate check near the patch join. |
| Different resolutions | Align by reference coordinates and resample both outputs with the same filter. Compare the Dehaze effect relative to each path's zero-strength render so unrelated resampling differences do not hide an error. In common SDR display RGB normalized to `[0, 1]`, require the 95th percentile absolute effect difference to be at most 0.02 per channel. Inspect smooth sky and patch edges separately. |
| Export | Export lossless 16-bit TIFF at native size and at a reduced size. Compare decoded pixels to the matching Vulkan render with the same crop, rotation, display method, and ICC profile. Allow one 16-bit quantization step for a direct encoded-pixel comparison. Run the scene-linear matched-geometry check before output conversion. Repeat the comparison for ALDRT and Film Print, and verify an HDR output through its existing export path. |

Use the same document version for each pair. Hold other adjustments fixed and disable stochastic grain for numeric comparisons. Use an independent export workspace and a cold export run. Verify file size, output dimensions, color profile, and the published file after success. A failing render must leave the destination file unchanged.

### Slider latency and resources

Use optimized builds. Use a Windows RTX 4060-class 8 GiB GPU and an Apple M2-class 16 GiB system as initial reference systems. Record CPU, GPU, driver, display refresh rate, viewport pixel size, display method, decode method, source megapixels, and build revision. Exercise the same fixture at Fit and 100%, with at least one 24 MP and one 45 MP or larger RAW.

- Run at least 10 cold activations after discarding the Dehaze analysis while the photo is open. Run at least 30 warm slider drags across both signs and 30 releases per zoom level. Use input times and the first displayed frame that includes the value. Associate request IDs with the existing timing data. Report median and P95, along with the number of sampled and coalesced requests. Count a release with no final frame as a failure.
- On the reference systems require warm drag P95 at most 100 ms at Fit and 150 ms at 100%. Require cold activation P95 at most 600 ms. Require release-to-settled P95 at most 600 ms at Fit and 900 ms at 100%. Measure the settled detail frame when the viewport requests one. Record the same timings for the upstream build using Clarity on the same input as context for pipeline overhead.
- Report GPU analysis time and reconstruction time separately. A warm strength change at a fixed input must cause zero analysis rebuilds. Measure peak extra analysis memory and export GPU memory. Keep analysis buffers and scratch at or below 128 MiB, separate from the existing frame buffers. Run one available 100 MP class RAW at Fit, at 100%, and through native export. Record timings, allocations, and any Vulkan device-memory error.
- Record Linux Vulkan and macOS MoltenVK results using the same invariants. If a platform or scale case is unavailable, record it as unverified. Do not infer a platform pass or a latency value.

## Build and evidence

Run the commands from the repository root in PowerShell. Use the installed Qt prefix for this machine. Use one build at a time and wait for linking to finish before starting tests. Use the standard build directories and the repository's full-suite authorization rule.

```powershell
cmd /c scripts\msvc_env.cmd --preset win_debug -DCMAKE_PREFIX_PATH="D:/Qt/6.9.3/msvc2022_64/lib/cmake"
cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target VulkanDehazeTest VulkanDrtTest GpuDagRawInputTest
cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target alcedo_main EditorParameterCatalogTest EditorPanelProjectionTest EditorPipelineCommandServiceTest PipelineHistoryApplierTest PipelineMapperTest DocumentTransferTest AdjustmentTransferCatalogTest
cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target VulkanExportTest ExportServiceTest
$env:PATH = "$(Resolve-Path 'build/debug/vcpkg_installed/x64-windows/debug/bin');$env:PATH"
$dehazeTestPattern = 'Dehaze|GpuDagGraphCompiler\.|RuntimeInvalidation\.|VulkanDrtTest\.|VulkanDiffusionFilterTest\.|EditorParameterCatalogTest\.|EditorPanelProjectionTest\.|EditorPipelineCommandServiceTest\.|PipelineHistoryApplierTest\.|DocumentTransferTest\.'
ctest --test-dir build/debug -N -R $dehazeTestPattern
ctest --test-dir build/debug --output-on-failure --no-tests=error -R $dehazeTestPattern
cmd /c scripts\msvc_env.cmd --preset win_release -DALCEDO_BUILD_TESTS=ON -DALCEDO_BUILD_TESTS_BY_DEFAULT=OFF -DCMAKE_PREFIX_PATH="D:/Qt/6.9.3/msvc2022_64/lib/cmake"
cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 4 --target alcedo_main ExportStageBenchmark
```

For DH1 or DH2, build only the targets that exist in that phase and run the named suites. Confirm that CTest lists the intended graph, cache, persistence, and export cases. Run direct binaries with a GoogleTest filter if their registered suite name differs from the target. Use `macos_debug` with `-DALCEDO_BUILD_TESTS=ON` for Mac correctness and `macos_release` for timing. Use the existing Linux Vulkan CI configuration for Linux correctness. Save temporary logs, comparisons, and measurements in `build/tmp/vulkan-dehaze/`. Record paths and observations in the completed phase before removing temporary files.

### Completion record

Copy this template into each phase when the phase closes.

```text
Phase, date, status, branch, and revision
Implemented behavior and actual changed modules
Primary success and failure call chains
Build and test commands, exit codes, and discovered/passed/failed/skipped counts
Image fixtures, manual checks, and result measurements
Latency, cache counts, and peak resources
Evidence location and unavailable cases
Plan changes and reasons
```
