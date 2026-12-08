//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <string>

// CMake sets ALCEDO_APP_NAME / ALCEDO_APP_VERSION on targets that need them
// (writers, alcedo_main). Defaults keep the header usable in isolated builds.
#ifndef ALCEDO_APP_NAME
#define ALCEDO_APP_NAME "Alcedo Studio"
#endif

#ifndef ALCEDO_APP_VERSION
#define ALCEDO_APP_VERSION "0.0.0"
#endif

namespace alcedo {

/// The release page of the last release with the CUDA, OpenCL, and Metal backends (#1408). Vulkan
/// is the only GPU backend after it; a computer whose Vulkan start fails can use that release. The
/// start failure dialog and the backend error dialog link it (#1409).
inline constexpr const char* kLastMultiBackendReleaseUrl =
    "https://github.com/zidage/AlcedoStudio/releases/tag/v0.3.8-preview";

/// EXIF IFD0 Software (0x0131) value: "<name> <version>".
inline auto AlcedoSoftwareExifString() -> std::string {
  return std::string(ALCEDO_APP_NAME) + " " + ALCEDO_APP_VERSION;
}

}  // namespace alcedo
