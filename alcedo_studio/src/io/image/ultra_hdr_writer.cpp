//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "io/image/ultra_hdr_writer.hpp"

#include <OpenImageIO/imageio.h>
#include <ultrahdr_api.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "color/color_encoding_math.h"
#include "io/image/export_icc_profile_resolver.hpp"
#include "io/image/jpeg_exif_app1.hpp"

namespace alcedo {
namespace {
OIIO_NAMESPACE_USING

constexpr float kSdrWhiteNits               = 203.0f;
constexpr float kHlgReferencePeakNits       = 1000.0f;
constexpr float kPqReferencePeakNits        = 10000.0f;
constexpr int   kUltraHdrGainMapScaleFactor = 1;

auto            OrderedDither8x8(int x, int y, int channel) -> float {
  static constexpr int kBayer8x8[8][8] = {
      {0, 48, 12, 60, 3, 51, 15, 63}, {32, 16, 44, 28, 35, 19, 47, 31},
      {8, 56, 4, 52, 11, 59, 7, 55},  {40, 24, 36, 20, 43, 27, 39, 23},
      {2, 50, 14, 62, 1, 49, 13, 61}, {34, 18, 46, 30, 33, 17, 45, 29},
      {10, 58, 6, 54, 9, 57, 5, 53},  {42, 26, 38, 22, 41, 25, 37, 21},
  };
  const int sample = kBayer8x8[(y + channel * 3) & 7][(x + channel * 5) & 7];
  return (static_cast<float>(sample) + 0.5f) / 64.0f - 0.5f;
}

auto QuantizeToU8WithDither(float value, int x, int y, int channel) -> uint8_t {
  const float scaled = std::clamp(value, 0.0f, 1.0f) * 255.0f;
  const int   quantized =
      static_cast<int>(std::floor(scaled + 0.5f + OrderedDither8x8(x, y, channel)));
  return static_cast<uint8_t>(std::clamp(quantized, 0, 255));
}

auto PathToUtf8(const std::filesystem::path& path) -> std::string {
  auto u8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

void ThrowIfUhdrError(const uhdr_error_info_t& status, std::string_view operation) {
  if (status.error_code == UHDR_CODEC_OK) {
    return;
  }

  std::string message = "UltraHdrWriter: ";
  message += operation;
  if (status.has_detail && status.detail[0] != '\0') {
    message += ": ";
    message += status.detail;
  }
  throw std::runtime_error(message);
}

auto ResolveUhdrColorGamut(ColorUtils::ColorSpace color_space) -> uhdr_color_gamut_t {
  switch (color_space) {
    case ColorUtils::ColorSpace::REC709:
      return UHDR_CG_BT_709;
    case ColorUtils::ColorSpace::P3_D65:
    case ColorUtils::ColorSpace::P3_D60:
    case ColorUtils::ColorSpace::P3_DCI:
      return UHDR_CG_DISPLAY_P3;
    case ColorUtils::ColorSpace::REC2020:
      return UHDR_CG_BT_2100;
    default:
      throw std::runtime_error("UltraHdrWriter: unsupported HDR color space \"" +
                               ColorUtils::ColorSpaceToString(color_space) + "\".");
  }
}

/// The encoding of the SDR base image: the primaries of the export and the sRGB curve of
/// BuildSdrBaseRgb8 (EncodeSrgb) and of the libultrahdr SDR intent (UHDR_CT_SRGB).
auto MakeSdrBaseColorProfile(const ExportColorProfileConfig& color_profile)
    -> ExportColorProfileConfig {
  ExportColorProfileConfig base_profile = color_profile;
  base_profile.encoding_eotf            = ColorUtils::EOTF::SRGB_PIECEWISE;
  base_profile.peak_luminance           = kSdrWhiteNits;
  return base_profile;
}

float DecodePq(float value) { return CePqDecode(std::clamp(value, 0.0f, 1.0f)); }

float EncodeSrgb(float value) { return CeSrgbEncode(std::clamp(value, 0.0f, 1.0f)); }

/// Gray axis of the 1000-nit HLG reference display.
float DecodeHlg(float value) {
  return CeGammaDecode(CeHlgDecode(std::clamp(value, 0.0f, 1.0f)), CE_HLG_OOTF_GAMMA);
}

auto LinearScaleFor(ColorUtils::EOTF eotf) -> float {
  switch (eotf) {
    case ColorUtils::EOTF::ST2084:
      return kPqReferencePeakNits / kSdrWhiteNits;
    case ColorUtils::EOTF::HLG:
      return kHlgReferencePeakNits / kSdrWhiteNits;
    default:
      return 1.0f;
  }
}

auto ConvertHdrIntentToLinear(const cv::Mat& rgba32f, ColorUtils::EOTF eotf) -> cv::Mat {
  if (eotf == ColorUtils::EOTF::LINEAR) {
    return rgba32f.isContinuous() ? rgba32f : rgba32f.clone();
  }

  cv::Mat     linear = rgba32f.clone();
  const float scale  = LinearScaleFor(eotf);
  for (int y = 0; y < linear.rows; ++y) {
    auto* row = linear.ptr<cv::Vec4f>(y);
    for (int x = 0; x < linear.cols; ++x) {
      for (int c = 0; c < 3; ++c) {
        if (eotf == ColorUtils::EOTF::ST2084) {
          row[x][c] = DecodePq(row[x][c]) * scale;
        } else if (eotf == ColorUtils::EOTF::HLG) {
          row[x][c] = DecodeHlg(row[x][c]) * scale;
        }
      }
    }
  }
  return linear;
}

auto QuantizeToU8(float value) -> uint8_t {
  return static_cast<uint8_t>(std::clamp(
      static_cast<int>(std::floor(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f)), 0, 255));
}

auto BuildSdrBaseRgb8(const cv::Mat& linear_rgba32f, bool dither_enabled) -> cv::Mat {
  cv::Mat rgb8(linear_rgba32f.rows, linear_rgba32f.cols, CV_8UC3);
  for (int y = 0; y < linear_rgba32f.rows; ++y) {
    const auto* src_row = linear_rgba32f.ptr<cv::Vec4f>(y);
    auto*       dst_row = rgb8.ptr<cv::Vec3b>(y);
    for (int x = 0; x < linear_rgba32f.cols; ++x) {
      for (int c = 0; c < 3; ++c) {
        const float base_linear = std::clamp(src_row[x][c], 0.0f, 1.0f);
        const float encoded     = EncodeSrgb(base_linear);
        dst_row[x][c] =
            dither_enabled ? QuantizeToU8WithDither(encoded, x, y, c) : QuantizeToU8(encoded);
      }
    }
  }
  return rgb8;
}

void ApplyBaseJpegColorProfile(ImageSpec& spec, const ExportColorProfileConfig& color_profile) {
  // libultrahdr reads the gamut of the base image from the colorants of its profile and accepts
  // only its own colorant values (tolerance 0.001); the bundled Display P3 profile is outside it.
  // The LittleCMS profile of the primaries is inside it for each space, on each platform. A
  // failure throws, and the export writes no file.
  const std::vector<uint8_t> icc_bytes =
      ExportIccProfileResolver::BuildDisplayIccProfile(color_profile);

  spec.attribute("oiio:ColorSpace",
                 ColorUtils::ColorSpaceToString(color_profile.encoding_space) + ":uhdr-base");
  spec.attribute("ICCProfile",
                 TypeDesc(TypeDesc::UINT8, TypeDesc::SCALAR, TypeDesc::NOSEMANTICS,
                          static_cast<int>(icc_bytes.size())),
                 icc_bytes.data());
}

void WriteBaseJpeg(const std::filesystem::path& path, const cv::Mat& rgb8, int quality,
                   const ExportColorProfileConfig& color_profile, bool embed_icc_profile) {
  const std::string dst = PathToUtf8(path);
  ImageSpec         spec(rgb8.cols, rgb8.rows, 3, TypeDesc::UINT8);
  spec.channelnames                 = {"R", "G", "B"};
  const int         clamped_quality = std::clamp(quality, 1, 100);
  const std::string compress        = "jpeg:" + std::to_string(clamped_quality);
  spec.attribute("compression", compress);
  spec.attribute("Compression", compress);
  spec.attribute("CompressionQuality", clamped_quality);
  spec.attribute("Orientation", 1);
  if (embed_icc_profile) ApplyBaseJpegColorProfile(spec, color_profile);

  std::unique_ptr<ImageOutput> out = ImageOutput::create(dst);
  if (!out) {
    throw std::runtime_error("UltraHdrWriter: failed to create base JPEG writer.");
  }
  if (!out->open(dst, spec)) {
    throw std::runtime_error("UltraHdrWriter: failed to open base JPEG path \"" + path.string() +
                             "\".");
  }
  if (!out->write_image(TypeDesc::UINT8, rgb8.data)) {
    const std::string error = out->geterror();
    out->close();
    throw std::runtime_error("UltraHdrWriter: failed to write base JPEG: " + error);
  }
  if (!out->close()) {
    throw std::runtime_error("UltraHdrWriter: failed to finalize base JPEG.");
  }
}

auto MakeTempBaseJpegPath() -> std::filesystem::path {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto tid   = std::hash<std::thread::id>{}(std::this_thread::get_id());
  return std::filesystem::temp_directory_path() /
         ("alcedo_uhdr_base_" + std::to_string(stamp) + "_" + std::to_string(tid) + ".jpg");
}

class TempFileGuard {
 public:
  explicit TempFileGuard(std::filesystem::path path) : path_(std::move(path)) {}
  ~TempFileGuard() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }

  auto path() const -> const std::filesystem::path& { return path_; }

 private:
  std::filesystem::path path_;
};

auto ReadFileBytes(const std::filesystem::path& path) -> std::vector<uint8_t> {
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    throw std::runtime_error("UltraHdrWriter: failed to read temporary base JPEG \"" +
                             path.string() + "\".");
  }
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(input), {});
}

