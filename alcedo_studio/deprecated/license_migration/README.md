# Files removed for the licence migration

Alcedo Studio moves from GPL-3.0-only to the Apache License, Version 2.0 (#1444). The project cannot distribute code that derives from GPL-3.0 sources under the new licence. The files in this record held such code, or parameter sets and constants taken from it. They are removed from the repository and are not distributed any more. This record states what each group of files did.

- The files are not in the repository, in a package, or in a release after this change.
- The maintainer keeps a private copy for reference. It is not public, and no build uses it.
- The Git history before this change still holds the files. Each revision in that history keeps the licence that it had: GPL-3.0-only.
- Do not restore one of these files, and do not write new code from them. A replacement comes from papers and public specifications only.
- The paths below are relative to `alcedo_studio/deprecated/`. The paths of the sections "OpenDRT of the host code and the Vulkan backend" and "RCD demosaic of the Vulkan backend" are relative to the repository root.

Source revision of the removed archive files: `90573184e`. The sections "OpenDRT of the host code and the Vulkan backend" and "RCD demosaic of the Vulkan backend" state their own source revisions.

## RCD demosaic

Upstream: [LuisSR/RCD-Demosaicing](https://github.com/LuisSR/RCD-Demosaicing), GPL-3.0.

The Ratio Corrected Demosaicing of a Bayer CFA into R, G, and B planes: the CPU function of the legacy `RawProcessor`, and the CUDA, OpenCL, and Metal kernels with their host functions and one comparison test. It was the Bayer demosaic of these backends.

| Removed path |
| --- |
| `cuda_backend/src/decoders/processor/operators/gpu/cuda_debayer_rcd.cu` |
| `cuda_backend/src/include/decoders/processor/operators/gpu/cuda_debayer_rcd.hpp` |
| `legacy_pipeline/src/decoders/processor/operators/cpu/debayer_rcd.cpp` |
| `legacy_pipeline/src/decoders/processor/operators/gpu/metal_debayer_rcd.cpp` |
| `legacy_pipeline/src/decoders/processor/operators/gpu/opencl_debayer_rcd.cpp` |
| `legacy_pipeline/src/include/decoders/processor/operators/cpu/debayer_rcd.hpp` |
| `legacy_pipeline/src/include/decoders/processor/operators/gpu/metal_debayer_rcd.hpp` |
| `legacy_pipeline/src/include/decoders/processor/operators/gpu/opencl_debayer_rcd.hpp` |
| `legacy_pipeline/tests/raw/opencl_cuda_rcd_compare_test.cpp` |
| `metal_backend/src/decoders/processor/operators/gpu/metal_shader/debayer_rcd.metal` |
| `opencl_backend/src/decoders/processor/operators/gpu/opencl_shader/debayer_rcd.cl` |

## Opposed highlight reconstruction

Upstream: [darktable](https://github.com/darktable-org/darktable) `src/iop/hlreconstruct/opposed.c`, GPL-3.0.

The inpaint-opposed reconstruction of clipped highlights: the CPU function of the legacy `RawProcessor`, the CUDA, OpenCL, Metal, and Vulkan kernels, their host functions, and the Vulkan test. `opencl_encode.cpp` held the host constants of the method together with the other OpenCL RAW encode functions. The Vulkan backend uses the censored Gaussian method of `docs/roadmap/alcedo_studio/edit/highlight_censored_gaussian_design.md` (#1275).

| Removed path |
| --- |
| `cuda_backend/src/decoders/processor/operators/gpu/cuda_highlight_reconstruct.cu` |
| `cuda_backend/src/include/decoders/processor/operators/gpu/cuda_highlight_reconstruct.hpp` |
| `legacy_pipeline/src/decoders/processor/operators/cpu/highlight_reconstruct.cpp` |
| `legacy_pipeline/src/decoders/processor/operators/gpu/metal_highlight_reconstruct.cpp` |
| `legacy_pipeline/src/decoders/processor/operators/gpu/opencl_highlight_reconstruct.cpp` |
| `legacy_pipeline/src/include/decoders/processor/operators/cpu/highlight_reconstruct.hpp` |
| `legacy_pipeline/src/include/decoders/processor/operators/gpu/metal_highlight_reconstruct.hpp` |
| `legacy_pipeline/src/include/decoders/processor/operators/gpu/opencl_highlight_reconstruct.hpp` |
| `opencl_backend/src/decoders/processor/operators/gpu/opencl_encode.cpp` |
| `opencl_backend/src/decoders/processor/operators/gpu/opencl_shader/highlight_reconstruct.cl` |
| `opposed_highlight_reconstruction/src/decoders/processor/operators/gpu/metal_shader/highlight_reconstruct.metal` |
| `opposed_highlight_reconstruction/src/decoders/processor/operators/gpu/vulkan_shader/highlight_reconstruct.slang` |
| `opposed_highlight_reconstruction/src/include/vulkan/vulkan_highlight_kernels.hpp` |
| `opposed_highlight_reconstruction/tests/raw/vulkan_highlight_reconstruct_test.cpp` |

## AMaZE demosaic

Upstream: AMaZE of Emil Martinec, through [RawTherapee](https://github.com/RawTherapee/RawTherapee), GPL-3.0.

An early CPU Bayer demosaic of the legacy `RawProcessor`. No release used it as the default method.

| Removed path |
| --- |
| `legacy_pipeline/src/decoders/processor/operators/cpu/debayer_amaze.cpp` |
| `legacy_pipeline/src/include/decoders/processor/operators/cpu/debayer_amaze.hpp` |

## OpenDRT display transform

Upstream: [open-display-transform](https://github.com/jedypod/open-display-transform) v1.1.0 of Jed Smith, GPL-3.0.

The OpenDRT output transform of the CUDA, OpenCL, and Metal backends and of the legacy pipeline: the kernel math, the look and tonescale preset tables, the host parameter resolution, the GPU parameter blocks that carry the OpenDRT parameter set, and the expected parameter blocks of the DRT tests (`*.bin`). ALDRT is the display transform of the application (#1343).

| Removed path |
| --- |
| `cuda_backend/src/edit/runtime/cuda/cuda_drt_runtime_state.cpp` |
| `cuda_backend/src/include/edit/runtime/cuda/cuda_drt_gpu_params.cuh` |
| `cuda_backend/src/include/edit/runtime/cuda/drt/open_drt_const.cuh` |
| `cuda_backend/src/include/edit/runtime/cuda/drt/open_drt_funcs.cuh` |
| `cuda_backend/tests/resources/expected_parameters/drt/cuda_opendrt_arriba_p3d65_gamma22_expected_params.bin` |
| `cuda_backend/tests/resources/expected_parameters/drt/cuda_opendrt_arriba_rec2020_hlg_1000nit_expected_params.bin` |
| `cuda_backend/tests/resources/expected_parameters/drt/cuda_opendrt_arriba_rec2020_pq_1000nit_expected_params.bin` |
| `cuda_backend/tests/resources/expected_parameters/drt/cuda_opendrt_arriba_rec709_gamma22_expected_params.bin` |
| `cuda_backend/tests/resources/expected_parameters/drt/cuda_opendrt_standard_p3d65_gamma22_expected_params.bin` |
| `cuda_backend/tests/resources/expected_parameters/drt/cuda_opendrt_standard_rec2020_hlg_1000nit_expected_params.bin` |
| `cuda_backend/tests/resources/expected_parameters/drt/cuda_opendrt_standard_rec2020_pq_1000nit_expected_params.bin` |
| `cuda_backend/tests/resources/expected_parameters/drt/cuda_opendrt_standard_rec709_gamma22_expected_params.bin` |
| `legacy_pipeline/src/edit/operators/GPU_kernels/metal_shader/common.metal` |
| `legacy_pipeline/src/edit/operators/GPU_kernels/metal_shader/cst.metal` |
| `legacy_pipeline/src/edit/operators/cst/odt_op.cpp` |
| `legacy_pipeline/src/include/edit/operators/GPU_kernels/fused_param.hpp` |
| `legacy_pipeline/src/include/edit/operators/GPU_kernels/metal_param.hpp` |
| `legacy_pipeline/src/include/edit/operators/GPU_kernels/opencl_param.hpp` |
| `legacy_pipeline/src/include/edit/operators/GPU_kernels/param.cuh` |
| `legacy_pipeline/src/include/edit/pipeline/default_pipeline_params.hpp` |
| `metal_backend/src/edit/runtime/metal/metal_drt_params.cpp` |
| `metal_backend/src/edit/runtime/metal/shader/drt.metal` |
| `metal_backend/src/edit/runtime/metal/shader/drt_opendrt.metal` |
| `metal_backend/src/include/edit/runtime/metal/metal_drt_gpu_params.hpp` |
| `metal_backend/tests/resources/expected_parameters/drt/metal_opendrt_arriba_p3d65_gamma22_expected_params.bin` |
| `metal_backend/tests/resources/expected_parameters/drt/metal_opendrt_arriba_rec2020_hlg_1000nit_expected_params.bin` |
| `metal_backend/tests/resources/expected_parameters/drt/metal_opendrt_arriba_rec2020_pq_1000nit_expected_params.bin` |
| `metal_backend/tests/resources/expected_parameters/drt/metal_opendrt_arriba_rec709_gamma22_expected_params.bin` |
| `metal_backend/tests/resources/expected_parameters/drt/metal_opendrt_standard_p3d65_gamma22_expected_params.bin` |
| `metal_backend/tests/resources/expected_parameters/drt/metal_opendrt_standard_rec2020_hlg_1000nit_expected_params.bin` |
| `metal_backend/tests/resources/expected_parameters/drt/metal_opendrt_standard_rec2020_pq_1000nit_expected_params.bin` |
| `metal_backend/tests/resources/expected_parameters/drt/metal_opendrt_standard_rec709_gamma22_expected_params.bin` |
| `opencl_backend/src/edit/runtime/opencl/opencl_drt_params.cpp` |
| `opencl_backend/src/edit/runtime/opencl/shader/cst.cl` |
| `opencl_backend/src/edit/runtime/opencl/shader/drt_params.cl` |
| `opencl_backend/src/include/edit/runtime/opencl/opencl_drt_gpu_params.hpp` |
| `opencl_backend/tests/resources/expected_parameters/drt/opencl_opendrt_arriba_p3d65_gamma22_expected_params.bin` |
| `opencl_backend/tests/resources/expected_parameters/drt/opencl_opendrt_arriba_rec2020_hlg_1000nit_expected_params.bin` |
| `opencl_backend/tests/resources/expected_parameters/drt/opencl_opendrt_arriba_rec2020_pq_1000nit_expected_params.bin` |
| `opencl_backend/tests/resources/expected_parameters/drt/opencl_opendrt_arriba_rec709_gamma22_expected_params.bin` |
| `opencl_backend/tests/resources/expected_parameters/drt/opencl_opendrt_standard_p3d65_gamma22_expected_params.bin` |
| `opencl_backend/tests/resources/expected_parameters/drt/opencl_opendrt_standard_rec2020_hlg_1000nit_expected_params.bin` |
| `opencl_backend/tests/resources/expected_parameters/drt/opencl_opendrt_standard_rec2020_pq_1000nit_expected_params.bin` |
| `opencl_backend/tests/resources/expected_parameters/drt/opencl_opendrt_standard_rec709_gamma22_expected_params.bin` |

## OpenDRT of the host code and the Vulkan backend

Upstream: [open-display-transform](https://github.com/jedypod/open-display-transform) v1.1.0 of Jed Smith, GPL-3.0.

The OpenDRT output transform of the host code and of the Vulkan backend, the last OpenDRT code of the repository. It is removed for the licence migration and is not distributed any more (#1349). ALDRT is the display transform of the application; ACES 2.0 and Film Print stay. A stored document with the method `open_drt` opens as ALDRT: the model keeps the stored object unchanged and reads no value from it (`docs/roadmap/alcedo_studio/edit/aldrt_display_transform_plan.md`, section 2.3).

The paths of this section are relative to the repository root. Source revision of the removed files and of the cut parts: `66b01f719`.

Removed files:

| Removed path | Purpose |
| --- | --- |
| `alcedo_studio/src/config/DRTs/OpenDRT.dctl` | The upstream DCTL source of OpenDRT v1.1.0, kept as the reference of the port. No build step read it. |
| `alcedo_studio/src/edit/runtime/drt/open_drt_runtime.cpp` | The host parameter resolution: the look, tonescale, and creative white preset tables, the display gamut and EOTF selection, the tonescale precompute, and the cache of the resolved parameter sets. |
| `alcedo_studio/src/include/edit/runtime/drt/open_drt_runtime.hpp` | The preset enumerations, the settings structures, and the declarations of the host parameter resolution. |
| `alcedo_studio/tests/edit/runtime/drt_expected_data_support.hpp` | The configuration matrix (ACES 2.0 and two OpenDRT looks, four encodings) of the stored parameter blocks of the archived backends. No test of the build used it. |

Shared files with cut parts (the files stay; the named parts are removed):

| Path | Cut parts |
| --- | --- |
| `alcedo_studio/src/edit/runtime/vulkan/shader/drt_display.slangh` | The kernel math: `DrtOpenDrtTransformFwd`, the `DrtOdrt*` functions, `DrtRows`, `kDrtOpenDrtSqrt3`, and the OpenDRT branch of `DrtDisplayPixel`. |
| `alcedo_studio/src/include/edit/runtime/vulkan/vulkan_drt_layout.h` | The 82 `ALCEDO_VK_DRT_ODRT_*` words of the GPU parameter block. |
| `alcedo_studio/src/edit/runtime/vulkan/vulkan_drt_params.cpp` | `PutOpenDrt`, which copied the resolved parameter set into the parameter block. |
| `alcedo_studio/src/include/edit/operators/utils/color_utils.hpp` | `OpenDRTParams` (the resolved parameter set with its default values), `ODTMethod::OPEN_DRT`, `TO_OUTPUT_Params::open_drt_params_`, `ODTMethodFromString`, and `ODTMethodToString`. |
| `alcedo_studio/src/include/edit/graph/drt_node_model.hpp` | `OpenDrtDetailedParams` (53 detailed values with their defaults), the OpenDRT fields of `DrtPayload` and of `DrtParameterUpdate` (look, tonescale, and creative white presets, 4 scalars, the detailed values), their accessors of `DrtParamsModel`, `DrtMethod::OpenDrt`, and `DrtDirty::OpenDrt`. |
| `alcedo_studio/src/edit/graph/drt_node_model.cpp` | `DetailedEqual`, the OpenDRT accessors, and the OpenDRT part of `DrtParamsModel::ApplyUpdate`. |
| `alcedo_studio/src/edit/runtime/drt/drt_output_resolver.cpp` | `ToOpenDrtDetail`, `ToOpenDrtSettings`, and the OpenDRT branch of `DrtOutputResolver::Resolve`. |
| `alcedo_studio/src/edit/runtime/profile_tone_reference.cpp` | `OpenDrtNeutral` (the achromatic path of the transform), `SafePow`, and `DefaultOpenDrtParams`. |
| `alcedo_studio/src/include/edit/runtime/profile_tone_reference.hpp` | The OpenDRT parameter member of `ProfileToneNeutralResponse`. |
| `alcedo_studio/tests/edit/runtime/drt_output_resolver_test.cpp` | The tests of the OpenDRT parameter resolution. |
| `alcedo_studio/tests/edit/runtime/vulkan_drt_test.cpp` | The checks of the OpenDRT words of the parameter block and the OpenDRT kernel cases. |
| `alcedo_studio/tests/edit/runtime/profile_tone_reference_test.cpp` | The checks of the OpenDRT neutral response. |

## RCD demosaic of the Vulkan backend

Upstream: [LuisSR/RCD-Demosaicing](https://github.com/LuisSR/RCD-Demosaicing), GPL-3.0.

The Slang form of the RCD demosaic, the last RCD code of the repository, and its host code. It was the method `Legacy` of a Bayer CFA and the demosaic of a reduced-resolution Bayer input. It is removed for the licence migration and is not distributed any more (#1442). The LMMSE demosaic, written from the paper of Zhang and Wu (2005), is the Bayer method; Neural Engine stays. A stored `legacy`, `classical`, or `default` method of a Bayer document renders with LMMSE, and the stored value does not change. The method `Legacy` of an X-Trans CFA is the X-Trans interpolation (dcraw, Frank Markesteijn), which holds no RCD code; it stays.

The paths of this section are relative to the repository root. Source revision of the removed files and of the cut parts: `73985694e`.

Removed files:

| Removed path | Purpose |
| --- | --- |
| `alcedo_studio/src/decoders/processor/operators/gpu/vulkan_shader/debayer_rcd.slang` | The kernel group `debayer_rcd`: the five RCD kernels (`rcd_init_and_vh`, `rcd_green_at_rb`, `rcd_pq_dir`, `rcd_rb_at_rb`, `rcd_rb_at_g`) on planes at device addresses. |
| `alcedo_studio/src/include/vulkan/vulkan_debayer_rcd_kernels.hpp` | The kernel names, the order of the five kernels, and the push constant layout (`RcdPushConstants`, `SinglePlaneParams`) of the kernel group. |

Shared files with cut parts (the files stay; the named parts are removed):

| Path | Cut parts |
| --- | --- |
| `alcedo_studio/src/include/decoders/processor/operators/gpu/vulkan_raw_encode.hpp` | `RcdPlanes` and the declaration of `EncodeBayerRcd`. |
| `alcedo_studio/src/decoders/processor/operators/gpu/vulkan_raw_encode.cpp` | `EncodeBayerRcd`, which recorded the five RCD dispatches. |
| `alcedo_studio/src/edit/runtime/vulkan/vulkan_develop_pass.cpp` | The RCD branch of `EncodeCfaInput`: the five planes, `EncodeBayerRcd`, and the pack or the highlight reconstruction of the RCD planes. |
| `alcedo_studio/tests/raw/vulkan_raw_operators_test.cpp` | `RcdOnVulkan`, the test `BayerRcdOfARealRawGivesFiniteValues`, and the RCD stage of the recording test. |
| `alcedo_studio/tests/raw/vulkan_lmmse_demosaic_test.cpp` | The comparison of the LMMSE error with the RCD error on photos mosaiced again (`GreenErrorOnPhotosMosaicedAgainIsBelowTheErrorOfRcd`). |
| `alcedo_studio/tests/edit/runtime/vulkan_develop_test.cpp` | The RCD chain of the highlight reconstruction test, the RCD comparisons of the LMMSE tests, and the stage completion test of the RCD planes. |

## Nikon Z-mount lens IDs from Exiv2

Upstream: [Exiv2](https://github.com/Exiv2/exiv2) `src/nikonmn_int.cpp` (table `nikonZMountLensId`, revision `8c7eaff2`), GPL-2.0-or-later.

`config/nikon_lens/id_map.json` names the lens of a Nikon RAW file from its lens ID. Six of its Z-mount IDs came from the Exiv2 table, because ExifTool did not list them. They are removed and are not distributed any more (#1443). The other entries come from ExifTool 13.66 (`THIRD_PARTY_NOTICE.txt`, item 35); ExifTool 13.66 does not list these six IDs either, so a file with one of these lenses has no lens name from the ID table. The ID 57346 is in the map again, read from a Nikon Z6 III NEF of the Tamron 35-150mm F/2-2.8 Di III VXD A058Z (#1479): `scripts/nikon_lens_ids_from_files.json` records the lens ID and the EXIF LensModel of that file, and its name is that LensModel. The application does not link Exiv2 any more: the own reader `ReadFileMetadata` (`image/file_metadata.hpp`) reads the EXIF and XMP.

The paths of this section are relative to the repository root. Source revision of the cut parts: `fbd44417b`.

Shared files with cut parts (the files stay; the named parts are removed):

| Path | Cut parts |
| --- | --- |
| `alcedo_studio/src/config/nikon_lens/id_map.json` | The Z-mount IDs 53 (Nikkor Z DX 16-50mm f/2.8 VR), 55 (Nikkor Z DX MC 35mm f/1.7), 2820 (Viltrox AF 16mm F1.8), 2822 (Viltrox AF 20mm F2.8), 53251 (Sigma 56mm F1.4 DC DN, C), and 57346 (Tamron 35-150mm F/2-2.8 Di III VXD), and the Exiv2 source in `meta`. |
| `scripts/build_nikon_lens_id_map.py` | The reader of the Exiv2 table (`--exiv2-nikonmn-int`, `--exiv2-revision`). |
| `alcedo_studio/tests/edit/runtime/lens_calibration_resolver_test.cpp` | The Lensfun match of the ID 53 in `NikonZLensIdNamesMatchAddedLensfunProfiles`. |
