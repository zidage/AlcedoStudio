//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_history_commit_presentation.hpp"

#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>

#include "app/editor_adjustment_pipeline.hpp"
#include "app/editor_aldrt_fields.hpp"
#include "app/editor_detail_fields.hpp"
#include "app/editor_history_types.hpp"
#include "app/pipeline_document_history.hpp"
#include "edit/graph/film_print_model.hpp"
#include "edit/graph/image_geometry_model.hpp"
#include "json.hpp"

namespace alcedo::ui {
namespace {

// ---- Formatting primitives (ported from legacy history_cards.cpp so the QML
// timeline reuses the same value rendering without parsing commit JSON). ----

auto FormatNumber(double v) -> QString {
  if (std::fabs(v - std::round(v)) < 1e-4 && std::fabs(v) < 1e9) {
    return QString::number(static_cast<long long>(std::llround(v)));
  }
  QString s = QString::number(v, 'f', 2);
  while (s.endsWith(QLatin1Char('0'))) {
    s.chop(1);
  }
  if (s.endsWith(QLatin1Char('.'))) {
    s.chop(1);
  }
  return s;
}

auto FormatSigned(double v) -> QString {
  const QString body = FormatNumber(std::fabs(v));
  if (v > 0.0) {
    return QStringLiteral("+") + body;
  }
  if (v < 0.0) {
    return QStringLiteral("-") + body;
  }
  return body;
}

auto WithUnit(const QString& value, const QString& unit, bool space_before_unit = false)
    -> QString {
  if (value.isEmpty() || unit.isEmpty()) {
    return value;
  }
  return space_before_unit ? value + QStringLiteral(" ") + unit : value + unit;
}

auto JsonAtPath(const nlohmann::json& root, std::initializer_list<const char*> path)
    -> const nlohmann::json* {
  const nlohmann::json* node = &root;
  for (const char* key : path) {
    if (!node->is_object()) {
      return nullptr;
    }
    const auto it = node->find(key);
    if (it == node->end()) {
      return nullptr;
    }
    node = &(*it);
  }
  return node;
}

auto JsonNumberAtPath(const nlohmann::json& root, std::initializer_list<const char*> path)
    -> std::optional<double> {
  const auto* node = JsonAtPath(root, path);
  if (!node) {
    return std::nullopt;
  }
  if (node->is_number_float()) {
    return node->get<double>();
  }
  if (node->is_number_integer()) {
    return static_cast<double>(node->get<long long>());
  }
  if (node->is_number_unsigned()) {
    return static_cast<double>(node->get<unsigned long long>());
  }
  return std::nullopt;
}

auto JsonBoolAtPath(const nlohmann::json& root, std::initializer_list<const char*> path)
    -> std::optional<bool> {
  const auto* node = JsonAtPath(root, path);
  if (!node || !node->is_boolean()) {
    return std::nullopt;
  }
  return node->get<bool>();
}

auto JsonStringAtPath(const nlohmann::json& root, std::initializer_list<const char*> path)
    -> std::optional<QString> {
  const auto* node = JsonAtPath(root, path);
  if (!node || !node->is_string()) {
    return std::nullopt;
  }
  return QString::fromStdString(node->get<std::string>());
}

auto JsonArrayNumber(const nlohmann::json* array, std::size_t index) -> std::optional<double> {
  if (!array || !array->is_array() || index >= array->size()) {
    return std::nullopt;
  }
  const auto& node = (*array)[index];
  if (node.is_number_float()) {
    return node.get<double>();
  }
  if (node.is_number_integer()) {
    return static_cast<double>(node.get<long long>());
  }
  if (node.is_number_unsigned()) {
    return static_cast<double>(node.get<unsigned long long>());
  }
  return std::nullopt;
}

auto PrettyToken(QString raw) -> QString {
  if (raw.isEmpty()) {
    return raw;
  }
  static const std::pair<const char*, const char*> kMap[] = {
      {"as_shot", "As Shot"},
      {"custom", "Custom"},
      {"REC709", "Rec.709"},
      {"DISPLAY_P3", "Display P3"},
      {"SRGB", "sRGB"},
      {"ACESCG", "ACEScg"},
      {"GAMMA_2_2", "Gamma 2.2"},
      {"GAMMA_2_4", "Gamma 2.4"},
      {"ST2084", "PQ"},
      // The method string of a document made before ALDRT reads as ALDRT (ALDRT plan, section 2.3).
      {"open_drt", "ALDRT"},
      {"HLG", "HLG"},
  };
  for (const auto& [from, to] : kMap) {
    if (raw.compare(QLatin1String(from), Qt::CaseInsensitive) == 0) {
      return QString::fromLatin1(to);
    }
  }
  raw.replace(QLatin1Char('_'), QLatin1Char(' '));
  raw.replace(QLatin1Char('-'), QLatin1Char(' '));
  const QStringList parts = raw.split(QLatin1Char(' '), Qt::SkipEmptyParts);
  QStringList       normalized;
  normalized.reserve(parts.size());
  for (const QString& part : parts) {
    const QString lower = part.toLower();
    if (part == part.toUpper() && part.size() <= 4) {
      normalized.push_back(part);
    } else {
      normalized.push_back(lower.left(1).toUpper() + lower.mid(1));
    }
  }
  return normalized.join(QLatin1Char(' '));
}

// Per-field display name and glyph used by the QML history rail. A field key that names no
// adjustment shows the generic "Edit" row.

auto DisplayName(std::optional<EditorAdjustmentField> field) -> QString {
  if (!field.has_value()) {
    return QStringLiteral("Edit");
  }
  switch (*field) {
    case EditorAdjustmentField::Exposure:
      return QStringLiteral("Exposure");
    case EditorAdjustmentField::Contrast:
      return QStringLiteral("Contrast");
    case EditorAdjustmentField::Whites:
      return QStringLiteral("Whites");
    case EditorAdjustmentField::Blacks:
      return QStringLiteral("Blacks");
    case EditorAdjustmentField::Shadows:
      return QStringLiteral("Shadows");
    case EditorAdjustmentField::Highlights:
      return QStringLiteral("Highlights");
    case EditorAdjustmentField::Curve:
      return QStringLiteral("Curve");
    case EditorAdjustmentField::Saturation:
      return QStringLiteral("Saturation");
    case EditorAdjustmentField::Vibrance:
      return QStringLiteral("Vibrance");
    case EditorAdjustmentField::GradeWhiteBalance:
      return QStringLiteral("Grade White Balance");
    case EditorAdjustmentField::Hls:
      return QStringLiteral("HSL");
    case EditorAdjustmentField::ColorWheel:
      return QStringLiteral("Color Wheel");
    case EditorAdjustmentField::Lut:
      return QStringLiteral("LUT");
    case EditorAdjustmentField::Clarity:
    case EditorAdjustmentField::ClarityScale:
    case EditorAdjustmentField::ClarityMidtoneEmphasis:
    case EditorAdjustmentField::ClarityEdgeProtection:
    case EditorAdjustmentField::Sharpen:
    case EditorAdjustmentField::SharpenRadius:
    case EditorAdjustmentField::SharpenThreshold:
    case EditorAdjustmentField::SharpenDetail:
    case EditorAdjustmentField::SharpenEdgeMasking:
    case EditorAdjustmentField::GradeClarity:
    case EditorAdjustmentField::GradeClarityScale:
    case EditorAdjustmentField::GradeClarityMidtoneEmphasis:
    case EditorAdjustmentField::GradeClarityEdgeProtection:
    case EditorAdjustmentField::GradeSharpen:
    case EditorAdjustmentField::GradeSharpenRadius:
    case EditorAdjustmentField::GradeSharpenThreshold:
    case EditorAdjustmentField::GradeSharpenDetail:
    case EditorAdjustmentField::GradeSharpenEdgeMasking: {
      // The row names its node, so a Grade value has the label of the DRT/Post value.
      const auto label = EditorDetailPropertySpecOf(*FindEditorDetailField(*field)).label;
      return QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size()));
    }
    case EditorAdjustmentField::Drt:
      return QStringLiteral("ODT");
    case EditorAdjustmentField::FilmGrain:
      return QStringLiteral("Grain");
    case EditorAdjustmentField::Halation:
      return QStringLiteral("Halation");
    case EditorAdjustmentField::CropRotate:
      return QStringLiteral("Crop / Rotate");
    case EditorAdjustmentField::GeometryTransform:
      return QStringLiteral("Transform");
    case EditorAdjustmentField::RawDecode:
      return QStringLiteral("RAW Decode");
    case EditorAdjustmentField::LensCalibration:
      return QStringLiteral("Lens Profile");
    case EditorAdjustmentField::ColorTemperature:
      return QStringLiteral("Color Temp");
    case EditorAdjustmentField::Diffusion:
      return QStringLiteral("Diffusion");
    case EditorAdjustmentField::InputProfile:
      return QStringLiteral("Input Profile");
    case EditorAdjustmentField::FilmFormat:
      return QStringLiteral("Film Format");
    case EditorAdjustmentField::CameraProfileFile:
      return QStringLiteral("Camera Profile");
    case EditorAdjustmentField::AldrtContrast:
    case EditorAdjustmentField::AldrtMidGrey:
    case EditorAdjustmentField::AldrtPurity:
    case EditorAdjustmentField::AldrtRolloff:
    case EditorAdjustmentField::AldrtCoupling:
    case EditorAdjustmentField::AldrtHueFlow:
    case EditorAdjustmentField::AldrtGamutHueFlow: {
      const auto* aldrt = FindEditorAldrtField(*field);
      return QString::fromUtf8(aldrt->label.data(), static_cast<qsizetype>(aldrt->label.size()));
    }
  }
  return QStringLiteral("Edit");
}

