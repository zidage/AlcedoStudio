# Files removed for the licence migration

Alcedo Studio moves from GPL-3.0-only to a permissive licence. The project cannot distribute code that derives from GPL-3.0 sources under the new licence. The files in this record held such code, or parameter sets and constants taken from it. They are removed from the repository and are not distributed any more. This record states what each group of files did.

- The files are not in the repository, in a package, or in a release after this change.
- The maintainer keeps a private copy for reference. It is not public, and no build uses it.
- The Git history before this change still holds the files. Each revision in that history keeps the licence that it had: GPL-3.0-only.
- Do not restore one of these files, and do not write new code from them. A replacement comes from papers and public specifications only.
- The paths below are relative to `alcedo_studio/deprecated/`.

Source revision of the removed archive files: `90573184e`.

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
