# Library photo delegates (archived)

This directory keeps the QML files that drew and pinned the photo of each Library grid cell
before the tile layer, kept for reference only. One `LibraryTileLayer` scene graph item now
draws the photos of the classic grid, the justified rows, and the grouped view, and it owns
their thumbnail pins (DESIGN.md "Library tile layer",
[#1550](https://github.com/zidage/AlcedoStudio/issues/1550)).

- The files are not built, installed, or packaged. No CMake QML file list, resource, or QML file
  refers to this directory.
- The files keep their original paths relative to `alcedo_studio/`: for example
  `alcedo_studio/src/ui/alcedo_main/qml/ThumbnailPinBinding.qml` is now
  `alcedo_studio/deprecated/library_photo_delegates/src/ui/alcedo_main/qml/ThumbnailPinBinding.qml`.
  They moved with `git mv` and no content change, so `git log --follow` shows their history.
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/ui/alcedo_main/qml/ThumbnailPinBinding.qml` | The thumbnail pin of one delegate: pin, tier change, release, and the pin generation of a bulk release |
| `src/ui/alcedo_main/qml/ThumbnailTier.js` | `keepsLargerTier` and `samePhoto`, the tier rules of a pin change in QML |
| `src/ui/alcedo_main/qml/ThumbnailDeleteMark.qml` | The scrim, the trash badge, and the saturation drop of a photo marked for deletion |
| `src/ui/alcedo_main/qml/ThumbnailLayoutAnimation.qml` | The 5 animations of one delegate in a zoom step or an in-place change. One progress value of the tile layer drives these moves now ([#1551](https://github.com/zidage/AlcedoStudio/issues/1551)) |
