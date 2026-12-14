# Opposed highlight reconstruction of the Vulkan and Metal backends (removed)

This directory held the Vulkan and Metal forms of the opposed highlight reconstruction. The method
is adapted from darktable (GPL-3.0). Since #1275 the Vulkan backend uses the highlight
reconstruction of `docs/roadmap/alcedo_studio/edit/highlight_censored_gaussian_design.md`.

The files are removed for the licence migration and are not distributed any more. See
[`../license_migration/README.md`](../license_migration/README.md).

| Removed path | What it held |
| --- | --- |
| `src/decoders/processor/operators/gpu/vulkan_shader/highlight_reconstruct.slang` | Vulkan kernel group `highlight_reconstruct` (plan phase VK5) |
| `src/include/vulkan/vulkan_highlight_kernels.hpp` | Its kernel names and push constant layouts |
| `tests/raw/vulkan_highlight_reconstruct_test.cpp` | `VulkanHighlightReconstructTest`: the Vulkan form against the OpenCL form |
| `src/decoders/processor/operators/gpu/metal_shader/highlight_reconstruct.metal` | Metal kernels `hlr_accumulate_stats` and `hlr_reconstruct_tex` |
