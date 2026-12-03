# ALDRT Display Transform Plan

Date: 2026-12-03

Status: **Planned.** No phase has implementation evidence.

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
| D1 | Metal is one of "the other backends": ALDRT has no Metal kernel, and macOS starts on Vulkan (MoltenVK, VK24) by default. | Yes. With Metal as the macOS default, each new document fails on macOS. | AL9 |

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
`ColorUtils::ODTMethod` gets `ALDRT = 3`, and AL11 removes `OPEN_DRT`.

### 2.2 ALDRT parameters

The JSON object is `params.aldrt` of the DRT node. `DrtParamsModel` owns the values in a new member
`AldrtParams` of `DrtPayload`. The defaults are those of the lab at revision `70fbf11`.

| Label | JSON key | Editor field key | Default | Range | Step | Function |
| --- | --- | --- | ---: | --- | ---: | --- |
| Contrast | `contrast` | `aldrt_contrast` | 1.20 | 0.80 to 1.80 | 0.01 | Slope of the tone curve below the shoulder |
| Mid Grey | `mid_grey_out` | `aldrt_mid_grey` | 0.100 | 0.060 to 0.180 | 0.001 | Display output of scene 0.18, relative to the reference white |
| Purity | `purity` | `aldrt_purity` | 1.28 | 0.50 to 2.00 | 0.01 | Purity factor before the dye coupling |
| Highlight Roll-off | `rolloff` | `aldrt_rolloff` | 1.90 | 0.50 to 3.00 | 0.01 | Power on the dye coupling: a larger value takes purity from the highlights earlier |
| Dye Coupling | `coupling` | `aldrt_coupling` | 1.00 | 0.00 to 1.00 | 0.01 | Part of the dye coupling that is applied |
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
   version. AL8 selects the operation from the owner of the thumbnail cache key (`ThumbnailService`).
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
    Highlight Roll-off  --------o-----   1.90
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
- The removal of `AcceleratorBackendPreference::TestDefault` (#488). AL10 only moves the tests that it must.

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
| DRT speed evidence | `tests/edit/runtime/export_stage_benchmark.cpp`, `include/edit/runtime/gpu_node_pass_stats.hpp` | A tool for stage times; no DRT-specific measurement | AL3 |
| Licence notes | `NOTICE:36-37`, `README.md:231,238`, `AboutPage.qml:66-68`, `config/DRTs/OpenDRT.dctl` | Name the OpenDRT port | AL12 |

Tests that name OpenDRT are in `tests/edit/runtime/` (`drt_output_resolver_test.cpp`, `vulkan_drt_test.cpp`,
`metal_drt_test.cpp`, `opencl_drt_product_test.cpp`, `cuda_drt_product_test.cpp`,
`cuda_drt_expected_output_test.cpp`, `drt_expected_data_support.hpp`), `tests/edit/graph/default_pipeline_test.cpp`,
`tests/app/` (catalog, import look, transfer, profile tone), and
`tests/ui/editor_display_transform_snapshot_qml_test.cpp`.

Inference, not verified in the source: the thumbnail cache key does not change when the rendering code changes
(rule 8 of section 2.3). AL8 verifies it first.

---

## 5. Target architecture

### 5.1 Lab deliverables

The lab repository delivers these items. They are prerequisites, tracked by the issue of AL0.

| Item | Content | Needed by |
| --- | --- | --- |
| L1 | A tagged reference revision with the final defaults (lab steps 6 and 7: `mid_grey_out`, the toe decision, the red-light hue) and a corrected `docs/design.md` (its section "Known limits" still names a search of 16 steps in the gamut stage, and stage 4 is a closed form) | AL1 |
| L2 | The HDR review of the user on an HDR display (ST 2084, 1000 nits) | AL4 |
| L3 | The Slang reference file of lab step 8, equal to the NumPy form to 1e-5 | AL2 |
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
- The parameter words of ALDRT follow the ACES block in `vulkan_drt_layout.h`. AL11 removes the OpenDRT words.

---

## 6. Phase summary

| Phase | Result | Main modules | Dependency | Expected diff | Status |
| --- | --- | --- | --- | ---: | --- |
| AL0 | Lab deliverables L1 to L4 | Lab repository | None | Lab | Planned |
| AL1 | ALDRT model, JSON, host reference, resolver | `edit/graph`, `edit/runtime/drt` | L1, L4 | 1200 to 1700 | Planned |
| AL2 | Vulkan kernel; named error on the other backends | `edit/runtime/vulkan`, `vulkan` | AL1, L3 | 1100 to 1600 | Planned |
| AL3 | Speed measurement and the speed target | `tests/edit/runtime`, kernel | AL2 | 300 to 700 | Planned |
| AL4 | Free pairs of encoding space and EOTF | `app`, `io/image`, resolver | AL2, L2 | 900 to 1400 | Planned |
| AL5 | 7 editor fields in the app layer | `app` | AL1 | 1100 to 1600 | Planned |
| AL6 | Panel, history labels, translations, automation | `ui/alcedo_main` | AL4, AL5 | 900 to 1400 | Planned |
| AL7 | Negative Scan shows through ALDRT | resolver, `film_print_scan.slang`, panel | AL2, AL6 | 500 to 900 | Planned |
| AL8 | Stored OpenDRT documents open as ALDRT | `edit/graph`, `app` | AL3, AL6, AL7, AL9 | 1000 to 1600 | Planned |
| AL9 | macOS starts on Vulkan by default (D1) | `app`, Settings, `AGENTS.md` | D1, AL2 | 300 to 600 | Planned |
| AL10 | ALDRT is the default of a new document | `edit/graph`, `app`, tests | AL8 (one stack) | 900 to 1700 | Planned |
| AL11 | Archive of OpenDRT: host and Vulkan | `edit/runtime/drt`, Vulkan | AL10 | 800 to 1500 | Planned |
| AL12 | Archive of OpenDRT: Metal, OpenCL, CUDA, notices | other backends, docs | AL11 | 900 to 1600 | Planned |

A moved file counts by its changed lines, not by its length. AL5 and AL6 are separate because the app layer and
the QML layer together pass 2000 lines. AL11 and AL12 are separate for the same reason.

---

## 7. Detailed phases

The build and run commands of each phase are in section 9. Each phase ends with the completion record of
section 11.

### AL0: lab deliverables

**Objective.** The lab delivers L1 to L4 of section 5.1. The product phases copy no number from an untagged lab
revision.

**Exit criteria**

- [ ] The lab has a tag for the product reference, and section 2.2 of this plan has its defaults.
- [ ] The lab findings have the HDR review and the range study.
- [ ] The lab has the Slang reference file and its difference from the NumPy form.

### AL1: model, JSON, host reference, resolver

**Objective and deliverables.** The document model holds method ALDRT and its 7 values. The host resolves the
runtime constants and evaluates one pixel. No UI and no kernel change. The default method does not change.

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

**Data rules and invariants**

- Section 2.2. A document without the key `aldrt` serializes to the bytes of before.
- `ApplyAldrtValue` validates before it changes the value, and reports no change for an equal value.

**Implementation steps**

1. Add the enum value, the struct, and the JSON rules. Result: a document with `"method":"aldrt"` loads and
   writes the same bytes.
2. Write `aldrt_runtime.cpp` from the lab design at the tag of L1. Result: `RenderPixel` gives the lab values.
3. Add the resolver branch and the neutral response. Result: `Resolve` fills `aldrt_params_`.
4. Run the range proof. Result: section 2.2 has the proven ranges.

**Primary success call chain:** `DrtNodeModel::FromJson` -> `DrtParamsModel::LoadJson` ->
`DrtOutputResolver::Resolve` -> `aldrt::ResolveRuntime` -> `TO_OUTPUT_Params`.

**Primary failure call chain:** `LoadJson` with `contrast` 5.0 -> exception that names the key, the value, and
the range -> the caller reports the load error; the model has no partial state.

**Tests and evidence** (`tests/edit/runtime/aldrt_runtime_test.cpp`, proposed; `drt_film_print_model_test.cpp`;
`drt_output_resolver_test.cpp`; `pipeline_document_checkpoint_test.cpp`)

- `AldrtMidGreyRendersToMidGreyOut`: scene 0.18 neutral gives `mid_grey_out`, SDR and HDR.
- `AldrtSdrNeutralIsTheClosedFormMapOfTheHdrNeutral`: `T1 = C(T2)` of the design to 1e-6.
- `AldrtNeutralStaysNeutral`, `AldrtOutputStaysInsideTheDisplayGamutAndBelowThePeak` (BT.2020 primaries, 20
  stops).
- `AldrtLuminanceRisesWithExposureAtEachRangeEnd`, `AldrtOutputIsFiniteAtEachRangeEnd`.
- `AldrtValuesAtDefaultWriteNoJsonKey`, `AldrtValueOutsideItsRangeIsRejected`,
  `ExistingRootBytesStayAfterTheAldrtFields` (the expected serialized files of
  `tests/edit/history/expected_serialized/`).
- `ProfileToneNeutralResponseResolvesAldrt`.

**Exit criteria**

- [ ] The named tests pass in the debug build.
- [ ] Each existing expected serialized document decodes and encodes to its bytes.

**Expected diff:** 1200 to 1700 lines.

### AL2: Vulkan kernel

**Objective and deliverables.** Vulkan renders a document with method ALDRT. Metal, OpenCL, and CUDA report the
named error. `AGENTS.md` states the new backend rule for this operator.

**Modules, files, and APIs**

- `edit/runtime/vulkan/shader/aldrt_display.slangh` (proposed): `AldrtDisplayPixel`.
- `edit/runtime/vulkan/shader/drt_display.slangh`: `DrtDisplayPixel` selects ALDRT by the method word.
- `include/edit/runtime/vulkan/vulkan_drt_layout.h`, `vulkan_drt_params.cpp`: the ALDRT words and their pack.
- `edit/runtime/{metal,opencl,cuda}/*_drt_pass.*`: the check before the bind of the parameters.
- `AGENTS.md`, section "GPU backends": "ALDRT has a Vulkan implementation only" and the error text.

**Implementation steps**

1. Add the words and `PackVulkanDrtParams`. Result: `ParameterBlockHoldsTheResolvedTransform` reads them back.
2. Write the kernel by the rules of section 5.3. Result: the kernel output equals `aldrt::RenderPixel`.
3. Add the named error to the three other DRT passes and to their Negative Scan passes.
4. Change `AGENTS.md`.

**Primary success call chain:** `ExecuteVulkanDrt` -> `VulkanDrtOps::BindDisplayParams` ->
`PackVulkanDrtParams` -> dispatch `drt_display_scene_rgba32f` -> `AldrtDisplayPixel` -> `DrtDisplayEncoding`.

**Primary failure call chain:** `ExecuteOpenClDrt` with method ALDRT -> exception `ALDRT is not implemented on
OpenCL.` -> catch of `PlanExecutor` -> error record -> backend error dialog. No image is published.

**Tests and evidence** (`tests/edit/runtime/vulkan_drt_test.cpp`)

- `AldrtKernelEqualsTheHostReferenceOnExposureHueAndPuritySweeps`: largest absolute difference of the
  display-linear value at most 2e-4 of the peak, for SDR Rec.709 and for Rec.2020 ST 2084 at 1000 nits.
- `AldrtKernelEqualsTheHostReferenceAtEachRangeEnd`.
- `AldrtStableRenderPacksOnceAndCreatesNothing`.
- `OpenClDrtReportsThatAldrtIsNotImplemented`, and the same test for CUDA and Metal in their suites.

**Exit criteria**

- [ ] The Vulkan tests pass with 0 validation messages.
- [ ] The error tests pass on each other backend that the development computers can run. An unavailable backend
      is recorded as not run.

**Expected diff:** 1100 to 1600 lines.

### AL3: speed

**Objective and deliverables.** A measurement tool gives the GPU time of the DRT dispatch for each method. The
ALDRT time meets the target.

**Target.** `t(ALDRT) <= 1.05 * t(OpenDRT)` for the median of 200 dispatches, on the same device, for each row:

| Image | Encoding |
| --- | --- |
| 2560 x 1707 (preview) | Rec.709 sRGB; Rec.2020 ST 2084 at 1000 nits |
| 3840 x 2560 (settled view) | The same two |
| 6000 x 4000 (24 MP) | The same two |
| 8256 x 5504 (45 MP) | The same two |

**Modules, files, and APIs**

- `tests/edit/runtime/drt_display_benchmark.cpp` (proposed): a Release measurement tool, not a ctest, as
  `export_stage_benchmark.cpp`. It fills a scene image with the wide-gamut exposure sweep of the lab, runs the
  DRT dispatch alone, and measures with Vulkan timestamp queries. It prints one line for each row and method.

**Implementation steps**

1. Add the tool. Record the OpenDRT and ACES 2.0 times of the development GPU (the OpenDRT code is removed in
   AL11, so this record is the only base value).
2. Measure ALDRT. When a row fails, change the kernel within section 5.3 (fewer transcendental calls, shared
   logarithms, host constants) and keep the test tolerance of AL2.
3. Record the times of an Apple M4 with MoltenVK when D1 is yes. Issue #1279 (`NoContraction` as helper calls in
   MSL) applies to exact-math helpers; the ALDRT kernel does not use them.

