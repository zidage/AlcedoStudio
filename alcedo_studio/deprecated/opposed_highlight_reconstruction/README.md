# Opposed highlight reconstruction of the Vulkan and Metal backends (archived)

This directory keeps the Vulkan and Metal forms of the opposed highlight reconstruction, kept for
reference only. The method is adapted from darktable (GPL-3.0). Since #1275 the Vulkan and Metal
backends use the highlight reconstruction of
`docs/roadmap/alcedo_studio/edit/highlight_censored_gaussian_design.md`. The deprecated OpenCL and
CUDA backends keep the opposed method in `alcedo_studio/src` until they are archived.

- The files are not built, formatted, tidied, installed, or packaged. No CMake target, source
  list, include directory, compile definition, install rule, `format` target, or `tidy` target
  refers to this directory.
- They do not compile against the current tree: the encode functions that they call were removed
  from `vulkan_raw_encode.{hpp,cpp}` and `metal_encode.{hpp,cpp}`.
- Each file keeps its original path relative to `alcedo_studio/`. The files moved with `git mv`
  and no content change, so `git log --follow` shows their history.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/decoders/processor/operators/gpu/vulkan_shader/highlight_reconstruct.slang` | Vulkan kernel group `highlight_reconstruct` (plan phase VK5) |
| `src/include/vulkan/vulkan_highlight_kernels.hpp` | Its kernel names and push constant layouts |
| `tests/raw/vulkan_highlight_reconstruct_test.cpp` | `VulkanHighlightReconstructTest`: the Vulkan form against the OpenCL form |
| `src/decoders/processor/operators/gpu/metal_shader/highlight_reconstruct.metal` | Metal kernels `hlr_accumulate_stats` and `hlr_reconstruct_tex` |
