# Vulkan reference backend comparison (archived)

This directory keeps the helpers that compared a Vulkan test result with the same render on a
second GPU backend, kept for reference only. The Vulkan pass tests of #1036 (decision B9) ran each
pass on Vulkan and on OpenCL (Windows) or Metal (macOS), on the same GPU, and compared the two
results value by value.

Vulkan is the only GPU backend from the plan `docs/roadmap/alcedo_studio/edit/vulkan_only_backend_plan.md`
(tracking issue #1408). Phase VO4 (#1411) removes the second backend from the Vulkan tests: each
test checks the Vulkan result alone (size, finite values, value range, the effect of a parameter)
and compares it only with a host evaluation of the same equations or with another Vulkan result.
The download and comparison helpers that the tests keep are in
`alcedo_studio/tests/edit/runtime/vulkan_pass_test_support.hpp`.

- The files are not built, installed, or packaged. No CMake target, source list, or test
  registration refers to this directory.
- The files keep their original paths relative to `alcedo_studio/`, for example
  `alcedo_studio/tests/vulkan/vulkan_opencl_comparison.hpp` is now
  `alcedo_studio/deprecated/vulkan_reference_comparison/tests/vulkan/vulkan_opencl_comparison.hpp`.
  They moved with `git mv` and no content change, so `git log --follow` shows their history.
  The last revision that built them is `9c8353c` (`feature/vulkan-session-marker-removal-1410`,
  2026-12-06).
- The comparison cases, the reference tolerances, and the CMake options
  `ALCEDO_VULKAN_NEURAL_CUDA_REFERENCE`, `ALCEDO_VULKAN_FILM_PRINT_CUDA_REFERENCE`, and
  `ALCEDO_VULKAN_NN_BENCHMARK_CUDA` were removed from the test files that remain; `git show 9c8353c`
  has them.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `tests/edit/runtime/vulkan_reference_backend_support.hpp` | The reference backend (OpenCL, else Metal) of the Vulkan pass tests, its pass functions, and the comparison of two RGBA32F images |
| `tests/vulkan/vulkan_opencl_comparison.hpp` | OpenCL on the GPU of the Vulkan context, the value comparison of a Vulkan and an OpenCL result, and an OpenCL test program of product sources |