auto IconResource(std::optional<EditorAdjustmentField> field) -> QString {
  if (!field.has_value()) {
    return QStringLiteral(":/history_icons/sliders-horizontal.svg");
  }
  switch (*field) {
    case EditorAdjustmentField::Exposure:
      return QStringLiteral(":/history_icons/sun-medium.svg");
    case EditorAdjustmentField::Contrast:
      return QStringLiteral(":/history_icons/contrast.svg");
    case EditorAdjustmentField::Whites:
    case EditorAdjustmentField::Halation:
    case EditorAdjustmentField::Diffusion:
      return QStringLiteral(":/history_icons/sun.svg");
    case EditorAdjustmentField::Blacks:
      return QStringLiteral(":/history_icons/moon.svg");
    case EditorAdjustmentField::Shadows:
      return QStringLiteral(":/history_icons/square-split-horizontal.svg");
    case EditorAdjustmentField::Highlights:
    case EditorAdjustmentField::Vibrance:
      return QStringLiteral(":/history_icons/sparkles.svg");
    case EditorAdjustmentField::Curve:
      return QStringLiteral(":/history_icons/chart-spline.svg");
    case EditorAdjustmentField::Saturation:
      return QStringLiteral(":/history_icons/droplets.svg");
    case EditorAdjustmentField::GradeWhiteBalance:
      return QStringLiteral(":/history_icons/pipette.svg");
    case EditorAdjustmentField::Hls:
      return QStringLiteral(":/history_icons/swatch-book.svg");
    case EditorAdjustmentField::ColorWheel:
      return QStringLiteral(":/history_icons/palette.svg");
    case EditorAdjustmentField::Lut:
      return QStringLiteral(":/history_icons/file-sliders.svg");
    case EditorAdjustmentField::Clarity:
    case EditorAdjustmentField::ClarityScale:
    case EditorAdjustmentField::ClarityMidtoneEmphasis:
    case EditorAdjustmentField::ClarityEdgeProtection:
    case EditorAdjustmentField::GradeClarity:
    case EditorAdjustmentField::GradeClarityScale:
    case EditorAdjustmentField::GradeClarityMidtoneEmphasis:
    case EditorAdjustmentField::GradeClarityEdgeProtection:
      return QStringLiteral(":/history_icons/focus.svg");
    case EditorAdjustmentField::Sharpen:
    case EditorAdjustmentField::SharpenRadius:
    case EditorAdjustmentField::SharpenThreshold:
    case EditorAdjustmentField::SharpenDetail:
    case EditorAdjustmentField::SharpenEdgeMasking:
    case EditorAdjustmentField::GradeSharpen:
    case EditorAdjustmentField::GradeSharpenRadius:
    case EditorAdjustmentField::GradeSharpenThreshold:
    case EditorAdjustmentField::GradeSharpenDetail:
    case EditorAdjustmentField::GradeSharpenEdgeMasking:
    case EditorAdjustmentField::FilmGrain:
      return QStringLiteral(":/history_icons/scan-line.svg");
    case EditorAdjustmentField::Drt:
      return QStringLiteral(":/history_icons/monitor.svg");
    case EditorAdjustmentField::CropRotate:
    case EditorAdjustmentField::GeometryTransform:
      return QStringLiteral(":/history_icons/crop.svg");
    case EditorAdjustmentField::RawDecode:
      return QStringLiteral(":/history_icons/scan-search.svg");
    case EditorAdjustmentField::LensCalibration:
      return QStringLiteral(":/history_icons/aperture.svg");
    case EditorAdjustmentField::ColorTemperature:
      return QStringLiteral(":/history_icons/thermometer.svg");
    case EditorAdjustmentField::InputProfile:
    case EditorAdjustmentField::CameraProfileFile:
      return QStringLiteral(":/history_icons/swatch-book.svg");
    case EditorAdjustmentField::FilmFormat:
      return QStringLiteral(":/history_icons/scan-line.svg");
    case EditorAdjustmentField::AldrtContrast:
    case EditorAdjustmentField::AldrtMidGrey:
    case EditorAdjustmentField::AldrtPurity:
    case EditorAdjustmentField::AldrtRolloff:
    case EditorAdjustmentField::AldrtCoupling:
    case EditorAdjustmentField::AldrtHueFlow:
    case EditorAdjustmentField::AldrtGamutHueFlow:
      return QStringLiteral(":/history_icons/monitor.svg");
  }
  return QStringLiteral(":/history_icons/sliders-horizontal.svg");
}

