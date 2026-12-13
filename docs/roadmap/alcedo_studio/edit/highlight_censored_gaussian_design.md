# Highlight reconstruction by a local censored Gaussian estimate: design

Status: implemented on the Vulkan and Metal backends (2026-11-30). Issue: #1275. The statistics
of sections 3.2, 3.4, and 3.5 have the form of the second change of 2026-11-30 (section 5.7): the
ratio of a channel pair comes from the texels where the third channel is censored.

## 1. Goal

A clipped channel of a RAW photo holds the white level in place of the scene value. Highlight
reconstruction estimates the scene value of each clipped channel from the channels of the same
texel that are not clipped and from the colors around the texel.

The earlier method of the project is the opposed method of darktable (GPL-3.0). It has a pink cast
with two and three clipped channels, and one chrominance offset for the whole image. This design
replaces it on the Vulkan and Metal backends with a method written from published papers and
mathematics. The code comes from the papers and the equations below only (clean-room rule of
#1275 for the darktable, RawTherapee, and LibRaw highlight sources).

Source files:

| File | Content |
| --- | --- |
| `include/decoders/processor/operators/highlight_censored_gaussian.hpp` | Parameters, clip levels, pyramid layout (shared by the backends and the tests) |
| `decoders/processor/operators/gpu/vulkan_shader/highlight_censored_gaussian.slang` | Vulkan kernel group `highlight_censored_gaussian` |
| `include/vulkan/vulkan_highlight_censored_gaussian_kernels.hpp` | Kernel names and push constant layouts |
| `{include/,}decoders/processor/operators/gpu/vulkan_highlight_reconstruct.{hpp,cpp}` | Encode functions `EncodeHighlightPlanesAndPack`, `EncodeHighlightRgbaAndPack` |
| `decoders/processor/operators/gpu/metal_shader/highlight_censored_gaussian.metal` | Metal kernels |
| `decoders/processor/operators/gpu/metal_encode.cpp` | Metal encode function `EncodeHighlightReconstruct` |
| `tests/raw/highlight_censored_gaussian_host.hpp` | Host form of the equations for the tests |
| `tests/raw/vulkan_highlight_censored_gaussian_test.cpp` | `VulkanHighlightCensoredGaussianTest` |

The deprecated OpenCL and CUDA backends keep the opposed method until they are archived. The
earlier Vulkan and Metal forms of the opposed method are in
`alcedo_studio/deprecated/opposed_highlight_reconstruction/`.

## 2. Sources

- X. Zhang and D. H. Brainard, "Estimation of saturated pixel values in digital color imaging",
  Journal of the Optical Society of America A 21 (12), 2004. The estimate of a saturated channel
  is the conditional mean of a Gaussian of the color values, given the channels that are not
  saturated and the fact that the saturated channel is at or above its clip level. The related
  patent US6731794 (HP) lapsed in 2008, and its term ended in 2022.
- A. Masood, J. Zhu, and M. Tappen, Computer Graphics Forum 28 (7), 2009: smooth channel ratios.
- I. Elboher and M. Werman, 2010: the color lines model.
- Patent US8861851 (Dolby, from Rouf, Lau, and Heidrich, CVPR Workshops 2012) is active until
  2032-11-30. It claims hue in-painting from the boundary of a clipped region with a gradient
  domain solve. This method estimates each texel from local statistics only.

The patent states come from the Google Patents pages; they are an engineering reading of those
pages.

## 3. Method

The input is the crop of R, G, B values after the demosaic, white balanced and linear: three
planes (LMMSE and RCD) or an RGBA buffer (X-Trans, Neural Engine, decoded RGB). The estimation
runs on the natural log `x_k = ln v_k` of the value `v_k` of channel `k`.

### 3.1 Clip level and censoring

The clip level `c_k` of channel `k` is `m * g_k`, where `m` is the clip margin and `g_k` the white
balance gain of `k` relative to green, limited to [0.25, 4] (`ClipLevels`). The censoring weight
of a channel is

    t_k = smoothstep(s * c_k, c_k, v_k)

where `s` is the censoring start. A channel with `t_k > 0` is censored. The demosaic gives
clipped samples values a little below the clip level; the soft ramp from `s * c_k` to `c_k`
takes them in without a hard edge.

### 3.2 Statistics

A channel of a texel is usable when it is above the smallest value `v_min` and no texel within
the guard distance `d` (on both axes) has this channel censored. The guard keeps out the values
that the demosaic mixed with clipped samples. The statistics have two parts, both in the log
domain. They use the chroma `u = x_R - x_G` and `v = x_B - x_G`: every estimate of section 3.5
has coefficients that sum to 1, so it needs only the differences of the log values.

**Chroma moments.** A texel with three usable channels adds with the weight

    w = b^2,  b = max_k (v_k / c_k)

so that the bright texels, which are nearest to the clipped ones in brightness, count most. For
each cell of `n x n` texels the kernel adds 6 values: `W = sum w`, `M_u = sum w u`,
`M_v = sum w v`, `S_uu = sum w u u`, `S_vv = sum w v v`, and `S_uv = sum w u v`.

**Pair ratios.** For each pair of channels `(j, k)` = (R, G), (R, B), (G, B), a texel adds when
`j` and `k` are usable and the third channel is censored. These texels are the ring around a
region with two censored channels: one channel is clipped there, and the two other channels hold
scene values. Its weight is

    w_jk = (max(v_j / c_j, v_k / c_k) / s)^32

so that the texels where the pair is nearest to its clip level decide the ratio: they are the
texels at the edge of the region where the next channel clips. The kernel adds 2 values for each
pair: `W_jk = sum w_jk` and `D_jk = sum w_jk (x_j - x_k)`.

A cell has 12 values.

### 3.3 Window

The moments of one cell are too few inside a large clipped region. A pyramid gives a window with
a heavy tail:

1. Level 0 is the cell moments. Level `l + 1` has the sums of 2 x 2 cells of level `l`, up to a
   level of one cell.
2. From the last level down, the combined level `l` is the 3 x 3 binomial blur of moment level
   `l` (weights 1/4, 1/2, 1/4 on each axis; cells outside the level add nothing) plus `a` times
   the bilinear sample of combined level `l + 1` at the centre of the cell.

The level weight `a` is the decay 0.5 for each level divided by the area ratio 4. For a texel at
distance `r` from the samples the window then falls as `r^-3`, so the statistics of the whole
image reach the inner part of a large clipped region, and the near statistics decide where they
exist.

### 3.4 Local statistics

At a texel with a censored channel, the combined level 0 is sampled bilinearly at the position of
the texel. With the prior of weight `p_w`, mean 0 (neutral chroma), and variance `p_v` on each
channel, and the variance floor `f` on each channel:

    mu_u  = M_u / (W + p_w),  mu_v = M_v / (W + p_w)
    s_uu  = (S_uu + 2 p_w p_v) / (W + p_w) - mu_u^2 + 2 f
    s_vv  = (S_vv + 2 p_w p_v) / (W + p_w) - mu_v^2 + 2 f
    s_uv  = (S_uv + p_w p_v) / (W + p_w) - mu_u mu_v + f,  limited to 0.999 sqrt(s_uu s_vv)

A variance of `p_v` or `f` on each of R, G, B is `2 p_v` or `2 f` on `u` and on `v` and `p_v` or
`f` on their covariance (green is in both). The floor keeps the covariance positive definite.
The prior decides only where the image has no statistics.

The ratio of the pair `(j, k)` is

    r_jk = (D_jk + p_w m_jk) / (W_jk + p_w),  r_kj = -r_jk

where `m_jk` is the mean of `x_j - x_k` of the chroma moments (`mu_u`, `mu_u - mu_v`, or `-mu_v`).
The chroma moments decide only where the image has no ring texel of the pair.

### 3.5 Estimate of a channel

The estimate of channel `c` from known channels has regression coefficients that sum to 1. This
condition makes the estimate scale with the exposure: a texel twice as bright gets an estimate
twice as large.

- One known channel `a`: the coefficient is 1, so `e_c = x_a + r_ca`: the ratio of `c` to `a` of
  the ring texels. At the edge of the region where `c` clips, the ring texels have `c` at its
  clip level, so the estimate starts at the clip level and the result has no step there.
- Two known channels `a, b`: `e_c = beta (x_a + m_ca) + (1 - beta) (x_b + m_cb)`, where `beta`
  minimizes the variance of the residual. With `d_a = x_c - x_a` and `d_b = x_c - x_b` the
  residual is `beta d_a + (1 - beta) d_b` less its mean, so
  `beta = (var d_b - cov(d_a, d_b)) / var(d_a - d_b)`. The variances come from `s_uu`, `s_vv`,
  and `s_uv`: each difference is a combination of `u` and `v`.

An unknown channel `o` with `0 < t_o < 1` adds to the estimate at its observed value with the
weight `1 - t_o`: `e_c = e_c(K) + (1 - t_o) (e_c(K + o) - e_c(K))`.

### 3.6 Order and lower limit

The channels with `t_k = 0` are known. The censored channels follow one at a time. In each step
the channel whose estimate is furthest below its observed value goes first. Its result is

    u_k = v_k + t_k (max(exp(e_k), v_k) - v_k)

so it is at or above its observed value, and at or above its clip level when `t_k = 1`. It then
becomes a known channel at `ln u_k`, and the next channel follows it.

When the estimate of a channel is below its observed value, the channel goes first and stays at
its observed value; the other censored channels then follow it through their covariance. This
rule removes most of the pink cast of two clipped channels: green and red both clipped, red
estimated from blue alone falls below its clip level, the earlier rule lifted red to its clip
level and left green at its own estimate.

### 3.7 Every channel censored

With every channel censored, the local chroma `d_k = q (mu_k - mean(mu))`, with the chroma
fraction `q` and the channel means of the chroma moments (`mu_R - mu_G = mu_u`,
`mu_B - mu_G = mu_v`), goes to the smallest level `L = max_k (x_k - d_k)` where every channel
is at or above its observed value: `e_k = L + d_k`. The result is blended with the sequential estimate
from the least censored channel (section 3.6 with that channel known) by its censoring weight,
so the rule is continuous with the rule of two censored channels.

## 4. Data and kernels

Vulkan kernel group `highlight_censored_gaussian`, workgroups of 16 x 16:

| Kernel | Invocations | Work |
| --- | --- | --- |
| `hcg_cell_statistics` | one for each cell | reads the 8 x 8 window of the cell, the guard of each channel as bit masks, the 12 values |
| `hcg_reduce` | one for each cell of level `l + 1` | 2 x 2 sums |
| `hcg_combine` | one for each cell of level `l` | 3 x 3 blur and the coarser level |
| `hcg_reconstruct_pack` | one for each texel of the crop | sections 3.4 to 3.7, then the pack with the inverse white balance and the orientation |

A crop of `W x H` has about `log2(max(W, H) / 4) + 1` levels (13 for 45 MP) and
`2 * levels + 1` dispatches.
The scratch is one buffer: the moment pyramid, then the combined pyramid, 48 bytes for each cell
(`HighlightScratchBytes`). 8 bytes for each texel of the crop (0.5 plane), the size of the two
masks of the opposed method:

| Photo | Opposed (two masks) | This method |
| --- | --- | --- |
| 24.5 MP | 196 MB | 196 MB |
| 45 MP | 360 MB | 360 MB |

The reconstruction reads only its own texel of the source and writes the output image, so the
RGBA paths (X-Trans, Neural Engine, decoded RGB) also lose the reconstructed RGBA copy and the
copy kernel of the opposed method: 16 bytes for each texel less.

Vulkan call sites (`vulkan_develop_pass.cpp`): LMMSE and RCD planes with
`EncodeHighlightPlanesAndPack`; X-Trans RGBA, the Neural Engine canvas, and decoded RGB with
`EncodeHighlightRgbaAndPack`. The statistics cover the crop only.

Metal (`highlight_censored_gaussian.metal`, kernels `hcg_cell_statistics`, `hcg_reduce`,
`hcg_combine`, `hcg_reconstruct`): the same equations on RGBA32F textures, with the whole texture
as the region; the Metal Develop crops after the reconstruction. The log and exp are the
`precise::` functions.

## 5. Measurements

### 5.1 Simulated clipping (2026-11-30)

Data: 12 Bayer and 8 X-Trans files of `tests/resources/sample_images/raw`, the centre
2304 x 1536 of the CFA. The mosaic is clipped at the 97 % (and the 90 %) quantile of green, and
the white level is set to that value; the product Vulkan demosaic (LMMSE, RCD, X-Trans) makes
the planes. The truth is the same demosaic of the mosaic without the clip, with a white level
`k` times higher, times `k` (the log ratios are the same for every `k`). Texels within 3 texels of a
raw sample at 95 % or more of the observed sensor maximum are left out: there the truth is
clipped by the sensor itself.

Values: chroma error = RMS of the log ratios R/G and B/G against the truth; tint = mean of
ln(G / sqrt(R B)) against the truth (negative is pink). The class is the number of channels at or
above `s * c_k`. Each value is the mean over the files with at least 100 texels of the class.

Clip at the 97 % quantile:

| Demosaic | Channels | Files | Opposed | This method |
| --- | --- | --- | --- | --- |
| LMMSE | 1 | 11 | 0.050 / -0.027 | 0.037 / -0.000 |
| LMMSE | 2 | 4 | 0.126 / -0.083 | 0.105 / -0.033 |
| LMMSE | 3 | 2 | 0.180 / -0.098 | 0.099 / -0.037 |
| RCD | 1 | 11 | 0.040 / -0.014 | 0.039 / +0.002 |
| RCD | 2 | 4 | 0.111 / -0.061 | 0.106 / -0.032 |
| RCD | 3 | 2 | 0.181 / -0.095 | 0.108 / -0.042 |
| X-Trans | 1 | 7 | 0.095 / -0.024 | 0.082 / +0.003 |
| X-Trans | 2 | 6 | 0.233 / -0.042 | 0.192 / +0.014 |
| X-Trans | 3 | 4 | 0.327 / +0.041 | 0.294 / +0.113 |

Clip at the 90 % quantile (more texels with two and three clipped channels):

| Demosaic | Channels | Files | Opposed | This method |
| --- | --- | --- | --- | --- |
| LMMSE | 1 | 12 | 0.063 / -0.042 | 0.044 / -0.011 |
| LMMSE | 2 | 10 | 0.111 / -0.064 | 0.085 / -0.008 |
| LMMSE | 3 | 5 | 0.199 / -0.117 | 0.097 / -0.037 |
| RCD | 1 | 12 | 0.047 / -0.025 | 0.041 / -0.009 |
| RCD | 2 | 10 | 0.089 / -0.029 | 0.080 / -0.002 |
| RCD | 3 | 5 | 0.190 / -0.089 | 0.100 / -0.037 |
| X-Trans | 1 | 7 | 0.103 / -0.027 | 0.096 / +0.005 |
| X-Trans | 2 | 6 | 0.210 / -0.042 | 0.197 / +0.009 |
| X-Trans | 3 | 5 | 0.343 / +0.015 | 0.302 / +0.083 |

Findings:

- The method has a lower chroma error in every class of both CFAs, and about half of the error
  of the opposed method with three clipped channels on Bayer.
- The pink cast of one and two clipped channels is gone (tint within 0.011 at the 90 % clip). The
  rule of section 3.6 decides the two-channel case: the earlier plane form of the issue had
  -0.031 there.
- X-Trans, three clipped channels: the mean tint +0.083 comes from one night photo with colored
  lamps (`night/8802757000.raf`: +0.342; opposed +0.243). The other four X-Trans files have a
  mean of +0.019 (opposed -0.043): neutral. A fully clipped lamp has no color information in
  the photo, and the local chroma of its surroundings is neutral; every rule of this kind gives
  the lamp a neutral color.

### 5.2 Variants that were measured and not taken (2026-11-30)

| Variant | Result |
| --- | --- |
| Coefficients pulled towards `sum beta = 1` by a ridge (strength 0.01 to 0.3) in place of the condition | Bayer 2 channels: chroma 0.085 to 0.075, X-Trans 2 channels: tint -0.049 (pink); the exposure scaling is lost |
| Weight `b^4` or `b^8` | changes of 0.001 to 0.009, in both directions between the 97 % and the 90 % clip |
| Chroma fraction `q` = 0, 0.25, 1 | tint unchanged; chroma error 0.133 (0) and 0.095 to 0.119 (1) against 0.097 to 0.099 (0.5) on LMMSE |

### 5.3 Real photos

The view of real clipped photos (no simulation) with no reconstruction, the opposed method, and
this method side by side, after a display transform of the white balanced values: blown screens,
car bodies, clouds, and rocks lose the magenta of the clipped channels with both methods; the
opposed method leaves a beige-pink cast on large blown areas (`xt5/DSCF2074.RAF`), and this method
gives them a neutral white and keeps the local color of the edges.

### 5.4 Agreement of the forms

| Form | Data | Largest relative difference to the host form |
| --- | --- | --- |
| Vulkan, LMMSE planes | `street/_DSC0155.NEF`, 384 x 256 window, 65 525 censored texels | 1.1e-6 |
| Vulkan, X-Trans RGBA | `xtrans_edge/DSCF0019.RAF`, 384 x 256 window, 14 978 censored texels | 3.1e-7 |
| Metal, Apple M4 | synthetic 257 x 181 scene with 3 391, 3 135, and 3 705 texels of one, two, and three censored channels; 16 136 changed channels | 1.2e-6 |

These values belong to the statistics of section 5.7; the first form of the statistics had
3.7e-6, 3.8e-6, and 3.7e-6. The Metal value comes from a standalone harness with the four kernels
in the dispatch order of `metal_encode.cpp`. With the first form of the statistics, on the same
Mac, `MetalRawOpsTest` and the Vulkan suites on MoltenVK 1.4.2
(`VulkanHighlightCensoredGaussianTest`, `VulkanLmmseDemosaicTest`, `VulkanDevelopTest`, the
catalog tests) passed with the validation layer on; they were not run again with the statistics
of section 5.7.

**The Metal Develop against the Vulkan Develop on the Apple M4** (temporary test, the Develop
output of both backends, color channels; the first form of the statistics):

| Photo | Reconstruction | Largest difference | RMS | Values above 1e-2 |
| --- | --- | --- | --- | --- |
| `linear_dng/mfzoty.dng` (no demosaic) | off | 0 | 0 | 0 of 72.0 M |
| | on | 1.7e-6 | 2.2e-10 | 0 of 72.0 M |
| `street/_DSC0155.NEF`, RCD | off | 0.47 | 6.8e-5 | 28 of 73.3 M |
| | on | 0.43 | 1.8e-4 | 619 of 73.3 M |
| `xtrans_edge/DSCF0019.RAF` | off | 0.14 | 1.1e-4 | 2 324 of 120.4 M |
| | on | 0.19 | 3.0e-4 | 14 633 of 120.4 M |

The reconstruction of the two backends agrees to float rounding on the DNG. On the CFA photos the
Metal demosaic with fast math differs from the Vulkan demosaic already with the reconstruction off;
the reconstruction carries these differences into the censored texels, and the Metal statistics
cover the whole image where the Vulkan statistics cover the crop.

### 5.5 Time (2026-11-30)

RTX 3080 Laptop GPU, debug build, wall time of the recording, the submission, and the wait; no
other GPU job ran. The tests that measured were temporary and are not in the tree. The validation
layer was on; a second run without it (`VK_LOADER_LAYERS_DISABLE=VK_LAYER_KHRONOS_validation`) gave
times within 7 % of these tables, and the OpenCL Develop with the opposed method on the same
photos: RCD 6064 x 4040 32.9 ms off and 50.5 ms on, 8000 x 5320 57.4 ms and 86.8 ms, X-Trans
60.8 ms and 100.8 ms.

**The reconstruction alone.** The encode function on a kept source and a kept scratch, the best
of 20 runs after 3 runs to warm up, in two runs of the test. The 2560 and 3840 px sources are the
full photo resampled, so the clipped part keeps its share of the image. The last column is the
encode function less the pack of the same source (`EncodePackPlanesCropInverseOrient` or
`EncodeCopyRgbaCropInverseOrient`), which the Develop with the reconstruction off also runs.

| Source | Size | Censored texels | Encode function | Pack alone | Reconstruction |
| --- | --- | --- | --- | --- | --- |
| `street/_DSC0155.NEF`, LMMSE planes | 2560 x 1706 | 6.7 % | 2.1 ms | 0.5 ms | 1.6 ms |
| | 3840 x 2558 | | 3.3 ms | 0.8 ms | 2.5 ms |
| | 6064 x 4040 | | 7.8 ms | 1.8 ms | 6.0 ms |
| `building/_DSC3870.ARW`, LMMSE planes | 2560 x 1702 | 1.1 % | 1.6 ms | 0.4 ms | 1.2 ms |
| | 3840 x 2554 | | 3.3 ms | 0.9 ms | 2.4 ms |
| | 8000 x 5320 | | 12.9 ms | 3.0 ms | 9.9 ms |
| `xtrans_edge/DSCF0019.RAF`, X-Trans RGBA | 2560 x 1690 | 0.1 % | 1.7 ms | 0.4 ms | 1.2 ms |
| | 3840 x 2535 | | 3.2 ms | 0.9 ms | 2.3 ms |
| | 7872 x 5196 | | 12.5 ms | 3.3 ms | 9.2 ms |

The time follows the texel count; the share of censored texels changes it little.

**The Develop.** One `ExecuteVulkanDevelop` with the upload on one render device, the best of 10
runs after 1 run to warm up. The opposed column is the table of
`vulkan_lmmse_demosaic_design.md` section 6, measured on the same machine on the same day with the
same test; the column with the reconstruction off, measured again, is within 6 % of that table.

| Photo | Demosaic | Off | On, opposed | On, this method |
| --- | --- | --- | --- | --- |
| 6064 x 4040 | RCD | 34.7 ms | 45.7 ms | 45.7 ms |
| 6064 x 4040 | LMMSE | 11.5 ms | 35.2 ms | 33.7 ms |
| 8000 x 5320 | RCD | 71.3 ms | 90.3 ms | 89.7 ms |
| 8000 x 5320 | LMMSE | 29.3 ms | 67.9 ms | 68.7 ms |
| 7872 x 5196 | X-Trans | 63.1 ms | | 82.4 ms |

The Develop time with the reconstruction is the same as with the opposed method.

**Where the time of the Develop goes.** With LMMSE and the reconstruction on, the Develop
allocates three R, G, B planes and the scratch for each render and releases them at its end
(#1271). That allocation with the write of the planes takes 16.2 ms at 6064 x 4040 and 29.7 ms at
8000 x 5320; the write of three kept planes takes 0.9 ms and 1.5 ms. So the 22 ms that the
reconstruction adds to the LMMSE Develop of 24.5 MP are about 16 ms of allocation and 6 ms of
kernels. At 2560 px the allocations reuse free blocks of the allocator and take 0.24 ms (6.3 ms
when the allocator adds a block). The RCD Develop allocates its planes also with the
reconstruction off, so the reconstruction adds 11 ms there.

### 5.6 Time on the Apple M4 with MoltenVK (2026-11-30)

MacBook with Apple M4 on AC power, MoltenVK 1.4.2, debug build, validation layer off, the same
temporary tests as section 5.5. The Metal column is the Metal Develop of the same build.

**The reconstruction alone:**

| Source | Size | Encode function | Pack alone | Reconstruction |
| --- | --- | --- | --- | --- |
| `street/_DSC0155.NEF`, LMMSE planes | 2560 x 1706 | 3.8 ms | 1.4 ms | 2.4 ms |
| | 3840 x 2558 | 7.8 ms | 2.9 ms | 4.9 ms |
| | 6064 x 4040 | 19.1 ms | 6.9 ms | 12.2 ms |
| `building/_DSC3870.ARW`, LMMSE planes | 2560 x 1702 | 4.8 ms | 1.5 ms | 3.3 ms |
| | 3840 x 2554 | 11.4 ms | 3.4 ms | 8.0 ms |
| | 8000 x 5320 | 49.7 ms | 12.3 ms | 37.4 ms |
| `xtrans_edge/DSCF0019.RAF`, X-Trans RGBA | 2560 x 1690 | 4.7 ms | 1.7 ms | 3.0 ms |
| | 3840 x 2535 | 9.6 ms | 3.3 ms | 6.3 ms |
| | 7872 x 5196 | 42.5 ms | 15.9 ms | 26.6 ms |

**The Develop:**

| Photo | Demosaic | Vulkan off | Vulkan on | Metal off | Metal on |
| --- | --- | --- | --- | --- | --- |
| 6064 x 4040 | RCD | 212.4 ms | 240.5 ms | 69.1 ms | 115.3 ms |
| 6064 x 4040 | LMMSE | 32.1 ms | 82.0 ms | | |
| 8000 x 5320 | RCD | 347.8 ms | 403.2 ms | 122.9 ms | 199.8 ms |
| 8000 x 5320 | LMMSE | 57.7 ms | 125.5 ms | | |
| 7872 x 5196 | X-Trans | 161.5 ms | 198.5 ms | 146.9 ms | 214.1 ms |

The reconstruction adds 28 to 68 ms to the Vulkan Develop and 46 to 77 ms to the Metal Develop.
The allocation of three planes and the scratch takes 13.3 ms at 6064 x 4040 and 28.4 ms at
8000 x 5320.

The Vulkan RCD demosaic takes most of the gap to Metal: `EncodeBayerRcd` alone takes 128.7 ms
at 6064 x 4040 and 29.1 ms with plain float operations in place of `AlcedoExactMul` and
`AlcedoExactAdd`; MoltenVK writes each `NoContraction` operation as a call to a helper marked
`[[clang::optnone]]` (#1279). On the RTX 3080 Laptop GPU the same function takes 5.6 ms. RCD is to
be deprecated (user decision 2026-11-30), so #1279 is closed without a change; the LMMSE kernels use
plain float operations and run on MoltenVK at the speed of the table above.

### 5.7 The edge of a region with two censored channels (2026-11-30)

**Finding.** `edge_case/_DSC4071.ARW` and `edge_case/_DSC4049.ARW` (clouds with green clipped on
large areas and blue clipped inside them): the areas with green and blue clipped had a hard edge
and a blue cast.

**Cause.** With green and blue censored, blue comes from red alone with the local ratio of blue
to red. The statistics had only the texels with no censored channel. The cloud texels around the
area have green clipped, so they were not in the statistics, and the ratio came from far texels:
the darker cloud parts and the blue sky. The estimate of blue at the edge of the area was above
the clip level of blue, and the censoring ramp made the step.

**Change.** The ratio of a pair of channels comes from the texels where the third channel is
censored and the pair is not (section 3.2), with a weight that takes the texels nearest to the
clip level of the pair. The statistics of the texels with no censored channel take the chroma
form: 6 values in place of 10, the same estimate of two known channels (the difference of the
two forms on the two photos is 5e-6, from float rounding). A cell has 12 values in place of 10.

**Step at the edge.** For the blue values inside the censoring ramp (`0.2 < t < 0.8`) of the
texels with two censored channels, `ln(estimate / observed value)`; 0 is a result with no step.
The LMMSE planes of the product (the top 2200 rows of each photo, from a temporary test); this
form is the result of the Vulkan kernels, the earlier form is a numpy port of the earlier host
form on the same planes:

| Photo | Texels | Earlier form, mean / 99 % | This form, mean / 99 % |
| --- | --- | --- | --- |
| `_DSC4049.ARW` | 93 924 | 0.142 / 0.233 | 0.009 / 0.025 |
| `_DSC4071.ARW` | 58 047 | 0.100 / 0.305 | 0.009 / 0.043 |

The step of green with one censored channel is 0.001 and 0.003 with both forms. In the view of
the two photos the hard edges and the blue cast are gone. On the planes of the LibRaw AHD
demosaic the values are 0.128 to 0.008 and 0.093 to 0.009.

**Simulated clipping.** The method of section 5.1 on the LibRaw AHD demosaic (not the product
demosaic): 16 Bayer files, the mosaic clipped at a quantile of green. Chroma error (mean over the
files, and the median over the files in brackets) / tint:

| Quantile | Channels | Files | Earlier form | This form |
| --- | --- | --- | --- | --- |
| 90 % | 1 | 16 | 0.093 (0.063) / +0.005 | 0.093 (0.063) / +0.005 |
| 90 % | 2 | 16 | 0.157 (0.102) / -0.013 | 0.121 (0.092) / +0.004 |
| 90 % | 3 | 11 | 0.162 (0.105) / +0.028 | 0.161 (0.101) / +0.029 |
| 97 % | 1 | 15 | 0.056 (0.027) / +0.010 | 0.056 (0.027) / +0.010 |
| 97 % | 2 | 10 | 0.109 (0.104) / +0.021 | 0.122 (0.109) / +0.029 |
| 97 % | 3 | 2 | 0.372 / +0.150 | 0.392 / +0.177 |

One censored channel is the same estimate. With two censored channels at the 90 % quantile, 11
of 16 files have a lower error (`daylight/3224436375.rw2`: 0.168 to 0.026;
`night/1867769480.rw2`: 0.884 to 0.380). The files with a higher error have the two channels
clipped together on a colored subject, so that the ring is thin or far
(`showcase/DSC_7169.NEF`: 0.306 to 0.411 at 90 %, 0.274 to 0.328 at 97 %;
`item/_DSC0915.ARW` at 97 %: 0.045 to 0.217 on 1 014 texels).

**Variants that were measured and not taken** (LibRaw AHD planes; step = mean of the two
photos; chroma = two censored channels at the 90 % quantile):

| Variant | Step | Chroma |
| --- | --- | --- |
| Ratio from every texel where the pair is usable (the third channel censored or not), power 2 | 0.021 | 0.171 |
| The same, power 8 | 0.013 | 0.190 (the night photo with colored lamps: 0.884 to 1.576) |
| Third channel censored, power 2, 8, 16 | | 0.126, 0.124, 0.122 |
| Third channel censored, power 32 (taken) | 0.009 | 0.118 to 0.121 |
| Third channel censored, power 64, 128 | 0.008 (64) | 0.128, 0.145 |
| Power 32 with the chroma moments as a prior of a fixed weight 0.01, 0.1 | 0.012, 0.027 | 0.145, 0.149 |
| Power 32 with the chroma moments as a prior of 0.02, 0.1, 0.5 of their weight | 0.010, 0.014, 0.026 | 0.148, 0.148, 0.150 |

The times of sections 5.5 and 5.6 are those of the first form of the statistics (10 values for
each cell); they were not measured again.

## 6. Tests

`VulkanHighlightCensoredGaussianTest`:

- `PlanesOfAClippedBayerRawMatchTheHostForm`, `RgbaOfAClippedXTransRawMatchesTheHostForm`: the
  kernel against the host form, tolerance 1e-4 relative; each orientation moves the texels only.
- `OneOrTwoCensoredChannelsGetTheLocalChromaBack`: a scene with one chroma; one and two censored
  channels come back within 1 %.
- `ThreeCensoredChannelsKeepHalfOfTheLocalChroma`: section 3.7 on the same scene.
- `TwoCensoredChannelsTakeTheRatioOfTheRingAroundThem`: a scene where the texels with no censored
  channel have another chroma than the ring; green and blue censored come back within 5 %.
- `UncensoredTexelsKeepTheirValueAndCensoredOnesDoNotFall`: a real Bayer RAW.
- `ReconstructionRecordsIntoOneRecordingWithoutASubmission`, `InvalidRequestIsRejectedBeforeACommand`.

`VulkanDevelopTest.HighlightDevelopOf*EqualsTheEncodeFunctions` compare the Develop with the chain
of encode functions for Bayer, X-Trans, and a linear DNG, bit for bit.

## 7. Parameters

| Symbol | Name in the code | Meaning | Unit | Value | Source |
| --- | --- | --- | --- | --- | --- |
| `m` | `kClipMargin` | clip level of green relative to the white level | ratio | 0.987 | the clip margin of the earlier method |
| `s` | `kCensorStart` | start of the censoring ramp relative to the clip level | ratio | 0.95 | study of #1275 (demosaic values below the clip level) |
| `n` | `kCellSize` | side of a statistics cell | texel | 4 | memory: 0.5 plane |
| `d` | `kGuardDistance` | distance from a censored texel that keeps a texel out of the statistics | texel | 2 | study of #1275 |
| `w` | | weight of a texel of the chroma moments | ratio | `b^2` | study of #1275; section 5.2 |
| `w_jk` | `kPairWeightSquarings` | weight of a texel of a pair ratio: its base squared 5 times | ratio | `(b_jk / s)^32` | section 5.7 |
| `a` | `kHighlightLevelWeight` | weight of a coarser pyramid level | ratio | 0.125 | decay 0.5 for each level (0.25 to 0.5 equal in the study) divided by the area ratio 4 |
| `v_min` | `kMinValue` | smallest value of a texel of the statistics and of a log | linear | 1e-5 | the zero border of the RCD planes spoiled the statistics (study of #1275) |
| `p_w` | `kPriorWeight` | weight of the prior of the chroma moments and of a pair ratio | weight | 1e-6 | below the weight of one texel at the coarsest level |
| `p_v` | `kPriorVariance` | variance of the prior | log^2 | 0.01 | inferred |
| `f` | `kVarianceFloor` | floor added to the variance of each channel | log^2 | 1e-3 | inferred |
| `q` | `kAllCensoredChromaKeep` | fraction of the local chroma of a texel with every channel censored | ratio | 0.5 | study of #1275; section 5.2 |
