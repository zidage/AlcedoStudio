<p align="center">
  <img src="docs/header.png" alt="AltRaw" width="25%"/>
</p>

<p align="center">
  <a href="https://aoraw.org/">Project website</a> | <a href="https://aoraw.org/zh-cn/">项目网页</a> | <a href="https://zidage.github.io/AlcedoStudio_docs/docs/intro">Documentation</a> | <a href="https://github.com/zidage/AltRaw/releases/tag/v0.3.8">Download v0.3.8</a>
</p>

<p align="right"><a href="./README.md"><strong>English</strong></a> | <a href="./README.zh-CN.md">简体中文</a></p>

![License](https://img.shields.io/badge/License-Apache--2.0-blue)
![C++](https://img.shields.io/badge/C++-20-blue)
![Platforms](https://img.shields.io/badge/Windows%20%7C%20macOS%20(Apple%20Silicon)%20%7C%20Linux%20(x86__64)-lightgrey)

**AltRaw** is a free and open-source RAW editor and photo library.

Import your photos to browse, rate, and search them in one project, then develop the RAW files in a 32-bit floating-point GPU pipeline that stays responsive on large medium-format files. The albums and the full edit history of every photo live in one project file, so a backup is a copy of that file.

It runs on Windows 10/11 (x64), on Macs with Apple Silicon, and, starting with 0.3.8, on x86_64 Linux as an experimental AppImage. All three render on the GPU with Vulkan.

<p align="center">
  <img src="docs/images/editor.jpg" alt="The AltRaw editor: a grassland photo with sheep, Inspect cards on the left, the Tone and Tone Curve panels on the right" width="100%"/>
  <br/><sub>Photo: zidage</sub>
</p>

<details>
<summary><strong>Demo Video</strong> (two short videos)</summary>

Editor

https://github.com/user-attachments/assets/d70cd10d-2045-42f3-a67d-97ab3ef9874b

Library

https://github.com/user-attachments/assets/ae0d9773-220e-4901-90f6-1989f58b0462

</details>

## What's New in 0.3.8

> [!WARNING]
> **Back up every project file (`.alcd`) before you update.** 0.3.8 changes a project file as soon as it opens it, and you cannot undo that change. Photos that you edited in 0.3.7 or earlier look different in 0.3.8, because ALDRT replaces OpenDRT and LMMSE replaces RCD. If your finished work has to keep its look, export it from 0.3.7 first. The [release notes](docs/changelog/0.3.8.en.txt) list every change.

- **ALDRT** is the new default display transform. On an RTX 3080 Laptop GPU it renders a 45 MP frame in 5.15 ms; OpenDRT took 13.74 ms.
- **LMMSE** is the new Bayer demosaic. It shows less false color on high-contrast edges than RCD and runs about three times as fast.
- **Inspect cards and the color probe** put up to three scopes beside the photo and mark the pixel under the pointer on all of them.
- **Comparison** shows A and B in the editor viewport, so you can zoom and pan while you compare.
- **White Balance and HSL Eyedroppers**, and eight named HSL bands with Orange as its own band.
- **Project Maintenance** finds duplicate entries, missing source files, and source files that changed after the import. Contributed by ClearSights.
- **Vulkan is the only GPU backend.** For a GPU without a Vulkan 1.3 driver, use the [0.3.8 preview](https://github.com/zidage/AltRaw/releases/tag/v0.3.8-preview), the last release with CUDA, OpenCL, and Metal.
- **Linux AppImage (experimental).** The port was started by steveyang137.
- **Apache-2.0.** AltRaw changed its licence from GPL-3.0; see [License](#license).

## Key Features

- **Scene-Referred Node-Based Color Pipeline**  
  Keeps the full range of the RAW file in 32-bit floating point from decoding to the display transform. Edits are structured as an intuitive node graph: a `Develop` node handles RAW decoding and color space transforms into a scene-referred AP1 image, followed by arbitrary `Color Grade` nodes with dedicated masks that grade in ACEScc, a logarithmic encoding of the same scene values. The final picture is formed by ALDRT (the AltRaw display transform), by the built-in ACES 2.0 output transform, or by the spectral Film Print simulation.

- **DAG-Based GPU Pipeline**  
  Edits are evaluated as a directed acyclic graph (DAG) in full 32-bit floating-point precision on Vulkan, on Windows, Linux, and macOS (through MoltenVK). The RAW decode, the geometry, the masks, and the Shadows/Highlights tone maps are cached, so moving a slider in a Color Grade node reruns the Color Grade nodes and the display transform, not the RAW decode. The preview updates while you drag and settles to full quality when you let go. When you zoom in, only the visible region is computed, at up to 1:1, so a large file opens without an offline proxy.

- **Inspect Cards and Color Probe**  
  The top of the left panel holds up to three cards: Navigator, Histogram, Waveform, RGB Parade, or Vectorscope. Move the pointer over the photo and the probe shows the color values in a row above the filmstrip and marks the point on every scope and on the Tone Curve. Press P to pin up to four points.

- **Stylize Toolbox: Spectral Film Simulation, Film LUTs, and Grain**  
  Film Print simulates 30 color negative films and 5 color reversal films spectrally: the scene light exposes the film layers, the layers develop into dyes, and the negative is printed on photographic paper or cinema print stock, or scanned and inverted for SDR or HDR output. Reversal films are viewed on a light table. Grain follows the 16mm, 35mm, or 70mm film format and the granularity data of each stock. Also includes 113 film LUTs and supports custom 3D CUBE LUTs in any color space.

- **AI Masks**  
  Select the subject, background, sky, or people with one click, or select any object with points, a drawn path, or a box. Add and subtract selections, adjust Feather and Expand, and restrict any mask by luminance and hue ranges. The models run on your device; saved masks stay in the project and render without running the models again.

- **AI Denoise**  
  A neural network removes noise and demosaics Bayer RAW files in one step, in the editor and on export. It runs on your device with DirectML on Windows and the Apple Neural Engine on Apple Silicon, in about half a second for a 45 MP photo on an RTX 3080 or an M4 Mac.

- **Local Asset Management (DuckDB & Local CLIP)**  
  The catalog is an embedded DuckDB database, so filtering stays fast as the library grows. An on-device multilingual CLIP model tags photos on import for natural-language search, with no cloud service involved. Import photos into the project, or mount folders that follow changes on disk. Nested collections, star ratings, and edit marks organize the library, and Project Maintenance cleans up duplicate and missing entries.

- **Branching Version History (Git-like DAG)**  
  Every adjustment is recorded in a non-linear version tree. Branch new variations from any step, undo changes permanently, or copy partial/complete Looks across images. Save any Version as an edit preset and apply it to other photos.

- **Full CLI & Agent Collaboration**  
  Every UI action, from culling and slider adjustments to branching history, maps 1:1 to `alcedo-cli`. Paired with [alcedo-skills](https://github.com/zidage/alcedo-skills), agents like Claude Code or Codex can run batch jobs headlessly or collaborate directly in the live window via a "preview → evaluate → adjust" loop.

## A Closer Look

<table>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/display-transform.jpg" alt="A mountain under clouds with the Display Transform panel open on ALDRT, showing its sliders and the encoding settings"/>
      <br/><b>ALDRT</b><br/>
      The default display transform. Bright colors fade smoothly to white and keep their hue, as on Kodak 2383 print film. Seven sliders shape the look for SDR and HDR. <a href="docs/features.md#aldrt">More</a>
      <br/><sub>Photo: zidage</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/film-print.jpg" alt="A desert rock arch with Film Print open and the film stock browser listing Kodak, Fujifilm, and Agfa negatives and cinema films"/>
      <br/><b>Film Print</b><br/>
      A spectral film simulation with 30 color negative and 5 reversal films, printed on paper or cinema print stock, or scanned for SDR or HDR. <a href="docs/features.md#film-print">More</a>
      <br/><sub>Photos: LaurentFromSF and other <a href="https://discuss.pixls.us/c/processing/playraw/">pixls.us</a> Play Raw photographers, CC BY-SA 4.0</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/inspect-cards.jpg" alt="The Inspect card menu open over the RGB Parade card, listing Navigator, Histogram, Waveform, RGB Parade, and Vectorscope"/>
      <br/><b>Inspect Cards</b><br/>
      Up to three scopes beside the photo, chosen from Navigator, Histogram, Waveform, RGB Parade, and Vectorscope. <a href="docs/features.md#inspect-cards">More</a>
      <br/><sub>Photo: Ryan Breitkreutz, Signature Edits free RAW files</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/color-probe.jpg" alt="A portrait with three pinned probe points, marked on the Vectorscope, the RGB Parade, and the Tone Curve"/>
      <br/><b>Color Probe</b><br/>
      The pixel under the pointer shows on every scope and on the Tone Curve. Press P to pin up to four points. <a href="docs/features.md#color-probe">More</a>
      <br/><sub>Photo: Ryan Breitkreutz, Signature Edits free RAW files</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/comparison.jpg" alt="An aerial photo of a pool split into side A and side B in the editor viewport, with the comparison controls on the right"/>
      <br/><b>Comparison</b><br/>
      A and B share the editor viewport, so zoom and pan work while you compare. <a href="docs/features.md#comparison">More</a>
      <br/><sub>Photo: Ryan Breitkreutz, Signature Edits free RAW files</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/masks.jpg" alt="An AI Mask of the sky over a coastal cliff, shown as a red overlay, with the AI Mask panel on the right"/>
      <br/><b>AI Masks</b><br/>
      Select the subject, background, sky, people, or any object you mark with points, a path, or a box. The models run on your device. <a href="docs/features.md#ai-masks">More</a>
      <br/><sub>Photo: Ryan Breitkreutz, Signature Edits free RAW files</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/ai-denoise.jpg" alt="Fire spinners at night with AI Denoise turned on in the RAW Decode panel"/>
      <br/><b>AI Denoise</b><br/>
      Removes noise and demosaics a Bayer RAW file in one step, in the editor and on export, in about half a second for 45 MP on an RTX 3080 or an M4 Mac. <a href="docs/features.md#ai-denoise">More</a>
      <br/><sub>Photo: Gerd Mann, <a href="https://discuss.pixls.us/c/processing/playraw/">pixls.us</a> Play Raw, CC BY-SA 4.0</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/presets.jpg" alt="Ancient ruins in the editor with the preset browser and the Versions list on the left"/>
      <br/><b>Versions and Presets</b><br/>
      Every edit goes into a branching history. Drag a Version into Presets to save it, or drag a preset into Versions to apply it. <a href="docs/features.md#edit-presets">More</a>
      <br/><sub>Photos: SAAM and other <a href="https://discuss.pixls.us/c/processing/playraw/">pixls.us</a> Play Raw photographers, CC BY-SA 4.0</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/library.jpg" alt="The Library grid of a mounted folder, with the Disk section in the sidebar and the album inspector grouped by capture date"/>
      <br/><b>Library</b><br/>
      Import photos or mount folders. Project Maintenance finds duplicate entries and missing or changed source files. <a href="docs/features.md#library">More</a>
      <br/><sub>Thumbnails: <a href="https://discuss.pixls.us/c/processing/playraw/">pixls.us</a> Play Raw photos under CC BY-SA 4.0, among them photos by Acroniix, aka, Duecki1, Haematopus, LaurentFromSF, Pat David, Pberg, Popanz, and Sean_Liu</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/search.jpg" alt="The search palette with search scope options, the natural-language switch, a command, and three matching photos"/>
      <br/><b>Search</b><br/>
      Search file names, EXIF, and AI labels, or describe the photo in your own words. <a href="docs/features.md#search">More</a>
      <br/><sub>Photos: zidage</sub>
    </td>
  </tr>
</table>

RAW decoding, node grading, LUTs, export, and alcedo-cli are described in the [feature guide](docs/features.md).

## System Requirements

- **Windows**: 10 or 11, x64, with a GPU and driver that support Vulkan 1.3.
- **macOS**: 13.3 or later, Apple Silicon (M1 or newer). Vulkan runs through MoltenVK, which is included in the app.
- **Linux (experimental)**: x86_64 with a Vulkan 1.3 driver, in a Wayland or X11 session. The AppImage is built on Ubuntu 22.04 and starts on distributions with glibc 2.35 or later. It uses the Vulkan loader and libOpenGL of the distribution (on Ubuntu: `libvulkan1` and `libopengl0`). So far it has run on a software Vulkan driver only, so a report from a real Linux GPU helps a lot. AI features are unavailable on Linux for now. The in-app update covers Windows and macOS; on Linux, download the new AppImage from the release page.
- The 0.3.8 preview is the last release with the CUDA, OpenCL, and Metal backends. For a GPU without a Vulkan 1.3 driver, use [AltRaw 0.3.8 Preview](https://github.com/zidage/AltRaw/releases/tag/v0.3.8-preview).
- Minimum 8 GB RAM; 16 GB or more recommended for large libraries.

To start the AppImage on Linux:

```sh
chmod +x AlcedoStudio-0.3.8-Linux-x86_64.AppImage
./AlcedoStudio-0.3.8-Linux-x86_64.AppImage
```

## Frequently Asked Features

Features that users ask for most often. Each one has an issue: add a 👍 or a comment there to support it or to describe your use.

| Feature | Issue |
| --- | --- |
| Reset all adjustments of a photo in one step | [#1324](https://github.com/zidage/AltRaw/issues/1324) |
| Guided geometry correction from drawn parallel lines | [#1328](https://github.com/zidage/AltRaw/issues/1328) |
| Skin smoothing in portraits that keeps pore texture and facial shading | [#1584](https://github.com/zidage/AltRaw/issues/1584) |

### Features That Will Not Be Considered

- Algorithmic lens blur
- Super-resolution
- Sky replacement / face swap
- Generative content

I do not intend to create any ***technical spectacle***. I won't bloat my software with features that have a 1/10,000 usage frequency and go against what I believe is the essence of photography. If you are interested in the above-mentioned features, use the CLI to connect AltRaw to your own processing script: AltRaw exports the image in a format that is suitable for further heavy adjustments (e.g. 32-bit EXR), and your script takes that file as its input.

## Documentation

User guides and developer notes are available on the [documentation site](https://zidage.github.io/AlcedoStudio_docs/docs/intro). The [feature guide](docs/features.md) describes each part of the app in detail. For building from source, see [docs/build_from_source.md](docs/build_from_source.md). Release notes are located in [docs/changelog/](docs/changelog/). To control AltRaw from scripts, terminals, or AI agents, refer to the [alcedo-cli documentation](https://github.com/zidage/alcedo-skills/blob/main/skills/alcedo/references/README.md).

## Acknowledgments

AltRaw builds upon the work of many open-source projects and authors:

- Community contributions: ClearSights wrote Project Maintenance ([#1236](https://github.com/zidage/AltRaw/pull/1236)) and skipping duplicates on import ([#798](https://github.com/zidage/AltRaw/pull/798)); steveyang137 started the Linux port ([#87](https://github.com/zidage/AltRaw/pull/87)).
- Photos in the screenshots: Ryan Breitkreutz (Signature Edits free RAW files), the Play Raw community of [pixls.us](https://discuss.pixls.us/c/processing/playraw/) (CC BY-SA 4.0), and zidage. Each screenshot names its photographer below the image.
- Film simulation LUTs from [JanLohse/spectral_film_lut](https://github.com/JanLohse/spectral_film_lut) and [andreavolpato/spektrafilm](https://github.com/andreavolpato/spektrafilm).
- The Film Print spectral simulation is inspired by [andreavolpato/spektrafilm](https://github.com/andreavolpato/spektrafilm) and [DhaliwalX/fotufilm-engine](https://github.com/DhaliwalX/fotufilm-engine). Its film data uses the digitized datasheets of [spectral_film_lut](https://github.com/JanLohse/spectral_film_lut) and the Astia 100F profile of fotufilm (CC BY-SA 4.0).
- AI Masks use [SAM 2.1](https://github.com/facebookresearch/sam2) (Hiera tiny) for point, path, and box selection, and [S3OD](https://github.com/KupynOrest/s3od) ([s3od-synth weights](https://huggingface.co/okupyn/s3od-synth), with a [DINOv3](https://github.com/facebookresearch/dinov3) image encoder) for Subject matting.
- AI Denoise uses a UtNet2 model fine-tuned in [alcedo-denoise-lab](https://github.com/zidage/alcedo-denoise-lab) from the public [RawNIND](https://github.com/trougnouf/rawnind_jddc) weights of Benoit Brummer and Christophe De Vleeschouwer (CC BY 4.0), trained on the [Raw Natural Image Noise Dataset](https://doi.org/10.14428/DVN/DEQCIM).
- Camera color matrices from [rawtoaces-data](https://github.com/AcademySoftwareFoundation/rawtoaces-data).
- Neural demosaicing model distilled from [mgharbi/demosaicnet](https://github.com/mgharbi/demosaicnet) ([Gharbi et al., 2016](https://groups.csail.mit.edu/graphics/demosaicnet/)).
- LMMSE demosaicing written from Zhang and Wu, "Color demosaicking via directional linear minimum mean square-error estimation" (IEEE Transactions on Image Processing, 2005).
- Highlight reconstruction written from [Zhang and Brainard, "Estimation of saturated pixel values in digital color imaging"](https://doi.org/10.1364/JOSAA.21.002301) (JOSA A, 2004).
- ALDRT, the AltRaw display transform, written from published papers and specifications: the tone curve of [Naka and Rushton](https://doi.org/10.1113/jphysiol.1966.sp008001) (1966), [ITU-R BT.2390](https://www.itu.int/pub/R-REP-BT.2390) and [ITU-R BT.2408](https://www.itu.int/pub/R-REP-BT.2408), and the ACES Reference Gamut Compression.
- ACES 2.0 output transforms implemented according to [aces-aswf/aces-core](https://github.com/aces-aswf/aces-core).
- Film grain based on [Realistic Film Grain Rendering](https://doi.org/10.5201/ipol.2017.192) (IPOL 2017).
- RAW decoding uses [LibRaw](https://www.libraw.org/), lens correction uses [Lensfun](https://lensfun.github.io/), image IO uses [OpenImageIO](https://github.com/AcademySoftwareFoundation/OpenImageIO) and [OpenCV](https://opencv.org/), color management uses [OpenColorIO](https://opencolorio.org/), catalog database uses [DuckDB](https://duckdb.org/), and UI uses [Qt](https://www.qt.io/) and [QuickQanava](https://github.com/cneben/QuickQanava).

For a complete list of third-party components and their licenses, see [THIRD_PARTY_NOTICE.txt](THIRD_PARTY_NOTICE.txt) and [third_party_licenses/](third_party_licenses/).

ACES is a trademark of the Academy of Motion Picture Arts and Sciences (A.M.P.A.S.). AltRaw is an independent project and is not affiliated with, certified, or endorsed by A.M.P.A.S., Academy Software Foundation, or any other upstream authors mentioned above. These names are used solely to identify the respective technologies. Film stock names such as Kodak and Fujifilm are trademarks of their owners and identify the films that Film Print simulates.

## License

AltRaw is licensed under the Apache License, Version 2.0 (Apache-2.0). The releases from v0.1.2 to v0.3.8-preview were licensed under GPL-3.0-only. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