// ---- Per-operator value formatting. Each helper receives the after (new) and
// before (old) operator params and returns the split before/after text plus a
// contextual delta line. ----

struct CommitSummary {
  QString before_text;
  QString after_text;
  QString delta_text;
};

auto SignedScalar(const std::optional<double>& old_v, const std::optional<double>& new_v,
                  const QString& unit = QString(), bool space_before_unit = false)
    -> CommitSummary {
  if (!new_v.has_value()) {
    return {};
  }
  const QString after = WithUnit(FormatSigned(*new_v), unit, space_before_unit);
  const QString before =
      old_v.has_value() ? WithUnit(FormatSigned(*old_v), unit, space_before_unit) : QString();
  const QString delta = before.isEmpty() ? QStringLiteral("Set to %1").arg(after)
                                         : QStringLiteral("%1 \u2192 %2").arg(before, after);
  return {before, after, delta};
}

/// Before and after of one Clarity or Sharpen value. A side is the Model JSON of the adjustment,
/// which omits some values at their defaults, so a missing key of a stored side reads as the
/// default. The amounts show with a sign, the other values with the decimals of their slider.
auto SummarizeDetailValue(const EditorDetailField& field, const nlohmann::json& after,
                          const nlohmann::json& before) -> CommitSummary {
  if (after.empty()) {
    return {};
  }
  const auto        spec = EditorDetailPropertySpecOf(field);
  const std::string key{spec.model_key};
  const auto        read = [&](const nlohmann::json& side) -> std::optional<double> {
    if (side.empty()) {
      return std::nullopt;
    }
    return JsonNumberAtPath(side, {key.c_str()}).value_or(spec.default_value);
  };
  const auto value     = read(after);
  const auto old_value = read(before);
  if (field.property == EditorDetailProperty::Amount) {
    return SignedScalar(old_value, value);
  }
  const QString after_text = QString::number(*value, 'f', spec.decimals);
  const QString before_text =
      old_value.has_value() ? QString::number(*old_value, 'f', spec.decimals) : QString();
  const QString delta = before_text.isEmpty()
                            ? QStringLiteral("Set to %1").arg(after_text)
                            : QStringLiteral("%1 → %2").arg(before_text, after_text);
  return {before_text, after_text, delta};
}

/// Before and after of one ALDRT value (`{"<key of params.aldrt>": value}`), with the decimal
/// places of its slider.
auto SummarizeAldrtValue(const EditorAldrtField& aldrt, const nlohmann::json& after,
                         const nlohmann::json& before) -> CommitSummary {
  const std::string key       = std::string{EditorAldrtModelKey(aldrt)};
  const auto        value     = JsonNumberAtPath(after, {key.c_str()});
  const auto        old_value = JsonNumberAtPath(before, {key.c_str()});
  if (!value.has_value()) {
    return {};
  }
  const QString after_text = QString::number(*value, 'f', aldrt.decimals);
  const QString before_text =
      old_value.has_value() ? QString::number(*old_value, 'f', aldrt.decimals) : QString();
  const QString delta = before_text.isEmpty()
                            ? QStringLiteral("Set to %1").arg(after_text)
                            : QStringLiteral("%1 \u2192 %2").arg(before_text, after_text);
  return {before_text, after_text, delta};
}

auto LensName(const nlohmann::json& params) -> QString {
  const QString maker = JsonStringAtPath(params, {"lens_calib", "lens_maker"}).value_or(QString());
  const QString model = JsonStringAtPath(params, {"lens_calib", "lens_model"}).value_or(QString());
  if (!maker.isEmpty() && !model.isEmpty()) {
    return maker + QStringLiteral(" ") + model;
  }
  if (!model.isEmpty()) {
    return model;
  }
  if (!maker.isEmpty()) {
    return maker;
  }
  return {};
}

auto ColorTempLabel(const nlohmann::json& params) -> QString {
  const QString mode =
      PrettyToken(JsonStringAtPath(params, {"color_temp", "mode"}).value_or(QString()));
  if (mode.compare(QStringLiteral("Custom"), Qt::CaseInsensitive) == 0) {
    const auto cct  = JsonNumberAtPath(params, {"color_temp", "cct"});
    const auto tint = JsonNumberAtPath(params, {"color_temp", "tint"});
    if (cct.has_value()) {
      QString label = WithUnit(FormatNumber(*cct), QStringLiteral("K"));
      if (tint.has_value() && std::fabs(*tint) > 1e-4) {
        label += QStringLiteral(" / ") + FormatSigned(*tint);
      }
      return label;
    }
  }
  return mode.isEmpty() ? QStringLiteral("Color Temp") : mode;
}

auto OdtTargetLabel(const nlohmann::json& params) -> QString {
  const QString space =
      PrettyToken(JsonStringAtPath(params, {"odt", "encoding_space"}).value_or(QString()));
  const QString eotf =
      PrettyToken(JsonStringAtPath(params, {"odt", "encoding_eotf"}).value_or(QString()));
  if (!space.isEmpty() && !eotf.isEmpty()) {
    return space + QStringLiteral(" / ") + eotf;
  }
  if (!space.isEmpty()) {
    return space;
  }
  if (!eotf.isEmpty()) {
    return eotf;
  }
  return QStringLiteral("Output");
}