**Failure rule.** When a row stays above the target after the kernel work, the phase stops and reports the
numbers in its issue. The user decides. The phase does not lower the precision of a stage and does not add a
table.

**Exit criteria**

- [ ] The record has the three methods, 8 rows, the GPU, the driver, and the build.
- [ ] Each ALDRT row meets the target, or the issue has the user decision.
- [ ] No user GPU job ran during the measurement.

**Expected diff:** 300 to 700 lines.

### AL4: free pairs of encoding space and EOTF

**Objective and deliverables.** Section 2.4 for ALDRT and ACES 2.0: catalog, resolver, viewport, export.

**Modules, files, and APIs**

- `app/editor_parameter_catalog.cpp`: remove the three lists, `OdtEotfOptions(space)`, and
  `encoding_eotf_by_space`; `OdtConstrain` keeps the Film Print rule; the Peak Luminance rule by EOTF class.
- `edit/runtime/drt/drt_output_resolver.cpp`, `aldrt_runtime.cpp`: `h` and the reference white by EOTF.
- `io/image/export_icc_profile_resolver.cpp`: `BuildDisplayIccProfile(const ExportColorProfileConfig&) ->
  std::vector<uint8_t>` (LittleCMS) for a pair with no file; an empty result is an export error in
  `image_writer.cpp:271` and `ultra_hdr_writer.cpp:163`.
