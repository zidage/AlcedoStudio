# ALDRT Display Transform Plan

Date: 2026-12-03

Status: **AL1, AL2, AL3, AL4, and AL5 complete** (AL1 to AL4 2026-12-03, AL5 2026-12-07; see their completion
records; the macOS start of AL4 waits for the confirmation of the user).

Tracking: [#1343](https://github.com/zidage/AlcedoStudio/issues/1343). Section 12 lists the phase issues.

Research source: [alcedo_display_transform](https://github.com/zidage/alcedo_display_transform) (private, MIT),
revision `70fbf11`. Its `docs/design.md` is the specification of the transform, and `aldrt/transform.py` is the
NumPy reference.

Direct prerequisites:

- [Vulkan Compute Backend](vulkan_compute_backend_plan.md): the Vulkan DRT pass, the kernel catalog, and the
  macOS Vulkan path of VK24 (#1280). This plan depends on it and changes its macOS default (decision D1).
- [Film Print DRT](film_print_drt_plan.md): the Negative Scan form. This plan replaces its statement "the DRT of
  the document (OpenDRT and its settings) shows the result" and its decision "Default DRT of a new document:
  OpenDRT stays".

Source audit revision: `cc4154892` on `main`. All source paths are relative to `alcedo_studio/src/` unless the path
starts with `alcedo_studio/` or `docs/`.

Before each phase, read `AGENTS.md` and each applicable skill again. These rules directly affect this work: no
fallback without user authorization, a real error on failure, the root id rule of section 2.3, the test rules
(no stored expected pixels, no full test suite), and the prohibited terminology.

---

## 1. Decision record

These are user decisions of 2026-12-03.

| Item | Decision |
| --- | --- |
| Goal | ALDRT (Alcedo Display Transform) replaces OpenDRT in Alcedo Studio. ALDRT is the default method. |
| Stored OpenDRT documents | Each document with method OpenDRT opens as an ALDRT document. The encoding parameters stay. All OpenDRT parameters are discarded. |
| Controls | The ALDRT parameters are open to the user. Each slider is its own adjustment item with its own history row. |
| Backend | ALDRT has a Vulkan implementation only. The other backends are to be deprecated. |
| Speed | The ALDRT dispatch is as fast as the OpenDRT dispatch on Vulkan. |
| Encoding | The encoding space and the EOTF are independent. Each pair is valid. |
| Negative Scan | The Negative Scan form of Film Print shows its result with ALDRT. |

Decisions of this plan that follow from the user decisions:

| Item | Decision | Reason |
| --- | --- | --- |
| Clean-room rule | The ALDRT product code comes from `docs/design.md` and `aldrt/transform.py` of the lab only. The implementer does not read the OpenDRT sources to write ALDRT code. | The lab is an independent design (lab `docs/plan.md`). |
| OpenDRT code | The OpenDRT code moves to `alcedo_studio/deprecated/open_drt/` and leaves the build. | Project rule: legacy code is archived. |
| Fixed constants | The powers `norm_p` 16, `gamut_power` 16, `limiter_power` 4, `reach_power` 32, the rendering basis, and the zeros of the hue flow are compile-time constants. | They are smoothness constants of the design. A constant integer power is a chain of multiplications in the kernel. |
| Raster documents | A scene-linear raster document gets ALDRT. A display-referred raster document keeps ACES 2.0. | The display-referred input uses the ACES 2.0 inverse, and ALDRT has no inverse form. |

### User decision that this plan needs

| Id | Decision | Recommendation | Closes before |
| --- | --- | --- | --- |
| D1 | Metal is one of "the other backends": ALDRT has no Metal kernel, and macOS starts on Vulkan (MoltenVK, VK24) by default. | Yes. With Metal as the macOS default, each new document fails on macOS. | AL4 |

Rejected work that must not return: a port of OpenDRT parameters to ALDRT parameters, an OpenDRT method that
stays for old documents, an ALDRT kernel for Metal, OpenCL, or CUDA, a list of EOTF values for each encoding
space, and one `odt` history row for an ALDRT slider.

---

## 2. Product design specification

### 2.1 Methods

| Method | Enum `DrtMethod` | Stored string | Backends |
| --- | --- | --- | --- |
| ALDRT (default) | `Aldrt` = 3 | `aldrt` | Vulkan |
| ACES 2.0 | `Aces20` = 0 | `aces_2_0` | All |
| Film Print, print and reversal forms | `FilmPrint` = 2 | `film_print` | All |
| Film Print, Negative Scan form | `FilmPrint` = 2 | `film_print` | Vulkan (it shows through ALDRT) |

The value 1 and the string `open_drt` are a stored spelling only (section 2.3). The runtime enum
`ColorUtils::ODTMethod` gets `ALDRT = 3`, and AL5 removes `OPEN_DRT`.

### 2.2 ALDRT parameters

The JSON object is `params.aldrt` of the DRT node. `DrtParamsModel` owns the values in a new member
`AldrtParams` of `DrtPayload`. The defaults are those of the lab at revision `70fbf11`, except the
roll-off: 1.28 in place of 1.90 (user review of 2026-12-03, before the first release with ALDRT),
so that skies and other bright colours keep their purity longer. The same review gave the RAW
import look saturation +15 (was +30) and the Cl. Digit curve the shoulder of Kodak 2383
(tone_curve_preset_study.md, section 4.6).

The object holds each value that differs from its stored default, and a missing key reads as its
stored default. The stored defaults are part of the stored format and do not change: they are the
defaults above, except the roll-off, whose stored default stays 1.90. A document stored with the
roll-off at 1.90 has no `rolloff` key, and its history stores the full value before each edit, so
its first roll-off edit starts at 1.90 and its replay compares 1.90 with the root. A new DRT has
roll-off 1.28 and writes `"rolloff": 1.28`.

| JSON key | Stored default |
| --- | ---: |
| `contrast` | 1.20 |
| `mid_grey_out` | 0.100 |
| `purity` | 1.28 |
| `rolloff` | 1.90 |
| `coupling` | 1.00 |
| `hue_flow` | 0.80 |
| `hue_flow_gamut` | 0.70 |

| Label | JSON key | Editor field key | Default | Range | Step | Function |
| --- | --- | --- | ---: | --- | ---: | --- |
| Contrast | `contrast` | `aldrt_contrast` | 1.20 | 0.80 to 1.80 | 0.01 | Slope of the tone curve below the shoulder |
| Mid Grey | `mid_grey_out` | `aldrt_mid_grey` | 0.100 | 0.060 to 0.180 | 0.001 | Display output of scene 0.18, relative to the reference white |
| Purity | `purity` | `aldrt_purity` | 1.28 | 0.50 to 2.00 | 0.01 | Purity factor before the dye coupling |
| Highlight Roll-off | `rolloff` | `aldrt_rolloff` | 1.28 | 0.50 to 3.00 | 0.01 | Power on the dye coupling: a larger value takes purity from the highlights earlier |
| Dye Coupling | `coupling` | `aldrt_coupling` | 1.00 | 0.80 to 1.00 | 0.01 | Part of the dye coupling that is applied |
| Hue Flow | `hue_flow` | `aldrt_hue_flow` | 0.80 | 0.00 to 2.00 | 0.01 | Rate of the hue flow under shoulder compression |
| Gamut Hue Flow | `hue_flow_gamut` | `aldrt_gamut_hue_flow` | 0.70 | 0.00 to 2.00 | 0.01 | Rate of the hue flow from the purity that the display gamut removes |

- Each row is one `EditorAdjustmentField` and one history row. A settled write of one slider changes one key.
- `ToJson` writes a key only when its value differs from the default. It omits the object when the object is
  empty. This is the rule of the Negative Scan keys, `film_format`, and `diffusion`.
- The defaults are part of the stored format from AL1. A later change of a default changes the rendering of each
  stored document that has the key at its default. Such a change needs a new format decision.
- `LoadJson` rejects a non-finite value and a value outside its range with the real error.
- Phase AL1 proves each range with the host reference (finite output, luminance that rises with the exposure).
  When a range end fails, AL1 narrows the range and records the new value here.
- Range proof of AL1 (2026-12-03): Dye Coupling was 0.00 to 1.00. Below 0.55 the luminance of a pale BT.2020
  colour falls with the exposure near the peak (0.0057 of the peak at 0.00); with Highlight Roll-off 0.50 it falls
  below 0.80. The range is 0.80 to 1.00. Each other range end passes alone and with Dye Coupling 0.80.
- ALDRT has no look preset, no tone curve preset, and no creative white.

### 2.3 Stored OpenDRT documents

Current facts (section 4): the root id of a history root is the hash of the serialized document, and
`TryDecodeRootState` rejects a root when the document does not serialize to the stored bytes. A history value of
field `odt` is applied through `ParseDrtUpdate`, and Undo compares model JSON with the stored value. The current
`OutputTransformJson` writes the object `open_drt` for each method.

Rules:

1. The string `open_drt` reads as `DrtMethod::Aldrt` in each reader: `MethodFromString`, `ParseDrtUpdate`, the
   preset file reader, the transfer package reader, the import look setting, and the remembered film print JSON.
2. `encoding_space`, `encoding_eotf`, `peak_luminance`, and `limiting_space` keep their stored values.
3. The stored object `open_drt` has no effect on the rendering. The ALDRT values of the document are the
   defaults of section 2.2 until the user changes a slider.
4. `DrtPayload` gets the member `stored_open_drt_json` (`std::optional<nlohmann::json>`). `LoadJson` and
   `ParseDrtUpdate` put the object `open_drt` of the input in it, and clear it when the input has no such key.
   `OutputTransformJson` writes the object back unchanged. With method `Aldrt` and a stored object, it writes the
   method string `open_drt`; with method `Aldrt` and no stored object, it writes `aldrt`. A document of before
   thus keeps its bytes and its root id, for each method. This is the pattern of
   `ColorWheelPayload::version_one_json`. The member is documented at its definition: purpose (byte-identical
   write-back), owner (`DrtParamsModel`), lifetime (until the next `odt` write), and the rule that no code reads
   a value from it.
5. A value of field `odt` from the panel, the automation, or a transfer package has no key `open_drt`. The first
   settled `odt` write of a document thus removes the stored object, and the document writes `aldrt`. Undo of
   that write restores the stored object from the history value.
6. A write of an ALDRT slider field does not change the stored object. A document can have the method string
   `open_drt`, the stored object, and a key of `params.aldrt` at the same time.
7. A transfer package or preset file of before applies as an ALDRT document with the default ALDRT values: the
   planner writes the method, the encoding fields, and each ALDRT field whose target value differs.
8. A library thumbnail of a stored OpenDRT document shows the ALDRT rendering after the first start of the new
   version. AL4 selects the operation from the owner of the thumbnail cache key (`ThumbnailService`).
9. `kPipelineDocumentFormatVersion` (7) does not change. An application of before reads the string `aldrt` as
   OpenDRT and rejects the root of such a document, as for each other new method value.

### 2.4 Encoding space and EOTF

Each of the 3 encoding spaces (Rec.709, P3-D65, Rec.2020) is valid with each of the 8 EOTF values. The lists
`kOdtEotfRec709Options`, `kOdtEotfP3D65Options`, `kOdtEotfRec2020Options`, the function
`EditorParameterCatalog::OdtEotfOptions(space)`, the pair check of `OdtConstrain`, and the catalog key
`encoding_eotf_by_space` are removed. The catalog has one list `encoding_eotf`.

| EOTF | Label | Class | Reference white | Headroom `h` of ALDRT | Peak Luminance control |
| --- | --- | --- | ---: | --- | --- |
| `srgb_piecewise` | sRGB | SDR | 100 nits | 1 | Disabled |
| `gamma_2_2` | Gamma 2.2 | SDR | 100 nits | 1 | Disabled |
| `bt1886` | BT.1886 | SDR | 100 nits | 1 | Disabled |
| `gamma_2_6` | Gamma 2.6 | SDR | 100 nits | 1 | Disabled |
| `gamma_1_8` | Gamma 1.8 | SDR | 100 nits | 1 | Disabled |
| `st2084` | ST 2084 (PQ) | HDR | 203 nits | `max(1, peak / 203)` | 100 to 1000 nits |
| `hlg` | HLG | HDR | 203 nits | `max(1, peak / 203)` | 100 to 1000 nits |
| `linear` | Linear | HDR | 100 nits | `peak / 100` | 100 to 1000 nits |

- A disabled control keeps its stored value. The SDR rendering does not read it.
- ALDRT renders into the primaries of the encoding space. The control Limiting Space is for ACES 2.0 only.
- ACES 2.0 accepts each pair. Film Print in the print and reversal forms keeps its rule: Rec.709 and an SDR EOTF
  (`CheckFilmPrintEncoding`).
- An export embeds an ICC profile for each pair. The 10 bundled files of `config/icc/` stay for their pairs. For
  each other pair, `ExportIccProfileResolver` builds a matrix and curve profile with LittleCMS: the primaries of
  the space, the curve of the EOTF, and the `cicp` tag for ST 2084 and HLG. An export with no profile for its
  pair is an error; it does not write an untagged file.
- Ultra HDR export accepts ST 2084 and HLG with each space.

### 2.5 Display Transform panel

```text
Display Transform
  Method            [ALDRT           v]        ALDRT, ACES 2.0, Film Print
  ALDRT
    Contrast            ------o-------   1.20
    Mid Grey            ----o---------   0.100
    Purity              -------o------   1.28
    Highlight Roll-off  -----o--------   1.28
    Dye Coupling        -------------o   1.00
    Hue Flow            -----o--------   0.80
    Gamut Hue Flow      ----o---------   0.70
  Color & Encoding
    Encoding Space    [Rec.709         v]
    Encoding EOTF     [sRGB            v]      all 8 values for each space
    Peak Luminance    ---------------   100    enabled for ST 2084, HLG, Linear
```

- The section "ALDRT" replaces the section "OpenDRT" and its three lists (Look, Tonescale, Creative White).
- The sliders are `AlcedoSlider` rows of the panel style. A double-click on a slider restores its default. Reset
  of the section restores the 7 defaults as 7 field writes in one history commit group, as other sections do.
- With Negative Scan, the panel shows the section "ALDRT" after the section "Scanner".
- With ACES 2.0 or a print form, the panel hides the section "ALDRT". The stored values do not change.
- The history rows have the labels of section 2.2. The row of field `odt` keeps method and encoding changes.
- Settings > Import look: the list "Display transform" has ALDRT and ACES 2.0. The list "OpenDRT look" is removed.

### 2.6 Failure behavior

- A plan with ALDRT (or Negative Scan) on Metal, OpenCL, or CUDA fails with an error that names the method and
  the backend: `ALDRT is not implemented on <backend>.` It does not render ACES 2.0 or another substitute. On
  Windows, a session on the OpenCL start fallback shows this error in the backend error dialog (#1299).
- A value outside its range in a document, a history value, or an automation write is rejected with the real
  error. The model keeps its earlier state.
- Non-finite output in a test is a failure. Product code does not clamp NaN to hide it.

---

## 3. Scope

Included, by module:

| Module | Responsibility |
| --- | --- |
| `edit/runtime/drt/` | ALDRT host constants, host reference, resolver branch |
| `edit/graph/` | `DrtMethod::Aldrt`, `AldrtParams`, JSON rules, default documents |
| `edit/runtime/vulkan/`, `vulkan/` | ALDRT kernel, parameter words, Negative Scan call |
| `edit/runtime/{metal,opencl,cuda}/` | The named error for ALDRT; the archive of the OpenDRT kernels |
| `app/` | Editor fields, catalog, parse, history labels, transfer, import look, export |
| `io/image/` | ICC profile for each pair |
| `ui/alcedo_main/` | Panel, import look section, translations, automation commands |
| `docs/`, `NOTICE`, `README.md`, `AGENTS.md` | Backend rule, licence notes, film plan section 3.4 |

Excluded:

- The design of ALDRT, its defaults, and its HDR review. The lab repository owns them (section 5.1).
- An inverse form of ALDRT. The LMT stage keeps the fixed ACES 2.0 inverse.
- The archive of the complete OpenCL and CUDA backends. Phases VK22 and VK23 of the Vulkan plan own it.
- The removal of `AcceleratorBackendPreference::TestDefault` (#488). AL4 only moves the tests that it must.

---

## 4. Current source audit

| Area | Current owner and path | Current behavior | Required change |
| --- | --- | --- | --- |
| Method enum | `include/edit/graph/drt_node_model.hpp:28`, `edit/graph/drt_node_model.cpp:27-47` | `Aces20`, `OpenDrt`, `FilmPrint`; an unknown string reads as `open_drt` | Add `Aldrt`; `open_drt` and an unknown string read as `Aldrt` |
| Payload and JSON | `DrtPayload` (`drt_node_model.hpp:118-139`), `OutputTransformJson` (`.cpp:741`), `LoadJson` (`.cpp:763-800`) | Writes `open_drt` (3 presets, 4 scalars, 53 detailed values) for each method | Sections 2.2 and 2.3 |
| Partial update | `DrtParameterUpdate` (`.cpp:172-206`), `ApplyUpdate` (`.cpp:609`) | One update type for field `odt` | Add one `Apply` operation for each ALDRT field, as `ApplyDiffusionStrength` |
| Default document | `edit/graph/pipeline_document.cpp:448-544`, `include/edit/graph/pipeline_document.hpp:199-241` | RAW: OpenDRT with look `standard`; raster: ACES 2.0 | RAW and scene-linear raster: ALDRT |
| Resolver | `edit/runtime/drt/drt_output_resolver.cpp` | Calls `odt_cpu::ResolveOpenDRTRuntime`; Negative Scan switches to `OPEN_DRT` (`:202-209`); rejects pairs that OpenDRT cannot encode | ALDRT branch; Negative Scan switches to `ALDRT`; each pair resolves |
| OpenDRT host code | `edit/runtime/drt/open_drt_runtime.{hpp,cpp}` (1340 lines), `edit/runtime/profile_tone_reference.cpp:36,52` | Precompute and neutral response of OpenDRT | Archive; ALDRT neutral response |
| Vulkan kernel | `edit/runtime/vulkan/shader/drt.slang`, `drt_display.slangh` (815 lines: ACES 2.0, OpenDRT, encoding), `include/edit/runtime/vulkan/vulkan_drt_layout.h`, `vulkan_drt_params.{hpp,cpp}`, `vulkan_drt_pass.{hpp,cpp}` | One compute dispatch after DiffusionFilter; parameter block of 11,096 bytes | ALDRT pixel function and words; archive of the OpenDRT part |
| Negative Scan kernel | `film_print_scan.slang:18,170`, `vulkan_film_print_pass.cpp:341,743-752` | Calls `DrtDisplayPixel` with the OpenDRT block | The block holds ALDRT |
| Other backends | `drt.metal`, `drt_opendrt.metal`, `drt.cl`, `cst.cl`, `cuda_drt_pass.cu`, `open_drt_funcs.cuh`, `open_drt_const.cuh`, `film_print_scan.{metal,cl}` | OpenDRT on each backend | Named error for ALDRT; archive |
| Pair rule | `app/editor_parameter_catalog.cpp:528-544,928-1003,2080,2132-2141` | A list of EOTF values for each space | Section 2.4 |
| Editor field | `fieldKey: "odt"` of each control of `ui/alcedo_main/qml/EditorDisplayTransformPanel.qml`; `EditorAdjustmentField::Drt` (`include/app/editor_adjustment_pipeline.hpp:19`) | One history row "ODT" for each control | 7 fields; `Diffusion` and `FilmFormat` are the model |
| Import look | `app/raw_import_look_settings.cpp`, `RawImportLookSettingsSection.qml` | Keys `import/look/drtMethod`, `import/look/openDrtLookPreset` | `open_drt` reads as `aldrt`; the look key is not read |
| Transfer and presets | `app/adjustment_transfer_package_builder.cpp:151`, `app/document_transfer_planner.cpp:257`, `app/preset_file.cpp:205,321` | A package stores `DrtParamsModel::ToJson()`; the planner splits it into `odt`, `diffusion`, `film_format` | Rule 7 of section 2.3; 7 more fields |
| Export profile | `io/image/export_icc_profile_resolver.cpp:77-121,259-285` | 10 pairs have a file; each other pair returns no bytes, and the file has no profile | Section 2.4 |
| Root id | `edit/history/pipeline_document_checkpoint.cpp:105,124`, `app/pipeline_root_state.cpp:34-57` | Hash of the serialized document; a mismatch rejects the root | No change; section 2.3 keeps the bytes |
| DRT speed evidence | `tests/edit/runtime/export_stage_benchmark.cpp`, `include/edit/runtime/gpu_node_pass_stats.hpp` | A tool for stage times; no DRT-specific measurement | AL1 |
| Licence notes | `NOTICE:36-37`, `README.md:231,238`, `AboutPage.qml:66-68`, `config/DRTs/OpenDRT.dctl` | Name the OpenDRT port | AL5 |

Tests that name OpenDRT are in `tests/edit/runtime/` (`drt_output_resolver_test.cpp`, `vulkan_drt_test.cpp`,
`metal_drt_test.cpp`, `opencl_drt_product_test.cpp`, `cuda_drt_product_test.cpp`,
`cuda_drt_expected_output_test.cpp`, `drt_expected_data_support.hpp`), `tests/edit/graph/default_pipeline_test.cpp`,
`tests/app/` (catalog, import look, transfer, profile tone), and
`tests/ui/editor_display_transform_snapshot_qml_test.cpp`.

Inference, not verified in the source: the thumbnail cache key does not change when the rendering code changes
(rule 8 of section 2.3). AL4 verifies it first.

---

## 5. Target architecture

### 5.1 Lab deliverables

The lab repository delivers these items. They are prerequisites of the phases in the last column. The lab repository tracks them.

| Item | Content | Needed by |
| --- | --- | --- |
| L1 | A tagged reference revision with the final defaults (lab steps 6 and 7: `mid_grey_out`, the toe decision, the red-light hue) and a corrected `docs/design.md` (its section "Known limits" still names a search of 16 steps in the gamut stage, and stage 4 is a closed form) | AL1 |
| L2 | The HDR review of the user on an HDR display (ST 2084, 1000 nits) | AL2 |
| L3 | The Slang reference file of lab step 8, equal to the NumPy form to 1e-5 | AL1 |
| L4 | A range study: for each range of section 2.2, the largest step change on the exposure, hue, and purity sweeps | AL1 |

### 5.2 Owners and data flow

| Owner | Input | Output | Changes | Error surface |
| --- | --- | --- | --- | --- |
| `DrtParamsModel` | Field writes, document JSON | `DrtPayload`, JSON | `AldrtParams`, `stored_open_drt_json`, method, encoding | Throws on an invalid value; the earlier state stays |
| `aldrt::ResolveRuntime` (proposed, `edit/runtime/drt/aldrt_runtime.cpp`) | `AldrtParams`, encoding space, EOTF, peak | `ColorUtils::AldrtParams`: matrices AP1 to rendering basis, rendering basis to BT.2020 and to the display, `a`, `b`, `g`, `h`, the 7 values | Nothing | Throws on a pair or a peak that it cannot resolve |
| `DrtOutputResolver` | `DrtPayload`, export override | `TO_OUTPUT_Params` with `aldrt_params_` | Nothing | Error string |
| `VulkanDrtOps` | `TO_OUTPUT_Params` | Parameter block in arena slot `drt.output` | The slot, on a new `Revision()` | The real Vulkan error |
| `drt.slang` | Linear AP1 image, block | Display image | Destination image | None |

```text
slider release
  -> EditorAdjustmentValueModel (fieldKey aldrt_contrast)
  -> ParseEditorParameterWrite -> DrtParamsModel::ApplyAldrtValue(AldrtField::Contrast, 1.35)
  -> history commit "Contrast" -> DrtParamsModel::Revision() changes
  -> ExecuteVulkanDrt -> DrtOutputResolver::ResolveNode -> aldrt::ResolveRuntime
  -> PackVulkanDrtParams -> drt_display_scene_rgba32f -> AldrtDisplayPixel -> DrtDisplayEncoding
```

No new consistency mechanism is added. The existing `Revision()` of `DrtParamsModel` repacks the block.

### 5.3 Kernel rules

- `aldrt_display.slangh` (proposed) holds `AldrtDisplayPixel(float3 ap1, uint64_t block) -> float3`: stages 0 to
  4 of the lab design. It returns display-linear RGB with 1.0 = reference white.
- The display encoding is the existing stage on `color/color_encoding_math.h` (`CE_TF_*`).
- Each constant power is a chain of multiplications. The pixel path has no loop, no table read, and no branch on
  a pixel value.
- The host computes each value that is equal for all pixels (`a`, `b`, the products of the matrices, the sines
  and cosines of the zeros of the hue flow).
- The parameter words of ALDRT follow the words of `OpenClToOutputParams` (after the display encoding words) in
  `vulkan_drt_layout.h`, so that the OpenCL bytes stay a prefix of the block and the OpenCL byte test keeps its
  comparison. AL5 removes the OpenDRT words.

---

## 6. Phase summary

User decision of 2026-12-03: the plan has 5 phases. A phase can pass the 2000-line value of the plan skill. A
phase can land as several pull requests in one GitHub stack; the split is the decision of the implementer.

| Phase | Result | Main modules | Dependency | Expected diff | Status |
| --- | --- | --- | --- | ---: | --- |
| AL1 | ALDRT renders on Vulkan at the speed of OpenDRT | `edit/graph`, `edit/runtime/drt`, `edit/runtime/vulkan` | L1, L3, L4 | 2600 to 4000 | Complete |
| AL2 | Free pairs of encoding space and EOTF | `app`, `io/image`, resolver | AL1, L2 | 900 to 1400 | Complete |
| AL3 | 7 sliders as 7 adjustment items; Negative Scan through ALDRT | `app`, `ui/alcedo_main`, film print | AL1, AL2 | 2500 to 3900 | Complete |
| AL4 | Stored OpenDRT documents open as ALDRT; ALDRT is the default | `edit/graph`, `app`, tests | AL3, D1 | 2200 to 3900 | Complete |
| AL5 | Removal of the OpenDRT code (the plan text says archive; see the record of AL5) | host code, Vulkan, docs | AL4 | 1700 to 3100 | Complete |

A moved file counts by its changed lines, not by its length. The lab deliverables of section 5.1 are
prerequisites, not a phase.

---

## 7. Detailed phases

The build and run commands of each phase are in section 9. Each phase ends with the completion record of
section 11.

### AL1: ALDRT on Vulkan

**Objective and deliverables.** The document model holds method ALDRT and its 7 values. The host resolves the
runtime constants and evaluates one pixel. Vulkan renders a document with method ALDRT at the speed of OpenDRT.
Metal, OpenCL, and CUDA report the named error. No UI change. The default method does not change.

**Inputs and prerequisites.** Lab items L1, L3, and L4.

**Modules, files, and APIs**

- `include/edit/graph/drt_node_model.hpp`, `edit/graph/drt_node_model.cpp`: `DrtMethod::Aldrt`; struct
  `AldrtParams` (7 floats); `enum class AldrtField`; `DrtParamsModel::ApplyAldrtValue(AldrtField, float)`;
  `DrtDirty::Aldrt`; `AldrtToJson`, the read in `LoadJson`.
- `include/edit/runtime/drt/aldrt_runtime.hpp`, `edit/runtime/drt/aldrt_runtime.cpp` (proposed): constants of
  the design (rendering basis, zeros, powers); `aldrt::ResolveRuntime(...)`; `aldrt::RenderPixel(const
  ColorUtils::AldrtParams&, const std::array<double, 3>& ap1) -> std::array<double, 3>` (host reference, double
  precision, the single source of the stage math for tests and for the neutral response).
- `include/edit/operators/utils/color_utils.hpp`: `ODTMethod::ALDRT`, struct `AldrtParams`, member
  `TO_OUTPUT_Params::aldrt_params_`.
- `edit/runtime/drt/drt_output_resolver.cpp`: the ALDRT branch.
- `edit/runtime/profile_tone_reference.cpp`: the ALDRT neutral response (`N' = a u / (u + b)`).
- `edit/runtime/vulkan/shader/aldrt_display.slangh` (proposed): `AldrtDisplayPixel`.
- `edit/runtime/vulkan/shader/drt_display.slangh`: `DrtDisplayPixel` selects ALDRT by the method word.
- `include/edit/runtime/vulkan/vulkan_drt_layout.h`, `vulkan_drt_params.cpp`: the ALDRT words and their pack.
- `edit/runtime/{metal,opencl,cuda}/*_drt_pass.*` and their Negative Scan passes: the check before the bind of
  the parameters.
- `tests/edit/runtime/drt_display_benchmark.cpp` (proposed): a Release measurement tool, not a ctest, as
  `export_stage_benchmark.cpp`. It fills a scene image with the wide-gamut exposure sweep of the lab, runs the
  DRT dispatch alone, and measures with Vulkan timestamp queries. It prints one line for each row and method.
- `AGENTS.md`, section "GPU backends": "ALDRT has a Vulkan implementation only" and the error text.

**Data rules and invariants**

- Section 2.2. A document without the key `aldrt` serializes to the bytes of before.
- `ApplyAldrtValue` validates before it changes the value, and reports no change for an equal value.
- The kernel rules of section 5.3.

**Speed target.** `t(ALDRT) <= 1.05 * t(OpenDRT)` for the median of 200 dispatches, on the same device, for each
row:

| Image | Encoding |
| --- | --- |
| 2560 x 1707 (preview) | Rec.709 sRGB; Rec.2020 ST 2084 at 1000 nits |
| 3840 x 2560 (settled view) | The same two |
| 6000 x 4000 (24 MP) | The same two |
| 8256 x 5504 (45 MP) | The same two |

**Implementation steps**

1. Add the enum value, the struct, and the JSON rules. Result: a document with `"method":"aldrt"` loads and
   writes the same bytes.
2. Write `aldrt_runtime.cpp` from the lab design at the tag of L1. Result: `RenderPixel` gives the lab values.
3. Add the resolver branch and the neutral response. Result: `Resolve` fills `aldrt_params_`.
4. Run the range proof. Result: section 2.2 has the proven ranges.
5. Add the parameter words and `PackVulkanDrtParams`. Result: `ParameterBlockHoldsTheResolvedTransform` reads
   them back.
6. Write the kernel by the rules of section 5.3. Result: the kernel output equals `aldrt::RenderPixel`.
7. Add the named error to the three other DRT passes and to their Negative Scan passes. Change `AGENTS.md`.
8. Add the measurement tool. Record the OpenDRT and ACES 2.0 times of the development GPU (AL5 removes the
   OpenDRT code, so this record is the only base value).
9. Measure ALDRT. When a row fails, change the kernel within section 5.3 (fewer transcendental calls, shared
   logarithms, host constants) and keep the test tolerance.
10. Record the times of an Apple M4 with MoltenVK when D1 is yes. Issue #1279 (`NoContraction` as helper calls
    in MSL) applies to exact-math helpers; the ALDRT kernel does not use them.

**Speed failure rule.** When a row stays above the target after the kernel work, the phase stops and reports the
numbers in its issue. The user decides. The phase does not lower the precision of a stage and does not add a
table.

**Primary success call chain:** `DrtNodeModel::FromJson` -> `DrtParamsModel::LoadJson` -> `ExecuteVulkanDrt` ->
`DrtOutputResolver::ResolveNode` -> `aldrt::ResolveRuntime` -> `PackVulkanDrtParams` -> dispatch
`drt_display_scene_rgba32f` -> `AldrtDisplayPixel` -> `DrtDisplayEncoding`.

**Primary failure call chains**

- `LoadJson` with `contrast` 5.0 -> exception that names the key, the value, and the range -> the caller reports
  the load error; the model has no partial state.
- `ExecuteOpenClDrt` with method ALDRT -> exception `ALDRT is not implemented on OpenCL.` -> catch of
  `PlanExecutor` -> error record -> backend error dialog. No image is published.

**Tests and evidence** (`tests/edit/runtime/aldrt_runtime_test.cpp`, proposed; `vulkan_drt_test.cpp`;
`drt_film_print_model_test.cpp`; `drt_output_resolver_test.cpp`; `pipeline_document_checkpoint_test.cpp`)

- `AldrtMidGreyRendersToMidGreyOut`: scene 0.18 neutral gives `mid_grey_out`, SDR and HDR.
- `AldrtSdrNeutralIsTheClosedFormMapOfTheHdrNeutral`: `T1 = C(T2)` of the design to 1e-6.
- `AldrtNeutralStaysNeutral`, `AldrtOutputStaysInsideTheDisplayGamutAndBelowThePeak` (BT.2020 primaries, 20
  stops).
- `AldrtLuminanceRisesWithExposureAtEachRangeEnd`, `AldrtOutputIsFiniteAtEachRangeEnd`.
- `AldrtValuesAtDefaultWriteNoJsonKey`, `AldrtValueOutsideItsRangeIsRejected`,
  `ExistingRootBytesStayAfterTheAldrtFields` (the expected serialized files of
  `tests/edit/history/expected_serialized/`).
- `ProfileToneNeutralResponseResolvesAldrt`.
- `AldrtKernelEqualsTheHostReferenceOnExposureHueAndPuritySweeps`: largest absolute difference of the
  display-linear value at most 2e-4 of the peak, for SDR Rec.709 and for Rec.2020 ST 2084 at 1000 nits.
- `AldrtKernelEqualsTheHostReferenceAtEachRangeEnd`, `AldrtStableRenderPacksOnceAndCreatesNothing`.
- `OpenClDrtReportsThatAldrtIsNotImplemented`, and the same test for CUDA and Metal in their suites.

**Exit criteria**

- [x] The named tests pass in the debug build; the Vulkan tests have 0 validation messages.
- [x] Each existing expected serialized document decodes and encodes to its bytes.
- [x] The error tests pass on each other backend that the development computers can run. An unavailable backend
      is recorded as not run.
- [x] The speed record has the three methods, 8 rows, the GPU, the driver, and the build. No user GPU job ran
      during the measurement.
- [x] Each ALDRT row meets the target, or the issue has the user decision.

**Expected diff:** 2600 to 4000 lines.

##### Phase AL1 completion record (2026-12-03)

**Status:** complete. ALDRT renders on Vulkan at 0.37 to 0.48 of the OpenDRT time; Metal, OpenCL, and CUDA report
the named error. No UI change; the default method stays OpenDRT.

Source revision and branch: `feature/aldrt-al1-vulkan` on `docs/aldrt-display-transform-plan` (#1357), base
`cc4154892`. Lab revision `70fbf11`.

**Implemented behavior**

- `DrtMethod::Aldrt` (3, stored `aldrt`), `DrtParamsModel::ApplyAldrtValue`, `DrtDirty::Aldrt`, and the module
  `edit/graph/aldrt_params`: `AldrtParams` (7 floats), `AldrtField`, the table `kAldrtFieldSpecs` (key, default,
  range), `SetAldrtFieldValue`, `ReadAldrtParams`, `AldrtParamsToJson`. `ToJson` writes `aldrt` with each
  value that differs from its default; `OutputTransformJson` (the `odt` field) does not hold it. `LoadJson`
  rejects an unknown key, a non-number, and a value outside the range with
  `DRT params: aldrt.<key> is <value>, outside [<min>, <max>]`; the range check is in single precision, so a value
  written from a float range end reads back.
- `aldrt::ResolveRuntime`, `aldrt::RenderPixel` (double), `NeutralResponse`, `InverseNeutralResponse`,
  `DisplayLinearScale` (`edit/runtime/drt/aldrt_runtime.cpp`). The headroom follows the EOTF of section 2.4 (SDR
  1; ST 2084 and HLG `max(1, peak / 203)`; Linear `peak / 100`); the display scale is 203 cd/m^2 for ST 2084 and
  0.203 of the 1000-nit HLG reference peak for HLG.
- The design constants are generated by `scripts/generate_aldrt_constants.py` from the lab code into
  `include/edit/runtime/drt/aldrt_constants.hpp`. Decision of AL1: the display and norm bases are built from their
  primaries and D65. The lab takes the sRGB matrix of colour-science, the rounded matrix of IEC 61966-2-1, whose
  white is 1.7e-4 away from D65; with it a neutral leaves the neutral axis by 1.7e-4, against stage 0 of the
  design.
- The host reference has no final clip to [0, h]. On the AL1 sweeps the clip of the lab changed no value, and the
  host reference stays inside [0, h] without it (test below). A clip would hide a NaN.
- `DrtOutputResolver`: the ALDRT branch (the primaries of the encoding space; the limiting space is not read) and
  `ResolveNodeMethod`, the method of the display transform without a precompute.
- `ProfileToneNeutralResponse` for ALDRT: the closed form tone curve; its inverse table is the closed form inverse
  below the peak, and 65504 (the top of the ACEScc domain) at the peak, the asymptote of the curve.
- Vulkan: 51 ALDRT words after the OpenCL words (`ALCEDO_VK_DRT_ALDRT_*`), packed for method ALDRT and zero for the
  other methods; `AldrtDisplayPixel` in `aldrt_display.slangh`; `DrtDisplayPixel` takes it for method 3 without
  the entry ACES gamut compression (ALDRT has its own reach stage). The kernel uses the GLSL exp2 and log2, power
  chains of multiplications, the precise `AlcedoSin`/`AlcedoCos` for the hue rotation, and the half angle of the
  log-ratio point from its coordinates (no atan2).
- Metal, OpenCL, CUDA: `DrtPostExecutor` checks `Ops::kImplementsAldrt` before any GPU start and throws
  `<prefix>: ALDRT is not implemented on <backend>.`. The Negative Scan pass runs inside the executor, so the check
  covers it when AL3 makes Negative Scan resolve as ALDRT.
- App: the method string `aldrt` in `ParseDrtMethod`, the panel projection, the profile curve method of an `odt`
  value, and the transfer item name, so that an `odt` history value of an ALDRT document replays.

**Primary success call chain**

```text
DrtNodeModel::FromJson -> DrtParamsModel::LoadJson (method aldrt, params.aldrt)
  -> ExecuteVulkanDrt -> DrtPostExecutor<VulkanDrtOps>::Execute -> VulkanDrtOps::BindDisplayParams
  -> DrtOutputResolver::ResolveNode -> aldrt::ResolveRuntime -> PackVulkanDrtParams (ALDRT words)
  -> drt_display_scene_rgba32f -> DrtDisplayPixel (method 3) -> AldrtDisplayPixel -> DrtDisplayEncoding
```

**Primary failure call chains**

```text
LoadJson with aldrt.contrast 5 -> ReadAldrt throws "DRT params: aldrt.contrast is 5, outside [0.8, 1.8]"
  before Mutate -> the model keeps its bytes and its revision
ExecuteOpenClDrt with method ALDRT -> DrtPostExecutor<OpenClDrtOps>::Execute
  -> ResolveNodeMethod == ALDRT -> "ExecuteOpenClDrt: ALDRT is not implemented on OpenCL." before any GPU start
  -> the device is not rendering; the next document renders
```

**Tests** (debug build `build/debug`, run directly; logs in `build/tmp/aldrt_al1/`)

| Test | Binary | Result |
| --- | --- | --- |
| `AldrtMidGreyRendersToMidGreyOut`, `AldrtSdrNeutralIsTheClosedFormMapOfTheHdrNeutral`, `AldrtNeutralStaysNeutral`, `AldrtOutputStaysInsideTheDisplayGamutAndBelowThePeak`, `AldrtLuminanceRisesWithExposureAtEachRangeEnd`, `AldrtOutputIsFiniteAtEachRangeEnd`, `InverseNeutralResponseIsTheInverseOfTheToneCurve`, `ResolveRuntimeRejectsADisplayWithoutRoomForMidGrey`, `HeadroomAndDisplayScaleFollowTheEotf` | `GpuDagModelGraphTest` (`AldrtRuntime.*`) | PASS |
| `AldrtValuesAtDefaultWriteNoJsonKey`, `EachAldrtValueWriteChangesOneJsonKeyAndReturnsToTheDefaultBytes`, `AnEqualAldrtValueChangesNothing`, `AldrtDocumentLoadsAndWritesTheSameBytes`, `AldrtRangeEndsRoundTripThroughJson`, `AldrtValueOutsideItsRangeIsRejected`, `MethodAldrtKeepsTheOtherFieldsOfTheDocument` | `GpuDagModelGraphTest` (`DrtAldrtModel.*`) | PASS |
| `ResolveFillsTheAldrtRuntimeInThePrimariesOfTheEncodingSpace`, `AldrtWithoutRoomForMidGreyFailsAndKeepsTheOutput`, `ResolveNodeMethodGivesTheMethodOfTheDisplayTransform` | `GpuDagModelGraphTest` (`DrtOutputResolver.*`) | PASS |
| `ExistingRootBytesStayAfterTheAldrtFields` | `PipelineDocumentCheckpointTest` | PASS |
| `ProfileToneNeutralResponseResolvesAldrt` | `ProfileToneReferenceTest` | PASS |
| `ParameterBlockHoldsTheResolvedAldrtTransform`, `ParameterBlockHoldsTheResolvedTransform` (ALDRT words zero, OpenCL bytes a prefix) | `VulkanDrtTest` | PASS |
| `AldrtKernelEqualsTheHostReferenceOnExposureHueAndPuritySweeps`: largest difference 5.8e-6 (Rec.709 sRGB) and 1.7e-5 (Rec.2020 ST 2084 1000 nits) of the peak, limit 2e-4 | `VulkanDrtTest` | PASS |
| `AldrtKernelEqualsTheHostReferenceAtEachRangeEnd` (14 range ends, both displays), `AldrtStableRenderPacksOnceAndCreatesNothing` | `VulkanDrtTest` | PASS |
| `OpenClDrtReportsThatAldrtIsNotImplemented` | `GpuDagOpenClDrtProductTest` | PASS |
| `CudaDrtReportsThatAldrtIsNotImplemented` | `GpuDagCudaDrtProductTest` | PASS |
| `MetalDrtReportsThatAldrtIsNotImplemented` | `MetalDrtTest` | Not run: no Metal device on the Windows development computer |
| `AldrtOdtHistoryValueReplaysToTheSameModelJson` | `EditorPanelProjectionTest` | PASS |

Caller suites: `GpuDagModelGraphTest` 232/232, `VulkanDrtTest` 26/26, `VulkanFilmPrintTest` 15/15 (0
validation messages in both Vulkan suites), `ProfileToneReferenceTest` 11/11 (1 skipped: user folder),
`GpuDagOpenClDrtProductTest` 34/34, `GpuDagCudaDrtProductTest` 125/125 (`CudaFilmGrainPostTest` stops in its
suite setup: the local film print resources have schema 12, not 11; unrelated), `EditorPanelProjectionTest` 16/16,
`PipelineDocumentCheckpointTest` 22/25: the 3 `Existing*Root*` tests that build a fresh default document fail on
the base revision as well (the HLS defaults, #553).

Command: `cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 8 --target <targets>`, then each
binary with `build/debug/vcpkg_installed/x64-windows/debug/bin` on `PATH`.

**Host reference against the lab.** A development harness (`build/tmp/aldrt_al1/compare_lab.py`, not a test)
rendered the AL1 sweep (41 stops, 36 hues, 8 chromas) with `aldrt::RenderPixel` and with the lab
`transform.render` (display bases from the primaries, as above), for the defaults and five range ends, on both
displays: largest difference 9.8e-8 (SDR) and 5.6e-7 (HDR), the rounding of the 7 values to float.

**Speed record** (`DrtDisplayBenchmark`, `win_release_test`, median of 200 timed dispatches after 20 untimed and
a discarded warm-up row; NVIDIA GeForce RTX 3080 Laptop GPU, driver 610.62, Vulkan 1.4.341; no compute job of the
user ran; CSV `build/tmp/aldrt_al1/drt_speed_release.csv`)

| Image | Encoding | ALDRT ms | OpenDRT ms | ACES 2.0 ms | ALDRT / OpenDRT |
| --- | --- | ---: | ---: | ---: | ---: |
| 2560 x 1707 | Rec.709 sRGB | 0.495 | 1.293 | 1.376 | 0.383 |
| 2560 x 1707 | Rec.2020 ST 2084 1000 | 0.758 | 1.574 | 1.667 | 0.481 |
| 3840 x 2560 | Rec.709 sRGB | 1.102 | 2.905 | 3.075 | 0.379 |
| 3840 x 2560 | Rec.2020 ST 2084 1000 | 1.708 | 3.545 | 3.754 | 0.482 |
| 6000 x 4000 | Rec.709 sRGB | 2.673 | 7.133 | 7.617 | 0.375 |
| 6000 x 4000 | Rec.2020 ST 2084 1000 | 4.197 | 8.782 | 9.275 | 0.478 |
| 8256 x 5504 | Rec.709 sRGB | 5.154 | 13.742 | 14.679 | 0.375 |
| 8256 x 5504 | Rec.2020 ST 2084 1000 | 8.172 | 17.252 | 19.034 | 0.474 |

**Lab deliverables.** L1 (a tagged revision with final defaults) does not exist: AL1 uses the defaults of
`70fbf11`, as section 2.2 states; a later lab default follows the risk row of section 10. L3: the kernel equals
the host reference (above), and the host reference equals the NumPy form to 5.6e-7. L4: the range study of AL1
(section 2.2).

**Not implemented in AL1:** step 10 (the M4 times with MoltenVK) waits for decision D1. The Metal error test is
written and not run.

**LOC:** about 2840 changed lines in 43 files. The ALDRT value object, its table of keys, defaults, and ranges, and
its JSON codec are the module `edit/graph/aldrt_params.{hpp,cpp}`, so that `drt_node_model.cpp` stays at 990
lines.

### AL2: free pairs of encoding space and EOTF

**Objective and deliverables.** Section 2.4 for ALDRT and ACES 2.0: catalog, resolver, viewport, export.

**Inputs and prerequisites.** AL1; lab item L2 for the HDR rows.

**Modules, files, and APIs**

- `app/editor_parameter_catalog.cpp`: remove the three lists, `OdtEotfOptions(space)`, and
  `encoding_eotf_by_space`; `OdtConstrain` keeps the Film Print rule; the Peak Luminance rule by EOTF class.
- `edit/runtime/drt/drt_output_resolver.cpp`, `aldrt_runtime.cpp`: `h` and the reference white by EOTF.
- `io/image/export_icc_profile_resolver.cpp`: `BuildDisplayIccProfile(const ExportColorProfileConfig&) ->
  std::vector<uint8_t>` (LittleCMS) for a pair with no file; an empty result is an export error in
  `image_writer.cpp:271` and `ultra_hdr_writer.cpp:163`.
- `include/edit/runtime/drt_display.hpp`, the frame presenters, `ui/edit_viewer/color_manager.mm`: audit of each
  pair in the viewport colour management; a pair that a presenter cannot show is an error with its name.
- `EditorDisplayTransformPanel.qml`: the single EOTF list and the Peak Luminance rule.
- `ui/alcedo_main/automation/commands/editor_commands.cpp`: the catalog output.

**Implementation steps**

1. Audit the ACES 2.0 precompute with each of the 24 pairs. Correct a rejected pair in the precompute.
2. Remove the pair lists. Result: an `odt` write with Rec.709 and ST 2084 is accepted.
3. Add the profile builder and the export error.
4. Audit the viewport for each pair on Windows (display ICC path) and macOS (EDR path).

**Primary failure call chain:** export of Rec.2020 with Gamma 2.2 -> `ResolveIccProfileBytes` -> the builder
fails -> `ImageWriter` returns the error `No ICC profile for rec2020 / gamma_2_2` -> the export queue shows it.
No file is written.

**Tests and evidence**

- `EachEncodingSpaceResolvesWithEachEotfForAldrtAndAces` (24 pairs, 2 methods).
- `OdtWriteAcceptsRec709WithSt2084`, `CatalogListsOneEotfListForAllSpaces`,
  `EotfListIsEqualForEachEncodingSpace` (panel).
- `BuiltIccProfileHasThePrimariesAndTheCurveOfItsPair` (read back with LittleCMS; 14 built pairs),
  `BundledIccProfileBytesStayForTheirPairs`, `HdrPairProfileHasTheCicpTag`.
- `ExportWithNoProfileForItsPairFails`, `PeakLuminanceIsNotReadForAnSdrEotf`.

**Exit criteria**

- [x] The named tests pass.
- [x] The record lists the viewport result of each pair on each platform, with unavailable displays named.

**Expected diff:** 900 to 1400 lines.

##### Phase AL2 completion record (2026-12-03)

**Status:** complete. Each of the 3 encoding spaces is valid with each of the 8 EOTFs for ALDRT, ACES
2.0, and (until AL5) OpenDRT; each pair exports with an ICC profile; Peak Luminance follows the EOTF class.
The HDR review of lab item L2 is the manual check of the user (section 9) and is not part of this record.

Source revision and branch: `feature/aldrt-al2-encoding-pairs` on `feature/aldrt-al1-vulkan` (#1358).

**Implemented behavior**

- `ColorUtils::IsHdrDisplayEotf` (ST 2084, HLG, Linear) and `RenderedPeakLuminance`: the single EOTF class of
  section 2.4 for the host code. `aldrt_runtime.cpp` uses it in place of its own SDR test.
- `DrtOutputResolver::Resolve`: an SDR EOTF renders for 100 nits for each method, so the stored value of the
  disabled control is not read (`peak_luminance_` of the result is 100); the positive-peak check applies to
  an HDR EOTF only. ACES 2.0 HLG takes `ref_lum / 1000` as its display scale (#1359).
- Catalog: one list `encoding_eotf` of 8 values (SDR first: sRGB, Gamma 2.2, BT.1886, Gamma 2.6, Gamma 1.8;
  then ST 2084, HLG, Linear). `OdtEotfOptions(space)` and `encoding_eotf_by_space` are removed;
  `OdtEotfReadsPeakLuminance` and the `editor.catalog` key `peak_luminance_eotfs` replace them.
  `OdtConstrain`: a write that changes `peak_luminance` with an SDR EOTF is rejected
  (`odt.peak_luminance needs encoding_eotf st2084, hlg, or linear; encoding_eotf is <eotf>`); the film
  print keeps Rec.709 and accepts each SDR EOTF, and a write of an HDR EOTF with it is rejected
  (`odt.encoding_eotf must be an SDR EOTF with method film_print`).
- Panel: the EOTF list is the catalog list for each space; a space change keeps the EOTF. Peak Luminance is
  enabled for an HDR EOTF only (`peakLuminanceRead`, adapter `odtEotfReadsPeakLuminance`) and keeps its
  stored value; each write carries it. `zh_CN.ts`: "Gamma 1.8", "Linear" (edited by hand).
- Automation: the catalog schema has `peak_luminance_eotfs`; `scripts/automation/generate_cli_reference.py`
  writes one line for it. The `alcedo-cli` documents of the skills repository are regenerated with AL3.
- Export: `ExportIccProfileResolver::BuildDisplayIccProfile` writes an ICC v4.4 `mntr` matrix and curve profile
  with LittleCMS: the primaries and white of the space, the decode curve of the EOTF (parametric for the
  power curves and sRGB, 4096 entries for ST 2084 and HLG with the 1.2 system gamma, as the bundled
  files), and the `cicp` tag for ST 2084 and HLG. `ResolveIccProfileBytes`: macOS named space, then the
  bundled file of the pair (a bundled pair whose file cannot be read is an error), then the built profile.
  A failure throws `No ICC profile for <space> / <eotf>: <reason>`; the writers no longer skip an empty
  profile, so no untagged file is written.
- Ultra HDR: the SDR base image declares the sRGB curve of its pixels (before: Gamma 2.2, and no profile
  for Rec.2020) and carries the built profile of its space, because libultrahdr reads the gamut from the
  colorants (tolerance 0.001) and rejects the colorants of the bundled Display P3 profile (#1360).
- macOS viewport (`color_manager.mm`): a pair without an exact named color space takes the export profile,
  which now exists for each pair; a resolver error is logged and the layer keeps the closest named space,
  as before.

**Decisions of AL2**

- OpenDRT resolves each pair until AL5 archives it: its display gamut follows the space and its tone intent
  (surround, display EOTF id) follows the EOTF; Gamma 1.8 takes the intent of Gamma 2.2, Linear takes id 0
  with display light 1.0 at 100 nits (`ts_dsc` 1), as ACES 2.0 and ALDRT. Reason: the default method is
  OpenDRT until AL4, and the single EOTF list of the panel would otherwise give documents that fail to
  render between AL2 and AL4. The new code reads no OpenDRT source for ALDRT (section 1).
- Built pairs: 16 of the 24, not 14. The 8 bundled pairs are Rec.709 BT.1886, Gamma 2.2, sRGB; P3-D65
  Gamma 2.2, ST 2084, sRGB; Rec.2020 ST 2084, HLG.
- The failure chain of this section named Rec.2020 with Gamma 2.2; that pair builds. Each of the 24 pairs
  has a profile. The resolver fails for an HDR EOTF with an export space that has no `cicp` primaries code
  (for example P3-D60 with ST 2084), and the image writer rejects an HDR EOTF outside Ultra HDR before the
  profile. `ExportWithNoProfileForItsPairFails` therefore tests the resolver.
- Peak Luminance rule of `OdtConstrain`: a write is rejected, not silently kept, when it changes the peak
  with an SDR EOTF; the panel never writes such a change (the control is disabled).

**Primary success call chain**

```text
panel EOTF select (Rec.709, ST 2084) -> EditorDisplayTransformPanel.buildOdtParams
  -> EditorParameterCatalog::UiStateToModelJson -> ParseEditorParameterWrite -> DrtParamsModel
  -> DrtOutputResolver::Resolve (HDR class: peak read; ACES scale ref_lum, ALDRT 203)
  -> Vulkan DRT pass -> viewport
export -> ExportService::EnqueueExportTask (ExportColorProfileFromDrt) -> ImageWriter::WriteImageToPath
  -> ApplyExportColorProfile -> ExportIccProfileResolver::ResolveIccProfileBytes
  -> bundled file, or BuildDisplayIccProfile (primaries, curve, cicp) -> ICCProfile attribute
```

**Primary failure call chain**

```text
export with P3-D60 / ST 2084 -> ResolveIccProfileBytes -> BuildDisplayIccProfile -> WriteCicpTag throws
  -> "No ICC profile for p3_d60 / st2084: the encoding space has no cicp colour primaries code"
  -> ImageWriter throws before ImageOutput::create -> ExportService result failed; no file
editor.set odt {encoding_eotf: gamma_2_6, peak_luminance: 600} -> OdtConstrain -> range error;
  no history commit
```

**Viewport audit (step 4)**

| Pairs | Windows (display ICC path) | macOS (EDR path) |
| --- | --- | --- |
| 5 SDR EOTFs and Linear, each space (18) | Converted to the monitor profile by the LittleCMS table of the pair (`EachSdrAndLinearEncodingPairHasAViewportDisplayTable`) | sRGB on Rec.709 and P3-D65: named space; each other pair: the export profile of the pair (bundled or built); Linear: the named linear space of the space. Code audit; not run (no Mac GUI run in this phase) |
| ST 2084 and HLG, each space (6) | No conversion: the behavior of before, decision D5 of the Windows display ICC plan; the same for the new pairs Rec.709 and P3-D65 HLG and Rec.709 ST 2084 | Named PQ and HLG spaces of each of the 3 spaces with EDR metadata. Code audit; not run |

No pair is unshowable, so no presenter error was added. Unavailable: an HDR display on the development
computer (Windows HDR presentation is not part of this plan), and the Mac.

**Tests** (debug build `build/debug`, run directly; logs in `build/tmp/aldrt_al2/`)

| Test | Binary | Result |
| --- | --- | --- |
| `EachEncodingSpaceResolvesWithEachEotfForAldrtAndAces`, `EachEncodingSpaceResolvesWithEachEotfForOpenDrt`, `PeakLuminanceIsNotReadForAnSdrEotf`, `HlgDisplayScaleIsTheSt2084ScaleOverTheHlgReferencePeak`, `DrtOutputResolverRejectsNonPositivePeakLuminance` (HDR EOTF) | `GpuDagModelGraphTest` (`DrtOutputResolver.*`) | PASS |
| `OdtWriteAcceptsRec709WithSt2084`, `CatalogListsOneEotfListForAllSpaces`, `PeakLuminanceWriteWithAnSdrEotfIsRejected`, `InvalidEotfOrSpaceIsRejectedWithValidList`, `FilmPrintRejectsAnotherOutputAndFieldsOfOtherMethods` | `EditorParameterCatalogTest` | PASS |
| `EachEncodingPairResolvesToAnRgbDisplayProfile` (24), `BuiltIccProfileHasThePrimariesAndTheCurveOfItsPair` (16), `BundledIccProfileBytesStayForTheirPairs` (8), `HdrPairProfileHasTheCicpTag`, `ExportWithNoProfileForItsPairFails` | `ExportIccProfileResolverTest` | PASS |
| `ExportedJpegEmbedsTheProfileOfAPairWithNoBundledFile`, `UltraHdrBaseImageProfileHasTheSrgbCurveOfItsPixels` (3 spaces, ST 2084 and HLG) | `ImageWriterTest` | PASS |
| `EotfListIsEqualForEachEncodingSpace`, `PeakLuminanceIsEnabledForAnHdrEotfOnly` | `EditorDisplayTransformSnapshotQmlTest` | PASS |
| `EachSdrAndLinearEncodingPairHasAViewportDisplayTable` | `DisplayColorTransformTest` | PASS |
| `FailedRenderOfCommitAnswersWithoutWaitingForTimeout` (now fails the render with method ALDRT on OpenCL) | `AutomationGuiSessionTest` | PASS |

Suite totals: `GpuDagModelGraphTest` 235/235, `EditorParameterCatalogTest` 55/55,
`ExportIccProfileResolverTest` 8/8, `ImageWriterTest` 33/33,
`EditorDisplayTransformSnapshotQmlTest` 39/39, `DisplayColorTransformTest` 11/11, `EditorPanelProjectionTest` 16/16,
`AutomationGuiSessionTest` 9/9 (OpenCL).

Command: `cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 8 --target <targets>`, then each
binary with `build/debug/vcpkg_installed/x64-windows/debug/bin` on `PATH`.

**Issues found:** #1359 (ACES 2.0 HLG clipped at 100 nits) and #1360 (Ultra HDR base profile), both fixed here.

**LOC:** about 1010 added and 310 removed lines in 28 files, tests included.

### AL3: sliders and Negative Scan

**Objective and deliverables.** Section 2.5: 7 editor fields with catalog entries, typed writes, history rows,
transfer, the panel section "ALDRT", translations, and automation. Negative Scan resolves as ALDRT with the
ALDRT values and the encoding of the document. The method entry "OpenDRT" stays in the list until AL4, and
ALDRT is selectable beside it.

**Modules, files, and APIs**

- `include/app/editor_adjustment_pipeline.hpp`, `app/editor_adjustment_pipeline.cpp`: 7 values of
  `EditorAdjustmentField` (`AldrtContrast` to `AldrtGamutHueFlow`) and their keys.
- `app/editor_parameter_catalog.cpp`: 7 scalar entries on page `display`, as the entry of `diffusion` (`:1592`);
  a Negative Scan write carries the encoding fields only (`:881-893`).
- `app/editor_parameter_write.cpp:240-262`, `app/editor_parameter_write_parse.cpp`: one branch that maps the
  field to `AldrtField` and calls `ApplyAldrtValue`.
- `app/editor_pipeline_command_service.cpp:160-182,450`, `app/editor_adjustment_context.cpp:238-321`: read-back
  and DRT target routing.
- `app/editor_panel_projection.cpp:373,559`: `EditorPanelOdtValue` gets the 7 values.
- `app/document_transfer_planner.cpp:257`, `app/adjustment_transfer_catalog.cpp:247`: 7 rows.
- `app/editor_history_commit_presentation.cpp:670`: the labels of section 2.2.
- `ui/alcedo_main/qml/EditorDisplayTransformPanel.qml`: the section "ALDRT" with 7 `EditorAdjustmentValueModel`
  rows, each with its own `fieldKey`; the method entry "ALDRT"; the section with Negative Scan.
- `ui/alcedo_main/album_backend/editor_panel_presentation.cpp:126-165`: the snapshot map.
- `ui/alcedo_main/automation/commands/editor_commands.cpp:305-340,490-590`.
- `ui/alcedo_main/i18n/alcedo_main_zh_CN.ts`, `alcedo_main_en.ts`: edited by hand.
- `edit/runtime/drt/drt_output_resolver.cpp:202-209`: Negative Scan switches to `ALDRT`.
- `edit/runtime/vulkan/shader/film_print_scan.slang`, `vulkan_film_print_pass.cpp:743-752`: the ALDRT block at
  `kScanDrtOffset`.
- `docs/roadmap/alcedo_studio/edit/film_print_drt_plan.md`, section 3.4, and
  `film_simulation/film_simulation_explained.md`.
- The `alcedo-cli` documents of the skills repository: a separate pull request there.

**Data rules and invariants**

- One table `kAldrtFields` (field, `AldrtField`, key, label, range, step) is the single source of the 7 rows for
  the catalog, the parse, the transfer, and the labels.
- The `alcedo-qml-ui` skill; `loadFromSnapshot` of the panel restores the 7 sliders; no explanatory text in the
  panel.
- The input of the Negative Scan display step is linear AP1 with 0.18 as mid grey, as before.

**Primary success call chain:** `IEditorAdjustmentSubmitter` write `aldrt_purity` 1.4 ->
`ParseEditorParameterWrite` -> `DrtParamsModel::ApplyAldrtValue` -> history commit with field `aldrt_purity`,
before 1.28, after 1.4 -> Undo applies 1.28 through the same parse.

**Primary failure call chain:** write `aldrt_purity` 9 -> the parse returns the range error -> no history
commit; the model value stays.

**Tests and evidence**

- `tests/app/`: `EachAldrtFieldWriteChangesOneJsonKey`, `AldrtFieldWriteMakesOneHistoryRowWithItsLabel`,
  `UndoOfAnAldrtFieldRestoresTheEarlierValueAndTheDocumentBytes`,
  `AldrtFieldValueOutsideItsRangeIsRejectedAndTheModelStays`, `TransferPlanWritesOnlyTheAldrtFieldsThatDiffer`,
  `CatalogHasTheSevenAldrtFieldsWithRangesAndDefaults`.
- `tests/ui/editor_display_transform_snapshot_qml_test.cpp`: `AldrtSlidersSubmitTheirOwnFieldKeys`,
  `SnapshotRestoresTheSevenAldrtValues`. QML tests can pass with no assertion (#526): each test asserts through
  the C++ submitter double.
- `tests/automation/automation_editor_e2e_test.cpp`: `AutomationWritesAnAldrtFieldAndReadsItBack`.
- `tests/edit/runtime/vulkan_film_print_test.cpp`, `drt_output_resolver_test.cpp`:
  `NegativeScanResolvesAsAldrtWithTheDocumentEncoding`, `NegativeScanMidGreyEqualsTheAldrtMidGrey` (a frame
  whose scan result is 0.18 renders to the ALDRT value of 0.18),
  `NegativeScanAldrtSliderChangesTheScanRendering`, `NegativeScanOnOpenClReportsThatAldrtIsNotImplemented`.
- Manual check by the user: slider drag, history rows, reset, the look on the sample RAW files, and Negative
  Scan on the sample negatives.

**Exit criteria**

- [x] The named tests pass (Metal not run; see the AL3 completion record).
- [ ] The user accepts the panel and the look of Negative Scan.

**Expected diff:** 2500 to 3900 lines.

##### Phase AL3 completion record (2026-12-03)

**Status:** complete. The 7 ALDRT values are 7 editor fields, each with its own history row, catalog entry,
typed write, transfer change, panel slider, translation, and automation field. Negative Scan resolves as ALDRT
with the ALDRT values and the encoding of the document, and shows the section "ALDRT" after "Scanner". The
acceptance of the panel and of the Negative Scan look is the manual check of the user and is not part of this
record.

Source revision and branch: `feature/aldrt-al3-sliders` on `feature/aldrt-al2-encoding-pairs`.

**Implemented behavior**

- `include/app/editor_aldrt_fields.hpp`: the table `kAldrtFields` (field key, `EditorAdjustmentField`,
  `AldrtField`, label, slider step, decimals) and its lookups. The range and the default come from
  `kAldrtFieldSpecs` of `edit/graph`, so each value has one owner.
- `EditorAdjustmentField` `AldrtContrast` to `AldrtGamutHueFlow` with the keys `aldrt_contrast`,
  `aldrt_mid_grey`, `aldrt_purity`, `aldrt_rolloff`, `aldrt_coupling`, `aldrt_hue_flow`,
  `aldrt_gamut_hue_flow`.
- Catalog: 7 scalar entries on page `display` (identity conversion; range and default of the spec, rounded to
  the decimals of the slider). The method list is `aces_2_0`, `open_drt`, `film_print`, `aldrt`.
  `OdtUiToModel`: method `aldrt` and Negative Scan write the method and the encoding only; an OpenDRT key
  (`look_preset`, `tonescale_preset`, `creative_white`, the detailed values) needs method `open_drt`
  (`odt.<key> needs method open_drt`).
- Parse and write: `ParseEditorParameterWrite` reads the value under the model key of the field and checks it
  with `CheckAldrtFieldValue` (`aldrt.purity is 9, outside [0.5, 2]`); `ApplyEditorParameterWrite` calls
  `DrtParamsModel::ApplyAldrtValue`. The read-back (the before and after value of the history row) is
  `{<model key>: AldrtFieldValue(...)}`. The target is always the document DRT node, as for `diffusion` and
  `film_format`.
- Panel projection: 7 scalar adapters on page `display`; history labels and the monitor icon; the summary
  formats before and after with the decimals of the field (`1.28 → 1.40`).
- Transfer: `DocumentTransferPlanner` splits the DRT package into the 7 field changes; only a value that
  differs from the target gives a change.
- `DrtOutputResolver`: Negative Scan resolves as `ODTMethod::ALDRT`. The Vulkan scan kernel calls
  `DrtDisplayPixel` with method ALDRT on the ALDRT block of `FilmScanDeviceData`. A change of an ALDRT value
  changes the DRT revision only: the film canvases and the prescan stay.
- `DrtPostExecutor`: Metal, OpenCL, and CUDA report `ALDRT is not implemented on <backend>.` for Negative Scan.
  The test output `film_scan_linear_output` reads no display transform, so it skips the check; the
  reference-backend and lab comparisons of the scan stages stay on each backend.
- Panel: 7 `EditorAdjustmentValueModel` rows with their own `fieldKey`, the section "ALDRT" (method ALDRT, and
  Negative Scan after "Scanner"); the OpenDRT section of Negative Scan and its info text are removed; the
  limiting space shows for ACES 2.0 only. `alcedo_main_zh_CN.ts` edited by hand.
- Automation: `editor.set` of an ALDRT field and `editor.get` read it back; a value outside the range answers
  `-32602` (`aldrt_purity must be in [0.5, 2]`). The `alcedo-cli` documents of the skills repository
  (`editor_catalog.json`, `editor_fields.md`, `film.md`) are updated in a pull request there.
- Documents: `AGENTS.md`, `film_print_drt_plan.md` section 3.4, and `film_simulation_explained.md`.

**Decisions of AL3**

- Method list: ALDRT is the last entry in AL3, so the stored indices of the panel and of the tests stay; AL4
  orders the list.
- Projection: 7 scalar adapters, not 7 more values in `EditorPanelOdtValue`, so a settled write updates only
  the projection of its own field.
- Transfer catalog: one item "Display Transform", as for `diffusion` and `film_format`; the planner splits it.
  `adjustment_transfer_catalog.cpp` is unchanged.
- No section reset: no section of a panel has one, and the session has no group commit of several QML field
  writes. Each slider has the double-click reset of one field. Issue #1363 proposes the section reset.
- `alcedo_main_en.ts` is not edited: it has no entry for the strings of AL1 and AL2 either, and an empty
  translation shows the source.
- Test placement: the history, Undo, and range tests are in `EditorSessionHistoryPortTest`
  (`tests/edit/history/`), which owns the history commit; `NegativeScanOnOpenClReportsThatAldrtIsNotImplemented`
  has the siblings `NegativeScanOnCudaReportsThatAldrtIsNotImplemented` and
  `NegativeScanOnMetalReportsThatAldrtIsNotImplemented`.
- Vulkan comparisons of Negative Scan: the reference backend compares linear AP1, and the Vulkan display is
  compared with the host `aldrt::RenderPixel` of the Vulkan linear AP1 (largest 1.4e-5 of the peak, HDR).
  The point row of linear AP1 has its own tolerance (largest 5e-4, rms 1e-5): the point at input level 6 and
  chroma 1.5 differs from CUDA by 2.5e-4 at 0.32 with the scan contrast 1.3; the image plane keeps 1e-4.

**Primary success call chain**

```text
slider "Purity" release -> EditorAdjustmentValueModel (fieldKey aldrt_purity) -> IEditorAdjustmentSubmitter
  -> EditorPipelineCommandService -> CompleteCurrentPanelParameterTarget (document DRT node)
  -> ParseEditorParameterWrite -> CheckAldrtFieldValue -> ApplyEditorParameterWrite
  -> DrtParamsModel::ApplyAldrtValue (DrtDirty::Aldrt, Revision + 1)
  -> history commit: field aldrt_purity, before {purity: 1.28}, after {purity: 1.4}, label "Purity"
  -> runtime: DRT revision changed -> Vulkan DRT block repacked -> display pass only -> viewport
Undo -> history row before value -> the same parse and write -> purity 1.28, document bytes of before
Negative Scan -> DrtOutputResolver::ToDisplayMethod (ALDRT) -> film_print_scan.slang ScanDisplayKernel
  -> DrtDisplayPixel (method ALDRT, encoding of the document) -> viewport
```

**Primary failure call chain**

```text
editor.set aldrt_purity 9 -> catalog range check -> -32602 "aldrt_purity must be in [0.5, 2]"
session write {purity: 9} -> ParseEditorParameterWrite -> CheckAldrtFieldValue throws
  "aldrt.purity is 9, outside [0.5, 2]" -> no history commit; the model keeps 1.28
Negative Scan on OpenCL, CUDA, or Metal -> DrtPostExecutor -> "ALDRT is not implemented on <backend>."
  -> the render fails with this error (section 2.6); no other method renders in its place
```

**Tests** (debug build `build/debug`, run directly; logs in `build/tmp/aldrt_al3/`)

| Test | Binary | Result |
| --- | --- | --- |
| `EachAldrtFieldWriteChangesOneJsonKey` | `EditorPipelineCommandServiceTest` | PASS |
| `AldrtFieldWriteMakesOneHistoryRowWithItsLabel`, `UndoOfAnAldrtFieldRestoresTheEarlierValueAndTheDocumentBytes`, `AldrtFieldValueOutsideItsRangeIsRejectedAndTheModelStays` | `EditorSessionHistoryPortTest` | PASS |
| `TransferPlanWritesOnlyTheAldrtFieldsThatDiffer` | `DocumentTransferTest` | PASS |
| `CatalogHasTheSevenAldrtFieldsWithRangesAndDefaults`, `NegativeScanWritesTheEncodingOfThePanelAndNoOpenDrtSettings` | `EditorParameterCatalogTest` | PASS |
| `AldrtSlidersSubmitTheirOwnFieldKeys`, `SnapshotRestoresTheSevenAldrtValues`, `NegativeScanShowsItsSettingsAndTheAldrtSection` | `EditorDisplayTransformSnapshotQmlTest` | PASS (no QTRY timeout in the log) |
| `AutomationWritesAnAldrtFieldAndReadsItBack` | `AutomationEditorE2ETest` | PASS |
| `NegativeScanResolvesAsAldrtWithTheDocumentEncoding`, `RuntimeInvalidation.ScanPrescanFollowsTheAmountsAndTheScannerAndNoRenderingSetting` (an ALDRT value) | `GpuDagModelGraphTest` | PASS |
| `NegativeScanMidGreyEqualsTheAldrtMidGrey` (scan grey 0.1829; display 1.4% above Mid Grey 0.10, 1.5% above 0.14), `NegativeScanAldrtSliderChangesTheScanRendering` (display change 0.18, 0.12, 0.12; linear 0; canvas rebuild 0) | `VulkanFilmPrintTest` | PASS, Vulkan validation on, 0 messages |
| `NegativeScanOnOpenClReportsThatAldrtIsNotImplemented` | `GpuDagOpenClDrtProductTest`, `GpuDagOpenClGradeTest` | PASS |
| `NegativeScanOnCudaReportsThatAldrtIsNotImplemented` | `GpuDagCudaDrtProductTest` | PASS |
| `NegativeScanOnMetalReportsThatAldrtIsNotImplemented` and the Metal scan stages | `metal_film_print_test.cpp` | Not run: no Mac in this phase |

Suite totals: `EditorPipelineCommandServiceTest` 25/25, `EditorPanelProjectionTest` 16/16,
`EditorParameterCatalogTest` 56/56, `EditorDisplayTransformSnapshotQmlTest` 41/41, `GpuDagModelGraphTest`
236/236, `VulkanFilmPrintTest` 17/17, `GpuDagOpenClGradeTest` (`OpenClFilmPrintFixture.*`) 29/29,
`GpuDagCudaDrtProductTest` (`CudaFilmPrintFixture.*`) 28/28, `AutomationEditorCommandsTest` 9/9,
`AutomationEditorE2ETest` 18/18. Failures that this phase does not cause:
`EditorSessionHistoryPortTest` 141/142 (`CheckoutAndPasteHashesAreUnchanged`, #555), `DocumentTransferTest`
37/38 (`TransferPackageCarriesOnlyOwnedDevelopKeysAndNoCaches`, #554), `GpuDagOpenClDrtProductTest` 34/35
(`OpenClDrtParameterBytesMatchStoredExpectedBytes`: the stored ACES 2.0 HLG bytes predate AL2, #1362),
`VulkanFilmGrainTest` 21/22 and `GpuDagRawInputTest` `FilmGrainPlanLabTest` (local film resources of schema
12). `AutomationReferenceDocsTest` fails until the skills pull request lands.

Command: `cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 8 --target <targets>`, then each
binary with `build/debug/vcpkg_installed/x64-windows/debug/bin` on `PATH`, the GPU binaries one at a time.

**Issues found:** #1362 (stored ACES 2.0 HLG parameter bytes), #1363 (section reset as one history group).

**LOC:** about 1310 added and 290 removed lines in 42 files; tests and documents 850 and 200 of them.

### AL4: stored OpenDRT documents and the default

**Objective and deliverables.** Section 2.3. A new RAW document and a new scene-linear raster document have
method ALDRT. The method list has ALDRT, ACES 2.0, Film Print. With decision D1, the default backend of macOS is
Vulkan. The phase lands on `main` in one operation (one pull request or one GitHub stack), so `main` has no
state in which a new document gets a method that reads as another method.

**Inputs and prerequisites.** AL3; decision D1; the speed record of AL1 on the M4.

**Modules, files, and APIs**

- `drt_node_model.{hpp,cpp}`: `stored_open_drt_json`; the read and write rules; `MethodFromString` reads
  `open_drt` as `Aldrt`; `DrtPayload::method = DrtMethod::Aldrt` (`:119`).
- `app/editor_parameter_write_parse.cpp:861`: `ParseDrtUpdate` carries the stored object;
  `ParseDetailedDrtParameters` (`:748`) is not called for a value that reads as ALDRT.
- `app/document_transfer_planner.cpp`, `app/preset_file.cpp`: rule 7.
- `app/raw_import_look_settings.cpp`, `raw_import_look_settings_model.{hpp,cpp}`,
  `RawImportLookSettingsSection.qml`: `open_drt` reads as `aldrt`; the list "OpenDRT look" removed.
- `include/ui/alcedo_main/album_backend/editor_behavior_preferences.hpp:43,72`: remembered film print JSON.
- `app/thumbnail_service.cpp`: rule 8.
- `include/edit/graph/pipeline_document.hpp:199-241`, `pipeline_document.cpp:448-544`:
  `kDefaultPipelineDrtMethod = DrtMethod::Aldrt`; `RawImportLook` without `open_drt_look_preset`;
  `RawImportOpenDrtLookPresets()` removed.
- `EditorDisplayTransformPanel.qml`: the entry and the section "OpenDRT" removed.
- macOS (D1): the backend default and the Settings list of `app/` and `ui/alcedo_main/` (the owners of VK24),
  the label `Metal (Deprecated)`, Metal as the start fallback; `AGENTS.md`; `vulkan_compute_backend_plan.md`
  (rows A and B, the platform table).
- Tests: each test that renders a default RAW document on a backend without ALDRT.

**Implementation steps**

1. Verify the inference of section 4 on the thumbnail cache key. Select the owner operation for rule 8 and record
   it here.
2. Add the member and the JSON rules. Result: each expected serialized file with `open_drt` decodes as ALDRT and
   encodes to its bytes.
3. Change the parse of history values and the transfer rules.
4. Add a stored project of version 0.3.8 with OpenDRT documents (an Arriba look, a custom tonescale, an HDR
   encoding, and history rows of field `odt`) to `tests/resources/compat/`.
5. Change the macOS default backend.
6. List the tests that render the default RAW document through `TestDefault`, OpenCL, CUDA, or Metal. Record the
   list in the phase issue before the change.
7. For each test: pass the Vulkan backend when the test checks the pipeline, or set ACES 2.0 when the test
   checks a stage in front of the DRT. A test that compares stored pixels of the DRT loses that comparison and
   keeps its other assertions.
8. Change the defaults and the lists.

**Primary success call chain:** project open -> `TryDecodeRootState` -> `DrtParamsModel::LoadJson` (method
`Aldrt`, stored object kept) -> `ComputeRootId` equals the stored id -> render with the default ALDRT values and
the stored encoding.

**Primary failure call chain:** a history value of field `odt` with an invalid `peak_luminance` -> the parse
returns the error of today; the reinterpretation adds no new failure.

**Tests and evidence**

- `StoredOpenDrtRootDecodesAsAldrtAndKeepsItsRootId`, `StoredOpenDrtDocumentKeepsEncodingSpaceEotfAndPeak`.
- `StoredOpenDrtParametersDoNotChangeTheResolvedTransform`: two documents that differ only in `open_drt` resolve
  to equal `TO_OUTPUT_Params`.
- `FirstOdtWriteRemovesTheStoredObjectAndUndoRestoresIt`, `AldrtSliderWriteKeepsTheStoredObject`,
  `UndoAndRedoAcrossStoredOdtHistoryRowsKeepTheDocumentBytes`.
- `PresetOfBeforeAppliesAsAldrtWithDefaultValues`, `ImportLookOpenDrtReadsAsAldrt`,
  `ThumbnailOfAStoredOpenDrtDocumentIsRenderedAgain`.
- `DefaultPipelineDocumentHasAldrtAndLensCorrectionOff`, `SceneLinearRasterDocumentHasAldrt`,
  `DisplayReferredRasterDocumentKeepsAces20`, `MethodListHasAldrtAcesAndFilmPrint`.
- `MacDefaultBackendIsVulkanAndTheStartFallbackIsMetal`; on the Mac, the editor opens a RAW file on Vulkan and
  the first frame shows.
- The record has the list of step 6 with the selected change of each test.

**Exit criteria**

- [x] The named tests pass (on Windows; the macOS test is for the Mac).
- [x] The 0.3.8 project opens with each root id valid.
- [ ] The user confirms the macOS start.

**Expected diff:** 2200 to 3900 lines.

##### Phase AL4 completion record (2026-12-03)

**Status:** complete on Windows. A stored `open_drt` document reads as ALDRT in each reader, keeps its encoding
fields, its bytes, and its root id, and renders with the default ALDRT values. A new RAW document and a new
scene-linear raster document have method ALDRT; the method list is ALDRT, ACES 2.0, Film Print. macOS starts on
Vulkan every session (decision D1). The macOS start and the Metal test files are not run in this phase (no Mac);
the exit criterion "the user confirms the macOS start" stays open for the user.

Source revision and branch: `feature/aldrt-al4-default` on `feature/aldrt-al3-sliders`.

**Step 1: the thumbnail cache key (section 4).** The inference is true: the disk cache key of
`ThumbnailService::BuildDiskCacheKey` is the project, the element, the resolution, the committed history label
(`CommittedHistoryLabel`), and `kDiskCacheSchemaVersion`; no part of it changes with the rendering code. The
history label of a stored OpenDRT document does not change in AL4 (rule 4), so the owner operation of rule 8 is
the cache schema of `ThumbnailService`: `kDiskCacheSchemaVersion` 3 to 4. An entry of schema 3 does not serve; the
first request of the new version renders and stores an entry of schema 4. The memory cache is per process.

**Implemented behavior**

- `DrtPayload::stored_open_drt_json` (`std::optional<nlohmann::json>`), documented at its definition (purpose,
  owner, lifetime, no reads). `DrtPayload::method` defaults to `Aldrt`. `MethodFromString` reads `aces_2_0` and
  `film_print` as themselves and every other string (`open_drt`, `aldrt`, missing, unknown) as `Aldrt`.
  `LoadJson` keeps the object `open_drt` verbatim and reads no OpenDRT value into the payload.
  `OutputTransformJson` writes the method string `open_drt` for `Aldrt` with a stored object, `aldrt` without
  one, and the stored object unchanged under `open_drt`. nlohmann's `dump` is canonical (sorted keys, shortest
  round-trip doubles), so a stored document serializes to its bytes.
- `DrtParameterUpdate::stored_open_drt_json` (`std::optional<std::optional<json>>`: keep, set, or remove) and
  the dirty bit `DrtDirty::StoredOpenDrt`. `ParseDrtUpdate` sets it from each `odt` value: the object of the
  value, or none. An ALDRT slider write does not set it (rule 6). `ParseDetailedDrtParameters` and
  `DetailedToJson` / `DetailedFromJson` are removed: their only input was the OpenDRT object, which is now kept
  verbatim.
- `DocumentTransferPlanner`: the DRT package of before loads as ALDRT, and its stored object is removed before
  the `odt` change, so a package or preset of before writes `aldrt` and the encoding fields (rule 7). A preset
  file applies through the planner; `preset_file.cpp` is unchanged.
- Catalog and panel: method options `aldrt` (ALDRT, the default), `aces_2_0`, `film_print`. The OpenDRT
  options (`look_preset`, `tonescale_preset`, `creative_white`), their projection, the panel section "OpenDRT",
  and the snapshot keys are removed. `OdtModelToUi` shows each method other than ACES 2.0 and Film Print as
  `aldrt`. The remembered film print JSON (`EditorBehaviorPreferences`) writes method `film_print` through the
  catalog and needs no change.
- Import look: `RawImportLook::open_drt_look_preset`, `RawImportOpenDrtLookPresets()`, the setting
  `openDrtLookPreset`, and the row "OpenDRT Look" are removed. A stored `import/look/drtMethod` of `open_drt`
  reads as ALDRT; the menu lists ALDRT and ACES 2.0. `kDefaultPipelineDrtMethod = DrtMethod::Aldrt`; a
  scene-linear raster document has ALDRT, a display-referred one keeps ACES 2.0.
- Labels: the adjustment transfer item and the history text say "ALDRT"; `alcedo_main_zh_CN.ts` has the new
  strings ("Metal（即将弃用）", the info text, the import look error).
- macOS (D1): `DefaultEditorBackendForPlatform` gives Vulkan when the build has Vulkan;
  `VulkanStartsEverySession` is true when Vulkan is in the build (Windows, macOS, and Linux);
  `VulkanFallbackBackend` gives Metal on macOS. Settings shows `Metal (Deprecated)`, lists the fallback only
  (Metal) as on Windows, and keeps a saved Metal choice as the fallback. `AGENTS.md` and
  `vulkan_compute_backend_plan.md` (A10, section 1.4, the macOS row of section 2.2.1) record it.
- `ThumbnailDiskCacheService::MakeKeyHashString` is public, so the thumbnail test writes an index entry of
  schema 3.

**Step 6 and 7: the tests that render a default document.** The list of step 6 is in the phase issue
(comment of 2026-12-03). The selected change of each test:

| Change | Tests |
| --- | --- |
| Vulkan (`test::kDefaultDocumentRenderBackend`, `test::MakeDefaultDocumentRenderExecutor`) | `ThumbnailServiceTest`, `ThumbnailCommittedRenderTest`, `ExportServiceTest`, `LibraryHistoryAndExportTest`, `ExecutorSnapshotRenderTest`, `ExecutorIsolationTest`, `BackgroundRenderIsolationTest`, `LutEncodingRenderPathsTest`, `CiRawWorkflowTest`, `ImportPipelineDocumentTest`, `ProjectCompatibilityTest` (`RenderCommittedElementHash` takes the backend), `AlbumBackendThumbnailTest`, `EditorPreviewPresentTrajectoryTest` and `EditorRealRawGpuE2eTest` (default backend Vulkan), `AutomationEditorE2ETest` and the other editor E2E tests of its fixture (`--editor-backend vulkan`), `AutomationGuiSessionTest` (Vulkan first). The renderer visitors of the executor and isolation tests get a Vulkan branch. |
| ACES 2.0 (`test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::Aces20)`): a stage in front of the DRT | the develop, grade, mask, multi-grade, diffusion, LLF, NM2, plan cache, result cache, scope, geometry request, and denoise fixtures of CUDA, OpenCL, and Metal; `PipelineDocumentRenderTest`; `AiDenoiseRenderTest`; `EditorSessionRenderSchedulerPortTest` (CUDA fixture); `EditorComparisonLargeRawPairTest`; the Metal full pipeline preview and the OpenCL/CUDA full pipeline benchmark |
| `DrtMethod::OpenDrt` explicit: the OpenDRT kernel (AL5 archives these tests) | the OpenDRT output tests of `cuda_drt_product_test.cpp`, `opencl_drt_product_test.cpp`, `metal_drt_test.cpp` |
| Stored render hash removed | `ProjectWrittenByCurrentMainOpensAndRendersUnchanged`: the stored hash was an OpenDRT render; the test renders on Vulkan and keeps its other assertions |
| Registration removed | the ctest `EditorPreviewPresentTrajectoryTest.CudaSubmitWriteToFrameSwapped`: CUDA cannot render a RAW document; the Vulkan trajectory stays |
| Own fixture | `FailedRenderOfCommitAnswersWithoutWaitingForTimeout`: `AutomationGuiSessionWithoutAldrtTest` opens on OpenCL, Metal, or CUDA with the import look ACES 2.0 (a temporary INI directory), so the first frame renders and the ALDRT write fails the later frames |
| Expected values | `PipelineDocumentCheckpointTest` (a document of before applies `DefaultOpenDrtParamsOfBeforeJson`), `DrtFilmPrintModelTest`, `PipelineMapperTest`, `AdjustmentTransferCatalogTest`, `EditorPipelineCommandServiceTest`, `PipelineHistoryApplierTest`, the profile tone entry history tests, `EditorDisplayTransformSnapshotQmlTest`, `RawImportLookSettings*Test`, `ImportServiceTest`, `AutomationEditorE2ETest`, `AutomationGuiSessionTest` |

**Primary success call chain**

```text
project open (0.3.8 package) -> PipelineMgmtService::LoadHistorySnapshot -> TryDecodeRootState
  -> PipelineDocument load -> DrtParamsModel::LoadJson (method "open_drt" -> Aldrt; stored_open_drt_json =
     the object; encoding_space, encoding_eotf, peak_luminance, limiting_space kept)
  -> serialize -> OutputTransformJson ("open_drt" + the object verbatim) -> ComputeRootId equals the stored id
  -> render: DrtOutputResolver::ResolveNode (ALDRT, default ALDRT values, the stored encoding)
  -> Vulkan DRT pass (DrtDisplayPixel, method ALDRT) -> viewport / thumbnail / export
first settled odt write -> ParseDrtUpdate (stored_open_drt_json = remove) -> ApplyUpdate (StoredOpenDrt)
  -> document writes "aldrt"; history row before value has the object
Undo -> ParseDrtUpdate (before value: the object) -> stored object back -> the document bytes of before
RAW import -> RawImportLookSettings::Read ("aldrt" or "open_drt" -> Aldrt) -> CreateRawImportPipelineDocument
  (kDefaultPipelineDrtMethod) -> ALDRT root
thumbnail -> ThumbnailService::BuildDiskCacheKey (history label, schema 4) -> schema 3 entry misses -> render
  -> entry of schema 4 stored -> next service hits
macOS start -> ChooseEditorBackendForStart -> VulkanStartsEverySession -> Vulkan, fallback Metal
  -> EditorBackendStartCandidates -> StartFirstEditorBackend
```

**Primary failure call chain**

```text
history value of odt with an invalid peak_luminance -> ParseDrtUpdate -> the error of before; no new failure
odt write with look_preset -> catalog -> "look_preset" is not a key of odt -> rejected, no commit
default document on OpenCL, CUDA, or Metal -> DrtPostExecutor -> "ALDRT is not implemented on <backend>."
  -> the render fails with this error (section 2.6)
macOS Vulkan start fails -> the start fallback Metal (A10) -> a new document fails with the error above
```

**Tests** (debug build `build/debug`, run directly; logs in `build/tmp/aldrt_al4/`)

| Test | Binary | Result |
| --- | --- | --- |
| `StoredOpenDrtRootDecodesAsAldrtAndKeepsItsRootId`, `StoredOpenDrtDocumentKeepsEncodingSpaceEotfAndPeak` (the 0.3.8 package `tests/resources/compat/raw_project_0_3_8_open_drt.alcd`: an Arriba look, a custom tonescale, Rec.2020 ST 2084 1000 nits, and 5 history rows of field `odt`) | `ProjectCompatibilityTest` | PASS |
| `StoredOpenDrtDocumentReadsAsAldrtAndWritesItsBytes`, `StoredOpenDrtDocumentKeepsEncodingSpaceEotfAndPeak`, `AcesAndFilmPrintDocumentsOfBeforeKeepTheirObjectAndMethod`, `MissingOrUnknownMethodReadsAsAldrt`, `AldrtValueWriteKeepsTheStoredObjectAndTheMethodString`, `OdtUpdateReplacesTheStoredObjectAndMarksOnlyItsField` | `GpuDagModelGraphTest` | PASS |
| `StoredOpenDrtParametersDoNotChangeTheResolvedTransform` | `GpuDagModelGraphTest` | PASS |
| `FirstOdtWriteRemovesTheStoredObjectAndUndoRestoresIt`, `AldrtSliderWriteKeepsTheStoredObject`, `UndoAndRedoAcrossStoredOdtHistoryRowsKeepTheDocumentBytes` | `EditorSessionHistoryPortTest` | PASS |
| `PresetOfBeforeAppliesAsAldrtWithDefaultValues` | `DocumentTransferTest` | PASS |
| `ImportLookOpenDrtReadsAsAldrt`; `StoredOpenDrtMethodShowsAldrt` | `RawImportLookSettingsTest`; `RawImportLookSettingsModelTest` | PASS |
| `ThumbnailOfAStoredOpenDrtDocumentIsRenderedAgain` (an entry of schema 3 misses, the new entry hits; Rec.2020 ST 2084 delivered) | `ThumbnailServiceTest` | PASS (Vulkan) |
| `DefaultPipelineDocumentHasAldrtAndLensCorrectionOff`, `SceneLinearRasterDocumentHasAldrt`, `DisplayReferredRasterDocumentKeepsAces20` | `GpuDagModelGraphTest` | PASS |
| `MethodListHasAldrtAcesAndFilmPrint`; `MethodModelDefaultIsAldrt` | `EditorParameterCatalogTest`; `EditorDisplayTransformSnapshotQmlTest` | PASS |
| `MacDefaultBackendIsVulkanAndTheStartFallbackIsMetal` | `EditorRhiBackendTypesTest` | skipped on Windows (macOS only); 21/21 others pass |
| The macOS start: the editor opens a RAW file on Vulkan and the first frame shows | the Mac | not run: no Mac in this phase; for the user |

Suite totals (Windows, after the change): `GpuDagModelGraphTest` 244/244, `EditorParameterCatalogTest` 57/57,
`EditorPipelineCommandServiceTest` 25/25, `PipelineMapperTest` 36/36, `AdjustmentTransferCatalogTest` 13/13,
`PipelineHistoryApplierTest` 15/15, `ProjectCompatibilityTest` 8/8, `ImportServiceTest` 19/19,
`RawImportLookSettingsTest` 8/8, `RawImportLookSettingsModelTest` 12/12, `RawImportLookSettingsQmlTest` 1/1,
`EditorRhiBackendTypesTest` 21/21, `EditorDisplayTransformSnapshotQmlTest` 40/40, `AutomationGuiSessionTest`
9/9, `AutomationEditorE2ETest` 18/18, `ThumbnailServiceTest` 25/25 (without the fuzz and stress tests),
`ThumbnailCommittedRenderTest` 13/13, `ExportServiceTest` 8/8, `LibraryHistoryAndExportTest` 11/11,
`ExecutorSnapshotRenderTest` 8/8, `ExecutorIsolationTest` 6/6, `BackgroundRenderIsolationTest` 2/2,
`LutEncodingRenderPathsTest` 1/1, `CiRawWorkflowTest` 3/3, `ImportPipelineDocumentTest` 2/2,
`PipelineDocumentRenderTest` 13/13, `AlbumBackendThumbnailTest` 9/9, `EditorSessionRenderSchedulerPortTest`
47/47, `EditorComparisonLargeRawPairTest` 1/1, `GpuDagCudaMaskTest` 31/31,
`GpuDagCudaDocumentGeometryRequestTest` 6/6, `AiDenoiseRenderTest` 7/7, `AiDenoiseLoaderTest` 32/32,
`VulkanExportTest` 8/8, `VulkanGeometryColorTest` 9/9, `VulkanLocalToneTest` 8/8, `VulkanMaskTest` 30/30,
`VulkanPrimaryGradeTest` 9/9, `AutomationAdjustmentsE2ETest` 1/1, `AutomationExportE2ETest` 3/3, `AutomationSearchE2ETest` 1/1, `AutomationVersionsE2ETest` 3/3, `EditorPreviewPresentTrajectoryTest` 1/1 (Vulkan); `EditorRealRawGpuE2eTest` is skipped without its environment setting.

Failures that this phase does not cause (each also fails with the fixture document on OpenDRT, the default of
before; checked by a build of the fixture on `DrtMethod::OpenDrt`):

- `GpuDagOpenClGradeTest` 136 pass: `OpenClMaskFixture` (3: expand, border margin, failed edge work) and
  `OpenClMultiGradeFixture` (6).
- `GpuDagCudaPrimaryGradeTest` 86 pass: `CudaNeighborGradeDetailPixelsAreUnchanged`, `CudaMultiGradeFixture` (6),
  `CudaSceneWorkPairFixture` (2), `TwoLutGradesReportIndependentPassGpuTimes`.
- `OpenClDrtParameterBytesMatchStoredExpectedBytes` and `CudaDrtParameterBytesMatchStoredExpectedBytes`: the
  stored ACES 2.0 HLG bytes (#1362).
- `GpuDagRawInputTest` 276 pass and the film grain suites: the local film resources of schema 12.
- `EditorSessionHistoryPortTest` `CheckoutAndPasteHashesAreUnchanged` (#555), `DocumentTransferTest`
  `TransferPackageCarriesOnlyOwnedDevelopKeysAndNoCaches` (#554), `PipelineDocumentCheckpointTest` (#553).

CUDA and OpenCL are deprecated (A8); their failures get no issue. The tests changed after the first run:
`DcpProfileMatchesScalarReference` (OpenCL, CUDA) measured the display change of a synthetic DCP with a limit of
0.005 that OpenDRT passed; with ACES 2.0 the change is 0.0046, and the limit is now 0.002 (0 is an unchanged
display). `CudaDrtRejectsUnknownEotfWithoutPublishingDisplay` and the NM2 multi-grade tests of CUDA and OpenCL
build their own default document and now use ACES 2.0.

Command: `cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 12 --target <targets>`, then each
binary with `build/debug/vcpkg_installed/x64-windows/debug/bin` on `PATH`, the GPU binaries one at a time.

**Not run:** the Metal test files (`metal_*_test.cpp`, `metal_full_pipeline_preview_test.cpp`) and the macOS
start: no Mac in this phase; the macOS CI build compiles them. `MacDefaultBackendIsVulkanAndTheStartFallbackIsMetal`
is skipped on Windows. The CUDA and OpenCL runtime binaries run only the tests in their lists below.

**Decisions of AL4**

- The OpenDRT fields of `DrtPayload` (`look_preset`, `tonescale_preset`, `creative_white`, the detailed values)
  and `DrtMethod::OpenDrt` stay until AL5: the OpenDRT kernel tests set the method explicitly, and no reader
  writes those fields from a document.
- `VulkanStartsEverySession` has no platform branch: a build with Vulkan starts on Vulkan, since a new document
  renders on Vulkan only.
- One pull request for the phase (section 7, "one operation"): the test move and the default change cannot be
  separate states of `main`.
- `README.md` keeps its OpenDRT text until AL5, which owns the documents and the licence notes (section 4).

**Issues found:** zidage/alcedo-skills#36 (the skill reference documents OpenDRT and the method list of AL3).
Failures that this phase does not cause: #553 (checkpoint HLS defaults), #554, #555, #1362.

**LOC:** about 2050 added and 1430 removed lines in 109 files: source 270 and 720 in 26 files, tests 1730 and 690 in 80 files (with the 0.3.8 package in Git LFS), documents the rest.

### AL5: archive of OpenDRT

**Objective and deliverables.** The build has no OpenDRT code on any backend. The notices name ALDRT.

**Rules:** move a complete OpenDRT file to `alcedo_studio/deprecated/open_drt/` with `git mv`. In a file that
also holds ACES 2.0 or shared code, remove the OpenDRT functions by their names (`DrtOdrt*`,
`DrtOpenDrtTransformFwd`, `ALCEDO_VK_DRT_ODRT_*`) and copy them to one archive file. The archive has a README
with the source revision and the licence note.

**Modules**

- Host and Vulkan: `open_drt_runtime.{hpp,cpp}`; `drt_display.slangh`; `vulkan_drt_layout.h`;
  `vulkan_drt_params.cpp`; `color_utils.hpp` (`OpenDRTParams`, `ODTMethod::OPEN_DRT`); `drt_node_model`
  (`OpenDrtDetailedParams`, the OpenDRT fields of `DrtPayload`, `DrtDirty::OpenDrt`, `DetailedToJson`);
  `editor_parameter_catalog.cpp:545-582`; `ParseDetailedDrtParameters`; `profile_tone_reference.cpp:36,52`.
- Metal: `drt_opendrt.metal`, the OpenDRT part of `drt.metal`, `MetalDrtOpenParams`, `film_print_scan.metal`.
- OpenCL: the OpenDRT part of `cst.cl`, `drt_params.cl`, `OpenClOpenDRTParams`, `film_print_scan.cl`.
- CUDA: `open_drt_funcs.cuh`, `open_drt_const.cuh`, `CudaDrtOpenDrtParams`, the Negative Scan part of
  `cuda_film_print_pass.cu`.
- `config/DRTs/OpenDRT.dctl`; `NOTICE:36-37`; `README.md:231,238`; `AboutPage.qml:66-68` (a credit of ALDRT with
  its sources of section "Sources of the parts" of the lab design).
- The OpenDRT tests and stored parameter bytes of each backend.

**Tests and evidence**

- `VulkanDrtParamBlockHasNoOpenDrtWords` (the size of the block is recorded).
- The tests of AL4 pass with the OpenDRT fields removed: the stored object is the only OpenDRT data.
- Each backend builds, and its ACES 2.0 and print-form tests pass on the computers that can run them. The
  parameter byte tests of Metal and CUDA lose the OpenDRT bytes and keep the ACES bytes.
- A search of `alcedo_studio/src` for `OpenDrt`, `open_drt`, `ODRT`, and `OpenDRT` gives only the stored
  spelling of section 2.3.
- A removed kernel group leaves stale `.spv` files in the build folder: delete them before the catalog test.
- Issue #1235 (Metal OpenDRT gives black for a neutral input) closes with a link to this phase.

**Expected diff:** 1700 to 3100 changed lines without the moved files.

#### AL5 completion record

**Phase / date / status:** AL5, 2026-12-07, complete. Issue #1349.

**Source revision and branch:** `66b01f719` (`chore/license-migration-archive`, the branch of the licence
migration #1440), branch `refact/open-drt-removal`.

**Changes against the plan text above**

- The OpenDRT code is removed from the repository; it is not moved to `alcedo_studio/deprecated/open_drt/`
  (user decision of 2026-12-07 for the licence migration, #1440). The project moves to a permissive licence, so
  no file of the repository can hold the OpenDRT math, the preset tables, the parameter resolution, or the
  parameter blocks. The record of the removed files and of the cut parts is
  `alcedo_studio/deprecated/license_migration/README.md`, section "OpenDRT of the host code and the Vulkan
  backend". The maintainer keeps a private copy of the files of before.
- The Metal, OpenCL, and CUDA items are not part of this phase: the three backends are archived (#1414, #1415,
  #1416), and their OpenDRT files left the repository with the archived files of the licence migration (#1441).
- Issue #1235 (Metal OpenDRT) is closed already.

**Actual changed modules**

- DRT model (`edit/graph`): `DrtMethod::OpenDrt`, `OpenDrtDetailedParams`, the OpenDRT fields of `DrtPayload`
  and of `DrtParameterUpdate`, their accessors, and `DrtDirty::OpenDrt` are removed. `DrtMethod` and
  `ColorUtils::ODTMethod` keep their values (`Aces20` 0, `FilmPrint` 2, `Aldrt` 3); the value 1 is not used.
  `MethodToString` writes `aldrt` for a value outside the enumeration. The stored spelling stays:
  `stored_open_drt_json`, `DrtDirty::StoredOpenDrt`, and the readers of section 2.3.
- Resolver (`edit/runtime/drt`): `open_drt_runtime.{hpp,cpp}` are removed. `DrtOutputResolver::Resolve` has the
  ACES 2.0, Film Print, and ALDRT branches; the value 1 gives "unsupported DRT method 1". `ExportSpaceToDrt` has
  the name `DrtSpaceOfExportSpace`, so that a search for `odrt` in `alcedo_studio/src` finds nothing.
- `color_utils.hpp`: `OpenDRTParams`, `ODTMethod::OPEN_DRT`, `TO_OUTPUT_Params::open_drt_params_`, and the two
  functions `ODTMethodFromString` and `ODTMethodToString` (no caller) are removed. `TO_OUTPUT_Params::method_`
  starts as `ALDRT`.
- Profile tone (`profile_tone_reference`): AL4 added the ALDRT neutral response. This phase removes the OpenDRT
  response; `ProfileToneNeutralResponse::Resolve` has ACES 2.0 and ALDRT, and each other value gives
  `std::invalid_argument`.
- Vulkan DRT: `drt_display.slangh` has ACES 2.0, the display encoding, and `DrtDisplayPixel` (method 3 is ALDRT,
  method 0 is ACES 2.0; the host dispatches the function with these two values only).
  `vulkan_drt_layout.h` has no `ALCEDO_VK_DRT_ODRT_*` word: the display encoding words follow the ACES 2.0
  words, and `ALCEDO_VK_DRT_ENCODING_END` replaces `ALCEDO_VK_DRT_OPENCL_WORDS`. **The parameter block has 2743
  words, 10 972 bytes** (before: 2825 words, 11 300 bytes). `PutOpenDrt` is removed.
- `config/DRTs/OpenDRT.dctl` is removed. No resource file and no install rule named it.
- Application: `editor_history_commit_presentation.cpp` shows the stored token `open_drt` as "ALDRT". The other
  application files (`editor_parameter_catalog.cpp`, `editor_parameter_write_parse.cpp`,
  `document_transfer_planner.cpp`, `raw_import_look_settings.cpp`, `editor_pipeline_command_service.cpp`) hold
  only the readers of the stored spelling since AL4; they do not change.
- UI text: the About page has the credit "ALDRT display transform" with 4 sources of the lab design (Naka and
  Rushton 1966, ITU-R BT.2390, ITU-R BT.2408, the ACES Reference Gamut Compression) in place of the OpenDRT
  credit. `alcedo_main_zh_CN.ts` and `alcedo_main_en.ts` lose the OpenDRT strings (edited by hand).
- Notices and documents: `NOTICE`, `THIRD_PARTY_NOTICE.txt`, `README.md`, `README.zh-CN.md`,
  `docs/dng_color_profiles.md`, `docs/editor_dialog_manual_test_matrix.md`, and the present-tense statements of
  `film_simulation_explained.md` name ALDRT. The screenshot of the README and the website copy still show
  OpenDRT (#1446).
- Tests: the OpenDRT tests of `drt_output_resolver_test.cpp` and the OpenDRT parameter words of
  `vulkan_drt_test.cpp` are removed; `drt_expected_data_support.hpp` (no user) is removed. The tests that used
  OpenDRT as "a method that is not ACES 2.0" use ALDRT: the Vulkan DRT render, finish, export override, and
  recording tests, the DRT/Post Film Grain tests, the DRT post schedule tests, the film print model tests, the
  DCP result key test, and the profile tone tests (their method list is ACES 2.0 and ALDRT). The tests of
  the stored spelling (`drt_stored_open_drt_model_test.cpp`, `stored_open_drt_params.hpp`, the project
  compatibility test, the 0.3.8 package) do not change. `DrtDisplayBenchmark` measures ALDRT and ACES 2.0; the
  OpenDRT times of the AL1 record are the base values.

**Decisions of AL5**

- The numeric values of `DrtMethod`, `ODTMethod`, and `DrtDirty` do not change. The kernel reads the method
  value, and a renumbering has no use.
- The check "an exactly neutral input must not render black" (#1235) of
  `DisplayTransformOfOneInputRendersFiniteValues` is removed with OpenDRT: it used the scene offset of OpenDRT,
  and the darkest row of the test input (2^-12) is below display value 0.01 with ALDRT.
- One pull request for the phase.

**New and changed tests**

- `VulkanDrtTest.VulkanDrtParamBlockHasNoOpenDrtWords`: the block is the ACES 2.0 words, the display encoding
  words, and the ALDRT words, one after the other; 2743 words, 10 972 bytes.
- `VulkanDrtTest.ParameterBlockHoldsTheResolvedAcesTransform` (before: `ParameterBlockHoldsTheResolvedTransform`).
- `DrtOutputResolver.DrtOutputResolverRejectsUnknownMethodAndColorSpaces`,
  `ProfileToneReferenceTest.ResolveBuildsEachMethodOnceAndRejectsFilmPrint`,
  `GpuDagModelGraph.RawImportLookOutsideTheRangesIsRejected`, and
  `RawImportLookSettingsTest` reject the method value 1.

**Search result.** `git grep -n -i -E "open_?drt|odrt"` over `alcedo_studio/src`, `scripts`, `packaging`, and
the root CMake files gives only the stored spelling of section 2.3: `stored_open_drt_json`,
`DrtDirty::StoredOpenDrt`, the string `open_drt` of the readers (`drt_node_model.cpp`,
`editor_parameter_write_parse.cpp`, `raw_import_look_settings.cpp`,
`editor_history_commit_presentation.cpp`), the local `without_stored_open_drt` of the transfer planner, and the
comments of these readers.

**Build and test commands with exit codes** (Windows, RTX 3080 Laptop GPU, `win_debug`, `build/debug`):
`cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target <targets>`, exit code 0 for each
call. Each binary ran alone with `build/debug/vcpkg_installed/x64-windows/debug/bin` on `PATH`.

| Binary | Result |
| --- | --- |
| `GpuDagModelGraphTest` (DRT model, stored OpenDRT model, resolver, default document) | 243 passed |
| `ProfileToneReferenceTest` (neutral responses, curve import) | 11 passed, 1 skipped (`ALCEDO_DCP_FOLDER` is not set) |
| `VulkanDrtTest` | 26 passed, no validation message |
| `VulkanFilmGrainTest` | 21 passed, 1 skipped (no lab grain file; the skip is of before) |
| `VulkanFilmPrintTest` | 17 passed |
| `VulkanComputePipelineCacheTest` (kernel catalog) | 15 passed; no kernel group is removed, so no stale module |
| `GpuDagRawInputTest` (DRT post schedule) | 291 passed, 1 skipped (lab values) |
| `DcpCameraProfileRenderTest` | 23 passed |
| `RawImportLookSettingsTest` | 8 passed |
| `RawImportLookSettingsModelTest` | 12 passed |
| `EditorPipelineCommandServiceTest` | 25 passed |
| `EditorParameterCatalogTest` | 57 passed |
| `ProjectCompatibilityTest` (the 0.3.8 package with OpenDRT documents) | 8 passed |
| `DocumentTransferTest` | 38 passed, 1 failed: #554 (the key `version`), not from this phase |
| `EditorSessionHistoryPortTest` | 144 passed, 1 failed: #555 (stored paste hashes), not from this phase |
| `PipelineDocumentCheckpointTest` | 18 passed, 7 failed: #553 (the stored documents have the import values of before: saturation 1.30, the HLS defaults), not from this phase |

Built with exit code 0 and not run: `alcedo_main`, `DrtDisplayBenchmark`.

**Not built or run:** the full test suite; the macOS and Linux builds (no such computer in this phase);
`ThumbnailServiceTest`, the QML tests of the Display Transform panel and of the import look section, and
`AutomationEditorE2ETest` (they read the stored spelling only, and their sources do not change). No test covers
the history text of the token `open_drt` and the About page credit; the application window was not started.
`DrtDisplayBenchmark` is built, not run (a Release measurement tool).

**Issues found:** #1446 (the README screenshot and the website copy show OpenDRT). Failures that this phase
does not cause: #553 (with a comment of this phase), #554, #555.

**LOC:** about 380 added and 3960 removed lines in 58 files; 2795 of the removed lines are the 4 removed files.
Source 80 and 3610 in 31 files, tests 115 and 300 in 18 files, documents the rest.

---

## 8. Cross-phase acceptance matrix

| Behavior | Expected result | Phase |
| --- | --- | --- |
| New RAW document | Method ALDRT, 7 defaults, Rec.709 with Gamma 2.2 | AL4 |
| Slider drag and release | One history row with the label of the slider; the viewport shows the value during the drag | AL3 |
| Value at a range end | Finite image; luminance rises with the exposure | AL1 |
| Value outside the range (automation) | Range error; no history row | AL3 |
| Project of 0.3.8 with OpenDRT documents | Opens; each root id is valid; the rendering is ALDRT with the stored encoding | AL4 |
| Undo across the first `odt` write of such a document | The document bytes of before return | AL4 |
| Close and open again after an ALDRT slider change | The value and the history row return | AL3, AL4 |
| Rec.2020 with sRGB, Rec.709 with ST 2084 | Renders, shows, exports with a profile | AL2 |
| Export of a pair with no profile | Export error; no file | AL2 |
| Negative Scan | ALDRT rendering; the 7 sliders act | AL3 |
| ALDRT on OpenCL, CUDA, Metal | Named error; no substitute image | AL1 |
| 45 MP export time of the DRT dispatch | At most 1.05 of the OpenDRT time | AL1 |
| Paste of adjustments between two versions | Only the ALDRT fields that differ are written | AL3 |
| Preset file of before | Applies as ALDRT with defaults | AL4 |

---

## 9. Build and evidence rules

- Windows: `cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4` from the PowerShell tool, with
  the targets of the phase. Tests use the debug build. The measurement tool of AL1 uses `win_release`.
- macOS (AL1, AL4, AL5): `macos_debug` with `-DALCEDO_BUILD_TESTS=ON` in `build/macos-debug`.
- Before a test run on Windows, add `build/debug/vcpkg_installed/x64-windows/debug/bin` to `PATH`. Run GPU
  tests with `ctest -j 1`. Confirm that `ctest -N -R '<pattern>'` lists the tests before a run.
- Run the suites of the changed code and of its direct callers. The full suite is not run.
- Vulkan tests record the validation message count; run the binary directly to read it.
- Logs and evidence go to `build/tmp/aldrt_<phase>/`.
- A test does not compare with stored pixels. The kernel is compared with `aldrt::RenderPixel`, and the host
  reference with the properties of the lab design.
- Record an unavailable backend or display as unavailable, not as a pass.
- Manual checks by the user: the look on the sample RAW files and Negative Scan (AL3), HDR output on an HDR
  display (AL2), macOS (AL4).

---

## 10. Risks and stop conditions

| Risk | Detection | Response |
| --- | --- | --- |
| The ALDRT kernel is slower than OpenDRT | AL1 rows | Kernel work within section 5.3; then the failure rule of AL1 |
| A lab default changes after AL1 | A new lab tag | Change the default before AL4 ships; after that, a format decision by the user |
| The stored object does not serialize to the bytes of before (number format) | `StoredOpenDrtRootDecodesAsAldrtAndKeepsItsRootId` on the 0.3.8 project | Keep the source text of the object in place of the parsed value |
| Many tests render the default document on OpenCL | Step 6 of AL4 | The test move lands as its own pull request of the AL4 stack |
| ACES 2.0 cannot encode a pair | Step 1 of AL2 | Correct the precompute; ACES 2.0 is first-party code |
| LittleCMS of the build has no `cicp` tag support | AL2 build | Write the tag bytes through the raw tag API; record it |
| MoltenVK compiles the kernel to slow MSL | AL1 on the M4 | Read the MSL (`MVK_CONFIG_SHADER_DUMP_DIR`); change the Slang form |
| D1 is "no" | Before AL4 | Stop. The plan needs a Metal kernel phase and a second speed target; update the plan first |

Stop a phase and update this plan when the source audit does not agree with the branch, when an owner API of section 4 does not exist, or when an operation needs a fallback.

---

## 11. Completion record template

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
Performance or resource evidence, if required:
Evidence path:
Remaining defects or unavailable platforms:
```

---

## 12. Tracking

Tracking issue: [#1343](https://github.com/zidage/AlcedoStudio/issues/1343).

| Phase | Issue |
| --- | --- |
| AL1 | #1345 |
| AL2 | #1346 |
| AL3 | #1347 |
| AL4 | #1348 |
| AL5 | #1349 |
