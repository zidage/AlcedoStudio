# Alcedo Studio Feature Guide

This guide describes each part of Alcedo Studio 0.3.8. The [README](../README.md) shows the screenshots.

## RAW Decode

### Cameras and Formats

Alcedo reads RAW files from Canon, Nikon, Sony, Fujifilm, Panasonic, OM System, Leica, Hasselblad, Phase One (including the 150 MP IQ4), Pentax, Sigma, and DNGs from phones and drones; see the lists of [supported formats](supported_raw_formats.md) and [supported cameras](supported_cameras.md). Through the project's [LibRaw fork](https://github.com/zidage/LibRaw), it also opens Nikon High Efficiency NEFs from the Z 8, Z 9, Z 6 III, and Z 50 II.

### Demosaic and Highlight Reconstruction

Bayer sensors demosaic with LMMSE, written from the paper of Zhang and Wu (2005). On a 6064 × 4040 frame it takes 12.0 ms where RCD, the previous default, took 36.9 ms, and it needs about a ninth of the GPU memory ([#1274](https://github.com/zidage/AlcedoStudio/pull/1274)). Neural, a compact neural network distilled from [DemosaicNet](https://groups.csail.mit.edu/graphics/demosaicnet/) that runs on the GPU, is the default for Fujifilm X-Trans and works with Bayer files as well. Legacy is the X-Trans interpolation. Alcedo also supports highlight reconstruction by a local censored Gaussian estimate written from the paper of Zhang and Brainard (2004), lens correction with Lensfun profiles and Lanczos-3 resampling, and the color profiles embedded in DNG files.

### AI Denoise

AI Denoise replaces demosaicing for Bayer files with a UtNet2 network that removes noise and demosaics in one step. The model is fine-tuned from the public [RawNIND](https://github.com/trougnouf/rawnind_jddc) weights and runs as an FP16 graph with DirectML on Windows and the Apple Neural Engine on Apple Silicon. Download the model in Settings > AI Models, then turn on AI Denoise in RAW Decode. To enable it on several photos, copy and paste the RAW Decode settings. While the first frame renders, the editor shows the library preview of the photo with the current render step and its progress. If the model cannot run on a photo, the editor and the export queue row show the reason with an action to turn AI Denoise off.

## Scene-Referred Color Pipeline

Alcedo keeps the full range of the RAW file through the whole edit and forms the picture for your display only at the last step:

```mermaid
flowchart LR
    A[RAW file] --> B[Decode and demosaic]
    B --> C[Scene-referred linear image]
    C --> D[Grading in ACEScc]
    D --> E[Display rendering transform:<br/>ALDRT, ACES 2.0, or Film Print]
    E --> F[SDR, wide-gamut, or HDR display]
```

### Display Transforms

For the display rendering transform, you can choose ALDRT, the ACES 2.0 output transform, or Film Print. With ALDRT and ACES 2.0, you set the target color space, transfer function, and peak luminance. On a Mac with an HDR display, the editor previews the HDR result directly.

### ALDRT

ALDRT, the Alcedo display transform, is the default. Its highlights take after Kodak 5207 negative printed on 2383 print film: bright colors fade smoothly to white and keep their hue, so the brightest part of a sunset sky or a stage light blends into white in one even gradient. Seven sliders shape it: Contrast, Mid Grey, Purity, Highlight Roll-off, Dye Coupling, Hue Flow, and Gamut Hue Flow. Each encoding space (Rec.709, P3-D65, Rec.2020) works with each transfer function. ALDRT is written from published papers and specifications (see [Acknowledgments](../README.md#acknowledgments)).

### Film Print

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

Scene Light defaults to As Shot and follows the temperature and tint of the RAW white balance. The film format (16mm, 35mm, or 70mm) sets the grain size relative to the frame, and smaller formats also enlarge light spread and halation. Grain forms in the film layers before printing or scanning, with the granularity data of the selected stock. The stock browser filters films by process and brand and shows a color swatch of each stock. Film Print runs on the GPU with Vulkan, and the film data is included in the installer. For the physics, the data sources, and the GPU implementation, see [the Film Print explainer](roadmap/alcedo_studio/edit/film_simulation/film_simulation_explained.md) (in Chinese).

## Node-Based Grading

Each photo's edit is a node graph. The Develop node turns the RAW into a scene-referred image, any number of Color Grade nodes follow in sequence, and the Display Transform node forms the final picture. Every Color Grade node carries its own adjustments and its own masks, so a grade can apply to the whole frame or only to the region you choose.

```mermaid
flowchart LR
    D[Develop] --> G1[Color Grade: Base]
    G1 --> G2[Color Grade: Sky<br/>with gradient mask]
    G2 --> G3[Color Grade: Subject<br/>with radial mask]
    G3 --> T[Display Transform]
```

### Tools in Each Node

Each node provides standard tone and color controls, tone curves, Lift/Gamma/Gain and Offset color wheels, selective color, and detail tools. Shadows and highlights are handled by local tone mapping. Alcedo also includes [CUBE LUTs built from the spectral response of real film](https://github.com/JanLohse/spectral_film_lut), as well as physically modeled film grain and halation. Grain strength ranges from 0 to 200%, and its scale stays consistent as you zoom.

### Eyedroppers and HSL Bands

Two eyedroppers take their input from a point that you click on the photo. The White Balance Eyedropper in RAW Decode sets Temperature and Tint from a neutral point that you click. Selective Color has eight named bands: Red, Orange, Yellow, Green, Aqua, Blue, Purple, and Magenta. The HSL Eyedropper selects the band of the color that you click. HSL adjustments made in earlier versions keep their bands and their result.

## Inspect Cards, Color Probe, and Comparison

### Inspect Cards

The top of the editor's left panel holds up to three Inspect cards. Choose each one from Navigator, Histogram, Waveform, RGB Parade, and Vectorscope, and reorder or fold them as you like. A strip above the cards shows the file name and the EXIF of the open photo.

### Color Probe

The color probe follows the pointer over the photo. A row above the filmstrip shows the color values, and each scope and the Tone Curve mark the same point.

| Key | Action |
| --- | --- |
| P | Pin the point under the pointer (up to four) |
| Shift+P | Clear the pins |
| Alt+P | Turn the probe off or on |

### Comparison

In a comparison, A and B show in the editor viewport, so zoom, pan, actual pixels, and fit work while you compare. Each scope card and the color probe can read side A or side B.

## AI Masks and Range Masks

### AI Masks

A Color Grade node can use gradient, radial, and AI Masks. AI Masks select the subject, background, sky, or people, or any object you mark with points, a drawn path, or a box. You can add and subtract selections, include or exclude individual people, and adjust Feather and Expand; a red overlay shows the selection. The tool keeps its own Undo and Redo, and Confirm saves the result as one history step. Saved AI Masks stay in the project and render without running the models again.

### Range Masks

Any mask can be restricted by a Luminance/Hue Range, with two-handle bars, numeric fields, softness, and a saturation threshold. Show selection displays the resulting coverage.

### AI Models

The AI Mask, AI Denoise, and CLIP models run on your device. Download them in Settings > AI Models, where each model card shows its license, size, and download progress. AI features are unavailable on Linux for now.

## LUTs in Any Color Space

Alongside the built-in film LUT pack, you can use your own 3D CUBE LUTs: drop them into the folder suggested by the LUT browser, and they appear under the "User" category. You can set the expected input encoding and resulting output encoding for each LUT. Scene encodings include ACES, ARRI LogC3 and LogC4, Fujifilm F-Log, Panasonic V-Log, Nikon N-Log, Apple Log, and DaVinci Intermediate; display encodings include sRGB, BT.1886, PQ, and HLG. When a LUT outputs a display encoding, Alcedo applies an ACES 2.0 inverse output transform to bring the result back into the scene space, allowing the LUT to integrate into the scene-referred pipeline like any other adjustment. Alcedo remembers encoding pairs per LUT and carries them when copying adjustments. The LUT browser supports filtering by category, source, brand, and print stock.

## Versions and Edit History

### Versions

Each photo can store multiple named versions, or branch into a new version from any step in history. Adjustments are recorded in a Git-like history inside the project file, making every step reversible. You can copy an entire Look, or select specific adjustments, across photos.

### Edit Presets

Edit presets live next to the Versions. Drag a Version into Presets to save it, or drag a preset into Versions to apply it as a new Version. The preset browser offers search with grid and list previews, applies a preset to several Library photos at once, and adds preset files shared by others. Export Version in the context menu saves a Version as an `.alcpreset` file.

For architecture details, see the [edit history design notes](https://zidage.github.io/AlcedoStudio_docs/en/docs/developer/edit-history-architecture).

## Library and Search

### Library

The library is stored in a [DuckDB](https://duckdb.org/) database, keeping browsing, filtering, and search responsive as your collection expands. The album inspector groups photos by date, camera, lens, tag, and rating; selecting any group filters the catalog instantly. Nested collections form a compact tree with inline create and rename, drag to move, and photo counts. Photo cards show edit marks and star ratings, and larger cards let you rate a photo by clicking a star.

### Mounted Folders

Besides importing, you can mount folders from the Collections sidebar. A mounted collection follows changes on disk, and a photo keeps its edits when it moves within the mount. The Disk section groups mounted folders by drive and marks offline drives. You can reconnect a folder, locate a missing photo, or remove missing entries, and folder views list subfolders above the photos. Import Folder can remember whether to import or mount.

### Duplicates and Project Maintenance

Import skips the files that a collection already has and shows the skipped count in the import summary; "Skip duplicate imports" in Settings > Default Behavior > Import turns this off. Project Maintenance, which you open from the sidebar, scans the whole project for duplicate entries, missing source files, and source files that changed after the import. You choose which entries to remove. Rated or edited photos stay protected, and the photo files on disk stay untouched. Changed source files get a mark on their Library thumbnail. ClearSights contributed both features ([#1236](https://github.com/zidage/AlcedoStudio/pull/1236), [#798](https://github.com/zidage/AlcedoStudio/pull/798)).

### Search

Alcedo supports EXIF queries by camera, lens, date, ISO, focal length, and aperture, and natural-language search via on-device multilingual CLIP models that can also auto-tag on import. Download and activate the CLIP models in Settings > AI Models. The search palette puts recent searches, commands, filters, and photo previews in one window, and Enter applies the search to the Library.

## Export

Alcedo exports to JPEG, PNG, TIFF, OpenEXR, and Ultra HDR JPEG, supporting 8, 16, or 32 bits where applicable. Sizing can be defined by long edge, exact dimensions, or print size, with embedded ICC profiles and flexible filename patterns. Built-in presets (Standard, Web, Social Media, Email, Maximum Quality JPEG, 16-bit TIFF, and EXR Archive) configure all settings except destination, and custom presets can be saved. Metadata export options let you choose whether to retain EXIF, ICC profiles, and GPS coordinates. Camera/lens serial numbers and edit history are never written to exported files.

## AI Agents and alcedo-cli

alcedo-cli is installed alongside the application (inside the app bundle on macOS). Agents, shell scripts, or terminal users can perform any UI action through the CLI:

- **Projects and Library**: Create, open, and save projects; import or mount folders; list, rate, select, and delete photos; inspect metadata and thumbnails; query via search rules including natural-language queries.
- **Editing**: Open photos, inspect and set any adjustment, update multiple fields atomically, manipulate nodes and LUTs, list Film Print stocks, undo/redo, and read edit histories.
- **Versions**: Create, branch, switch, rename, and delete versions; copy and paste adjustments across photos; list, save, and apply edit presets.
- **Output**: Render previews for inspection, export using identical settings to the UI panel, and monitor background tasks until completion.

### Headless Sessions and Live Control

Agents operate in two modes. Headless sessions run in the background for batch workflows. Alternatively, an agent can take control of your active window: editing controls are locked during its operations while viewport panning, zooming, and scopes remain active. Agent sessions are pinned to the task island and background tasks dialog, listing executed commands; clicking Stop immediately returns control. Agent edits are badged in the history with rationales for easy review and rollback.

```sh
alcedo-cli session start --headless --project <project>.alcd
alcedo-cli call search.query '{"text": "sunset over the ocean"}'
alcedo-cli schema          # Parameter and result definitions per command
alcedo-cli session stop
```

### alcedo-skills

Paired with the `alcedo` skill in [alcedo-skills](https://github.com/zidage/alcedo-skills), an agent establishes a "render preview → inspect frame → refine adjustments" loop, adapting edits dynamically to the image rather than applying static numbers. Install by telling your agent "Install the skill zidage/alcedo-skills", or in Claude Code via `/plugin marketplace add zidage/alcedo-skills` and `/plugin install alcedo@alcedo-skills`. New capabilities are added as lightweight Python scripts rather than compiled plugins. For example, `contact_sheet.py` generates contact sheets across hundreds of images in a single batch call for automated culling and rating, while `analyze_preview.py` measures tones, color casts, and horizon tilt, writing results directly back into the project. The complete [command reference](https://github.com/zidage/alcedo-skills/blob/main/skills/alcedo/references/README.md) is available in the same repository.
