//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

#include "io/image/export_color_profile_config.hpp"

namespace alcedo {

/**
 * @brief The ICC profile that an export embeds for its encoding space and EOTF.
 *
 * Each encoding space is valid with each EOTF (ALDRT plan, section 2.4), and each pair has a
 * profile. An export with no profile for its pair is an error; it does not write an untagged file.
 */
class ExportIccProfileResolver {
 public:
  /**
   * @brief The profile bytes of @p config.
   *
   * In this order: on macOS a CoreGraphics named color space with the primaries, the white point,
   * and the curve of the pair; the bundled file of `config/icc/` for its pair; else the profile of
   * @ref BuildDisplayIccProfile.
   *
   * @throws std::runtime_error `No ICC profile for <space> / <eotf>: <reason>` when the bundled
   *         file of the pair is missing or the profile cannot be built.
   */
  static auto ResolveIccProfileBytes(const ExportColorProfileConfig& config) -> std::vector<uint8_t>;

  /// The path of the bundled file of the pair of @p config; nullopt for a pair with no bundled
  /// file, or when the file is not found.
  static auto ResolveConfigProfilePath(const ExportColorProfileConfig& config)
      -> std::optional<std::filesystem::path>;

  /**
   * @brief A matrix and curve display profile (ICC v4.4, class `mntr`) of @p config, written with
   *        LittleCMS.
   *
   * The primaries and the white point of the encoding space; the decode curve of the EOTF (code
   * value to display light, 1 at code value 1: the HLG curve includes the 1.2 system gamma of the
   * 1000-nit reference display); for ST 2084 and HLG the `cicp` tag. The peak luminance is not
   * part of the profile.
   *
   * @throws std::runtime_error with the reason when the space has no primaries or LittleCMS
   *         fails.
   */
  static auto BuildDisplayIccProfile(const ExportColorProfileConfig& config)
      -> std::vector<uint8_t>;
};

}  // namespace alcedo