- `include/edit/runtime/drt_display.hpp`, the frame presenters, `ui/edit_viewer/color_manager.mm`: audit of each
  pair in the viewport colour management; a pair that a presenter cannot show is an error with its name.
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
- `OdtWriteAcceptsRec709WithSt2084`, `CatalogListsOneEotfListForAllSpaces`.
- `BuiltIccProfileHasThePrimariesAndTheCurveOfItsPair` (read back with LittleCMS; 14 built pairs),
  `BundledIccProfileBytesStayForTheirPairs`, `HdrPairProfileHasTheCicpTag`.
- `ExportWithNoProfileForItsPairFails`.
- `PeakLuminanceIsNotReadForAnSdrEotf`.

**Exit criteria**

- [ ] The named tests pass.
- [ ] The record lists the viewport result of each pair on each platform, with unavailable displays named.

**Expected diff:** 900 to 1400 lines.

### AL5: editor fields in the app layer

**Objective and deliverables.** 7 editor fields with catalog entries, typed writes, history values, transfer, and
the panel projection. No QML change.

**Modules, files, and APIs**

- `include/app/editor_adjustment_pipeline.hpp`, `app/editor_adjustment_pipeline.cpp`: 7 values of
  `EditorAdjustmentField` (`AldrtContrast` to `AldrtGamutHueFlow`) and their keys.
