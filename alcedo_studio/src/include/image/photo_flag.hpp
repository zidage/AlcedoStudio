//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>
#include <optional>

namespace alcedo {

/// One project-owned flag of a photo. The values are stored in Image.photo_flag.
enum class PhotoFlag : std::uint8_t { kUnflagged = 0, kPicked = 1, kMarkedForDeletion = 2 };

inline constexpr int kPhotoFlagCount = 3;

/// Parse a stored or UI flag value. Unknown codes are invalid.
[[nodiscard]] constexpr auto PhotoFlagFromCode(int code) -> std::optional<PhotoFlag> {
  if (code < 0 || code >= kPhotoFlagCount) {
    return std::nullopt;
  }
  return static_cast<PhotoFlag>(code);
}

/// The legacy Delete command clears only its own state. It leaves a Pick intact.
[[nodiscard]] constexpr auto PhotoFlagWithDeleteMark(PhotoFlag flag, bool on) -> PhotoFlag {
  if (on) {
    return PhotoFlag::kMarkedForDeletion;
  }
  return flag == PhotoFlag::kMarkedForDeletion ? PhotoFlag::kUnflagged : flag;
}

}  // namespace alcedo