// Crop / Rotate commits store ImageGeometryModel::ToJson() for the before and after values.
auto CropAreaPercent(const ImageGeometryModel& geometry) -> double {
  const auto crop = geometry.CropRect();
  return std::clamp(static_cast<double>(crop.w) * crop.h * 100.0, 0.0, 100.0);
}

auto FormatCropAspect(const ImageGeometryModel& geometry) -> QString {
  const QString preset = QString::fromStdString(geometry.AspectPreset());
  if (preset.compare(QStringLiteral("custom"), Qt::CaseInsensitive) == 0) {
    const auto ratio = geometry.AspectRatio();
    return QStringLiteral("%1:%2").arg(FormatNumber(ratio.width), FormatNumber(ratio.height));
  }
  if (preset.isEmpty() || preset.compare(QStringLiteral("free"), Qt::CaseInsensitive) == 0) {
    return QStringLiteral("Free");
  }
  return PrettyToken(preset);
}

auto CurvePointCount(const nlohmann::json& params) -> std::optional<std::size_t> {
  const auto* points = JsonAtPath(params, {"curve", "points"});
  if (!points || !points->is_array()) {
    return std::nullopt;
  }
  return points->size();
}

auto SummarizeRawDecode(const nlohmann::json& after, const nlohmann::json& before)
    -> CommitSummary {
  const auto next = JsonBoolAtPath(after, {"raw", "highlights_reconstruct"});
  const auto old  = JsonBoolAtPath(before, {"raw", "highlights_reconstruct"});
  if (!next.has_value()) {
    return {};
  }
  const QString after_text = next.value() ? QStringLiteral("Recover") : QStringLiteral("Basic");
  const QString before_text =
      old.has_value() ? (old.value() ? QStringLiteral("Recover") : QStringLiteral("Basic"))
                      : QString();
  const QString delta = old.has_value() && *old != *next
                            ? QStringLiteral("Highlights %1 \u2192 %2")
                                  .arg(old.value() ? QStringLiteral("on") : QStringLiteral("off"),
                                       next.value() ? QStringLiteral("on") : QStringLiteral("off"))
                            : after_text;
  return {before_text, after_text, delta};
}

auto SummarizeLens(const nlohmann::json& after, const nlohmann::json& before) -> CommitSummary {
  const bool    enabled  = JsonBoolAtPath(after, {"lens_calib", "enabled"}).value_or(true);
  const auto    old_en   = JsonBoolAtPath(before, {"lens_calib", "enabled"});
  const QString lens     = LensName(after);
  const QString old_lens = LensName(before);
  if (!old_lens.isEmpty() && lens != old_lens) {
    return {old_lens, lens.isEmpty() ? QStringLiteral("Auto") : lens,
            QStringLiteral("%1 \u2192 %2")
                .arg(old_lens, lens.isEmpty() ? QStringLiteral("Auto") : lens)};
  }
  if (!lens.isEmpty()) {
    return {old_lens.isEmpty() ? QString() : old_lens, lens, lens};
  }
  if (old_en.has_value() && *old_en != enabled) {
    const QString o = old_en.value() ? QStringLiteral("on") : QStringLiteral("off");
    const QString n = enabled ? QStringLiteral("on") : QStringLiteral("off");
    return {o, n, QStringLiteral("Profile %1 \u2192 %2").arg(o, n)};
  }
  const QString label = enabled ? QStringLiteral("Auto lens profile") : QStringLiteral("Off");
  return {QString(), label, label};
}

auto SummarizeColorTemp(const nlohmann::json& after, const nlohmann::json& before)
    -> CommitSummary {
  const QString value     = ColorTempLabel(after);
  const QString old_value = ColorTempLabel(before);
  if (!old_value.isEmpty() && old_value != value) {
    return {old_value, value, QStringLiteral("%1 \u2192 %2").arg(old_value, value)};
  }
  return {old_value.isEmpty() ? QString() : old_value, value,
          value.isEmpty() ? QStringLiteral("White balance updated") : value};
}

auto SummarizeInputProfile(const nlohmann::json& after, const nlohmann::json& before)
    -> CommitSummary {
  const QString value =
      PrettyToken(JsonStringAtPath(after, {"input", "profile_override"}).value_or(QString()));
  const QString old_value =
      PrettyToken(JsonStringAtPath(before, {"input", "profile_override"}).value_or(QString()));
  if (old_value.isEmpty()) {
    return {QString(), value, value};
  }
  return {old_value, value, QStringLiteral("%1 → %2").arg(old_value, value)};
}

auto SummarizeFilmFormat(const nlohmann::json& after, const nlohmann::json& before)
    -> CommitSummary {
  const QString value     = JsonStringAtPath(after, {"film_format"}).value_or(QString());
  const QString old_value = JsonStringAtPath(before, {"film_format"}).value_or(QString());
  if (old_value.isEmpty()) {
    return {QString(), value, value};
  }
  return {old_value, value, QStringLiteral("%1 → %2").arg(old_value, value)};
}

/// Profile name of a stored Develop JSON. Without a DCP reference the import profile applies:
/// the embedded profile of a DNG file, or the built-in camera matrices.
auto CameraProfileName(const nlohmann::json& develop) -> QString {
  if (const auto name = JsonStringAtPath(develop, {"camera_profile_file", "profile_name"})) {
    return *name;
  }
  const auto* embedded = JsonAtPath(develop, {"camera_profile", "dng_profile_fingerprint"});
  return embedded != nullptr && embedded->is_string() ? QStringLiteral("Embedded")
                                                      : QStringLiteral("Built-in");
}

auto SummarizeCameraProfileFile(const nlohmann::json& after, const nlohmann::json& before)
    -> CommitSummary {
  const QString value     = CameraProfileName(after);
  const QString old_value = CameraProfileName(before);
  return {old_value, value, QStringLiteral("%1 → %2").arg(old_value, value)};
}