- `app/editor_parameter_catalog.cpp`: 7 scalar entries on page `display`, as the entry of `diffusion` (`:1592`).
- `app/editor_parameter_write.cpp:240-262`, `app/editor_parameter_write_parse.cpp`: one branch that maps the
  field to `AldrtField` and calls `ApplyAldrtValue`.
- `app/editor_pipeline_command_service.cpp:160-182,450`, `app/editor_adjustment_context.cpp:238-321`: read-back
  and DRT target routing.
- `app/editor_panel_projection.cpp:373,559`: `EditorPanelOdtValue` gets the 7 values.
- `app/document_transfer_planner.cpp:257`, `app/adjustment_transfer_catalog.cpp:247`: 7 rows.
- `app/editor_history_commit_presentation.cpp:670`: the labels of section 2.2.

**Data rules:** one table `kAldrtFields` (field, `AldrtField`, key, label, range, step) is the single source of
the 7 rows for the catalog, the parse, the transfer, and the labels.

**Primary success call chain:** `IEditorAdjustmentSubmitter` write `aldrt_purity` 1.4 ->
`ParseEditorParameterWrite` -> `DrtParamsModel::ApplyAldrtValue` -> history commit with field `aldrt_purity`,
before 1.28, after 1.4 -> Undo applies 1.28 through the same parse.

