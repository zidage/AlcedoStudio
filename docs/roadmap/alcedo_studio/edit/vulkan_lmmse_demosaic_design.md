# Vulkan LMMSE Bayer demosaic: design

Status: implemented on the Vulkan backend (2026-11-30). Related issue: #1273 (scratch memory of
the Vulkan Develop). Since #1442 (2026-12-08) LMMSE is the Bayer method: the RCD demosaic is
removed (section 7). The RCD values of sections 1, 5, and 6 are the measurements of 2026-11-30.

## 1. Goal

The Develop of a Bayer RAW photo on Vulkan uses RCD, which holds six planes of the photo size
before it writes the output image (#1273). The project also wants a demosaic that comes from a
published method and has no code of another program.

This design is a Bayer demosaic from the paper

> L. Zhang and X. Wu, "Color demosaicking via directional linear minimum mean square-error
> estimation", IEEE Transactions on Image Processing 14 (12), 2005.

The code comes from the equations of the paper only. The source files are
`demosaic_lmmse.slang`, `vulkan_lmmse_kernels.hpp`, `vulkan_lmmse_demosaic.hpp`, and
`vulkan_lmmse_demosaic.cpp`.

Result on the RTX 3080 Laptop GPU (8 GB), W x H the CFA size, one plane = 4 bytes for each texel:

| Value | RCD | LMMSE |
| --- | --- | --- |
| Scratch next to the output image, highlight reconstruction off | 6.5 planes | 0.75 plane |
| Largest total with the output image, highlight reconstruction off | 7 planes | 4.75 planes |
| Develop time, 24.5 MP, highlight reconstruction off | 36.9 ms | 12.0 ms |
| Develop time, 42.6 MP, highlight reconstruction off | 73.0 ms | 28.3 ms |
| Green error on four photos mosaiced again (section 6) | reference | 2.1 to 4.7 dB lower |

## 2. Method

### 2.1 The paper

The paper estimates the difference between green and the native color (the primary difference
signal) at each red and blue site, then gets red and blue from the difference.

1. Along one row, the second-order interpolation of Hamilton and Adams gives the missing color
   at each sample. The difference between green and the other color of the row is then known at
   each sample of the row: the observation `y`. Equations (2-2) to (2-6).
2. `y` is the true difference `x` plus an interpolation error. `x` is low-pass and the error is
   band-pass. A Gaussian low-pass filter of `y` gives `ys`. In a window of 9 samples, the mean
   of `ys` is the mean of `x`, the variance of `ys` is the variance of `x`, and the mean square
   of `ys - y` is the variance of the error. Equations (3-4) to (3-10).
3. The LMMSE estimate is `mean + var_x / (var_x + var_error) * (y - mean)`, and its error
   variance is `var_x * var_error / (var_x + var_error)`. Equations (2-12) and (3-11).
4. The same steps along the column give a second estimate. The fused estimate gives each
   estimate the weight of the error variance of the other one. Equation (4-7).
5. Green at a red or blue site is the native sample plus the fused difference. The difference of
   the other color at that site is the mean of the four diagonal sites. The difference of a
   color at a green site is the mean of its four neighbors. Section V.

### 2.2 Parameters

| Parameter | Value | Source |
| --- | --- | --- |
| Low-pass filter | Gaussian, sigma 2, 9 taps | paper, section VI |
| Statistics window | 9 samples (L = 4) | paper, section VI |
| Reach of one direction | 10 samples on each side (2 + 4 + 4) | follows from the two values above |
| Companding curve | `v = sqrt(x + toe^2) - toe`, toe 1/16 | this design, section 2.3 |
| Variance floor | 1e-10 in the unit of the CFA code | this design: keeps the divisions finite |

### 2.3 Changes from the paper

**The working domain is a square root.** The paper needs a color difference that is low-pass, and
it states that this is nearer to the truth for gamma corrected data. A study on four RAW photos
(a numpy model of the method, the photos mosaiced again) gave a green error that is 1.5 to 5 dB
lower in the square root domain than in the linear domain; in the linear domain the method was not
better than Hamilton and Adams. The curve `sqrt(x + toe^2) - toe` has a finite slope at black. The
square root also makes the noise of the photons almost uniform, which agrees with the variance
estimates of the method. The inverse is `v * (v + 2 * toe)`: one multiply.

**The chroma step is the step of the paper.** Six other rules for the green sites and four for
the diagonal sites (direction weights from the difference, from green, the line estimate at the
green site) changed red and blue by less than 0.3 dB in each direction on the four photos.

## 3. Data

The demosaic holds two ranges and no plane of the photo size.

| Range | Size | Content |
| --- | --- | --- |
| CFA code | 2 bytes for each sample (0.5 plane) | The uploaded U16 samples, coded in place: `65535 * v(x) / v(limit)`, where `x` is the linear, white balanced sample and `limit` is its upper limit |
| Difference words | 4 bytes for each 2 x 2 cell (0.25 plane) | Low half: green minus red at the red site of the cell. High half: green minus blue at the blue site. Each half is a signed 16-bit fraction of the code unit |

Rules:

- **In place.** `lmmse_encode_cfa` has one invocation for each 32-bit word of the upload. A word
  has two samples and one writer, so the kernel needs no 16-bit storage feature and no second
  buffer. The Develop has no linear float plane.
- **16-bit square root codes.** The step of a code is 1 / 65535 of the companded range. With a
  white balance gain up to 4, this step in the linear value is smaller than the step of a 14-bit
  sample at each level (at the limit 1: 2.9e-5 against 6.5e-5), and far below the noise of the
  photons, which the square root makes uniform. A native sample keeps its code: the output value
  of the native color at each site is the inverse curve of the code.
- **Sample limit.** Without highlight reconstruction each sample is clamped to 1 (the rule of the
  CFA clamp of the other methods). With it, the limit is the largest relative white balance gain,
  so the samples above 1 stay.
- **Borders.** A sample outside the CFA is the reflection about the first or the last sample. The
  reflection keeps the parity of the index, so the reflected sample has the correct color. An odd
  width or height gives a last cell with sites outside the CFA; the same reflection gives them.

## 4. Kernels

Kernel group `demosaic_lmmse`, workgroup 16 x 16.

| Kernel | Invocations | Work |
| --- | --- | --- |
| `lmmse_encode_cfa` | one for each two samples | black, white, white balance (the values of `to_linear_ref_u16_to_f32`), limit, companding, code; in place |
| `lmmse_estimate_difference` | one for each 2 x 2 cell | at the red site and at the blue site: 21 samples of the row and 21 of the column, the two directional estimates, the fusion; one word |
| `lmmse_pack_crop_inverse_orient` | one for each texel of the crop | red, green, blue of the texel from the code and at most 12 difference words; inverse curve; inverse white balance; orientation; writes the output image |
| `lmmse_rgb_planes` | one for each texel | the same values as R, G, B planes, for the highlight reconstruction |

**One pass, in registers.** One directional estimate depends on 21 samples of one row or one
column only. `lmmse_estimate_difference` computes the 17 observations, the 9 low-pass values, the
statistics, and the estimate of each direction in registers. The paper form with planes needs
the observation, the low-pass observation, the estimate, and the error variance of two directions:
eight planes. This form needs none. The 21 samples of a row are in 11 words, which the kernel
loads as words.

**No pack copy.** The last kernel computes each output texel at its destination, with the crop
and the orientation. The R, G, B planes of the RCD path and their pack step do not exist.

## 5. Memory of the Develop

Planes of the photo size that the Vulkan Develop holds at once. The U16 upload of RCD stays until
the recorded work completes.

| Stage | RCD | LMMSE |
| --- | --- | --- |
| Demosaic, before the output image | upload 0.5, linear 1, R, G, B, VH, PQ 5: 6.5 | code 0.5, difference 0.25: 0.75 |
| Output, highlight reconstruction off | R, G, B 3, output 4: 7 | code 0.5, difference 0.25, output 4: 4.75 |
| Output, highlight reconstruction on | R, G, B 3, scratch 0.5, output 4: 7.5 | R, G, B 3, scratch 0.5, output 4: 7.5 |

Bytes for three sizes, highlight reconstruction off:

| Photo | One plane | RCD scratch | LMMSE scratch | RCD largest total | LMMSE largest total |
| --- | --- | --- | --- | --- | --- |
| 24.5 MP | 98 MB | 637 MB | 73 MB | 686 MB | 465 MB |
| 45 MP | 180 MB | 1.17 GB | 135 MB | 1.26 GB | 855 MB |
| 102 MP | 408 MB | 2.65 GB | 306 MB | 2.86 GB | 1.94 GB |

`VulkanDevelopTest.LmmseDevelopHoldsLessThanAPlaneOfScratchBesideTheOutput` measures the device
memory of a 1024 x 768 Develop: 0.72 plane for LMMSE and 6.47 planes for RCD.

With highlight reconstruction the largest total is the total of the reconstruction, which reads
R, G, B planes and holds the two statistics pyramids of #1275 (0.5 plane,
highlight_censored_gaussian_design.md). The demosaic part before it holds 3.75 planes (RCD: 6.5).