auto SummarizeHls(const nlohmann::json& after, const nlohmann::json& before) -> CommitSummary {
  constexpr std::array<const char*, 8> kHueLabels       = {"Red",  "Orange", "Yellow", "Green",
                                                           "Cyan", "Blue",   "Purple", "Magenta"};
  constexpr std::array<const char*, 3> kComponentLabels = {"Hue", "Light", "Chroma"};

  const auto*                          table       = JsonAtPath(after, {"HLS", "hls_adj_table"});
  const auto*                          old_table   = JsonAtPath(before, {"HLS", "hls_adj_table"});
  const auto*                          range_table = JsonAtPath(after, {"HLS", "h_range_table"});
  const auto*                          old_range   = JsonAtPath(before, {"HLS", "h_range_table"});

  if (table && table->is_array()) {
    for (std::size_t i = 0; i < table->size() && i < kHueLabels.size(); ++i) {
      const auto&           row     = (*table)[i];
      const nlohmann::json* old_row = (old_table && old_table->is_array() && i < old_table->size())
                                          ? &(*old_table)[i]
                                          : nullptr;
      if (!row.is_array()) {
        continue;
      }
      for (std::size_t j = 0; j < 3 && j < row.size(); ++j) {
        const auto next = JsonArrayNumber(&row, j);
        const auto old  = old_row ? JsonArrayNumber(old_row, j) : std::nullopt;
        if (!next.has_value() || (old.has_value() && std::fabs(*old - *next) <= 1e-6)) {
          continue;
        }
        const bool    is_hue     = j == 0;
        const double  scale      = is_hue ? 1.0 : 1000.0;
        const QString unit       = is_hue ? QStringLiteral("\u00b0") : QString();
        const QString after_text = WithUnit(FormatSigned(*next * scale), unit);
        const QString before_text =
            old.has_value() ? WithUnit(FormatSigned(*old * scale), unit) : QString();
        const QString prefix = QStringLiteral("%1 %2").arg(
            QString::fromLatin1(kHueLabels[i]), QString::fromLatin1(kComponentLabels[j]));
        const QString delta =
            before_text.isEmpty()
                ? QStringLiteral("%1 %2").arg(prefix, after_text)
                : QStringLiteral("%1 %2 \u2192 %3").arg(prefix, before_text, after_text);
        return {before_text.isEmpty() ? QString() : (prefix + QStringLiteral(" ") + before_text),
                prefix + QStringLiteral(" ") + after_text, delta};
      }
    }
  }

  if (range_table && range_table->is_array()) {
    for (std::size_t i = 0; i < range_table->size() && i < kHueLabels.size(); ++i) {
      const auto next = JsonArrayNumber(range_table, i);
      const auto old  = old_range ? JsonArrayNumber(old_range, i) : std::nullopt;
      if (!next.has_value() || (old.has_value() && std::fabs(*old - *next) <= 1e-6)) {
        continue;
      }
      const QString after_text = WithUnit(FormatNumber(*next), QStringLiteral("\u00b0"));
      const QString before_text =
          old.has_value() ? WithUnit(FormatNumber(*old), QStringLiteral("\u00b0")) : QString();
      const QString hue = QString::fromLatin1(kHueLabels[i]);
      const QString delta =
          before_text.isEmpty()
              ? QStringLiteral("%1 Smoothness %2").arg(hue, after_text)
              : QStringLiteral("%1 Smoothness %2 \u2192 %3").arg(hue, before_text, after_text);
      return {before_text.isEmpty() ? QString()
                                    : QStringLiteral("%1 Smoothness %2").arg(hue, before_text),
              QStringLiteral("%1 Smoothness %2").arg(hue, after_text), delta};
    }
  }
  return {};
}

auto SummarizeColorWheel(const nlohmann::json& after, const nlohmann::json& before)
    -> CommitSummary {
  static const std::array<std::pair<const char*, const char*>, 4> kWheels = {
      {{"lift", "Shadows"}, {"gamma", "Midtones"}, {"gain", "Highlights"}, {"offset", "Offset"}}};
  // The panel strength is a fixed scale of the disc; the Master value is the edit to report. A
  // value without a version is version 1 JSON, whose Master is not in stops.
  const bool before_in_stops = JsonNumberAtPath(before, {"color_wheel", "version"}) == 2.0;
  for (const auto& [key, label] : kWheels) {
    const auto lum     = JsonNumberAtPath(after, {"color_wheel", key, "luminance_offset"});
    const auto old_lum = before_in_stops
                             ? JsonNumberAtPath(before, {"color_wheel", key, "luminance_offset"})
                             : std::nullopt;
    if (lum.has_value() && (!old_lum.has_value() || std::fabs(*lum - *old_lum) > 1e-6)) {
      const QString after_text  = WithUnit(FormatSigned(*lum), QStringLiteral("EV"), true);
      const QString before_text = old_lum.has_value()
                                      ? WithUnit(FormatSigned(*old_lum), QStringLiteral("EV"), true)
                                      : QString();
      return {before_text.isEmpty()
                  ? QString()
                  : QStringLiteral("%1 Master %2").arg(QString::fromLatin1(label), before_text),
              QStringLiteral("%1 Master %2").arg(QString::fromLatin1(label), after_text),
              QStringLiteral("%1 Master %2 \u2192 %3")
                  .arg(QString::fromLatin1(label), before_text, after_text)};
    }
  }
  return {};
}

auto SummarizeCurve(const nlohmann::json& after, const nlohmann::json& before) -> CommitSummary {
  const auto next_pts = CurvePointCount(after);
  const auto old_pts  = CurvePointCount(before);
  if (!next_pts.has_value()) {
    return {};
  }
  const QString after_text = QStringLiteral("%1 pts").arg(static_cast<int>(*next_pts));
  const QString before_text =
      old_pts.has_value() ? QStringLiteral("%1 pts").arg(static_cast<int>(*old_pts)) : QString();
  const QString delta =
      before_text.isEmpty()
          ? QStringLiteral("Tone curve updated")
          : QStringLiteral("%1 \u2192 %2 control points").arg(before_text, after_text);
  return {before_text, after_text, delta};
}

auto SummarizeLut(const nlohmann::json& after, const nlohmann::json& before) -> CommitSummary {
  const QString path      = JsonStringAtPath(after, {"ocio_lmt"}).value_or(QString());
  const QString old_path  = JsonStringAtPath(before, {"ocio_lmt"}).value_or(QString());
  const QString file_name = path.isEmpty() ? QString() : QFileInfo(path).fileName();
  const QString old_file  = old_path.isEmpty() ? QString() : QFileInfo(old_path).fileName();
  if (path.isEmpty()) {
    const QString before_text = old_file.isEmpty() ? QStringLiteral("None") : old_file;
    return {before_text, QStringLiteral("Cleared"),
            QStringLiteral("%1 \u2192 Cleared").arg(before_text)};
  }
  const QString after_text = file_name.isEmpty() ? QStringLiteral("Loaded") : file_name;
  const QString before_text =
      old_path.isEmpty() ? QString() : (old_file.isEmpty() ? QStringLiteral("None") : old_file);
  return {before_text, after_text,
          before_text.isEmpty() ? after_text
                                : QStringLiteral("%1 \u2192 %2").arg(before_text, after_text)};
}