**Primary failure call chain:** write `aldrt_purity` 9 -> the parse returns the range error -> no history
commit; the model value stays.

**Tests and evidence** (`tests/app/`)

- `EachAldrtFieldWriteChangesOneJsonKey`, `AldrtFieldWriteMakesOneHistoryRowWithItsLabel`.
- `UndoOfAnAldrtFieldRestoresTheEarlierValueAndTheDocumentBytes`.
- `AldrtFieldValueOutsideItsRangeIsRejectedAndTheModelStays`.
- `TransferPlanWritesOnlyTheAldrtFieldsThatDiffer`.
- `CatalogHasTheSevenAldrtFieldsWithRangesAndDefaults`.

**Exit criteria**

- [ ] The named tests pass.

**Expected diff:** 1100 to 1600 lines.

### AL6: panel, translations, automation

**Objective and deliverables.** Section 2.5. The automation catalog and its commands have the 7 fields.

**Modules, files, and APIs**

- `ui/alcedo_main/qml/EditorDisplayTransformPanel.qml`: the section "ALDRT" with 7 `EditorAdjustmentValueModel`
  rows, each with its own `fieldKey`; the single EOTF list; the Peak Luminance rule; the method entry "ALDRT".
- `ui/alcedo_main/album_backend/editor_panel_presentation.cpp:126-165`: the snapshot map.
- `ui/alcedo_main/automation/commands/editor_commands.cpp:305-340,490-590`.
- `ui/alcedo_main/i18n/alcedo_main_zh_CN.ts`, `alcedo_main_en.ts`: edited by hand.
- The `alcedo-cli` documents of the skills repository: a separate pull request there.

**Rules:** the `alcedo-qml-ui` skill; `loadFromSnapshot` of the panel restores the 7 sliders; no explanatory
text in the panel; the method entry "OpenDRT" stays in the list until AL10, and ALDRT is selectable beside it.

**Tests and evidence**