## 6. Measurements

RTX 3080 Laptop GPU, debug build with the validation layer.

**Equal to the host form.** `VulkanLmmseDemosaicTest` has a host form of each kernel. On 256 rows
of a 24 MP NEF and on synthetic CFAs of 64 x 48, 37 x 29, 7 x 5, and 2 x 2 with each of the four
Bayer patterns: each CFA code and each difference half is within one code of the host value, and
the planes are within 2.4e-7 of the host form on the same words. The pack with a crop and each
of the four orientations has the bits of the planes.

**Error against RCD.** Each 12 x 12 block of a RAW photo gives one RGB texel (the mean of 36 red,
72 green, and 36 blue samples), which is a sharp image with little noise. The image is mosaiced
again as RGGB and both methods run on it. The value is `-10 log10` of the mean square error of
the square root of the values, in dB; a larger value is a smaller error.

| Photo | LMMSE R / G / B | RCD R / G / B |
| --- | --- | --- |
| airplane, NEF, 504 x 336 | 49.66 / 56.05 / 50.83 | 50.45 / 53.80 / 50.98 |
| building, ARW, 666 x 442 | 48.03 / 52.56 / 50.09 | 46.75 / 50.45 / 49.14 |
| landscape, ARW, 666 x 442 | 54.40 / 56.17 / 53.29 | 50.66 / 51.45 / 51.46 |
| plant, ARW, 666 x 442 | 51.58 / 54.06 / 48.22 | 49.65 / 50.32 / 47.56 |