/// Base JPEG may already carry APP1 Exif. libultrahdr API-3 (HDR raw + SDR
/// JPEG) ignores uhdr_enc_set_exif_data and only keeps Exif from the base JPEG.
auto BuildBaseJpegBytes(const cv::Mat& linear_rgba32f, const ExportFormatOptions& options,
                        const ExportColorProfileConfig& color_profile, bool embed_icc_profile,
                        const std::vector<uint8_t>& exif_payload) -> std::vector<uint8_t> {
  const cv::Mat                  base_rgb8 =
      BuildSdrBaseRgb8(linear_rgba32f, options.ultra_hdr_dither_enabled_);
  const TempFileGuard            temp_file(MakeTempBaseJpegPath());
  const ExportColorProfileConfig base_profile = MakeSdrBaseColorProfile(color_profile);
  WriteBaseJpeg(temp_file.path(), base_rgb8, options.ultra_hdr_quality_, base_profile,
                embed_icc_profile);
  if (!exif_payload.empty() && !ReplaceJpegExifApp1Segment(temp_file.path(), exif_payload)) {
    throw std::runtime_error("UltraHdrWriter: failed to inject EXIF into base JPEG.");
  }
  return ReadFileBytes(temp_file.path());
}

}  // namespace

void UltraHdrWriter::WriteImageToPath(const image_path_t& /*src_path*/,
                                      const std::filesystem::path& export_path,
                                      const cv::Mat& rgba32f, const ExportFormatOptions& options,
                                      const ExportColorProfileConfig&    color_profile,
                                      std::optional<ExifDisplayMetaData> export_metadata,
                                      bool include_exif_metadata, bool embed_icc_profile,
                                      const ExifIfdEntries& source_exif_entries) {
  if (rgba32f.empty() || rgba32f.type() != CV_32FC4) {
    throw std::runtime_error("UltraHdrWriter: expected non-empty CV_32FC4 image.");
  }

  cv::Mat              linear_rgba32f = ConvertHdrIntentToLinear(rgba32f, color_profile.encoding_eotf);

  std::vector<uint8_t> exif_payload;
  if (include_exif_metadata) {
    // The EXIF ColorSpace describes the SDR base image, which is what non-HDR readers show.
    exif_payload = BuildJpegExifApp1Payload(ExportExifOptions{
        .metadata_         = export_metadata,
        .width_            = linear_rgba32f.cols,
        .height_           = linear_rgba32f.rows,
        .include_software_ = true,
        .source_entries_   = source_exif_entries,
        .color_space_      = ExifColorSpaceFor(MakeSdrBaseColorProfile(color_profile)),
        .resolution_dpi_   = 0.0,
    });
  }

  // API-3 (HDR raw + compressed SDR) keeps Exif only from the base JPEG and
  // ignores uhdr_enc_set_exif_data. Inject APP1 into the base before encode.
  std::vector<uint8_t> base_jpeg_bytes =
      BuildBaseJpegBytes(linear_rgba32f, options, color_profile, embed_icc_profile, exif_payload);

  cv::Mat rgba16f;
  linear_rgba32f.convertTo(rgba16f, CV_16FC4);
  if (!rgba16f.isContinuous()) {
    rgba16f = rgba16f.clone();
  }

  uhdr_raw_image_t hdr_image          = {};
  hdr_image.fmt                       = UHDR_IMG_FMT_64bppRGBAHalfFloat;
  hdr_image.cg                        = ResolveUhdrColorGamut(color_profile.encoding_space);
  hdr_image.ct                        = UHDR_CT_LINEAR;
  hdr_image.range                     = UHDR_CR_FULL_RANGE;
  hdr_image.w                         = static_cast<unsigned>(rgba16f.cols);
  hdr_image.h                         = static_cast<unsigned>(rgba16f.rows);
  hdr_image.planes[UHDR_PLANE_PACKED] = rgba16f.data;
  hdr_image.stride[UHDR_PLANE_PACKED] = static_cast<unsigned>(rgba16f.cols);

  uhdr_compressed_image_t sdr_image = {};
  sdr_image.data                    = base_jpeg_bytes.data();
  sdr_image.data_sz                 = base_jpeg_bytes.size();
  sdr_image.capacity                = base_jpeg_bytes.size();
  sdr_image.cg                      = ResolveUhdrColorGamut(color_profile.encoding_space);
  sdr_image.ct                      = UHDR_CT_SRGB;
  sdr_image.range                   = UHDR_CR_FULL_RANGE;

  using EncoderPtr = std::unique_ptr<uhdr_codec_private_t, decltype(&uhdr_release_encoder)>;
  EncoderPtr encoder(uhdr_create_encoder(), &uhdr_release_encoder);
  if (!encoder) {
    throw std::runtime_error("UltraHdrWriter: failed to create encoder.");
  }

  ThrowIfUhdrError(uhdr_enc_set_raw_image(encoder.get(), &hdr_image, UHDR_HDR_IMG),
                   "uhdr_enc_set_raw_image");
  ThrowIfUhdrError(uhdr_enc_set_compressed_image(encoder.get(), &sdr_image, UHDR_SDR_IMG),
                   "uhdr_enc_set_compressed_image");
  ThrowIfUhdrError(uhdr_enc_set_output_format(encoder.get(), UHDR_CODEC_JPG),
                   "uhdr_enc_set_output_format");
  ThrowIfUhdrError(
      uhdr_enc_set_quality(encoder.get(), options.ultra_hdr_quality_, UHDR_GAIN_MAP_IMG),
      "uhdr_enc_set_quality(gainmap)");
  ThrowIfUhdrError(uhdr_enc_set_using_gainmap_dithering(encoder.get(),
                                                        options.ultra_hdr_dither_enabled_ ? 1 : 0),
                   "uhdr_enc_set_using_gainmap_dithering");
  ThrowIfUhdrError(uhdr_enc_set_gainmap_scale_factor(encoder.get(), kUltraHdrGainMapScaleFactor),
                   "uhdr_enc_set_gainmap_scale_factor");
  ThrowIfUhdrError(uhdr_enc_set_using_multi_channel_gainmap(encoder.get(), 1),
                   "uhdr_enc_set_using_multi_channel_gainmap");
  ThrowIfUhdrError(uhdr_enc_set_preset(encoder.get(), UHDR_USAGE_BEST_QUALITY),
                   "uhdr_enc_set_preset");
  ThrowIfUhdrError(uhdr_enc_set_target_display_peak_brightness(
                       encoder.get(), std::clamp(color_profile.peak_luminance, 203.0f, 10000.0f)),
                   "uhdr_enc_set_target_display_peak_brightness");

  ThrowIfUhdrError(uhdr_encode(encoder.get()), "uhdr_encode");

  uhdr_compressed_image_t* encoded_stream = uhdr_get_encoded_stream(encoder.get());
  if (!encoded_stream || !encoded_stream->data || encoded_stream->data_sz == 0) {
    throw std::runtime_error("UltraHdrWriter: encoder produced an empty stream.");
  }

  {
    std::ofstream output(export_path, std::ios::binary);
    if (!output.is_open()) {
      throw std::runtime_error("UltraHdrWriter: failed to open output file \"" +
                               export_path.string() + "\".");
    }
    output.write(static_cast<const char*>(encoded_stream->data),
                 static_cast<std::streamsize>(encoded_stream->data_sz));
    if (!output.good()) {
      throw std::runtime_error("UltraHdrWriter: failed to write output file \"" +
                               export_path.string() + "\".");
    }
  }

  // Safety net: rewrite APP1 after encode (ofstream must be closed first).
  if (!exif_payload.empty() && !ReplaceJpegExifApp1Segment(export_path, exif_payload)) {
    throw std::runtime_error("UltraHdrWriter: failed to rewrite EXIF on Ultra HDR output.");
  }
}

}  // namespace alcedo