- `tests/ui/editor_display_transform_snapshot_qml_test.cpp`: `AldrtSlidersSubmitTheirOwnFieldKeys`,
  `EotfListIsEqualForEachEncodingSpace`, `SnapshotRestoresTheSevenAldrtValues`. QML tests can pass with no
  assertion (#526): each test asserts through the C++ submitter double.
- `tests/automation/automation_editor_e2e_test.cpp`: `AutomationWritesAnAldrtFieldAndReadsItBack`.
- Manual check by the user: slider drag, history rows, reset, Negative Scan layout.

**Expected diff:** 900 to 1400 lines.

### AL7: Negative Scan shows through ALDRT

**Objective and deliverables.** Negative Scan resolves as ALDRT with the ALDRT values and the encoding of the
document. Its input is linear AP1 with 0.18 as mid grey, as before.

**Modules, files, and APIs**

- `edit/runtime/drt/drt_output_resolver.cpp:202-209`: the switch to `ALDRT`.
- `edit/runtime/vulkan/shader/film_print_scan.slang`, `vulkan_film_print_pass.cpp:743-752`: the ALDRT block at
  `kScanDrtOffset`.
- `app/editor_parameter_catalog.cpp:881-893`: a Negative Scan write carries the encoding fields only.
- `EditorDisplayTransformPanel.qml`: the section "ALDRT" with Negative Scan.
- `docs/roadmap/alcedo_studio/edit/film_print_drt_plan.md`, section 3.4, and
  `film_simulation/film_simulation_explained.md`.

**Tests and evidence** (`tests/edit/runtime/vulkan_film_print_test.cpp`, `drt_output_resolver_test.cpp`)

- `NegativeScanResolvesAsAldrtWithTheDocumentEncoding`.
- `NegativeScanMidGreyEqualsTheAldrtMidGrey`: a frame whose scan result is 0.18 renders to the ALDRT value of
  0.18.
- `NegativeScanAldrtSliderChangesTheScanRendering`.
- `NegativeScanOnOpenClReportsThatAldrtIsNotImplemented`.
- Manual check by the user: the look of Negative Scan on the sample negatives.

**Expected diff:** 500 to 900 lines.

### AL8: stored OpenDRT documents

**Objective and deliverables.** Section 2.3. AL8 and AL10 are one GitHub stack and land on `main` in one
operation, so `main` has no state in which a new document gets a method that reads as another method.

**Modules, files, and APIs**

- `drt_node_model.{hpp,cpp}`: `stored_open_drt_json`; the read and write rules; `MethodFromString` reads
  `open_drt` as `Aldrt`.
- `app/editor_parameter_write_parse.cpp:861`: `ParseDrtUpdate` carries the stored object; `ParseDetailedDrtParameters`
  (`:748`) is not called for a value that reads as ALDRT.
- `app/document_transfer_planner.cpp`, `app/preset_file.cpp`: rule 7.
- `app/raw_import_look_settings.cpp`: `open_drt` reads as `aldrt`.
- `include/ui/alcedo_main/album_backend/editor_behavior_preferences.hpp:43,72`: remembered film print JSON.
- `app/thumbnail_service.cpp`: rule 8.

**Implementation steps**

1. Verify the inference of section 4 on the thumbnail cache key. Select the owner operation for rule 8 and record
   it here.
2. Add the member and the JSON rules. Result: each expected serialized file with `open_drt` decodes as ALDRT and
   encodes to its bytes.
3. Change the parse of history values and the transfer rules.
4. Add a stored project of version 0.3.8 with OpenDRT documents (an Arriba look, a custom tonescale, an HDR
   encoding, and history rows of field `odt`) to `tests/resources/compat/`.

**Primary success call chain:** project open -> `TryDecodeRootState` -> `DrtParamsModel::LoadJson` (method
`Aldrt`, stored object kept) -> `ComputeRootId` equals the stored id -> render with the default ALDRT values and
the stored encoding.

**Primary failure call chain:** a history value of field `odt` with an invalid `peak_luminance` -> the parse
returns the error of today; the reinterpretation adds no new failure.

**Tests and evidence**

- `StoredOpenDrtRootDecodesAsAldrtAndKeepsItsRootId`.
- `StoredOpenDrtDocumentKeepsEncodingSpaceEotfAndPeak`.
- `StoredOpenDrtParametersDoNotChangeTheResolvedTransform`: two documents that differ only in `open_drt` resolve
  to equal `TO_OUTPUT_Params`.
- `FirstOdtWriteRemovesTheStoredObjectAndUndoRestoresIt`.
- `AldrtSliderWriteKeepsTheStoredObject`.
- `UndoAndRedoAcrossStoredOdtHistoryRowsKeepTheDocumentBytes`.
- `PresetOfBeforeAppliesAsAldrtWithDefaultValues`, `ImportLookOpenDrtReadsAsAldrt`.
- `ThumbnailOfAStoredOpenDrtDocumentIsRenderedAgain`.

**Expected diff:** 1000 to 1600 lines.

### AL9: macOS starts on Vulkan by default

**Objective and deliverables.** With decision D1: the default backend of macOS is Vulkan, Metal is the start
fallback and has the label `Metal (Deprecated)` in Settings. `AGENTS.md` and the Vulkan plan (rows A and B, the
platform table) state it.

**Modules:** the backend default and the Settings list of `app/` and `ui/alcedo_main/` (the owners of VK24);
`AGENTS.md`; `vulkan_compute_backend_plan.md`.

**Tests and evidence:** `MacDefaultBackendIsVulkanAndTheStartFallbackIsMetal`; on the Mac, the editor opens a
RAW file on Vulkan and the first frame shows; the times of AL3 on the M4.

**Expected diff:** 300 to 600 lines.

### AL10: ALDRT is the default

**Objective and deliverables.** A new RAW document and a new scene-linear raster document have method ALDRT.
The method list has ALDRT, ACES 2.0, Film Print.

**Modules, files, and APIs**

- `include/edit/graph/pipeline_document.hpp:199-241`, `pipeline_document.cpp:448-544`:
  `kDefaultPipelineDrtMethod = DrtMethod::Aldrt`; `RawImportLook` without `open_drt_look_preset`;
  `RawImportOpenDrtLookPresets()` removed.
- `drt_node_model.hpp:119`: `DrtPayload::method = DrtMethod::Aldrt`.
- `RawImportLookSettingsSection.qml`, `raw_import_look_settings_model.{hpp,cpp}`.
- `EditorDisplayTransformPanel.qml`: the entry and the section "OpenDRT" removed.
- Tests: each test that renders a default RAW document on a backend without ALDRT.

**Implementation steps**

1. List the tests that render the default RAW document through `TestDefault`, OpenCL, CUDA, or Metal. Record the
   list in the phase issue before the change.
2. For each test: pass the Vulkan backend when the test checks the pipeline, or set ACES 2.0 when the test
   checks a stage in front of the DRT. A test that compares stored pixels of the DRT loses that comparison and
   keeps its other assertions.
3. Change the defaults and the lists.

**Stop condition.** When the list of step 1 needs more than 2000 changed lines, the test move becomes its own
phase in front of AL10.

**Tests and evidence**

- `DefaultPipelineDocumentHasAldrtAndLensCorrectionOff`, `SceneLinearRasterDocumentHasAldrt`,
  `DisplayReferredRasterDocumentKeepsAces20`.
- `MethodListHasAldrtAcesAndFilmPrint`.
- The record has the list of step 1 with the selected change of each test.

**Expected diff:** 900 to 1700 lines.

### AL11: archive of OpenDRT, host and Vulkan

**Objective and deliverables.** The build has no OpenDRT host code and no OpenDRT Vulkan code.

**Rules:** move a complete OpenDRT file to `alcedo_studio/deprecated/open_drt/` with `git mv`. In a file that
also holds ACES 2.0 or shared code, remove the OpenDRT functions by their names (`DrtOdrt*`,
`DrtOpenDrtTransformFwd`, `ALCEDO_VK_DRT_ODRT_*`) and copy them to one archive file. The archive has a README
with the source revision and the licence note.

**Modules:** `open_drt_runtime.{hpp,cpp}`; `drt_display.slangh`; `vulkan_drt_layout.h`; `vulkan_drt_params.cpp`;
`color_utils.hpp` (`OpenDRTParams`, `ODTMethod::OPEN_DRT`); `drt_node_model` (`OpenDrtDetailedParams`, the
OpenDRT fields of `DrtPayload`, `DrtDirty::OpenDrt`, `DetailedToJson`); `editor_parameter_catalog.cpp:545-582`;
`ParseDetailedDrtParameters`; `profile_tone_reference.cpp:36,52`; the OpenDRT tests of the Vulkan and host
suites.

**Tests and evidence**

- `VulkanDrtParamBlockHasNoOpenDrtWords` (the size of the block is recorded).
- The tests of AL8 pass with the OpenDRT fields removed: the stored object is the only OpenDRT data.
- A search of `alcedo_studio/src` for `OpenDrt`, `open_drt`, `ODRT`, and `OpenDRT` gives only the stored
  spelling of section 2.3, the other backends (AL12), and their comments.
- A removed kernel group leaves stale `.spv` files in the build folder: delete them before the catalog test.

**Expected diff:** 800 to 1500 changed lines without the moved files.

### AL12: archive of OpenDRT, other backends and notices

**Objective and deliverables.** Metal, OpenCL, and CUDA have no OpenDRT code. The notices name ALDRT.

**Modules:** `drt_opendrt.metal`, the OpenDRT part of `drt.metal` and `MetalDrtOpenParams`; the OpenDRT part of
`cst.cl`, `drt_params.cl`, `OpenClOpenDRTParams`; `open_drt_funcs.cuh`, `open_drt_const.cuh`,
`CudaDrtOpenDrtParams`; `film_print_scan.{metal,cl}` and the Negative Scan part of `cuda_film_print_pass.cu`
(Negative Scan has the named error there since AL2); `config/DRTs/OpenDRT.dctl`; `NOTICE:36-37`;
`README.md:231,238`; `AboutPage.qml:66-68` (a credit of ALDRT with its sources of section "Sources of the parts"
of the lab design); the OpenDRT tests and stored parameter bytes of the three backends.

**Tests and evidence**

- Each backend builds, and its ACES 2.0 and print-form tests pass on the computers that can run them.
- `MetalDrtParameterBytes...` and `CudaDrtParameterBytes...` tests lose the OpenDRT bytes and keep the ACES bytes.
- Issue #1235 (Metal OpenDRT gives black for a neutral input) closes with a link to this phase.
- The search of AL11 gives only the stored spelling.

**Expected diff:** 900 to 1600 changed lines without the moved files.

---

## 8. Cross-phase acceptance matrix

| Behavior | Expected result | Phase |
| --- | --- | --- |
| New RAW document | Method ALDRT, 7 defaults, Rec.709 with Gamma 2.2 | AL10 |
| Slider drag and release | One history row with the label of the slider; the viewport shows the value during the drag | AL5, AL6 |
| Value at a range end | Finite image; luminance rises with the exposure | AL1, AL2 |
| Value outside the range (automation) | Range error; no history row | AL5 |
| Project of 0.3.8 with OpenDRT documents | Opens; each root id is valid; the rendering is ALDRT with the stored encoding | AL8 |
| Undo across the first `odt` write of such a document | The document bytes of before return | AL8 |
| Close and open again after an ALDRT slider change | The value and the history row return | AL5, AL8 |
| Rec.2020 with sRGB, Rec.709 with ST 2084 | Renders, shows, exports with a profile | AL4 |
| Export of a pair with no profile | Export error; no file | AL4 |
| Negative Scan | ALDRT rendering; the 7 sliders act | AL7 |
| ALDRT on OpenCL, CUDA, Metal | Named error; no substitute image | AL2 |
| 45 MP export time of the DRT dispatch | At most 1.05 of the OpenDRT time | AL3 |
| Paste of adjustments between two versions | Only the ALDRT fields that differ are written | AL5 |
| Preset file of before | Applies as ALDRT with defaults | AL8 |

---

## 9. Build and evidence rules

- Windows: `cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4` from the PowerShell tool, with
  the targets of the phase. Tests use the debug build. The measurement tool of AL3 uses `win_release`.
- macOS (AL3, AL9, AL12): `macos_debug` with `-DALCEDO_BUILD_TESTS=ON` in `build/macos-debug`.
- Before a test run on Windows, add `build/debug/vcpkg_installed/x64-windows/debug/bin` to `PATH`. Run GPU
  tests with `ctest -j 1`. Confirm that `ctest -N -R '<pattern>'` lists the tests before a run.
- Run the suites of the changed code and of its direct callers. The full suite is not run.
- Vulkan tests record the validation message count; run the binary directly to read it.
- Logs and evidence go to `build/tmp/aldrt_<phase>/`.
- A test does not compare with stored pixels. The kernel is compared with `aldrt::RenderPixel`, and the host
  reference with the properties of the lab design.
- Record an unavailable backend or display as unavailable, not as a pass.
- Manual checks by the user: the look on the sample RAW files (AL6), Negative Scan (AL7), HDR output on an HDR
  display (AL4), macOS (AL9).

---

## 10. Risks and stop conditions

| Risk | Detection | Response |
| --- | --- | --- |
| The ALDRT kernel is slower than OpenDRT | AL3 rows | Kernel work within section 5.3; then the failure rule of AL3 |
| A lab default changes after AL1 | A new lab tag | Change the default before AL10 ships; after that, a format decision by the user |
| The stored object does not serialize to the bytes of before (number format) | `StoredOpenDrtRootDecodesAsAldrtAndKeepsItsRootId` on the 0.3.8 project | Keep the source text of the object in place of the parsed value |
| Many tests render the default document on OpenCL | Step 1 of AL10 | The stop condition of AL10 |
| ACES 2.0 cannot encode a pair | Step 1 of AL4 | Correct the precompute; ACES 2.0 is first-party code |
| LittleCMS of the build has no `cicp` tag support | AL4 build | Write the tag bytes through the raw tag API; record it |
| MoltenVK compiles the kernel to slow MSL | AL3 on the M4 | Read the MSL (`MVK_CONFIG_SHADER_DUMP_DIR`); change the Slang form |
| D1 is "no" | Before AL9 | Stop. The plan needs a Metal kernel phase and a second speed target; update the plan first |

Stop a phase and update this plan when the source audit does not agree with the branch, when a phase can pass
2000 lines, when an owner API of section 4 does not exist, or when an operation needs a fallback.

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
| AL0 | #1344 |
| AL1 | #1345 |
| AL2 | #1346 |
| AL3 | #1347 |
| AL4 | #1348 |
| AL5 | #1349 |
| AL6 | #1350 |
| AL7 | #1351 |
| AL8 | #1352 |
| AL9 | #1353 |
| AL10 | #1354 |
| AL11 | #1355 |
| AL12 | #1356 |