Green is better in the four photos. Red and blue are better in three photos; in the airplane
photo red is 0.8 dB and blue 0.15 dB below RCD.
The test `GreenErrorOnPhotosMosaicedAgainIsBelowTheErrorOfRcd` required the green result; it is
removed with the RCD demosaic (#1442).

**Time.** One Develop with the upload, the best of five, in ms:

| Photo | Highlight reconstruction | RCD | LMMSE |
| --- | --- | --- | --- |
| 6064 x 4040 | off | 36.9 | 12.0 |
| 6064 x 4040 | on | 45.7 | 35.2 |
| 8000 x 5320 | off | 73.0 | 28.3 |
| 8000 x 5320 | on | 90.3 | 67.9 |

## 7. Product behavior

- The demosaic method has the new value `lmmse` (`RawDemosaicMethod::Lmmse`); the RAW panel shows
  it as `LMMSE`.
- `ResolveDevelopDemosaicMethod` gives the method of a CFA from the stored value at render time
  (#1282, #1442):

  | Stored value | Bayer, full resolution | Bayer, reduced resolution | X-Trans, full resolution | X-Trans, reduced resolution |
  | --- | --- | --- | --- | --- |
  | `default` | LMMSE | LMMSE | Neural Engine | Legacy |
  | `lmmse` | LMMSE | LMMSE | Legacy | Legacy |
  | `legacy`, `classical` | LMMSE | LMMSE | Legacy | Legacy |
  | `neural_engine` | Neural Engine | LMMSE | Neural Engine | Legacy |

  Legacy is the X-Trans interpolation. The resolved method is not written into the document, so
  the root id of a photo stays the same, also for a document of an older version with `legacy`.
- Record of 2026-12-08 (#1442, licence migration #1440): the RCD demosaic (LuisSR/RCD-Demosaicing,
  GPL-3.0) is removed from the repository (`alcedo_studio/deprecated/license_migration/README.md`).
  Before, `legacy` on a Bayer CFA and each reduced-resolution Bayer input used RCD, and RCD was
  selectable as `Legacy` for comparisons. `DevelopDemosaicSupport` and
  `VulkanBackend::kHasLmmseDemosaic` are removed: Vulkan is the only backend, and LMMSE is the
  Bayer method. A reduced-resolution Bayer input is a Bayer CFA of the same pattern
  (`DownsampleBayer2x`), and LMMSE has no rule of the CFA size beyond 2 x 2, so it runs there
  without a change. The RAW panel shows `Legacy` for an X-Trans photo only. The 4-texel border of
  a Bayer Develop (`kBayerOutputBorder` of `raw_input_loader.cpp`) stays, because the stored
  geometry of each document is measured on that output.

## 8. Call chain

`ExecuteVulkanDevelop` -> `EncodeCfaInput` -> `EncodeBayerLmmse`:

1. Upload of the U16 samples into the CFA range.
2. `EncodeLmmseCfaCode`: the code in place.
3. `EncodeLmmseDifference`: the difference words.
4. Highlight reconstruction off: `EncodeLmmsePackCropInverseOrient` into the output image.
5. Highlight reconstruction on: `EncodeLmmsePlanes`, the release of the two ranges,
   `EncodeHighlightPlanesAndPack` (#1275).

Failure: each encode function checks its views, the pattern, and the size before it records, and
throws `std::invalid_argument` with the function and the values.

## 9. Next steps that this design makes possible

- The highlight reconstruction can read red, green, and blue of a texel from the CFA code and
  the difference words in place of the R, G, B planes. Its largest total then goes from 7.42
  planes to 5.17.
- A Metal form of the four kernels gives macOS the method.