/// Summary of a film print write: the method, a selection, or a slider that changed. No value when
/// none of them changed.
auto SummarizeFilmPrint(const nlohmann::json& after, const nlohmann::json& before)
    -> std::optional<CommitSummary> {
  const auto method     = JsonStringAtPath(after, {"odt", "method"});
  const auto old_method = JsonStringAtPath(before, {"odt", "method"});
  if (method != QStringLiteral("film_print")) {
    return std::nullopt;
  }
  const auto changed = [](const QString& before_text, const QString& after_text) {
    return CommitSummary{before_text, after_text,
                         QStringLiteral("%1 \u2192 %2").arg(before_text, after_text)};
  };
  if (old_method != method) {
    return changed(PrettyToken(old_method.value_or(QString())), QStringLiteral("Film Print"));
  }
  for (const char* key : {"negative", "print_material", "scene_light"}) {
    const auto value     = JsonStringAtPath(after, {"odt", "film_print", key});
    const auto old_value = JsonStringAtPath(before, {"odt", "film_print", key});
    if (value.has_value() && value != old_value) {
      return changed(PrettyToken(old_value.value_or(QString())), PrettyToken(*value));
    }
  }
  for (const char* key : {"light_spread", "halation", "enlarger_flare"}) {
    const auto value     = JsonNumberAtPath(after, {"odt", "film_print", key});
    const auto old_value = JsonNumberAtPath(before, {"odt", "film_print", key});
    if (value.has_value() && old_value.has_value() && std::fabs(*value - *old_value) > 1e-6) {
      return changed(FormatNumber(*old_value), FormatNumber(*value));
    }
  }
  // Negative Scan: the Model omits a key at its default, so a missing key reads as the default.
  const alcedo::FilmNegativeScanParams scan;
  const std::pair<const char*, QString> scan_options[] = {
      {"auto", QString::fromStdString(scan.auto_colour)},
      {"scanner_light", QString::fromStdString(scan.scanner_light)}};
  for (const auto& [key, fallback] : scan_options) {
    const auto value     = JsonStringAtPath(after, {"odt", "film_print", key}).value_or(fallback);
    const auto old_value = JsonStringAtPath(before, {"odt", "film_print", key}).value_or(fallback);
    if (value != old_value) {
      return changed(PrettyToken(old_value), PrettyToken(value));
    }
  }
  const std::pair<const char*, float> scan_numbers[] = {
      {"auto_strength", scan.auto_strength},       {"auto_density", scan.auto_density},
      {"scan_contrast", scan.contrast},            {"scan_exposure_stops", scan.exposure_stops},
      {"cyan", scan.cyan},                         {"magenta", scan.magenta},
      {"yellow", scan.yellow},                     {"black", scan.black},
      {"scanner_red_nm", scan.scanner_red_nm},     {"scanner_green_nm", scan.scanner_green_nm},
      {"scanner_blue_nm", scan.scanner_blue_nm},   {"scanner_width_nm", scan.scanner_width_nm}};
  for (const auto& [key, fallback] : scan_numbers) {
    const auto value =
        JsonNumberAtPath(after, {"odt", "film_print", key}).value_or(static_cast<double>(fallback));
    const auto old_value = JsonNumberAtPath(before, {"odt", "film_print", key})
                               .value_or(static_cast<double>(fallback));
    if (std::fabs(value - old_value) > 1e-6) {
      return changed(FormatNumber(old_value), FormatNumber(value));
    }
  }
  return std::nullopt;
}

auto SummarizeOdt(const nlohmann::json& after, const nlohmann::json& before) -> CommitSummary {
  if (auto film_print = SummarizeFilmPrint(after, before); film_print.has_value()) {
    return *film_print;
  }
  const auto    peak       = JsonNumberAtPath(after, {"odt", "peak_luminance"});
  const auto    old_peak   = JsonNumberAtPath(before, {"odt", "peak_luminance"});
  const QString target     = OdtTargetLabel(after);
  const QString old_target = OdtTargetLabel(before);
  if (peak.has_value() && (!old_peak.has_value() || std::fabs(*peak - *old_peak) > 1e-6)) {
    const QString after_text  = WithUnit(FormatNumber(*peak), QStringLiteral("nit"), true);
    const QString before_text = old_peak.has_value()
                                    ? WithUnit(FormatNumber(*old_peak), QStringLiteral("nit"), true)
                                    : QString();
    return {before_text, after_text,
            before_text.isEmpty() ? target
                                  : QStringLiteral("%1 \u2192 %2").arg(before_text, after_text)};
  }
  if (!target.isEmpty() && target != old_target && !old_target.isEmpty()) {
    return {old_target, target, QStringLiteral("%1 \u2192 %2").arg(old_target, target)};
  }
  return {old_target.isEmpty() ? QString() : old_target,
          target.isEmpty() ? QStringLiteral("Output") : target,
          QStringLiteral("Output transform updated")};
}

auto SummarizeCropRotate(const nlohmann::json& after, const nlohmann::json& before)
    -> CommitSummary {
  if (!after.is_object()) {
    return {QString(), QStringLiteral("Crop"), QStringLiteral("Geometry updated")};
  }
  const auto after_geometry  = ImageGeometryModel::FromJson(after);
  const auto before_geometry = before.is_object() ? std::optional<ImageGeometryModel>(
                                                        ImageGeometryModel::FromJson(before))
                                                  : std::nullopt;
  const std::optional<double> angle = after_geometry.RotationDegrees();
  const std::optional<double> old_angle =
      before_geometry.has_value() ? std::optional<double>(before_geometry->RotationDegrees())
                                  : std::nullopt;
  const bool angle_changed = old_angle.has_value() ? std::fabs(*angle - *old_angle) > 1e-6
                                                   : std::fabs(*angle) > 1e-6;
  if (angle_changed) {
    return SignedScalar(old_angle, angle, QStringLiteral("°"));
  }
  const double area = CropAreaPercent(after_geometry);
  const auto   old_area =
      before_geometry.has_value() ? std::optional<double>(CropAreaPercent(*before_geometry))
                                  : std::nullopt;
  if (!old_area.has_value() || std::fabs(area - *old_area) > 1e-4) {
    const QString after_text = QStringLiteral("%1%").arg(FormatNumber(area));
    const QString before_text =
        old_area.has_value() ? QStringLiteral("%1%").arg(FormatNumber(*old_area)) : QString();
    return {before_text, after_text,
            before_text.isEmpty() ? QStringLiteral("Crop area %1").arg(after_text)
                                  : QStringLiteral("%1 → %2").arg(before_text, after_text)};
  }
  const QString aspect = FormatCropAspect(after_geometry);
  const QString old_aspect =
      before_geometry.has_value() ? FormatCropAspect(*before_geometry) : QString();
  if (aspect != old_aspect && !old_aspect.isEmpty()) {
    return {old_aspect, aspect, QStringLiteral("%1 → %2").arg(old_aspect, aspect)};
  }
  return {QString(), QStringLiteral("Crop"), QStringLiteral("Geometry updated")};
}

