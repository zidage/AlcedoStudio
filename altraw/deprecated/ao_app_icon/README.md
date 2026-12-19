# AO app icon and its tauri pipeline (archived)

This directory keeps the AO application icon and the scripts that made its platform files, kept
for reference only. The application now uses the AltRaw Porcelain icon package in
`altraw/src/config/ICON/AltRaw-Porcelain/` (see its `README.md`).

- No file here is built, installed, or packaged. No CMake file, resource file, `.rc` file, or
  package script refers to this directory.
- The files moved with `git mv` and no content change, so `git log --follow` shows their history.
  The image files keep their path relative to `altraw/`; the scripts were in `scripts/` at the
  repository root.
- `packaging/windows/alcedo.ico` and `packaging/macos/alcedo.icns` were byte copies of
  `alcedo_icon.ico` and `alcedo_icon.icns`. They were removed and are not kept here.
- Do not run the scripts on the Porcelain package. `cargo tauri icon` scales one master image to
  every size. It replaces the hand-drawn 16 to 32 pixel images, the Classic macOS images with
  their own margin and shadow, and the Icon Composer package.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/config/ICON/alcedo_icon.png` | The 1024 px AO master image; Qt window icon on Linux |
| `src/config/ICON/alcedo_icon.ico` | The 6-size AO ICO: EXE resource, Qt window icon on Windows, shortcut sidecar `alcedo_studio_ao.ico` |
| `src/config/ICON/alcedo_icon.icns` | The AO ICNS: bundle icon `alcedo_studio_ao.icns` and DMG volume icon |
| `src/config/ICON/alcedo_icon_svg.svg` | A vector draft of the mark |
| `src/config/ICON/unnamed.ico`, `unnamed.png` | Unused drafts |
| `src/config/ICON/generated/` | tauri previews; `icon.png` was the Linux AppImage icon |
| `scripts/build_app_icons.ps1` | Ran `cargo tauri icon` on `alcedo_icon.png` and overwrote the ICO, ICNS, and packaging copies |
| `scripts/build_windows_icon.ps1` | A wrapper of `build_app_icons.ps1` |
