<p align="center">
  <img src="docs/header.png" alt="Alcedo Studio" width="25%"/>
</p>

<p align="center">
  <a href="https://aoraw.org/">Project website</a> | <a href="https://aoraw.org/zh-cn/">项目网页</a> | <a href="https://zidage.github.io/AlcedoStudio_docs/docs/intro">Documentation</a> | <a href="https://github.com/zidage/AlcedoStudio/releases/tag/v0.3.7">Download v0.3.7</a>
</p>

<p align="right"><a href="./README.md"><strong>English</strong></a> | <a href="./README.zh-CN.md">简体中文</a></p>

![License](https://img.shields.io/badge/License-GPLv3-blue)
![C++](https://img.shields.io/badge/C++-20-blue)
![Platforms](https://img.shields.io/badge/Windows%20%7C%20macOS%20(Apple%20Silicon)-lightgrey)

**Alcedo Studio** is a free and open-source RAW editor and photo library.

Import your photos to browse, rate, and search them within a single project, then develop RAW files in an end-to-end 32-bit floating-point GPU pipeline that handles large medium-format files without lag. The album structure and every photo's complete edit history stay inside one project file, making backups and moving libraries as simple as copying a standard file.

Supports Windows 10/11 (x64) and Macs with Apple Silicon, with GPU processing on Vulkan.

<p align="center">
  <img src="docs/images/editor.jpg" alt="The Alcedo Studio editor with a RAW photo open, the adjustment panels on the right, and the filmstrip along the bottom" width="100%"/>
</p>

<details>
<summary><strong>Demo Video</strong> (two short videos)</summary>

Editor

https://github.com/user-attachments/assets/d70cd10d-2045-42f3-a67d-97ab3ef9874b

Library

https://github.com/user-attachments/assets/ae0d9773-220e-4901-90f6-1989f58b0462

</details>

## Key Features

- **Scene-Referred Node-Based Color Pipeline**  
  Keeps the full range of the RAW file in 32-bit floating point from decoding to the display transform. Edits are structured as an intuitive node graph: a `Develop` node handles RAW decoding and color space transforms into a scene-referred AP1 image, followed by arbitrary `Color Grade` nodes with dedicated masks that grade in ACEScc, a logarithmic encoding of the same scene values. The final picture is formed by ALDRT (the Alcedo display transform), by the built-in ACES 2.0 output transform, or by the spectral Film Print simulation.

- **DAG-Based GPU Pipeline**  
  Edits are evaluated as a directed acyclic graph (DAG) in full 32-bit floating-point precision on Vulkan (on macOS through MoltenVK). Each node and mask caches its output, so moving a slider only recalculates what comes after it rather than reprocessing the entire image. The preview updates in real time while dragging and settles to full quality on release. Zooming in only computes the visible region at 1:1 detail, eliminating the need to wait for offline proxies.

- **Stylize Toolbox: Spectral Film Simulation, Film LUTs, and Grain**  
  Film Print simulates 30 color negative films and 5 color reversal films spectrally: the scene light exposes the film layers, the layers develop into dyes, and the negative is printed on photographic paper or cinema print stock, or scanned and inverted for SDR or HDR output. Reversal films are viewed on a light table. Grain follows the 16mm, 35mm, or 70mm film format and the granularity data of each stock. Also includes 113 film LUTs and supports custom 3D CUBE LUTs in any color space.

- **AI Masks**  
  Select the subject, background, sky, or people with one click, or select any object with points, a drawn path, or a box. Add and subtract selections, adjust Feather and Expand, and restrict any mask by luminance and hue ranges. The models run on your device; saved masks stay in the project and render without running the models again.

- **AI Denoise**  
  A neural network removes noise and demosaics Bayer RAW files in one step, in the editor and on export. It runs on your device with DirectML on Windows and the Apple Neural Engine on Apple Silicon, in about half a second for a 45 MP photo on an RTX 3080 or an M4 Mac.

- **Local Asset Management (DuckDB & Local CLIP)**  
  Catalogs are backed by an embedded DuckDB engine for sub-millisecond filtering across massive libraries. An on-device multilingual CLIP model tags photos upon import for natural language search without cloud dependencies. Import photos into the project, or mount folders that follow changes on disk. Nested collections, star ratings, and edit marks organize the library.

- **Branching Version History (Git-like DAG)**  
  Every adjustment is recorded in a non-linear version tree. Branch new variations from any step, undo changes permanently, or copy partial/complete Looks across images. Save any Version as an edit preset and apply it to other photos.

- **Full CLI & Agent Collaboration**  
  Every UI action—from culling and slider adjustments to branching history—maps 1:1 to `alcedo-cli`. Paired with [alcedo-skills](https://github.com/zidage/alcedo-skills), agents like Claude Code or Codex can run batch jobs headlessly or collaborate directly in the live window via a "preview → evaluate → adjust" loop.

## A Closer Look

### RAW Decode

Alcedo reads RAW files from Canon, Nikon, Sony, Fujifilm, Panasonic, OM System, Leica, Hasselblad, Phase One (including the 150 MP IQ4), Pentax, Sigma, and DNGs from phones and drones; see the lists of [supported formats](docs/supported_raw_formats.md) and [supported cameras](docs/supported_cameras.md). Through the project's [LibRaw fork](https://github.com/zidage/LibRaw), it also opens Nikon High Efficiency NEFs from the Z 8, Z 9, Z 6 III, and Z 50 II.

It offers three demosaicing methods. LMMSE, written from the paper of Zhang and Wu (2005), is the default for Bayer sensors. Legacy is RCD. Neural, a compact neural network distilled from [DemosaicNet](https://groups.csail.mit.edu/graphics/demosaicnet/) that runs on the GPU, is the default for Fujifilm X-Trans and works with Bayer files as well. Alcedo also supports highlight reconstruction by a local censored Gaussian estimate written from the paper of Zhang and Brainard (2004), lens correction with Lensfun profiles and Lanczos-3 resampling, and the color profiles embedded in DNG files.

AI Denoise replaces demosaicing for Bayer files with a UtNet2 network that removes noise and demosaics in one step. The model is fine-tuned from the public [RawNIND](https://github.com/trougnouf/rawnind_jddc) weights and runs as an FP16 graph with DirectML on Windows and the Apple Neural Engine on Apple Silicon. Download the model in Settings > AI Models, then turn on AI Denoise in RAW Decode. To enable it on several photos, copy and paste the RAW Decode settings. While the first frame renders, the editor shows the library preview of the photo with the current render step and its progress. If the model cannot run on a photo, the editor and the export queue row show the reason with an action to turn AI Denoise off.

### Scene-Referred Color Pipeline

Alcedo keeps the full range of the RAW file through the whole edit and forms the picture for your display only at the last step:

```mermaid
flowchart LR
    A[RAW file] --> B[Decode and demosaic]
    B --> C[Scene-referred linear image]
    C --> D[Grading in ACEScc]
    D --> E[Display rendering transform:<br/>ALDRT, ACES 2.0, or Film Print]
    E --> F[SDR, wide-gamut, or HDR display]
```

For the display rendering transform, you can choose ALDRT, the ACES 2.0 output transform, or Film Print. With ALDRT and ACES 2.0, you set the target color space, transfer function, and peak luminance. On a Mac with an HDR display, the editor previews the HDR result directly.

Film Print is a spectral film simulation. It treats the graded scene-linear image as the light that reaches the film: it reconstructs a spectrum for each pixel, exposes each emulsion layer through its spectral sensitivity, spreads the light inside the emulsion and adds halation, and develops the layers along their characteristic curves with interlayer inhibition. The developed film then goes to one of three outputs:

```mermaid
flowchart LR
    A[Scene-referred linear image] --> B[Spectral reconstruction]
    B --> C[Film layer exposure]
    C --> D[Light spread and halation]
    D --> E[Development with<br/>interlayer inhibition]
    E --> F[Negative density]
    F --> G[Print on paper or<br/>cinema print stock]
    F --> H[Negative Scan]
    E --> I[Reversal film<br/>on a light table]
    G --> J[Rec. 709 SDR]
    I --> J
    H --> K[ALDRT: SDR or HDR]
```

- **Print**: combine any of the 30 negative films with a photographic paper or a cinema print stock, including Cine Look (Kodak Vision 2383).
- **Negative Scan**: a virtual scanner reads and inverts the negative, and ALDRT forms the SDR or HDR picture. Adjust scan exposure, contrast, cyan, magenta, yellow, and black. Neutral auto color keeps the balance of the full frame while you zoom and pan.
- **Reversal**: view the 5 color reversal films on a light table.

Scene Light defaults to As Shot and follows the temperature and tint of the RAW white balance. The film format (16mm, 35mm, or 70mm) sets the grain size relative to the frame, and smaller formats also enlarge light spread and halation. Grain forms in the film layers before printing or scanning, with the granularity data of the selected stock. The stock browser filters films by process and brand and shows a color swatch of each stock. Film Print runs on the GPU with Vulkan, and the film data is included in the installer. For the physics, the data sources, and the GPU implementation, see [the Film Print explainer](docs/roadmap/alcedo_studio/edit/film_simulation/film_simulation_explained.md) (in Chinese).

### Node-Based Grading

Each photo's edit is a node graph. The Develop node turns the RAW into a scene-referred image, any number of Color Grade nodes follow in sequence, and the Display Transform node forms the final picture. Every Color Grade node carries its own adjustments and its own masks, so a grade can apply to the whole frame or only to the region you choose.

```mermaid
flowchart LR
    D[Develop] --> G1[Color Grade: Base]
    G1 --> G2[Color Grade: Sky<br/>with gradient mask]
    G2 --> G3[Color Grade: Subject<br/>with radial mask]
    G3 --> T[Display Transform]
```

Each node provides standard tone and color controls, tone curves, Lift/Gamma/Gain and Offset color wheels, selective color, and detail tools. Shadows and highlights are handled by local tone mapping. Alcedo also includes [CUBE LUTs built from the spectral response of real film](https://github.com/JanLohse/spectral_film_lut), as well as physically modeled film grain and halation. Grain strength ranges from 0 to 200%, and its scale stays consistent as you zoom.

### AI Masks and Range Masks

A Color Grade node can use gradient, radial, and AI Masks. AI Masks select the subject, background, sky, or people, or any object you mark with points, a drawn path, or a box. You can add and subtract selections, include or exclude individual people, and adjust Feather and Expand; a red overlay shows the selection. The tool keeps its own Undo and Redo, and Confirm saves the result as one history step. Saved AI Masks stay in the project and render without running the models again.

Any mask can be restricted by a Luminance/Hue Range, with two-handle bars, numeric fields, softness, and a saturation threshold. Show selection displays the resulting coverage.

The AI Mask models run on your device. Download them in Settings > AI Models, where each model card shows its license, size, and download progress.

### LUTs in Any Color Space

Alongside the built-in film LUT pack, you can use your own 3D CUBE LUTs: drop them into the folder suggested by the LUT browser, and they appear under the "User" category. You can set the expected input encoding and resulting output encoding for each LUT. Scene encodings include ACES, ARRI LogC3 and LogC4, Fujifilm F-Log, Panasonic V-Log, Nikon N-Log, Apple Log, and DaVinci Intermediate; display encodings include sRGB, BT.1886, PQ, and HLG. When a LUT outputs a display encoding, Alcedo applies an ACES 2.0 inverse output transform to bring the result back into the scene space, allowing the LUT to integrate into the scene-referred pipeline like any other adjustment. Alcedo remembers encoding pairs per LUT and carries them when copying adjustments. The LUT browser supports filtering by category, source, brand, and print stock.

### Versions and Edit History

Each photo can store multiple named versions, or branch into a new version from any step in history. Adjustments are recorded in a Git-like history inside the project file, making every step reversible. You can copy an entire Look, or select specific adjustments, across photos.

Edit presets live next to the Versions. Drag a Version into Presets to save it, or drag a preset into Versions to apply it as a new Version. The preset browser offers search with grid and list previews, applies a preset to several Library photos at once, and adds preset files shared by others. Export Version in the context menu saves a Version as an `.alcpreset` file.

For architecture details, see the [edit history design notes](https://zidage.github.io/AlcedoStudio_docs/en/docs/developer/edit-history-architecture).

### Library and Search

The library is stored in a [DuckDB](https://duckdb.org/) database, keeping browsing, filtering, and search responsive as your collection expands. The album inspector groups photos by date, camera, lens, tag, and rating; selecting any group filters the catalog instantly. Nested collections form a compact tree with inline create and rename, drag to move, and photo counts. Photo cards show edit marks and star ratings, and larger cards let you rate a photo by clicking a star.

Besides importing, you can mount folders from the Collections sidebar. A mounted collection follows changes on disk, and a photo keeps its edits when it moves within the mount. The Disk section groups mounted folders by drive and marks offline drives. You can reconnect a folder, locate a missing photo, or remove missing entries, and folder views list subfolders above the photos. Import Folder can remember whether to import or mount.

Alcedo supports EXIF queries by camera, lens, date, ISO, focal length, and aperture, and natural-language search via on-device multilingual CLIP models that can also auto-tag on import. Download and activate the CLIP models in Settings > AI Models. The search palette puts recent searches, commands, filters, and photo previews in one window, and Enter applies the search to the Library.

### Export

Alcedo exports to JPEG, PNG, TIFF, OpenEXR, and Ultra HDR JPEG, supporting 8, 16, or 32 bits where applicable. Sizing can be defined by long edge, exact dimensions, or print size, with embedded ICC profiles and flexible filename patterns. Built-in presets (Standard, Web, Social Media, Email, Maximum Quality JPEG, 16-bit TIFF, and EXR Archive) configure all settings except destination, and custom presets can be saved. Metadata export options let you choose whether to retain EXIF, ICC profiles, and GPS coordinates. Camera/lens serial numbers and edit history are never written to exported files.

### AI Agents and alcedo-cli

alcedo-cli is installed alongside the application (inside the app bundle on macOS). Agents, shell scripts, or terminal users can perform any UI action through the CLI:

- **Projects and Library**: Create, open, and save projects; import or mount folders; list, rate, select, and delete photos; inspect metadata and thumbnails; query via search rules including natural-language queries.
- **Editing**: Open photos, inspect and set any adjustment, update multiple fields atomically, manipulate nodes and LUTs, list Film Print stocks, undo/redo, and read edit histories.
- **Versions**: Create, branch, switch, rename, and delete versions; copy and paste adjustments across photos; list, save, and apply edit presets.
- **Output**: Render previews for inspection, export using identical settings to the UI panel, and monitor background tasks until completion.

Agents operate in two modes. Headless sessions run in the background for batch workflows. Alternatively, an agent can take control of your active window: editing controls are locked during its operations while viewport panning, zooming, and scopes remain active. Agent sessions are pinned to the task island and background tasks dialog, listing executed commands; clicking Stop immediately returns control. Agent edits are badged in the history with rationales for easy review and rollback.

```sh
alcedo-cli session start --headless --project <project>.alcd
alcedo-cli call search.query '{"text": "sunset over the ocean"}'
alcedo-cli schema          # Parameter and result definitions per command
alcedo-cli session stop
```

Paired with the `alcedo` skill in [alcedo-skills](https://github.com/zidage/alcedo-skills), an agent establishes a "render preview → inspect frame → refine adjustments" loop, adapting edits dynamically to the image rather than applying static numbers. Install by telling your agent "Install the skill zidage/alcedo-skills", or in Claude Code via `/plugin marketplace add zidage/alcedo-skills` and `/plugin install alcedo@alcedo-skills`. New capabilities are added as lightweight Python scripts rather than compiled plugins. For example, `contact_sheet.py` generates contact sheets across hundreds of images in a single batch call for automated culling and rating, while `analyze_preview.py` measures tones, color casts, and horizon tilt, writing results directly back into the project. The complete [command reference](https://github.com/zidage/alcedo-skills/blob/main/skills/alcedo/references/README.md) is available in the same repository.

## Screenshots

<table>
  <tr>
    <td width="50%"><img src="docs/images/library.jpg" alt="Library grid with album inspector grouped by camera and lens"/></td>
    <td width="50%"><img src="docs/images/display-transform.jpg" alt="Display transform panel showing HDR output settings"/></td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/nodes.jpg" alt="Node editor with multiple Color Grade nodes and an active mask"/></td>
    <td width="50%"><img src="docs/images/masks.jpg" alt="Mask editor displaying active masks on the image"/></td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/search.jpg" alt="Natural language search results in the Library"/></td>
    <td width="50%"><img src="docs/images/export.jpg" alt="Export panel showing format, sizing, and naming options"/></td>
  </tr>
</table>

## System Requirements

- **Windows**: 10 or 11, x64, with a GPU and driver that support Vulkan 1.3.
- **macOS**: 13.3 or later, Apple Silicon (M1 or newer). Vulkan runs through MoltenVK, which is included in the app.
- Version 0.3.8 is the last release with the CUDA, OpenCL, and Metal backends. For a GPU without a Vulkan 1.3 driver, use [Alcedo Studio 0.3.8](https://github.com/zidage/AlcedoStudio/releases/tag/v0.3.8-preview).
- Minimum 8 GB RAM; 16 GB or more recommended for large libraries.

## Frequently Asked Features

Features that users ask for most often. Each one has an issue: add a 👍 or a comment there to support it or to describe your use.

| Feature | Issue |
| --- | --- |
| Rate the open photo in the editor | [#1321](https://github.com/zidage/AlcedoStudio/issues/1321) |
| White balance eyedropper, HSL eyedropper, and an Orange HSL band | [#1323](https://github.com/zidage/AlcedoStudio/issues/1323) |
| Reset all adjustments of a photo in one step | [#1324](https://github.com/zidage/AlcedoStudio/issues/1324) |
| Zoom and pan in the comparison view | [#1326](https://github.com/zidage/AlcedoStudio/issues/1326) |
| More Sharpen and Clarity controls (radius, threshold, detail) | [#1327](https://github.com/zidage/AlcedoStudio/issues/1327) |
| Guided geometry correction from drawn parallel lines | [#1328](https://github.com/zidage/AlcedoStudio/issues/1328) |

## Documentation

User guides and developer notes are available on the [documentation site](https://zidage.github.io/AlcedoStudio_docs/docs/intro). For building from source, see [docs/build_from_source.md](docs/build_from_source.md). Release notes are located in [docs/changelog/](docs/changelog/). To control Alcedo Studio from scripts, terminals, or AI agents, refer to the [alcedo-cli documentation](https://github.com/zidage/alcedo-skills/blob/main/skills/alcedo/references/README.md).

## Acknowledgments

Alcedo Studio builds upon the work of many open-source projects and authors:

- Film simulation LUTs from [JanLohse/spectral_film_lut](https://github.com/JanLohse/spectral_film_lut) and [andreavolpato/spektrafilm](https://github.com/andreavolpato/spektrafilm).
- The Film Print spectral simulation is inspired by [andreavolpato/spektrafilm](https://github.com/andreavolpato/spektrafilm) and [DhaliwalX/fotufilm-engine](https://github.com/DhaliwalX/fotufilm-engine). Its film data uses the digitized datasheets of [spectral_film_lut](https://github.com/JanLohse/spectral_film_lut) and the Astia 100F profile of fotufilm (CC BY-SA 4.0).
- AI Masks use [SAM 2.1](https://github.com/facebookresearch/sam2) (Hiera tiny) for point, path, and box selection, and [S3OD](https://github.com/KupynOrest/s3od) ([s3od-synth weights](https://huggingface.co/okupyn/s3od-synth), with a [DINOv3](https://github.com/facebookresearch/dinov3) image encoder) for Subject matting.
- AI Denoise uses a UtNet2 model fine-tuned in [alcedo-denoise-lab](https://github.com/zidage/alcedo-denoise-lab) from the public [RawNIND](https://github.com/trougnouf/rawnind_jddc) weights of Benoit Brummer and Christophe De Vleeschouwer (CC BY 4.0), trained on the [Raw Natural Image Noise Dataset](https://doi.org/10.14428/DVN/DEQCIM).
- Camera color matrices from [rawtoaces-data](https://github.com/AcademySoftwareFoundation/rawtoaces-data).
- Neural demosaicing model distilled from [mgharbi/demosaicnet](https://github.com/mgharbi/demosaicnet) ([Gharbi et al., 2016](https://groups.csail.mit.edu/graphics/demosaicnet/)).
- LMMSE demosaicing written from Zhang and Wu, "Color demosaicking via directional linear minimum mean square-error estimation" (IEEE Transactions on Image Processing, 2005).
- Highlight reconstruction written from [Zhang and Brainard, "Estimation of saturated pixel values in digital color imaging"](https://doi.org/10.1364/JOSAA.21.002301) (JOSA A, 2004).
- Earlier releases held an inpaint-opposed highlight reconstruction (removed for the licence migration, see [`alcedo_studio/deprecated/license_migration/`](alcedo_studio/deprecated/license_migration/README.md)) adapted from [darktable](https://github.com/darktable-org/darktable/blob/master/src/iop/hlreconstruct/opposed.c) and [RawTherapee](https://github.com/RawTherapee/RawTherapee/blob/dev/rtengine/hilite_recon.cc).
- RCD demosaicing adapted from [LuisSR/RCD-Demosaicing](https://github.com/LuisSR/RCD-Demosaicing).
- ALDRT, the Alcedo display transform, written from published papers and specifications: the tone curve of [Naka and Rushton](https://doi.org/10.1113/jphysiol.1966.sp008001) (1966), [ITU-R BT.2390](https://www.itu.int/pub/R-REP-BT.2390) and [ITU-R BT.2408](https://www.itu.int/pub/R-REP-BT.2408), and the ACES Reference Gamut Compression.
- ACES 2.0 output transforms implemented according to [aces-aswf/aces-core](https://github.com/aces-aswf/aces-core).
- Film grain based on [Realistic Film Grain Rendering](https://doi.org/10.5201/ipol.2017.192) (IPOL 2017).
- RAW decoding uses [LibRaw](https://www.libraw.org/), lens correction uses [Lensfun](https://lensfun.github.io/), metadata uses [Exiv2](https://exiv2.org/), image IO uses [OpenImageIO](https://github.com/AcademySoftwareFoundation/OpenImageIO) and [OpenCV](https://opencv.org/), color management uses [OpenColorIO](https://opencolorio.org/), catalog database uses [DuckDB](https://duckdb.org/), and UI uses [Qt](https://www.qt.io/) and [QuickQanava](https://github.com/cneben/QuickQanava).

For a complete list of third-party components and their licenses, see [THIRD_PARTY_NOTICE.txt](THIRD_PARTY_NOTICE.txt) and [third_party_licenses/](third_party_licenses/).

ACES is a trademark of the Academy of Motion Picture Arts and Sciences (A.M.P.A.S.). Alcedo Studio is an independent project and is not affiliated with, certified, or endorsed by A.M.P.A.S., Academy Software Foundation, or any other upstream authors mentioned above. These names are used solely to identify the respective technologies. Film stock names such as Kodak and Fujifilm are trademarks of their owners and identify the films that Film Print simulates.

## License

Alcedo Studio is licensed under the GNU General Public License v3.0 (GPL-3.0-only). See [LICENSE](LICENSE) and [NOTICE](NOTICE).