auto BuildSummary(std::optional<EditorAdjustmentField> field, const nlohmann::json& after,
                  const nlohmann::json& before) -> CommitSummary {
  if (!field.has_value()) {
    return {};
  }
  switch (*field) {
    case EditorAdjustmentField::Exposure:
      return SignedScalar(JsonNumberAtPath(before, {"exposure"}),
                          JsonNumberAtPath(after, {"exposure"}));
    case EditorAdjustmentField::Contrast:
      return SignedScalar(JsonNumberAtPath(before, {"contrast"}),
                          JsonNumberAtPath(after, {"contrast"}));
    case EditorAdjustmentField::Whites:
      return SignedScalar(JsonNumberAtPath(before, {"white"}), JsonNumberAtPath(after, {"white"}));
    case EditorAdjustmentField::Blacks:
      return SignedScalar(JsonNumberAtPath(before, {"black"}), JsonNumberAtPath(after, {"black"}));
    case EditorAdjustmentField::Shadows:
      return SignedScalar(JsonNumberAtPath(before, {"shadows"}),
                          JsonNumberAtPath(after, {"shadows"}));
    case EditorAdjustmentField::Highlights:
      return SignedScalar(JsonNumberAtPath(before, {"highlights"}),
                          JsonNumberAtPath(after, {"highlights"}));
    case EditorAdjustmentField::Saturation:
      return SignedScalar(JsonNumberAtPath(before, {"saturation"}),
                          JsonNumberAtPath(after, {"saturation"}));
    case EditorAdjustmentField::Vibrance:
      return SignedScalar(JsonNumberAtPath(before, {"vibrance"}),
                          JsonNumberAtPath(after, {"vibrance"}));
    case EditorAdjustmentField::Clarity:
    case EditorAdjustmentField::ClarityScale:
    case EditorAdjustmentField::ClarityMidtoneEmphasis:
    case EditorAdjustmentField::ClarityEdgeProtection:
    case EditorAdjustmentField::Sharpen:
    case EditorAdjustmentField::SharpenRadius:
    case EditorAdjustmentField::SharpenThreshold:
    case EditorAdjustmentField::SharpenDetail:
    case EditorAdjustmentField::SharpenEdgeMasking:
    case EditorAdjustmentField::GradeClarity:
    case EditorAdjustmentField::GradeClarityScale:
    case EditorAdjustmentField::GradeClarityMidtoneEmphasis:
    case EditorAdjustmentField::GradeClarityEdgeProtection:
    case EditorAdjustmentField::GradeSharpen:
    case EditorAdjustmentField::GradeSharpenRadius:
    case EditorAdjustmentField::GradeSharpenThreshold:
    case EditorAdjustmentField::GradeSharpenDetail:
    case EditorAdjustmentField::GradeSharpenEdgeMasking:
      return SummarizeDetailValue(*FindEditorDetailField(*field), after, before);
    case EditorAdjustmentField::FilmGrain:
      return SignedScalar(JsonNumberAtPath(before, {"film_grain", "strength"}),
                          JsonNumberAtPath(after, {"film_grain", "strength"}));
    case EditorAdjustmentField::Halation:
      return SignedScalar(JsonNumberAtPath(before, {"halation", "strength"}),
                          JsonNumberAtPath(after, {"halation", "strength"}));
    case EditorAdjustmentField::Diffusion:
      return SignedScalar(JsonNumberAtPath(before, {"strength"}),
                          JsonNumberAtPath(after, {"strength"}));
    case EditorAdjustmentField::RawDecode:
      return SummarizeRawDecode(after, before);
    case EditorAdjustmentField::LensCalibration:
      return SummarizeLens(after, before);
    case EditorAdjustmentField::ColorTemperature:
      return SummarizeColorTemp(after, before);
    case EditorAdjustmentField::InputProfile:
      return SummarizeInputProfile(after, before);
    case EditorAdjustmentField::FilmFormat:
      return SummarizeFilmFormat(after, before);
    case EditorAdjustmentField::CameraProfileFile:
      return SummarizeCameraProfileFile(after, before);
    case EditorAdjustmentField::Hls:
      return SummarizeHls(after, before);
    case EditorAdjustmentField::ColorWheel:
      return SummarizeColorWheel(after, before);
    case EditorAdjustmentField::Curve:
      return SummarizeCurve(after, before);
    case EditorAdjustmentField::Lut:
      return SummarizeLut(after, before);
    case EditorAdjustmentField::Drt:
      return SummarizeOdt(after, before);
    case EditorAdjustmentField::CropRotate:
      return SummarizeCropRotate(after, before);
    case EditorAdjustmentField::AldrtContrast:
    case EditorAdjustmentField::AldrtMidGrey:
    case EditorAdjustmentField::AldrtPurity:
    case EditorAdjustmentField::AldrtRolloff:
    case EditorAdjustmentField::AldrtCoupling:
    case EditorAdjustmentField::AldrtHueFlow:
    case EditorAdjustmentField::AldrtGamutHueFlow:
      return SummarizeAldrtValue(*FindEditorAldrtField(*field), after, before);
    case EditorAdjustmentField::GeometryTransform:
      return {};
    case EditorAdjustmentField::GradeWhiteBalance:
      break;
  }
  return {};
}

auto DisplayTextFromStoredJson(const std::string& json_text, const std::string& fallback)
    -> QString {
  if (!json_text.empty()) {
    try {
      const auto parsed = nlohmann::json::parse(json_text);
      if (parsed.is_string()) {
        return QString::fromStdString(parsed.get<std::string>());
      }
      if (parsed.is_object() && parsed.contains("display_name") &&
          parsed.at("display_name").is_string()) {
        return QString::fromStdString(parsed.at("display_name").get<std::string>());
      }
    } catch (...) {
    }
  }
  return QString::fromStdString(fallback);
}

