//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "io/image/export_icc_profile_resolver.hpp"

#include <lcms2.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include "color/color_encoding_catalog.hpp"
#include "color/color_encoding_math.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CGColorSpace.h>
#endif

namespace alcedo {
namespace {

auto CanonicalPath(const std::filesystem::path& path) -> std::filesystem::path {
  if (path.empty()) {
    return {};
  }

  std::error_code ec;
  const auto canonical = std::filesystem::weakly_canonical(path, ec);
  return ec ? path.lexically_normal() : canonical;
}

auto IsRegularFile(const std::filesystem::path& path) -> bool {
  if (path.empty()) {
    return false;
  }

  std::error_code ec;
  return std::filesystem::exists(path, ec) && !ec &&
         std::filesystem::is_regular_file(path, ec) && !ec;
}

auto GetExecutableDir() -> std::filesystem::path {
#if defined(_WIN32)
  std::wstring buffer(MAX_PATH, L'\0');
  while (true) {
    const DWORD copied =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (copied == 0) {
      return {};
    }
    if (copied < buffer.size()) {
      buffer.resize(copied);
      return CanonicalPath(std::filesystem::path(buffer).parent_path());
    }
    buffer.resize(buffer.size() * 2);
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  if (_NSGetExecutablePath(nullptr, &size) != -1 || size == 0) {
    return {};
  }
  std::string buffer(size, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
    return {};
  }
  return CanonicalPath(std::filesystem::path(buffer.c_str()).parent_path());
#else
  return {};
#endif
}

auto ResolveConfigProfileFileName(const ExportColorProfileConfig& config) -> std::string_view {
  using ColorSpace = ColorUtils::ColorSpace;
  using EOTF = ColorUtils::EOTF;

  switch (config.encoding_space) {
    case ColorSpace::REC709:
      switch (config.encoding_eotf) {
        case EOTF::BT1886:
          return "rec709_bt1886.icc";
        case EOTF::GAMMA_2_2:
          return "rec709_gamma22.icc";
        case EOTF::SRGB_PIECEWISE:
          return "srgb_piecewise.icc";
        default:
          return {};
      }
    case ColorSpace::P3_D65:
      switch (config.encoding_eotf) {
        case EOTF::GAMMA_2_2:
          return "p3_d65_gamma22.icc";
        case EOTF::ST2084:
          return "p3_d65_pq.icc";
        case EOTF::SRGB_PIECEWISE:
          return "upstream_displayp3_compat_v4.icc";
        default:
          return {};
      }
    case ColorSpace::P3_D60:
      return config.encoding_eotf == EOTF::GAMMA_2_6 ? "p3_d60_gamma26.icc" : std::string_view{};
    case ColorSpace::P3_DCI:
      return config.encoding_eotf == EOTF::GAMMA_2_6 ? "p3_dci_gamma26.icc" : std::string_view{};
    case ColorSpace::XYZ:
      return config.encoding_eotf == EOTF::GAMMA_2_6 ? "xyz_gamma26.icc" : std::string_view{};
    case ColorSpace::REC2020:
      switch (config.encoding_eotf) {
        case EOTF::ST2084:
          return "rec2020_pq.icc";
        case EOTF::HLG:
          return "rec2020_hlg.icc";
        default:
          return {};
      }
    default:
      return {};
  }
}

auto ResolveConfigSearchRoots() -> std::vector<std::filesystem::path> {
  std::vector<std::filesystem::path> roots;

  // A packaged ICC directory next to the executable is authoritative: a profile missing from it
  // must not be silently read from the build machine's source checkout.
  const auto exe_dir = GetExecutableDir();
  if (!exe_dir.empty()) {
    for (const auto& packaged_root : {exe_dir / "config" / "icc", exe_dir / "icc"}) {
      std::error_code ec;
      if (std::filesystem::is_directory(packaged_root, ec) && !ec) {
        roots.emplace_back(packaged_root);
      }
    }
    if (!roots.empty()) {
      return roots;
    }
  }

#ifdef CONFIG_PATH
  roots.emplace_back(std::filesystem::path(CONFIG_PATH) / "icc");
#endif
  roots.emplace_back(std::filesystem::path("config/icc"));
  roots.emplace_back(std::filesystem::path("src/config/icc"));
  roots.emplace_back(std::filesystem::path("alcedo/src/config/icc"));

  return roots;
}

#if defined(__APPLE__)
auto ResolveLinearAppleColorSpace(ColorUtils::ColorSpace encoding_space) -> CFStringRef {
  switch (encoding_space) {
    case ColorUtils::ColorSpace::REC709:
      return kCGColorSpaceLinearSRGB;
    case ColorUtils::ColorSpace::P3_D65:
    case ColorUtils::ColorSpace::P3_D60:
    case ColorUtils::ColorSpace::P3_DCI:
      return kCGColorSpaceExtendedLinearDisplayP3;
    case ColorUtils::ColorSpace::REC2020:
      return kCGColorSpaceExtendedLinearITUR_2020;
    case ColorUtils::ColorSpace::XYZ:
      return kCGColorSpaceGenericXYZ;
    default:
      return nullptr;
  }
}

// A CoreGraphics named color space is used only when its primaries, white point and transfer curve
// equal the encoding of the exported pixels. CoreGraphics has no named color space for a pure power
// curve on Rec.709 or P3-D65 primaries (kCGColorSpaceITUR_709 carries the BT.709 camera curve and
// kCGColorSpaceDisplayP3 the sRGB curve), none with the P3-D60 white point, and
// kCGColorSpaceGenericXYZ is a linear XYZ profile. Those encodings return nullptr and use the
// bundled profile.
auto ResolveAppleColorSpace(const ExportColorProfileConfig& config) -> CFStringRef {
  if (config.encoding_eotf == ColorUtils::EOTF::LINEAR) {
    return ResolveLinearAppleColorSpace(config.encoding_space);
  }

  switch (config.encoding_space) {
    case ColorUtils::ColorSpace::REC709:
      switch (config.encoding_eotf) {
        case ColorUtils::EOTF::ST2084:
          return kCGColorSpaceITUR_709_PQ;
        case ColorUtils::EOTF::HLG:
          return kCGColorSpaceITUR_709_HLG;
        case ColorUtils::EOTF::SRGB_PIECEWISE:
          return kCGColorSpaceSRGB;
        default:
          return nullptr;
      }
    case ColorUtils::ColorSpace::P3_D65:
      switch (config.encoding_eotf) {
        case ColorUtils::EOTF::ST2084:
          return kCGColorSpaceDisplayP3_PQ;
        case ColorUtils::EOTF::HLG:
          return kCGColorSpaceDisplayP3_HLG;
        case ColorUtils::EOTF::SRGB_PIECEWISE:
          return kCGColorSpaceDisplayP3;
        default:
          return nullptr;
      }
    case ColorUtils::ColorSpace::P3_DCI:
      return config.encoding_eotf == ColorUtils::EOTF::GAMMA_2_6 ? kCGColorSpaceDCIP3 : nullptr;
    case ColorUtils::ColorSpace::REC2020:
      switch (config.encoding_eotf) {
        case ColorUtils::EOTF::ST2084:
          return kCGColorSpaceITUR_2100_PQ;
        case ColorUtils::EOTF::HLG:
          return kCGColorSpaceITUR_2100_HLG;
        default:
          return nullptr;
      }
    default:
      return nullptr;
  }
}

auto ResolveAppleIccProfileBytes(const ExportColorProfileConfig& config) -> std::vector<uint8_t> {
  std::vector<uint8_t> bytes;
  CFStringRef color_name = ResolveAppleColorSpace(config);
  if (!color_name) {
    return bytes;
  }

  CGColorSpaceRef color_space = CGColorSpaceCreateWithName(color_name);
  if (!color_space) {
    return bytes;
  }

  CFDataRef icc_data = CGColorSpaceCopyICCData(color_space);
  CGColorSpaceRelease(color_space);
  if (!icc_data) {
    return bytes;
  }

  const auto size = static_cast<size_t>(CFDataGetLength(icc_data));
  bytes.resize(size);
  if (size > 0) {
    CFDataGetBytes(icc_data, CFRangeMake(0, static_cast<CFIndex>(size)), bytes.data());
  }
  CFRelease(icc_data);
  return bytes;
}
#endif

auto ReadFileBytes(const std::filesystem::path& path) -> std::vector<uint8_t> {
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return {};
  }

  return std::vector<uint8_t>(std::istreambuf_iterator<char>(input), {});
}

auto PairText(const ExportColorProfileConfig& config) -> std::string {
  return ColorUtils::ColorSpaceToString(config.encoding_space) + " / " +
         ColorUtils::EOTFToString(config.encoding_eotf);
}

struct ProfileCloser {
  void operator()(void* profile) const { cmsCloseProfile(profile); }
};
using ProfileHandle = std::unique_ptr<void, ProfileCloser>;

struct CurveFreer {
  void operator()(cmsToneCurve* curve) const { cmsFreeToneCurve(curve); }
};
using CurveHandle = std::unique_ptr<cmsToneCurve, CurveFreer>;

struct MluFreer {
  void operator()(cmsMLU* mlu) const { cmsMLUfree(mlu); }
};
using MluHandle = std::unique_ptr<cmsMLU, MluFreer>;

/// Entries of a tabulated curve: the size of the bundled ST 2084 and HLG profiles.
constexpr int kTabulatedCurveEntries = 4096;

/// Display light of the HLG reference display for code value @p code, 1 at code value 1: the
/// inverse OETF and the 1.2 system gamma on the grey axis.
auto DecodeHlgDisplay(float code) -> float {
  return CeGammaDecode(CeHlgDecode(code), CE_HLG_OOTF_GAMMA);
}

auto BuildTabulatedCurve(float (*decode)(float)) -> CurveHandle {
  std::vector<cmsUInt16Number> entries(kTabulatedCurveEntries);
  for (int i = 0; i < kTabulatedCurveEntries; ++i) {
    const float code  = static_cast<float>(i) / static_cast<float>(kTabulatedCurveEntries - 1);
    const float light = std::clamp(decode(code), 0.0f, 1.0f);
    entries[i]        = static_cast<cmsUInt16Number>(std::lround(light * 65535.0f));
  }
  return CurveHandle(
      cmsBuildTabulatedToneCurve16(nullptr, kTabulatedCurveEntries, entries.data()));
}

/// The decode curve of @p eotf: code value to display light, 1 at code value 1.
auto BuildDecodeCurve(ColorUtils::EOTF eotf) -> CurveHandle {
  switch (eotf) {
    case ColorUtils::EOTF::LINEAR:
      return CurveHandle(cmsBuildGamma(nullptr, 1.0));
    case ColorUtils::EOTF::GAMMA_2_2:
      return CurveHandle(cmsBuildGamma(nullptr, CE_GAMMA_2_2_EXPONENT));
    case ColorUtils::EOTF::GAMMA_2_6:
      return CurveHandle(cmsBuildGamma(nullptr, CE_GAMMA_2_6_EXPONENT));
    case ColorUtils::EOTF::GAMMA_1_8:
      return CurveHandle(cmsBuildGamma(nullptr, CE_GAMMA_1_8_EXPONENT));
    case ColorUtils::EOTF::BT1886:
      return CurveHandle(cmsBuildGamma(nullptr, CE_BT1886_GAMMA));
    case ColorUtils::EOTF::SRGB_PIECEWISE: {
      // ICC parametric type 4 (IEC 61966-2-1): Y = ((a X + b)^g for X >= d, else c X.
      const cmsFloat64Number params[5] = {2.4, 1.0 / 1.055, 0.055 / 1.055, 1.0 / 12.92, 0.04045};
      return CurveHandle(cmsBuildParametricToneCurve(nullptr, 4, params));
    }
    case ColorUtils::EOTF::ST2084:
      return BuildTabulatedCurve(&CePqDecode);
    case ColorUtils::EOTF::HLG:
      return BuildTabulatedCurve(&DecodeHlgDisplay);
  }
  return nullptr;
}

/// The ITU-T H.273 ColourPrimaries code of @p space, or 0 when it has none.
auto CicpColourPrimaries(ColorUtils::ColorSpace space) -> cmsUInt8Number {
  switch (space) {
    case ColorUtils::ColorSpace::REC709:
      return 1;
    case ColorUtils::ColorSpace::REC2020:
      return 9;
    case ColorUtils::ColorSpace::P3_D65:
      return 12;
    default:
      return 0;
  }
}

auto WriteCicpTag(cmsHPROFILE profile, const ExportColorProfileConfig& config) -> void {
  const cmsUInt8Number primaries = CicpColourPrimaries(config.encoding_space);
  if (primaries == 0) {
    throw std::runtime_error("the encoding space has no cicp colour primaries code");
  }
  cmsVideoSignalType signal{};
  signal.ColourPrimaries         = primaries;
  signal.TransferCharacteristics = config.encoding_eotf == ColorUtils::EOTF::ST2084 ? 16 : 18;
  signal.MatrixCoefficients      = 0;
  signal.VideoFullRangeFlag      = 1;
  if (!cmsWriteTag(profile, cmsSigcicpTag, &signal)) {
    throw std::runtime_error("LittleCMS could not write the cicp tag");
  }
}

auto WriteDescription(cmsHPROFILE profile, const ExportColorProfileConfig& config) -> void {
  const MluHandle   description(cmsMLUalloc(nullptr, 1));
  const std::string text = "Alcedo Studio " + PairText(config);
  if (!description || !cmsMLUsetASCII(description.get(), "en", "US", text.c_str()) ||
      !cmsWriteTag(profile, cmsSigProfileDescriptionTag, description.get())) {
    throw std::runtime_error("LittleCMS could not write the description tag");
  }
}

}  // namespace

auto ExportIccProfileResolver::ResolveIccProfileBytes(const ExportColorProfileConfig& config)
    -> std::vector<uint8_t> {
#if defined(__APPLE__)
  if (auto apple_bytes = ResolveAppleIccProfileBytes(config); !apple_bytes.empty()) {
    return apple_bytes;
  }
#endif

  const std::string_view file_name = ResolveConfigProfileFileName(config);
  if (!file_name.empty()) {
    const auto path  = ResolveConfigProfilePath(config);
    auto       bytes = path.has_value() ? ReadFileBytes(*path) : std::vector<uint8_t>{};
    if (bytes.empty()) {
      throw std::runtime_error("No ICC profile for " + PairText(config) + ": the bundled file " +
                               std::string(file_name) + " cannot be read.");
    }
    return bytes;
  }
  try {
    return BuildDisplayIccProfile(config);
  } catch (const std::runtime_error& failure) {
    throw std::runtime_error("No ICC profile for " + PairText(config) + ": " + failure.what());
  }
}

auto ExportIccProfileResolver::BuildDisplayIccProfile(const ExportColorProfileConfig& config)
    -> std::vector<uint8_t> {
  const auto&           xy = color::GamutPrimariesXy(
      ColorUtils::ColorSpaceToGamutId(config.encoding_space));
  const cmsCIExyY       white{xy[6], xy[7], 1.0};
  const cmsCIExyYTRIPLE primaries{{xy[0], xy[1], 1.0}, {xy[2], xy[3], 1.0}, {xy[4], xy[5], 1.0}};
  const CurveHandle     curve = BuildDecodeCurve(config.encoding_eotf);
  if (!curve) {
    throw std::runtime_error("LittleCMS could not build the curve of " +
                             ColorUtils::EOTFToString(config.encoding_eotf));
  }
  cmsToneCurve*       curves[3] = {curve.get(), curve.get(), curve.get()};
  const ProfileHandle profile(cmsCreateRGBProfile(&white, &primaries, curves));
  if (!profile) {
    throw std::runtime_error("LittleCMS could not build a profile for " +
                             ColorUtils::ColorSpaceToString(config.encoding_space));
  }
  // Version 4.4 has the cicp tag.
  cmsSetProfileVersion(profile.get(), 4.4);
  WriteDescription(profile.get(), config);
  if (config.encoding_eotf == ColorUtils::EOTF::ST2084 ||
      config.encoding_eotf == ColorUtils::EOTF::HLG) {
    WriteCicpTag(profile.get(), config);
  }

  cmsUInt32Number size = 0;
  if (!cmsSaveProfileToMem(profile.get(), nullptr, &size) || size == 0) {
    throw std::runtime_error("LittleCMS could not measure the profile");
  }
  std::vector<uint8_t> bytes(size);
  if (!cmsSaveProfileToMem(profile.get(), bytes.data(), &size)) {
    throw std::runtime_error("LittleCMS could not write the profile");
  }
  bytes.resize(size);
  return bytes;
}

auto ExportIccProfileResolver::ResolveConfigProfilePath(const ExportColorProfileConfig& config)
    -> std::optional<std::filesystem::path> {
  const std::string_view file_name = ResolveConfigProfileFileName(config);
  if (file_name.empty()) {
    return std::nullopt;
  }

  for (const auto& root : ResolveConfigSearchRoots()) {
    const auto candidate = root / std::filesystem::path(std::string(file_name));
    if (IsRegularFile(candidate)) {
      return CanonicalPath(candidate);
    }
  }

  return std::nullopt;
}

}  // namespace alcedo
