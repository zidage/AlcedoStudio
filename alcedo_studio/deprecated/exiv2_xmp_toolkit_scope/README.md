# Exiv2 XMP toolkit scope (archived)

This directory keeps `Exiv2XmpToolkitScope` and its test, kept for reference only. The GUI host,
the headless host, and the shared main of the in-process Qt tests created one instance on the main
thread before any import or thumbnail worker read XMP. It started the XMP toolkit of Exiv2 and
serialized the namespace registrations of `Exiv2::XmpParser::decode`, so that parallel XMP reads
did not race on the global namespace map (#389).

#1443 replaces Exiv2 (GPL-2.0-or-later) with the own EXIF and XMP reader `ReadFileMetadata`
(`image/file_metadata.hpp`). That reader keeps no global state, so the hosts start nothing before
the workers read metadata. The headless host exit code 6 (`MetadataLibraryError`, "the XMP toolkit
cannot be initialized") was removed with it.

- The files are not built, installed, or packaged. No CMake target, source list, or test
  registration refers to this directory.
- The files keep their original paths relative to `alcedo_studio/`, for example
  `alcedo_studio/src/include/image/exiv2_xmp_toolkit_scope.hpp` is now
  `alcedo_studio/deprecated/exiv2_xmp_toolkit_scope/src/include/image/exiv2_xmp_toolkit_scope.hpp`.
  They moved with `git mv` and no content change, so `git log --follow` shows their history.
  The last revision that built them is `fbd44417b` (`refact/exiv2-replacement`, 2026-12-08).
- Do not add a `CMakeLists.txt` here.

| Archived path | What it held |
| --- | --- |
| `src/include/image/exiv2_xmp_toolkit_scope.hpp` | The scope that started and stopped the Exiv2 XMP toolkit |
| `tests/image/exiv2_xmp_toolkit_scope_test.cpp` | Parallel XMP decodes with new namespaces after the scope starts (`Exiv2XmpToolkitScopeTest`) |