auto PresentGraphOperation(const alcedo::EditorHistoryCommit& commit)
    -> std::optional<EditorHistoryCommitPresentation> {
  const auto add_key =
      alcedo::PresentationKeyForOperation(alcedo::PipelineEditOperationKind::AddColorGrade);
  const auto rename_key =
      alcedo::PresentationKeyForOperation(alcedo::PipelineEditOperationKind::RenameColorGrade);
  const auto remove_key =
      alcedo::PresentationKeyForOperation(alcedo::PipelineEditOperationKind::RemoveColorGrade);
  const auto topology_key =
      alcedo::PresentationKeyForOperation(alcedo::PipelineEditOperationKind::EditNodeGraph);
  const auto enabled_key =
      alcedo::PresentationKeyForOperation(alcedo::PipelineEditOperationKind::SetNodeEnabled);
  if (commit.presentation_key != add_key && commit.presentation_key != rename_key &&
      commit.presentation_key != remove_key && commit.presentation_key != topology_key &&
      commit.presentation_key != enabled_key) {
    return std::nullopt;
  }

  EditorHistoryCommitPresentation out;
  if (commit.presentation_key == enabled_key) {
    bool shown = true;
    try {
      const auto parsed = nlohmann::json::parse(commit.after_value_json);
      if (parsed.is_boolean()) shown = parsed.get<bool>();
    } catch (...) {
    }
    out.display_name = shown ? QStringLiteral("Show Color Grade")
                             : QStringLiteral("Hide Color Grade");
    out.after_text   = QString::fromStdString(commit.node_display_name);
    out.delta_text   = out.after_text;
    out.icon_key     = QStringLiteral(":/history_icons/workflow.svg");
    return out;
  }
  const QString name = DisplayTextFromStoredJson(commit.after_value_json, commit.node_display_name);
  if (commit.presentation_key == add_key) {
    out.display_name = QStringLiteral("Add Color Grade");
    out.after_text   = name;
    out.delta_text   = name;
    out.icon_key     = QStringLiteral(":/history_icons/git-commit-horizontal.svg");
    return out;
  }
  if (commit.presentation_key == rename_key) {
    const QString before =
        DisplayTextFromStoredJson(commit.before_value_json, commit.node_display_name);
    out.display_name = QStringLiteral("Rename Color Grade");
    out.before_text  = before;
    out.after_text   = name.isEmpty() ? QString::fromStdString(commit.node_display_name) : name;
    out.delta_text   = out.before_text.isEmpty()
                           ? out.after_text
                           : QStringLiteral("%1 \u2192 %2").arg(out.before_text, out.after_text);
    out.icon_key     = QStringLiteral(":/history_icons/workflow.svg");
    return out;
  }
  if (commit.presentation_key == topology_key) {
    out.display_name = QStringLiteral("Edit Node Graph");
    out.after_text   = name;
    out.delta_text   = name;
    out.icon_key     = QStringLiteral(":/history_icons/workflow.svg");
    return out;
  }
  out.display_name = QStringLiteral("Delete Color Grade");
  out.after_text   = name.isEmpty() ? QString::fromStdString(commit.node_display_name) : name;
  out.delta_text   = out.after_text;
  out.icon_key     = QStringLiteral(":/history_icons/square-split-horizontal.svg");
  return out;
}

}  // namespace

auto PresentEditorHistoryCommit(const std::string& field_key, const std::string& before_value_json,
                                const std::string& after_value_json, bool before_enabled,
                                bool after_enabled)
    -> EditorHistoryCommitPresentation {
  alcedo::EditorHistoryCommit commit;
  commit.field_key         = field_key;
  commit.before_value_json = before_value_json;
  commit.after_value_json  = after_value_json;
  commit.before_enabled    = before_enabled;
  commit.after_enabled     = after_enabled;
  return PresentEditorHistoryCommit(commit);
}

auto PresentEditorHistoryCommit(const alcedo::EditorHistoryCommit& commit)
    -> EditorHistoryCommitPresentation {
  if (const auto graph = PresentGraphOperation(commit)) {
    return *graph;
  }

  const auto& field_key         = commit.field_key;
  const auto& before_value_json = commit.before_value_json;
  const auto& after_value_json  = commit.after_value_json;
  const bool  before_enabled    = commit.before_enabled;
  const bool  after_enabled     = commit.after_enabled;

  EditorHistoryCommitPresentation out;
  const auto field = alcedo::ResolveEditorAdjustmentField(field_key);
  out.display_name = DisplayName(field);
  out.icon_key     = IconResource(field);

  nlohmann::json after    = nlohmann::json::object();
  nlohmann::json before   = nlohmann::json::object();
  if (!after_value_json.empty()) {
    try {
      after = nlohmann::json::parse(after_value_json);
    } catch (...) {
    }
  }
  if (!before_value_json.empty()) {
    try {
      before = nlohmann::json::parse(before_value_json);
    } catch (...) {
    }
  }
  if (!after.is_object()) after = nlohmann::json::object();
  if (!before.is_object()) before = nlohmann::json::object();
  if (field_key == "exposure") {
    if (!after.contains("exposure") && after.contains("exposure_ev")) {
      after["exposure"] = after.at("exposure_ev");
    }
    if (!before.contains("exposure") && before.contains("exposure_ev")) {
      before["exposure"] = before.at("exposure_ev");
    }
  }
  const CommitSummary summary = BuildSummary(field, after, before);
  out.before_text             = summary.before_text;
  out.after_text              = summary.after_text;
  out.delta_text              = summary.delta_text;

  // A disabled operator is a meaningful state change even when the numeric
  // value is unchanged; surface it so the card never reads as a no-op.
  if (!after_enabled && out.after_text.isEmpty()) {
    out.after_text = before_enabled ? QStringLiteral("Off") : QStringLiteral("Off");
    out.delta_text = before_enabled ? QStringLiteral("Enabled \u2192 Off") : QStringLiteral("Off");
  } else if (after_enabled && !before_enabled && out.delta_text.isEmpty()) {
    out.after_text = QStringLiteral("On");
    out.delta_text = QStringLiteral("Off \u2192 On");
  }
  if (out.delta_text.isEmpty() && !out.after_text.isEmpty()) {
    out.delta_text = out.before_text.isEmpty()
                         ? out.after_text
                         : QStringLiteral("%1 \u2192 %2").arg(out.before_text, out.after_text);
  }
  return out;
}

}  // namespace alcedo::ui
