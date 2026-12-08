//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/image_controller.hpp"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QMetaObject>
#include <QPointer>
#include <QStringList>
#include <QUrl>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <exception>
#include <json.hpp>
#include <memory>
#include <numeric>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "ai/ai_description.hpp"
#include "ai/ai_rating.hpp"
#include "image/image.hpp"
#include "sleeve/storage.hpp"
#include "ui/alcedo_main/album_backend/background_task_controller.hpp"
#include "ui/alcedo_main/album_backend/folder_controller.hpp"
#include "ui/alcedo_main/album_backend/image_controller.hpp"
#include "ui/alcedo_main/album_backend/import_export.hpp"
#include "ui/alcedo_main/album_backend/interaction_policy_controller.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "ui/alcedo_main/album_backend/semantic_generation_controller.hpp"
#include "ui/alcedo_main/album_backend/stats_engine.hpp"
#include "ui/alcedo_main/album_backend/ui_status_sink.hpp"

namespace alcedo::ui {

#define PL_TEXT(text, ...)                     \
  i18n::MakeLocalizedText(ALCEDO_I18N_CONTEXT, \
                          QT_TRANSLATE_NOOP(ALCEDO_I18N_CONTEXT, text) __VA_OPT__(, ) __VA_ARGS__)

namespace {
using json                                                      = nlohmann::json;

// Translation registry for image-detail dialog strings. Listed via
// QT_TRANSLATE_NOOP so lupdate registers them under the "Alcedo" context;
// the call sites below resolve them at runtime via Tr().
[[maybe_unused]] constexpr auto kImageDetailsTranslationSources = std::to_array<const char*>({
    QT_TRANSLATE_NOOP("Alcedo", "(unnamed)"),
    QT_TRANSLATE_NOOP("Alcedo", "Capture"),
    QT_TRANSLATE_NOOP("Alcedo", "Gear"),
    QT_TRANSLATE_NOOP("Alcedo", "Exposure"),
    QT_TRANSLATE_NOOP("Alcedo", "Storage"),
    QT_TRANSLATE_NOOP("Alcedo", "Original Size"),
    QT_TRANSLATE_NOOP("Alcedo", "Original Aspect Ratio"),
    QT_TRANSLATE_NOOP("Alcedo", "Captured At"),
    QT_TRANSLATE_NOOP("Alcedo", "Camera Brand"),
    QT_TRANSLATE_NOOP("Alcedo", "Camera Model"),
    QT_TRANSLATE_NOOP("Alcedo", "Lens Brand"),
    QT_TRANSLATE_NOOP("Alcedo", "Lens Model"),
    QT_TRANSLATE_NOOP("Alcedo", "Aperture"),
    QT_TRANSLATE_NOOP("Alcedo", "Shutter"),
    QT_TRANSLATE_NOOP("Alcedo", "ISO"),
    QT_TRANSLATE_NOOP("Alcedo", "Focal Length"),
    QT_TRANSLATE_NOOP("Alcedo", "35mm Equivalent"),
    QT_TRANSLATE_NOOP("Alcedo", "Focus Distance"),
    QT_TRANSLATE_NOOP("Alcedo", "Rating"),
    QT_TRANSLATE_NOOP("Alcedo", "Source Directory"),
    QT_TRANSLATE_NOOP("Alcedo", "Open in file manager"),
    QT_TRANSLATE_NOOP("Alcedo", "Camera"),
    QT_TRANSLATE_NOOP("Alcedo", "Lens"),
    QT_TRANSLATE_NOOP("Alcedo", "Aperture / Shutter"),
    QT_TRANSLATE_NOOP("Alcedo", "Description"),
    QT_TRANSLATE_NOOP("Alcedo", "Rating Reason"),
    QT_TRANSLATE_NOOP("Alcedo", "No AI description yet"),
    QT_TRANSLATE_NOOP("Alcedo", "No rating reason yet"),
    QT_TRANSLATE_NOOP("Alcedo", "Manual edit"),
    QT_TRANSLATE_NOOP("Alcedo", "Description cannot be empty."),
    QT_TRANSLATE_NOOP("Alcedo", "Rating reason cannot be empty."),
    QT_TRANSLATE_NOOP("Alcedo", "Description saved."),
    QT_TRANSLATE_NOOP("Alcedo", "Rating reason saved."),
    QT_TRANSLATE_NOOP("Alcedo", "Failed to save image description."),
    QT_TRANSLATE_NOOP("Alcedo", "Failed to save rating reason."),
});

constexpr const char*           kManualAnnotationIdentity       = "manual";
constexpr const char*           kManualAnnotationModel          = "user";
constexpr const char*           kDescribeTaskId                 = "describe";
constexpr const char*           kScoreTaskId                    = "rate";

auto ToVariantIdList(const std::vector<sl_element_id_t>& ids) -> QVariantList {
  QVariantList out;
  out.reserve(static_cast<qsizetype>(ids.size()));
  for (const auto id : ids) {
    out.push_back(static_cast<uint>(id));
  }
  return out;
}

/// The status text of a request that SleeveServiceImpl refused (Mounted Folder Plan, MF5).
auto SleeveRefusalText(const SleeveError code) -> i18n::LocalizedText {
  switch (code) {
    case SleeveError::kMountedFolderStructureIsReadOnly:
      return PL_TEXT("The structure of a mounted folder is read-only.");
    case SleeveError::kMountedPhotoIsPresent:
      return PL_TEXT("A mounted photo stays in the library while its file is on the disk.");
    case SleeveError::kMountedPhotoIsMissing:
      return PL_TEXT("Remove Missing Photos of the mount removes a missing photo.");
  }
  return PL_TEXT("The request was refused.");
}

auto DashValue() -> QString { return QString::fromUtf8("\u2014"); }

auto ToDisplayText(const std::string& value) -> QString {
  const QString text = QString::fromUtf8(value.c_str()).trimmed();
  return text.isEmpty() ? DashValue() : text;
}

auto ToOptionalDisplayText(const std::string& value) -> QString {
  return QString::fromUtf8(value.c_str()).trimmed();
}

auto DashIfEmpty(const QString& value) -> QString {
  const QString trimmed = value.trimmed();
  return trimmed.isEmpty() ? DashValue() : trimmed;
}

auto PathToGenericText(const std::filesystem::path& path) -> QString {
  QString text = album_util::PathToQString(path);
  text.replace('\\', '/');
  return text;
}

auto FormatUnsigned(uint64_t value) -> QString {
  return value > 0 ? QString::number(value) : DashValue();
}

auto FormatFixed(double value, int precision, const QString& prefix = QString{},
                 const QString& suffix = QString{}) -> QString {
  if (!std::isfinite(value) || value <= 0.0) {
    return DashValue();
  }
  return prefix + QString::number(value, 'f', precision) + suffix;
}

auto FormatRating(int value) -> QString {
  return value > 0 ? QStringLiteral("%1/5").arg(value) : DashValue();
}

auto JsonNumberOrZero(const json& metadata, const char* key) -> double {
  if (!metadata.contains(key)) {
    return 0.0;
  }
  const auto& value = metadata.at(key);
  return value.is_number() ? value.get<double>() : 0.0;
}

auto JsonUnsignedOrZero(const json& metadata, const char* key) -> uint32_t {
  if (!metadata.contains(key)) {
    return 0;
  }
  const auto& value = metadata.at(key);
  return value.is_number_unsigned() ? value.get<uint32_t>()
         : value.is_number_integer()
             ? static_cast<uint32_t>(std::max<int64_t>(value.get<int64_t>(), 0))
             : 0;
}

auto JsonStringOrEmpty(const json& metadata, const char* key) -> std::string {
  if (!metadata.contains(key)) {
    return {};
  }
  const auto& value = metadata.at(key);
  return value.is_string() ? value.get<std::string>() : std::string{};
}

auto FormatAspectRatio(uint32_t width, uint32_t height) -> QString {
  if (width == 0 || height == 0) {
    return DashValue();
  }

  const double longer_edge  = static_cast<double>(std::max(width, height));
  const double shorter_edge = static_cast<double>(std::min(width, height));
  if (shorter_edge <= 0.0) {
    return DashValue();
  }

  const double normalized_ratio = longer_edge / shorter_edge;

  struct CommonAspectRatio {
    double      ratio;
    const char* label;
  };
  constexpr std::array<CommonAspectRatio, 4> kCommonAspectRatios = {
      CommonAspectRatio{3.0 / 2.0, "3:2"},
      CommonAspectRatio{1.85, "1.85:1"},
      CommonAspectRatio{1.79, "1.79:1"},
      CommonAspectRatio{4.0 / 3.0, "4:3"},
  };
  constexpr double kCommonRatioTolerance = 0.03;

  const auto       nearest               = std::min_element(
      kCommonAspectRatios.begin(), kCommonAspectRatios.end(),
      [normalized_ratio](const CommonAspectRatio& lhs, const CommonAspectRatio& rhs) {
        return std::abs(normalized_ratio - lhs.ratio) < std::abs(normalized_ratio - rhs.ratio);
      });
  if (nearest != kCommonAspectRatios.end() &&
      std::abs(normalized_ratio - nearest->ratio) <= kCommonRatioTolerance) {
    return QString::fromLatin1(nearest->label);
  }

  return QStringLiteral("%1:1").arg(QString::number(normalized_ratio, 'f', 2));
}

auto FormatDimensions(uint32_t width, uint32_t height) -> QString {
  if (width == 0 || height == 0) {
    return DashValue();
  }
  return QStringLiteral("%1 × %2 px").arg(width).arg(height);
}

auto FormatShutterSpeed(const json& metadata) -> QString {
  if (!metadata.contains("ShutterSpeed")) {
    return DashValue();
  }
  const auto& value = metadata.at("ShutterSpeed");
  if (!value.is_array() || value.size() < 2 || !value[0].is_number_integer() ||
      !value[1].is_number_integer()) {
    return DashValue();
  }

  const int64_t numerator   = value[0].get<int64_t>();
  const int64_t denominator = value[1].get<int64_t>();
  if (numerator <= 0 || denominator <= 0) {
    return DashValue();
  }
  if (denominator == 1) {
    return QStringLiteral("%1 s").arg(numerator);
  }
  return QStringLiteral("%1/%2 s").arg(numerator).arg(denominator);
}

auto MakeDetailsRow(const QString& section, const QString& label, const QString& value,
                    bool emphasized = false, const QString& actionId = QString{},
                    const QString& actionValue   = QString{},
                    const QString& actionTooltip = QString{}) -> QVariantMap {
  return QVariantMap{{"section", section},
                     {"label", label},
                     {"value", value},
                     {"emphasized", emphasized},
                     {"actionId", actionId},
                     {"actionValue", actionValue},
                     {"actionTooltip", actionTooltip}};
}

auto MakeInspectionTile(const QString& id, const QString& label, const QString& value,
                        const QString& detail = QString{}, bool editable = false) -> QVariantMap {
  return QVariantMap{
      {"id", id}, {"label", label}, {"value", value}, {"detail", detail}, {"editable", editable}};
}

void AppendDetailsRow(QVariantList& rows, const QString& section, const QString& label,
                      const QString& value, bool emphasized = false,
                      const QString& actionId = QString{}, const QString& actionValue = QString{},
                      const QString& actionTooltip = QString{}) {
  rows.push_back(
      MakeDetailsRow(section, label, value, emphasized, actionId, actionValue, actionTooltip));
}

struct SourceDirectoryInfo {
  QString displayText = DashValue();
  QString pathText{};
  bool    canOpen = false;
};

auto ResolveSourceDirectory(const AlbumItem* item, const std::shared_ptr<Image>& image)
    -> SourceDirectoryInfo {
  (void)item;
  std::filesystem::path source_path;
  if (image && !image->image_path_.empty()) {
    source_path = image->image_path_;
  }
  if (source_path.empty()) {
    return {};
  }

  const std::filesystem::path directory = source_path.parent_path();
  if (directory.empty()) {
    return {};
  }

  const QString pathText = PathToGenericText(directory);
  if (pathText.trimmed().isEmpty()) {
    return {};
  }

  return SourceDirectoryInfo{pathText, pathText, true};
}

auto ComposeSubtitle(const json& metadata) -> QString {
  const QString camera = ToOptionalDisplayText(JsonStringOrEmpty(metadata, "Model"));
  const QString lens   = ToOptionalDisplayText(JsonStringOrEmpty(metadata, "Lens"));

  QStringList   parts;
  if (!camera.isEmpty()) {
    parts.push_back(camera);
  }
  if (!lens.isEmpty()) {
    parts.push_back(lens);
  }
  return parts.join(QStringLiteral(" · "));
}

auto ComposeModelIdentity(const QString& provider, const QString& model_id) -> QString {
  QStringList parts;
  if (!provider.trimmed().isEmpty()) {
    parts.push_back(provider.trimmed());
  }
  if (!model_id.trimmed().isEmpty()) {
    parts.push_back(model_id.trimmed());
  }
  return parts.join(QStringLiteral(" · "));
}

auto ResolveTitle(const AlbumItem* item, const std::shared_ptr<Image>& image) -> QString {
  if (item && !item->file_name.trimmed().isEmpty()) {
    return item->file_name.trimmed();
  }
  if (image && !image->image_name_.empty()) {
    const QString from_image = album_util::WStringToQString(image->image_name_).trimmed();
    if (!from_image.isEmpty()) {
      return from_image;
    }
  }
  return Tr("(unnamed)");
}

auto ParseExifDisplayJson(const std::shared_ptr<Image>& image) -> json {
  if (!image) {
    return json::object();
  }
  try {
    return image->ExifDisplayToJson();
  } catch (...) {
    return json::object();
  }
}

auto BuildDetailsResult(const AlbumItem* item, const std::shared_ptr<Image>& image,
                        const QString& semantic_tags) -> QVariantMap {
  const json                metadata         = ParseExifDisplayJson(image);
  const QString             section_capture  = Tr("Capture");
  const QString             section_gear     = Tr("Gear");
  const QString             section_exposure = Tr("Exposure");
  const QString             section_storage  = Tr("Storage");
  const uint32_t            width            = JsonUnsignedOrZero(metadata, "ImageWidth");
  const uint32_t            height           = JsonUnsignedOrZero(metadata, "ImageHeight");
  const SourceDirectoryInfo source_directory = ResolveSourceDirectory(item, image);

  QVariantList              rows;
  rows.reserve(15);

  AppendDetailsRow(rows, section_capture, Tr("Original Size"), FormatDimensions(width, height),
                   true);
  AppendDetailsRow(rows, section_capture, Tr("Original Aspect Ratio"),
                   FormatAspectRatio(width, height));
  AppendDetailsRow(rows, section_capture, Tr("Captured At"),
                   ToDisplayText(JsonStringOrEmpty(metadata, "DateTimeString")));

  AppendDetailsRow(rows, section_gear, Tr("Camera Brand"),
                   ToDisplayText(JsonStringOrEmpty(metadata, "Make")));
  AppendDetailsRow(rows, section_gear, Tr("Camera Model"),
                   ToDisplayText(JsonStringOrEmpty(metadata, "Model")), true);
  AppendDetailsRow(rows, section_gear, Tr("Lens Brand"),
                   ToDisplayText(JsonStringOrEmpty(metadata, "LensMake")));
  AppendDetailsRow(rows, section_gear, Tr("Lens Model"),
                   ToDisplayText(JsonStringOrEmpty(metadata, "Lens")), true);

  AppendDetailsRow(rows, section_exposure, Tr("Aperture"),
                   FormatFixed(JsonNumberOrZero(metadata, "Aperture"), 1, "f/"));
  AppendDetailsRow(rows, section_exposure, Tr("Shutter"), FormatShutterSpeed(metadata));
  AppendDetailsRow(rows, section_exposure, Tr("ISO"),
                   FormatUnsigned(JsonUnsignedOrZero(metadata, "ISO")));
  AppendDetailsRow(rows, section_exposure, Tr("Focal Length"),
                   FormatFixed(JsonNumberOrZero(metadata, "FocalLength"), 0, QString{}, " mm"));
  AppendDetailsRow(rows, section_exposure, Tr("35mm Equivalent"),
                   FormatFixed(JsonNumberOrZero(metadata, "FocalLength35mm"), 0, QString{}, " mm"));
  AppendDetailsRow(rows, section_exposure, Tr("Focus Distance"),
                   FormatFixed(JsonNumberOrZero(metadata, "FocusDistanceM"), 2, QString{}, " m"));
  AppendDetailsRow(rows, section_exposure, Tr("Rating"),
                   FormatRating(static_cast<int>(JsonUnsignedOrZero(metadata, "Rating"))));
  AppendDetailsRow(rows, section_storage, Tr("Source Directory"), source_directory.displayText,
                   false, source_directory.canOpen ? QStringLiteral("open-directory") : QString{},
                   source_directory.pathText,
                   source_directory.canOpen ? Tr("Open in file manager") : QString{});

  return QVariantMap{{"success", true},
                     {"message", QString{}},
                     {"title", ResolveTitle(item, image)},
                     {"subtitle", ComposeSubtitle(metadata)},
                     {"semanticTags", semantic_tags},
                     {"rows", rows}};
}

auto BuildInspectionResult(const AlbumItem* item, const std::shared_ptr<Image>& image,
                           sl_element_id_t file_id, image_id_t image_id,
                           const QString&                      semantic_tags,
                           const std::optional<AiDescription>& description,
                           const std::optional<AiRating>&      rating_reason) -> QVariantMap {
  const json                metadata         = ParseExifDisplayJson(image);
  const uint32_t            width            = JsonUnsignedOrZero(metadata, "ImageWidth");
  const uint32_t            height           = JsonUnsignedOrZero(metadata, "ImageHeight");
  const SourceDirectoryInfo source_directory = ResolveSourceDirectory(item, image);

  const QString camera_make  = ToOptionalDisplayText(JsonStringOrEmpty(metadata, "Make"));
  const QString camera_model = ToOptionalDisplayText(JsonStringOrEmpty(metadata, "Model"));
  const QString lens_make    = ToOptionalDisplayText(JsonStringOrEmpty(metadata, "LensMake"));
  const QString lens_model   = ToOptionalDisplayText(JsonStringOrEmpty(metadata, "Lens"));
  const QString aperture     = FormatFixed(JsonNumberOrZero(metadata, "Aperture"), 1, "f/");
  const QString shutter      = FormatShutterSpeed(metadata);
  const QString iso          = FormatUnsigned(JsonUnsignedOrZero(metadata, "ISO"));
  const QString focal  = FormatFixed(JsonNumberOrZero(metadata, "FocalLength"), 0, QString{}, "mm");
  const int     rating = static_cast<int>(JsonUnsignedOrZero(metadata, "Rating"));
  QString       lens_value = DashIfEmpty(lens_model);
  if (focal != DashValue()) {
    lens_value = lens_value == DashValue() ? focal : QStringLiteral("%1@%2").arg(lens_value, focal);
  }

  const QString caption =
      description.has_value() ? QString::fromStdString(description->caption_).trimmed() : QString{};
  const QString scene =
      description.has_value() ? QString::fromStdString(description->scene_).trimmed() : QString{};
  const QString description_identity =
      description.has_value()
          ? ComposeModelIdentity(QString::fromStdString(description->provider_id_),
                                 QString::fromStdString(description->model_id_))
          : QString{};

  const QString reasons = rating_reason.has_value()
                              ? QString::fromStdString(rating_reason->reasons_).trimmed()
                              : QString{};
  const QString reason_identity =
      rating_reason.has_value()
          ? ComposeModelIdentity(QString::fromStdString(rating_reason->provider_id_),
                                 QString::fromStdString(rating_reason->model_id_))
          : QString{};

  QVariantList tiles;
  tiles.reserve(6);
  tiles.push_back(MakeInspectionTile(QStringLiteral("camera"), Tr("Camera"),
                                     DashIfEmpty(camera_model), DashIfEmpty(camera_make)));
  tiles.push_back(
      MakeInspectionTile(QStringLiteral("lens"), Tr("Lens"), lens_value, DashIfEmpty(lens_make)));
  tiles.push_back(MakeInspectionTile(QStringLiteral("exposure"), Tr("Aperture / Shutter"),
                                     QStringLiteral("%1 · %2").arg(aperture, shutter)));
  tiles.push_back(MakeInspectionTile(QStringLiteral("iso"), Tr("ISO"), iso));
  tiles.push_back(MakeInspectionTile(QStringLiteral("description"), Tr("Description"),
                                     caption.isEmpty() ? Tr("No AI description yet") : caption,
                                     scene.isEmpty() ? description_identity : scene, true));
  tiles.push_back(MakeInspectionTile(QStringLiteral("rating"), Tr("Rating"), FormatRating(rating),
                                     reasons.isEmpty() ? Tr("No rating reason yet") : reasons,
                                     true));

  return QVariantMap{
      {"success", true},
      {"message", QString{}},
      {"elementId", static_cast<uint>(file_id)},
      {"fileId", static_cast<uint>(file_id)},
      {"imageId", static_cast<uint>(image_id)},
      {"title", ResolveTitle(item, image)},
      {"subtitle", ComposeSubtitle(metadata)},
      {"semanticTags", semantic_tags},
      {"dimensions", FormatDimensions(width, height)},
      {"aspectRatio", FormatAspectRatio(width, height)},
      {"capturedAt", ToDisplayText(JsonStringOrEmpty(metadata, "DateTimeString"))},
      {"sourceDirectory", source_directory.displayText},
      {"sourceDirectoryPath", source_directory.pathText},
      {"sourceDirectoryCanOpen", source_directory.canOpen},
      {"rating", rating},
      {"description", caption},
      {"descriptionScene", scene},
      {"descriptionProvider",
       description.has_value() ? QString::fromStdString(description->provider_id_) : QString{}},
      {"descriptionModelId",
       description.has_value() ? QString::fromStdString(description->model_id_) : QString{}},
      {"ratingReason", reasons},
      {"ratingReasonProvider",
       rating_reason.has_value() ? QString::fromStdString(rating_reason->provider_id_) : QString{}},
      {"ratingReasonModelId",
       rating_reason.has_value() ? QString::fromStdString(rating_reason->model_id_) : QString{}},
      {"tiles", tiles}};
}

void FillManualDescriptionIdentity(AiDescription& description) {
  if (description.task_id_.empty()) description.task_id_ = kDescribeTaskId;
  if (description.provider_id_.empty()) description.provider_id_ = kManualAnnotationIdentity;
  if (description.model_id_.empty()) description.model_id_ = kManualAnnotationModel;
  if (description.prompt_profile_id_.empty()) {
    description.prompt_profile_id_ = kManualAnnotationIdentity;
  }
  if (description.rendition_kind_.empty()) description.rendition_kind_ = kManualAnnotationIdentity;
}

void FillManualRatingIdentity(AiRating& rating) {
  if (rating.task_id_.empty()) rating.task_id_ = kScoreTaskId;
  if (rating.provider_id_.empty()) rating.provider_id_ = kManualAnnotationIdentity;
  if (rating.model_id_.empty()) rating.model_id_ = kManualAnnotationModel;
  if (rating.prompt_profile_id_.empty()) rating.prompt_profile_id_ = kManualAnnotationIdentity;
  if (rating.rendition_kind_.empty()) rating.rendition_kind_ = kManualAnnotationIdentity;
  if (rating.rubric_id_.empty()) rating.rubric_id_ = kManualAnnotationIdentity;
  if (rating.rubric_version_.empty()) rating.rubric_version_ = kManualAnnotationIdentity;
}
}  // namespace

ImageController::ImageController(ProjectModule* project, LibraryModule* library,
                                 FolderController* folders, IUiStatusSink* status, QObject* parent)
    : QObject(parent), project_(project), library_(library), folders_(folders), status_(status) {}

ImageController::~ImageController() {
  if (mark_worker_.joinable()) {
    mark_worker_.join();
  }
}

void ImageController::BindCollaborators(StatsEngine* stats, ImportExportHandler* import_export,
                                        SemanticGenerationController* semantic,
                                        InteractionPolicyController*  policy,
                                        BackgroundTaskController*     background_tasks) {
  stats_            = stats;
  import_export_    = import_export;
  semantic_         = semantic;
  policy_           = policy;
  background_tasks_ = background_tasks;
}

void ImageController::BindMountScans(MountScanCoordinator* mount_scans) {
  mount_scans_ = mount_scans;
}

auto ImageController::SaveProjectSnapshot() -> bool {
  bool save_ok = true;
  try {
    if (!project_->handler().meta_path().empty()) {
      project_->handler().project()->SaveProject(project_->handler().meta_path());
    }
    QString ignored_error;
    if (!project_->handler().PackageCurrentProjectFiles(&ignored_error)) {
      save_ok = false;
    }
  } catch (...) {
    save_ok = false;
  }
  return save_ok;
}

auto ImageController::CollectDeleteTargets(const QVariantList& targetEntries) const
    -> std::vector<DeleteTarget> {
  std::vector<DeleteTarget> targets;
  targets.reserve(static_cast<size_t>(targetEntries.size()));

  std::unordered_set<sl_element_id_t> seen_element_ids;
  seen_element_ids.reserve(static_cast<size_t>(targetEntries.size()) * 2 + 1);

  for (const QVariant& row_var : targetEntries) {
    const QVariantMap row        = row_var.toMap();
    const auto        element_id = static_cast<sl_element_id_t>(row.value("elementId").toUInt());
    if (element_id == 0 || !seen_element_ids.insert(element_id).second) {
      continue;
    }

    DeleteTarget target;
    target.element_id_ = element_id;
    target.image_id_   = static_cast<image_id_t>(row.value("imageId").toUInt());
    target.folder_id_  = static_cast<sl_element_id_t>(row.value("folderId").toUInt());

    if (const auto* item = library_->FindAlbumItem(element_id); item) {
      if (target.image_id_ == 0) {
        target.image_id_ = item->image_id;
      }
      if (target.folder_id_ == 0) {
        target.folder_id_ = item->folder_id;
      }
      target.file_path_ = item->file_path_;
    }

    targets.push_back(target);
  }

  return targets;
}

auto ImageController::ResolveRatingTarget(uint elementId, uint imageId) const -> RatingTarget {
  RatingTarget target;
  target.element_id_ = static_cast<sl_element_id_t>(elementId);
  target.image_id_   = static_cast<image_id_t>(imageId);

  if (target.element_id_ != 0) {
    if (const auto* item = library_->FindAlbumItem(target.element_id_); item) {
      if (target.image_id_ == 0) {
        target.image_id_ = item->image_id;
      }
    }
  }

  return target;
}

auto ImageController::DeleteResultMap(const DeleteExecutionResult& result) -> QVariantMap {
  return QVariantMap{
      {QStringLiteral("success"), result.success_},
      {QStringLiteral("deletedCount"), result.deleted_count_},
      {QStringLiteral("failedCount"), result.failed_count_},
      {QStringLiteral("deletedElementIds"), ToVariantIdList(result.deleted_element_ids_)},
      {QStringLiteral("failedElementIds"), ToVariantIdList(result.failed_element_ids_)},
      {QStringLiteral("keptMountedElementIds"), ToVariantIdList(result.kept_mounted_element_ids_)},
      {QStringLiteral("lockedElementIds"), ToVariantIdList(result.locked_element_ids_)},
      {QStringLiteral("refusal"), result.refusal_.has_value()
                                      ? QString::fromLatin1(SleeveErrorName(*result.refusal_))
                                      : QString{}},
      {QStringLiteral("message"), result.message_}};
}

auto ImageController::StartDeleteImages(const QVariantList& targetEntries) -> QVariantMap {
  return StartDeleteBatch(targetEntries, std::nullopt);
}

auto ImageController::StartDeleteImagesInFolder(const QVariantList& targetEntries,
                                                sl_element_id_t     folder_id) -> QVariantMap {
  return StartDeleteBatch(targetEntries, folder_id);
}

auto ImageController::StartDeleteBatch(const QVariantList&            targetEntries,
                                       std::optional<sl_element_id_t> folder_id) -> QVariantMap {
  QVariantMap result{{QStringLiteral("started"), false}, {QStringLiteral("message"), QString{}}};
  auto        targets = CollectDeleteTargets(targetEntries);
  std::vector<sl_element_id_t> locked_ids;
  if (policy_) {
    // A photo that a running task locks stays; the other photos are deleted (#1135).
    std::optional<QString> lock_reason;
    std::erase_if(targets, [this, &locked_ids, &lock_reason](const DeleteTarget& target) {
      auto reason = policy_->DeleteImageRefusal(static_cast<quint64>(target.element_id_));
      if (!reason.has_value()) {
        return false;
      }
      locked_ids.push_back(target.element_id_);
      if (!lock_reason.has_value()) {
        lock_reason = std::move(reason);
      }
      return true;
    });
    if (targets.empty() && lock_reason.has_value()) {
      QString reason = *lock_reason;
      if (reason.isEmpty()) {
        reason = PL_TEXT("These images cannot be deleted right now.").Render();
      }
      if (status_) {
        status_->SetTaskState(PL_TEXT("%1", reason), 0, false);
      }
      result[QStringLiteral("message")] = reason;
      result[QStringLiteral("locked")]  = true;
      return result;
    }
  }
  QString refusal;
  auto    batch = PrepareDeleteBatch(targets, folder_id, &refusal);
  if (!batch.has_value()) {
    result[QStringLiteral("message")] = refusal;
    return result;
  }
  batch->locked_element_ids_ = std::move(locked_ids);

  const int target_count     = static_cast<int>(batch->targets_.size());
  delete_running_            = true;
  if (background_tasks_ != nullptr) {
    const QString          reason = PL_TEXT("Images are being deleted.").Render();
    BackgroundTaskSnapshot snapshot;
    snapshot.kind_             = BackgroundTaskKind::ImageDelete;
    snapshot.state_            = BackgroundTaskState::Running;
    snapshot.detail_           = PL_TEXT("%1 images", target_count).Render();
    snapshot.progress_percent_ = -1;
    snapshot.cancelable_       = false;
    snapshot.shutdown_policy_  = BackgroundTaskShutdownPolicy::WaitForFinish;
    if (batch->delete_from_library_) {
      snapshot.title_ = PL_TEXT("Deleting images").Render();
    } else {
      snapshot.title_ = PL_TEXT("Removing images from album").Render();
    }
    snapshot.locks_ = {
        {InteractionCapability::DeleteImages, 0, reason},
        {InteractionCapability::CloseProject, 0, reason},
    };
    for (const auto& target : batch->targets_) {
      const auto element_id = static_cast<quint64>(target.element_id_);
      snapshot.affected_targets_.push_back(element_id);
      snapshot.locks_.push_back({InteractionCapability::EditImageRating, element_id, reason});
      snapshot.locks_.push_back({InteractionCapability::EditImageDescription, element_id, reason});
      snapshot.locks_.push_back({InteractionCapability::EditImageRatingReason, element_id, reason});
      snapshot.locks_.push_back({InteractionCapability::EditImageMarks, element_id, reason});
    }
    delete_task_id_ = background_tasks_->RegisterTask(snapshot);
  }
  QVariantList target_ids;
  target_ids.reserve(target_count);
  for (const auto& target : batch->targets_) {
    target_ids.push_back(static_cast<uint>(target.element_id_));
  }
  emit DeleteImagesStarting(target_ids);
  status_->SetTaskState(batch->delete_from_library_
                            ? PL_TEXT("Deleting %1 image(s)...", target_count)
                            : PL_TEXT("Removing %1 image(s) from album...", target_count),
                        0, false);

  QPointer<ImageController> self(this);
  auto                      job          = MakeDeleteJob(*batch);
  auto                      shared_batch = std::make_shared<DeleteBatch>(std::move(*batch));
  // #1016: no scan batch writes the project while the delete runs. The worker starts when the
  // running scan has completed its batch.
  delete_scan_hold_ = mount_scans_ != nullptr ? mount_scans_->Hold() : MountScanHold{};
  delete_scan_hold_.WhenReady([self, job = std::move(job), shared_batch]() {
    std::thread([self, job, shared_batch]() {
      auto outcome = std::make_shared<DeleteBatchOutcome>(job());
      FinishDeleteOnUiThread(self, shared_batch, outcome);
    }).detach();
  });

  result[QStringLiteral("started")] = true;
  result[QStringLiteral("taskId")]  = delete_task_id_;
  return result;
}

void ImageController::FinishDeleteOnUiThread(const QPointer<ImageController>&           self,
                                             const std::shared_ptr<DeleteBatch>&        batch,
                                             const std::shared_ptr<DeleteBatchOutcome>& outcome) {
  QMetaObject::invokeMethod(
      self.data(),
      [self, outcome, batch]() {
        if (!self) {
          return;
        }
        const QVariantMap result = DeleteResultMap(self->FinishDeleteBatch(*batch, *outcome));
        // The delete is stored and saved; the held scans start again.
        self->delete_scan_hold_.Release();
        if (self->background_tasks_ != nullptr && !self->delete_task_id_.isEmpty()) {
          self->background_tasks_->FinishTask(self->delete_task_id_,
                                              result.value(QStringLiteral("success")).toBool()
                                                  ? BackgroundTaskState::Succeeded
                                                  : BackgroundTaskState::Failed,
                                              result.value(QStringLiteral("message")).toString());
          self->delete_task_id_.clear();
        }
        self->delete_running_ = false;
        emit self->DeleteImagesFinished(result);
      },
      Qt::QueuedConnection);
}

auto ImageController::AddImagesToFolder(const QVariantList& targetEntries, uint targetFolderId)
    -> QVariantMap {
  QVariantMap result{{"success", false},
                     {"addedCount", 0},
                     {"failedCount", 0},
                     {"addedElementIds", QVariantList{}},
                     {"failedElementIds", QVariantList{}},
                     {"message", QString{}}};
  if (const QString refusal = UserStateChangeRefusal(policy_); !refusal.isEmpty()) {
    result["message"] = refusal;
    return result;
  }
  const auto target_folder_id = folders_->FolderElementIdForUiId(targetFolderId);
  if (!target_folder_id.has_value() || target_folder_id.value() == 0) {
    const auto msg    = PL_TEXT("Select an album folder.");
    result["message"] = msg.Render();
    return result;
  }
  return LinkImagesToFolder(targetEntries, target_folder_id.value());
}

auto ImageController::LinkImagesToFolder(const QVariantList& targetEntries,
                                         sl_element_id_t     folder_id) -> QVariantMap {
  QVariantMap result{{"success", false},
                     {"addedCount", 0},
                     {"failedCount", 0},
                     {"addedElementIds", QVariantList{}},
                     {"failedElementIds", QVariantList{}},
                     {"alreadyLinkedElementIds", QVariantList{}},
                     {"refusal", QString{}},
                     {"message", QString{}}};
  auto&       ph = project_->handler();
  if (ph.project_loading()) {
    const auto msg    = PL_TEXT("Project is loading. Please wait.");
    result["message"] = msg.Render();
    return result;
  }
  if (!ph.project()) {
    const auto msg    = PL_TEXT("No project is loaded.");
    result["message"] = msg.Render();
    return result;
  }

  const auto targets = CollectDeleteTargets(targetEntries);
  if (targets.empty()) {
    const auto msg    = PL_TEXT("No valid images selected.");
    result["message"] = msg.Render();
    return result;
  }

  const std::optional<sl_element_id_t> target_folder_id = folder_id;
  if (folder_id == kLibraryRootFolderId) {
    const auto msg    = PL_TEXT("Select an album folder.");
    result["message"] = msg.Render();
    return result;
  }

  auto browse = ph.project()->GetAlbumBrowseService();
  if (!browse) {
    const auto msg    = PL_TEXT("Image service is unavailable.");
    result["message"] = msg.Render();
    return result;
  }

  std::vector<sl_element_id_t> ids;
  ids.reserve(targets.size());
  for (const auto& target : targets) {
    if (target.element_id_ != 0) {
      ids.push_back(target.element_id_);
    }
  }

  const auto link_result = browse->LinkFilesToFolder(ids, target_folder_id.value());

  std::vector<sl_element_id_t> added_ids;
  added_ids.reserve(link_result.deleted_files_.size());
  for (const auto& file : link_result.deleted_files_) {
    added_ids.push_back(file.element_id_);
  }

  bool save_ok = true;
  if (!added_ids.empty()) {
    try {
      if (!ph.meta_path().empty()) {
        ph.project()->SaveProject(ph.meta_path());
      }
      QString ignored_error;
      if (!ph.PackageCurrentProjectFiles(&ignored_error)) {
        save_ok = false;
      }
    } catch (...) {
      save_ok = false;
    }
  }

  if (!added_ids.empty()) {
    folders_->RefreshImageCounts();
  }
  if (folders_->CurrentFolderElementId() == target_folder_id) {
    // The shown album gained photos; the query is the same.
    library_->RequestLibraryContentRefresh();
  }

  const int added_count  = static_cast<int>(added_ids.size());
  const int failed_count = static_cast<int>(link_result.failed_element_ids_.size());
  auto      msg          = i18n::LocalizedText{};
  if (added_count == 0 && link_result.refusal_.has_value()) {
    msg = SleeveRefusalText(*link_result.refusal_);
  } else if (added_count == 0 && failed_count == 0 &&
             !link_result.already_linked_element_ids_.empty()) {
    msg = PL_TEXT("The album already holds these images.");
  } else if (added_count == 0) {
    msg = PL_TEXT("No images were added.");
  } else if (failed_count == 0) {
    msg = PL_TEXT("Added %1 image(s) to album.", added_count);
  } else {
    msg = PL_TEXT("Added %1 image(s); %2 failed.", added_count, failed_count);
  }
  if (!save_ok) {
    msg = PL_TEXT("%1 Project state save failed.", msg.Render());
  }

  status_->SetServiceMessage(msg);
  status_->SetTaskState(msg, added_count > 0 ? 100 : 0, false);
  if (added_count > 0) {
    status_->ScheduleIdleTaskStateReset(1200);
  }

  result["success"]          = added_count > 0;
  result["addedCount"]       = added_count;
  result["failedCount"]      = failed_count;
  result["addedElementIds"]  = ToVariantIdList(added_ids);
  result["failedElementIds"] = ToVariantIdList(link_result.failed_element_ids_);
  result["alreadyLinkedElementIds"] = ToVariantIdList(link_result.already_linked_element_ids_);
  result["refusal"]          = link_result.refusal_.has_value()
                                   ? QString::fromLatin1(SleeveErrorName(*link_result.refusal_))
                                   : QString{};
  result["message"]          = msg.Render();
  return result;
}

auto ImageController::PrepareDeleteBatch(const std::vector<DeleteTarget>& targets,
                                         std::optional<sl_element_id_t>   scope_folder_id,
                                         QString* refusal) -> std::optional<DeleteBatch> {
  const auto refuse = [this,
                       refusal](const i18n::LocalizedText& msg) -> std::optional<DeleteBatch> {
    status_->SetTaskState(msg, 0, false);
    *refusal = msg.Render();
    return std::nullopt;
  };

  auto& ph = project_->handler();
  if (ph.project_loading()) {
    return refuse(PL_TEXT("Project is loading. Please wait."));
  }
  if (!ph.project()) {
    return refuse(PL_TEXT("No project is loaded."));
  }
  if (delete_running_) {
    return refuse(PL_TEXT("Images are being deleted."));
  }

  auto* ie = import_export_;
  if (ie && ie->current_import_job() && !ie->current_import_job()->IsCancelationAcked()) {
    return refuse(PL_TEXT("Cannot delete images while import is running."));
  }
  if (ie && ie->export_inflight()) {
    return refuse(PL_TEXT("Cannot delete images while export is running."));
  }

  if (targets.empty()) {
    return refuse(PL_TEXT("No valid images selected for deletion."));
  }

  const auto folder_id =
      scope_folder_id.has_value() ? scope_folder_id : folders_->CurrentFolderElementId();
  if (!folder_id.has_value()) {
    return refuse(PL_TEXT("Folder scope is unavailable."));
  }
  if (!ph.project()->GetAlbumBrowseService()) {
    return refuse(PL_TEXT("Image service is unavailable."));
  }

  DeleteBatch batch;
  batch.folder_id_           = folder_id.value();
  batch.delete_from_library_ = folder_id.value() == 0;
  batch.targets_             = targets;
  for (auto& target : batch.targets_) {
    if (target.image_id_ == 0 || target.file_path_.empty()) {
      if (const auto* item = library_->FindAlbumItem(target.element_id_); item) {
        if (target.image_id_ == 0) {
          target.image_id_ = item->image_id;
        }
        if (target.file_path_.empty()) {
          target.file_path_ = item->file_path_;
        }
        if (target.folder_id_ == 0) {
          target.folder_id_ = item->folder_id;
        }
      }
    }
  }
  return batch;
}

auto ImageController::MakeDeleteJob(DeleteBatch batch) const
    -> std::function<DeleteBatchOutcome()> {
  const auto& ph   = project_->handler();
  const auto& proj = ph.project();
  return [batch = std::move(batch), browse = proj->GetAlbumBrowseService(),
          image_pool = proj->GetImagePoolService(), export_svc = ph.export_service(),
          pipeline_svc = ph.pipeline_service(), save_job = ph.MakeSaveAndPackageJob()]() {
    DeleteBatchOutcome           outcome;

    std::vector<sl_element_id_t> delete_element_ids;
    delete_element_ids.reserve(batch.targets_.size());
    for (const auto& target : batch.targets_) {
      if (target.element_id_ != 0) {
        delete_element_ids.push_back(target.element_id_);
      }
    }
    try {
      const auto delete_result =
          browse->DeleteFilesInFolderByElementIds(batch.folder_id_, delete_element_ids);
      outcome.refusal_                  = delete_result.refusal_;
      outcome.kept_mounted_element_ids_ = delete_result.kept_mounted_element_ids_;
      outcome.deleted_element_ids_.reserve(delete_result.deleted_files_.size());
      for (const auto& file : delete_result.deleted_files_) {
        outcome.deleted_element_ids_.push_back(file.element_id_);
      }
    } catch (...) {
      // Nothing was deleted: every target counts as failed.
      outcome.deleted_element_ids_.clear();
      return outcome;
    }
    if (outcome.deleted_element_ids_.empty()) {
      return outcome;
    }

    // A file removed from an album stays in the project, with its pipeline and image.
    std::vector<sl_element_id_t> cleanup_element_ids;
    std::vector<image_id_t>      cleanup_image_ids;
    if (batch.delete_from_library_) {
      const std::unordered_set<sl_element_id_t> deleted_id_set(outcome.deleted_element_ids_.begin(),
                                                               outcome.deleted_element_ids_.end());
      for (const auto& target : batch.targets_) {
        if (!deleted_id_set.contains(target.element_id_)) {
          continue;
        }
        cleanup_element_ids.push_back(target.element_id_);
        if (target.image_id_ != 0) {
          cleanup_image_ids.push_back(target.image_id_);
        }
      }
    }

    if (!cleanup_element_ids.empty() && export_svc) {
      try {
        export_svc->RemoveExportTasks(cleanup_element_ids);
      } catch (...) {
      }
    }
    if (!cleanup_element_ids.empty() && pipeline_svc) {
      try {
        pipeline_svc->DeletePipelines(cleanup_element_ids);
      } catch (...) {
      }
    }
    if (!cleanup_image_ids.empty() && image_pool) {
      try {
        image_pool->RemoveBatch(cleanup_image_ids);
        image_pool->SyncWithStorage();
      } catch (...) {
        outcome.save_ok_ = false;
      }
    }

    QString ignored_error;
    if (!save_job(&ignored_error)) {
      outcome.save_ok_ = false;
    }
    return outcome;
  };
}

auto ImageController::FinishDeleteBatch(const DeleteBatch& batch, const DeleteBatchOutcome& outcome)
    -> DeleteExecutionResult {
  const std::unordered_set<sl_element_id_t> deleted_id_set(outcome.deleted_element_ids_.begin(),
                                                           outcome.deleted_element_ids_.end());
  const std::unordered_set<sl_element_id_t> kept_id_set(outcome.kept_mounted_element_ids_.begin(),
                                                        outcome.kept_mounted_element_ids_.end());
  std::vector<sl_element_id_t>              failed_ids;
  for (const auto& target : batch.targets_) {
    if (target.element_id_ == 0 || kept_id_set.contains(target.element_id_)) {
      continue;
    }
    if (!deleted_id_set.contains(target.element_id_)) {
      failed_ids.push_back(target.element_id_);
      continue;
    }
    if (batch.delete_from_library_) {
      try {
        library_->thumbs().RemoveThumbnailState(target.element_id_, target.image_id_);
      } catch (...) {
      }
    }
  }

  if (!outcome.deleted_element_ids_.empty()) {
    library_->selection()->Prune(outcome.deleted_element_ids_);
    library_->RequestLibraryContentRefresh();
    folders_->RefreshImageCounts();
  }

  const bool delete_from_library = batch.delete_from_library_;
  const int  deleted_count       = static_cast<int>(outcome.deleted_element_ids_.size());
  const int  failed_count        = static_cast<int>(failed_ids.size());
  const int  kept_count          = static_cast<int>(kept_id_set.size());

  auto       msg                 = i18n::LocalizedText{};
  if (deleted_count == 0 && outcome.refusal_.has_value()) {
    msg = SleeveRefusalText(*outcome.refusal_);
  } else if (deleted_count == 0 && kept_count > 0) {
    msg = SleeveRefusalText(SleeveError::kMountedPhotoIsPresent);
  } else if (deleted_count == 0) {
    msg = delete_from_library ? PL_TEXT("No images were deleted.")
                              : PL_TEXT("No images were removed from this album.");
  } else if (failed_count == 0) {
    msg = delete_from_library ? PL_TEXT("Deleted %1 image(s).", deleted_count)
                              : PL_TEXT("Removed %1 image(s) from album.", deleted_count);
  } else {
    msg = delete_from_library
              ? PL_TEXT("Deleted %1 image(s); %2 failed.", deleted_count, failed_count)
              : PL_TEXT("Removed %1 image(s); %2 failed.", deleted_count, failed_count);
  }
  // The photos that the delete skipped (#1135).
  if (deleted_count > 0 && kept_count > 0) {
    msg = PL_TEXT("%1 %2 mounted photo(s) stay in the library.", msg.Render(), kept_count);
  }
  if (deleted_count > 0 && !batch.locked_element_ids_.empty()) {
    msg = PL_TEXT("%1 %2 image(s) were skipped while a task changes them.", msg.Render(),
                  static_cast<int>(batch.locked_element_ids_.size()));
  }
  if (!outcome.save_ok_) {
    msg = PL_TEXT("%1 Project state save failed.", msg.Render());
  }

  status_->SetServiceMessage(msg);
  status_->SetTaskState(msg, deleted_count > 0 ? 100 : 0, false);
  if (deleted_count > 0) {
    status_->ScheduleIdleTaskStateReset(1500);
  }

  DeleteExecutionResult result;
  result.success_                  = deleted_count > 0;
  result.deleted_count_            = deleted_count;
  result.failed_count_             = failed_count;
  result.deleted_element_ids_      = outcome.deleted_element_ids_;
  result.failed_element_ids_       = std::move(failed_ids);
  result.kept_mounted_element_ids_ = outcome.kept_mounted_element_ids_;
  result.locked_element_ids_       = batch.locked_element_ids_;
  result.refusal_                  = outcome.refusal_;
  result.message_                  = msg.Render();
  return result;
}

auto ImageController::DeleteTargets(const std::vector<DeleteTarget>& targets)
    -> DeleteExecutionResult {
  // #1016: this delete runs on the calling thread, so it cannot wait for a scan worker. No scan
  // starts during the call: the scans start on this thread.
  if (mount_scans_ != nullptr && mount_scans_->HasWorker()) {
    DeleteExecutionResult result;
    result.message_ = PL_TEXT("A mounted folder is being scanned. Please try again.").Render();
    status_->SetTaskState(PL_TEXT("A mounted folder is being scanned. Please try again."), 0,
                          false);
    return result;
  }
  QString refusal;
  auto    batch = PrepareDeleteBatch(targets, std::nullopt, &refusal);
  if (!batch.has_value()) {
    DeleteExecutionResult result;
    result.message_ = refusal;
    return result;
  }
  const DeleteBatchOutcome outcome = MakeDeleteJob(*batch)();
  return FinishDeleteBatch(*batch, outcome);
}

auto ImageController::GetImageDetails(uint elementId, uint imageId) -> QVariantMap {
  QVariantMap result{{"success", false},          {"message", QString{}},
                     {"title", QString{}},        {"subtitle", QString{}},
                     {"semanticTags", QString{}}, {"rows", QVariantList{}}};

  auto&       ph = project_->handler();
  if (ph.project_loading()) {
    const auto msg = PL_TEXT("Project is loading. Please wait.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
  if (!ph.project()) {
    const auto msg = PL_TEXT("No project is loaded.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  image_id_t  resolved_image_id   = static_cast<image_id_t>(imageId);
  const auto  resolved_element_id = static_cast<sl_element_id_t>(elementId);
  const auto* item =
      resolved_element_id != 0 ? library_->FindAlbumItem(resolved_element_id) : nullptr;
  const auto resolved_file_id =
      item != nullptr && item->file_id != 0 ? item->file_id : resolved_element_id;
  if (resolved_image_id == 0 && item) {
    resolved_image_id = item->image_id;
  }
  if (resolved_image_id == 0) {
    const auto msg = PL_TEXT("No valid image was selected.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  auto image_pool = ph.project()->GetImagePoolService();
  if (!image_pool) {
    const auto msg = PL_TEXT("Image service is unavailable.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  try {
    const QString semantic_tags =
        resolved_file_id != 0
            ? (semantic_ ? semantic_->LabelDisplayText(resolved_file_id) : QString{})
            : QString{};
    return image_pool->Read<QVariantMap>(
        resolved_image_id, [item, semantic_tags](const std::shared_ptr<Image>& image) {
          return BuildDetailsResult(item, image, semantic_tags);
        });
  } catch (const std::exception&) {
    const auto msg = PL_TEXT("Failed to load image details.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  } catch (...) {
    const auto msg = PL_TEXT("Failed to load image details.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
}

auto ImageController::GetFocusedImageInspection(uint elementId, uint imageId) -> QVariantMap {
  QVariantMap result{{"success", false},          {"message", QString{}},
                     {"elementId", elementId},    {"imageId", imageId},
                     {"title", QString{}},        {"subtitle", QString{}},
                     {"semanticTags", QString{}}, {"rating", 0},
                     {"description", QString{}},  {"ratingReason", QString{}},
                     {"tiles", QVariantList{}}};

  auto&       ph = project_->handler();
  if (ph.project_loading()) {
    const auto msg = PL_TEXT("Project is loading. Please wait.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
  if (!ph.project()) {
    const auto msg = PL_TEXT("No project is loaded.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  image_id_t  resolved_image_id   = static_cast<image_id_t>(imageId);
  const auto  resolved_element_id = static_cast<sl_element_id_t>(elementId);
  const auto* item =
      resolved_element_id != 0 ? library_->FindAlbumItem(resolved_element_id) : nullptr;
  const auto resolved_file_id =
      item != nullptr && item->file_id != 0 ? item->file_id : resolved_element_id;
  if (resolved_image_id == 0 && item) {
    resolved_image_id = item->image_id;
  }
  if (resolved_image_id == 0 || resolved_file_id == 0) {
    const auto msg = PL_TEXT("No valid image was selected.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  auto project     = ph.project();
  auto image_pool  = project->GetImagePoolService();
  auto storage_svc = project->GetStorage();
  if (!image_pool || !storage_svc) {
    const auto msg = PL_TEXT("Image service is unavailable.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  try {
    auto&                              ai            = storage_svc->GetAiStore();
    const std::optional<AiDescription> description   = ai.GetActiveUnderstanding(resolved_file_id);
    const std::optional<AiRating>      rating_reason = ai.GetActiveRating(resolved_file_id);
    const QString                      semantic_tags =
        semantic_ ? semantic_->LabelDisplayText(resolved_file_id) : QString{};
    return image_pool->Read<QVariantMap>(
        resolved_image_id, [item, resolved_file_id, resolved_image_id, semantic_tags, description,
                            rating_reason](const std::shared_ptr<Image>& image) {
          return BuildInspectionResult(item, image, resolved_file_id, resolved_image_id,
                                       semantic_tags, description, rating_reason);
        });
  } catch (const std::exception&) {
    const auto msg = PL_TEXT("Failed to load image details.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  } catch (...) {
    const auto msg = PL_TEXT("Failed to load image details.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
}

auto ImageController::GetImageRating(uint elementId, uint imageId) -> QVariantMap {
  QVariantMap result{{"success", false}, {"message", QString{}}, {"rating", 0}};

  auto&       ph = project_->handler();
  if (ph.project_loading()) {
    const auto msg    = PL_TEXT("Project is loading. Please wait.");
    result["message"] = msg.Render();
    return result;
  }
  if (!ph.project()) {
    const auto msg    = PL_TEXT("No project is loaded.");
    result["message"] = msg.Render();
    return result;
  }

  const RatingTarget target = ResolveRatingTarget(elementId, imageId);
  if (target.image_id_ == 0) {
    const auto msg    = PL_TEXT("No valid image was selected.");
    result["message"] = msg.Render();
    return result;
  }

  auto image_pool = ph.project()->GetImagePoolService();
  if (!image_pool) {
    const auto msg    = PL_TEXT("Image service is unavailable.");
    result["message"] = msg.Render();
    return result;
  }

  try {
    const int rating =
        image_pool->Read<int>(target.image_id_, [](const std::shared_ptr<Image>& image) -> int {
          if (!image) {
            return 0;
          }
          if (image->has_exif_display_.load()) {
            return ExifDisplayMetaData::NormalizeRating(image->exif_display_.rating_);
          }
          if (image->has_exif_json_.load()) {
            ExifDisplayMetaData metadata;
            metadata.FromJson(image->exif_json_);
            return ExifDisplayMetaData::NormalizeRating(metadata.rating_);
          }
          return 0;
        });
    result["success"] = true;
    result["rating"]  = rating;
    return result;
  } catch (...) {
    const auto msg    = PL_TEXT("Failed to load image rating.");
    result["message"] = msg.Render();
    return result;
  }
}

auto ImageController::SetImageRating(uint elementId, uint imageId, int rating) -> QVariantMap {
  QVariantMap result{{"success", false}, {"message", QString{}}, {"rating", 0}};

  if (rating < ExifDisplayMetaData::kMinRating || rating > ExifDisplayMetaData::kMaxRating) {
    const auto msg    = PL_TEXT("Rating must be between 0 and 5.");
    result["message"] = msg.Render();
    return result;
  }

  auto& ph = project_->handler();
  if (ph.project_loading()) {
    const auto msg = PL_TEXT("Project is loading. Please wait.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
  if (!ph.project()) {
    const auto msg = PL_TEXT("No project is loaded.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  const RatingTarget target = ResolveRatingTarget(elementId, imageId);
  if (target.image_id_ == 0) {
    const auto msg = PL_TEXT("No valid image was selected.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  auto proj       = ph.project();
  auto image_pool = proj->GetImagePoolService();
  if (!image_pool) {
    const auto msg = PL_TEXT("Image service is unavailable.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  try {
    image_pool->Write_NoSync<void>(target.image_id_, [rating](const std::shared_ptr<Image>& image) {
      if (!image) {
        return;
      }
      ExifDisplayMetaData metadata;
      if (image->has_exif_display_.load()) {
        metadata = image->exif_display_;
      } else if (image->has_exif_json_.load()) {
        metadata.FromJson(image->exif_json_);
      }
      metadata.rating_ = ExifDisplayMetaData::NormalizeRating(rating);
      image->SetExifDisplayMetaData(std::move(metadata));
    });

    const auto sync_status = image_pool->SyncWithStorage();
    const auto failed_it =
        std::find_if(sync_status.failed_images_.begin(), sync_status.failed_images_.end(),
                     [target](const ImagePoolSyncErrorResult& error) {
                       return error.image_id_ == target.image_id_;
                     });
    if (failed_it != sync_status.failed_images_.end()) {
      const auto msg = PL_TEXT("Failed to save image rating.");
      status_->SetTaskState(msg, 0, false);
      result["message"] = msg.Render();
      return result;
    }

    for (auto& item : library_->view_state().all_images_) {
      if ((target.element_id_ != 0 && item.element_id == target.element_id_) ||
          (target.element_id_ == 0 && item.image_id == target.image_id_)) {
        item.rating = rating;
      }
    }
    library_->model().updateRating(target.element_id_, target.image_id_, rating);
    library_->NoteRatingsChanged();

    bool save_ok = true;
    try {
      if (!ph.meta_path().empty()) {
        proj->SaveProject(ph.meta_path());
      }
      QString ignored_error;
      if (!ph.PackageCurrentProjectFiles(&ignored_error)) {
        save_ok = false;
      }
    } catch (...) {
      save_ok = false;
    }

    auto msg = rating == 0 ? PL_TEXT("Image rating cleared.")
                           : PL_TEXT("Image rating set to %1/5.", rating);
    if (!save_ok) {
      msg = PL_TEXT("%1 Project state save failed.", msg.Render());
    }
    status_->SetServiceMessage(msg);
    status_->SetTaskState(msg, save_ok ? 100 : 0, false);
    if (save_ok) {
      status_->ScheduleIdleTaskStateReset(1200);
    }

    result["success"] = true;
    result["rating"]  = rating;
    result["message"] = msg.Render();
    return result;
  } catch (...) {
    const auto msg = PL_TEXT("Failed to save image rating.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
}

auto ImageController::PrepareRatingBatch(const QVariantList& targetEntries, int rating,
                                         QVariantMap* error_result)
    -> std::optional<RatingBatch> {
  auto fail = [&](const QString& message, bool show_status) -> std::optional<RatingBatch> {
    if (show_status) {
      status_->SetTaskState(PL_TEXT("%1", message), 0, false);
    }
    error_result->insert("message", message);
    return std::nullopt;
  };

  if (rating < ExifDisplayMetaData::kMinRating || rating > ExifDisplayMetaData::kMaxRating) {
    return fail(PL_TEXT("Rating must be between 0 and 5.").Render(), false);
  }

  // An AI scoring run, or a rating batch that is still saving, holds EditImageRating
  // locks. A batch that touches any locked image is refused as a whole, like a batch
  // delete.
  if (policy_) {
    const QVariantMap policy = policy_->EvaluateEditImageRatings(targetEntries);
    if (!policy.value(QStringLiteral("allowed")).toBool()) {
      QString reason = policy.value(QStringLiteral("reason")).toString();
      if (reason.isEmpty()) {
        reason = PL_TEXT("These images cannot be rated right now.").Render();
      }
      return fail(reason, true);
    }
  }

  auto& ph = project_->handler();
  if (ph.project_loading()) {
    return fail(PL_TEXT("Project is loading. Please wait.").Render(), true);
  }
  if (!ph.project()) {
    return fail(PL_TEXT("No project is loaded.").Render(), true);
  }
  if (!ph.project()->GetImagePoolService()) {
    return fail(PL_TEXT("Image service is unavailable.").Render(), true);
  }

  RatingBatch batch;
  batch.rating_  = rating;
  batch.targets_ = ResolveBatchTargets(targetEntries, &batch.unresolved_element_ids_);
  if (batch.targets_.empty()) {
    return fail(PL_TEXT("No valid image was selected.").Render(), true);
  }
  return batch;
}

auto ImageController::ResolveBatchTargets(const QVariantList&           targetEntries,
                                          std::vector<sl_element_id_t>* unresolved_element_ids)
    const -> std::vector<RatingTarget> {
  std::vector<RatingTarget>      targets;
  std::unordered_set<image_id_t> seen_image_ids;
  targets.reserve(static_cast<size_t>(targetEntries.size()));
  seen_image_ids.reserve(static_cast<size_t>(targetEntries.size()) * 2 + 1);
  for (const QVariant& row_var : targetEntries) {
    const QVariantMap  row    = row_var.toMap();
    const RatingTarget target = ResolveRatingTarget(row.value("elementId").toUInt(),
                                                    row.value("imageId").toUInt());
    if (target.image_id_ == 0) {
      if (target.element_id_ != 0) {
        unresolved_element_ids->push_back(target.element_id_);
      }
      continue;
    }
    if (seen_image_ids.insert(target.image_id_).second) {
      targets.push_back(target);
    }
  }
  return targets;
}

auto ImageController::SetViewRatings(const std::vector<RatingTarget>& targets,
                                     const std::vector<int>& ratings) -> std::vector<int> {
  std::vector<int>                                previous(targets.size(), -1);
  std::unordered_map<sl_element_id_t, size_t>     index_by_element;
  std::unordered_map<image_id_t, size_t>          index_by_image;
  for (size_t i = 0; i < targets.size(); ++i) {
    if (targets[i].element_id_ != 0) {
      index_by_element.emplace(targets[i].element_id_, i);
    } else {
      index_by_image.emplace(targets[i].image_id_, i);
    }
  }

  // One pass over the view state for the whole batch.
  for (auto& item : library_->view_state().all_images_) {
    auto index_it = index_by_element.find(item.element_id);
    if (index_it == index_by_element.end()) {
      index_it = index_by_image.find(item.image_id);
      if (index_it == index_by_image.end()) {
        continue;
      }
    }
    const size_t index = index_it->second;
    if (previous[index] < 0) {
      previous[index] = item.rating;
    }
    item.rating = ratings[index];
  }
  for (size_t i = 0; i < targets.size(); ++i) {
    library_->model().updateRating(targets[i].element_id_, targets[i].image_id_, ratings[i]);
  }
  return previous;
}

auto ImageController::PersistRatingBatch(const std::shared_ptr<ProjectService>& project,
                                         const RatingBatch&                     batch,
                                         const std::function<bool(QString*)>&   save_job)
    -> RatingBatchOutcome {
  RatingBatchOutcome outcome;
  outcome.rated_.assign(batch.targets_.size(), false);
  auto image_pool = project ? project->GetImagePoolService() : nullptr;
  if (!image_pool) {
    return outcome;
  }

  const int rating = batch.rating_;
  try {
    // Mark every image MODIFIED in memory first. The single SyncWithStorage below
    // writes all of them in one batched UpdateImages transaction.
    for (size_t i = 0; i < batch.targets_.size(); ++i) {
      try {
        image_pool->Write_NoSync<void>(
            batch.targets_[i].image_id_, [rating](const std::shared_ptr<Image>& image) {
              if (!image) {
                return;
              }
              ExifDisplayMetaData metadata;
              if (image->has_exif_display_.load()) {
                metadata = image->exif_display_;
              } else if (image->has_exif_json_.load()) {
                metadata.FromJson(image->exif_json_);
              }
              metadata.rating_ = ExifDisplayMetaData::NormalizeRating(rating);
              image->SetExifDisplayMetaData(std::move(metadata));
            });
        outcome.rated_[i] = true;
      } catch (...) {
      }
    }

    const auto sync_status = image_pool->SyncWithStorage();
    if (!sync_status.failed_images_.empty()) {
      std::unordered_set<image_id_t> sync_failed_image_ids;
      for (const auto& error : sync_status.failed_images_) {
        sync_failed_image_ids.insert(error.image_id_);
      }
      for (size_t i = 0; i < batch.targets_.size(); ++i) {
        if (sync_failed_image_ids.count(batch.targets_[i].image_id_) > 0) {
          outcome.rated_[i] = false;
        }
      }
    }
  } catch (...) {
    outcome.rated_.assign(batch.targets_.size(), false);
    return outcome;
  }

  if (std::find(outcome.rated_.begin(), outcome.rated_.end(), true) != outcome.rated_.end()) {
    QString ignored_error;
    outcome.save_ok_ = save_job ? save_job(&ignored_error) : true;
  }
  return outcome;
}

auto ImageController::FinishRatingBatch(const RatingBatch&        batch,
                                        const RatingBatchOutcome& outcome) -> QVariantMap {
  std::vector<sl_element_id_t> rated_ids;
  std::vector<sl_element_id_t> failed_ids = batch.unresolved_element_ids_;
  std::vector<RatingTarget>    revert_targets;
  std::vector<int>             revert_ratings;
  for (size_t i = 0; i < batch.targets_.size(); ++i) {
    const auto& target = batch.targets_[i];
    if (outcome.rated_[i]) {
      rated_ids.push_back(target.element_id_);
      continue;
    }
    failed_ids.push_back(target.element_id_);
    if (i < batch.previous_view_ratings_.size() && batch.previous_view_ratings_[i] >= 0) {
      revert_targets.push_back(target);
      revert_ratings.push_back(batch.previous_view_ratings_[i]);
    }
  }
  // The view already shows the new rating. Put the old one back where the write failed.
  if (!revert_targets.empty()) {
    (void)SetViewRatings(revert_targets, revert_ratings);
  }

  QVariantMap result{{"success", false},
                     {"rating", batch.rating_},
                     {"ratedCount", static_cast<int>(rated_ids.size())},
                     {"failedCount", static_cast<int>(failed_ids.size())},
                     {"ratedElementIds", ToVariantIdList(rated_ids)},
                     {"failedElementIds", ToVariantIdList(failed_ids)}};

  if (rated_ids.empty()) {
    // The marks control showed the change; read the stored ratings again.
    library_->ScheduleSelectionMarksRead();
    const auto msg = PL_TEXT("Failed to save image rating.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  library_->NoteRatingsChanged();

  const int count = static_cast<int>(rated_ids.size());
  auto      msg   = batch.rating_ == 0
                        ? PL_TEXT("Rating cleared for %1 images.", count)
                        : PL_TEXT("Rating set to %1/5 for %2 images.", batch.rating_, count);
  if (!failed_ids.empty()) {
    msg = PL_TEXT("%1 %2 images failed.", msg.Render(), static_cast<int>(failed_ids.size()));
  }
  if (!outcome.save_ok_) {
    msg = PL_TEXT("%1 Project state save failed.", msg.Render());
  }
  status_->SetServiceMessage(msg);
  status_->SetTaskState(msg, outcome.save_ok_ ? 100 : 0, false);
  if (outcome.save_ok_) {
    status_->ScheduleIdleTaskStateReset(1200);
  }

  result["success"] = true;
  result["message"] = msg.Render();
  return result;
}

auto ImageController::SetImageRatings(const QVariantList& targetEntries, int rating)
    -> QVariantMap {
  QVariantMap error_result{{"success", false}, {"message", QString{}}, {"rating", 0},
                           {"ratedCount", 0},  {"failedCount", 0}};
  auto        batch = PrepareRatingBatch(targetEntries, rating, &error_result);
  if (!batch.has_value()) {
    return error_result;
  }
  batch->previous_view_ratings_ =
      SetViewRatings(batch->targets_, std::vector<int>(batch->targets_.size(), rating));
  library_->selection_marks()->ApplyRating(TargetElementIds(batch->targets_), rating);
  const auto& ph      = project_->handler();
  const auto  outcome = PersistRatingBatch(ph.project(), *batch, ph.MakeSaveAndPackageJob());
  return FinishRatingBatch(*batch, outcome);
}

auto ImageController::StartSetImageRatings(const QVariantList& targetEntries, int rating)
    -> QVariantMap {
  QVariantMap result{{"started", false}, {"message", QString{}}};
  if (rating_batch_running_) {
    result["message"] = PL_TEXT("Ratings are still being saved.").Render();
    return result;
  }
  auto batch = PrepareRatingBatch(targetEntries, rating, &result);
  if (!batch.has_value()) {
    return result;
  }

  // The library shows the new stars right away; FinishRatingBatch puts back the old
  // rating of any image whose write fails.
  batch->previous_view_ratings_ =
      SetViewRatings(batch->targets_, std::vector<int>(batch->targets_.size(), rating));
  library_->selection_marks()->ApplyRating(TargetElementIds(batch->targets_), rating);

  rating_batch_running_ = true;
  if (background_tasks_ != nullptr) {
    const QString          reason = PL_TEXT("Ratings are being saved.").Render();
    BackgroundTaskSnapshot snapshot;
    snapshot.kind_  = BackgroundTaskKind::RatingUpdate;
    snapshot.state_ = BackgroundTaskState::Running;
    snapshot.title_ = rating == 0 ? PL_TEXT("Clearing ratings").Render()
                                  : PL_TEXT("Setting ratings to %1/5", rating).Render();
    snapshot.detail_ =
        PL_TEXT("%1 images", static_cast<int>(batch->targets_.size())).Render();
    snapshot.progress_percent_ = -1;
    snapshot.cancelable_       = false;
    snapshot.shutdown_policy_  = BackgroundTaskShutdownPolicy::WaitForFinish;
    snapshot.locks_            = {
        {InteractionCapability::EditImageRating, 0, reason},
        {InteractionCapability::CloseProject, 0, reason},
    };
    for (const auto& target : batch->targets_) {
      snapshot.affected_targets_.push_back(static_cast<quint64>(target.element_id_));
      snapshot.locks_.push_back(
          {InteractionCapability::DeleteImages, static_cast<quint64>(target.element_id_), reason});
    }
    rating_task_id_ = background_tasks_->RegisterTask(snapshot);
  }

  const auto&               ph = project_->handler();
  QPointer<ImageController> self(this);
  std::thread([self, project = ph.project(), save_job = ph.MakeSaveAndPackageJob(),
               batch = std::move(*batch)]() mutable {
    auto outcome = std::make_shared<RatingBatchOutcome>(
        PersistRatingBatch(project, batch, save_job));
    auto finished_batch = std::make_shared<RatingBatch>(std::move(batch));
    QMetaObject::invokeMethod(
        self.data(),
        [self, outcome, finished_batch]() {
          if (!self) {
            return;
          }
          const QVariantMap result = self->FinishRatingBatch(*finished_batch, *outcome);
          if (self->background_tasks_ != nullptr && !self->rating_task_id_.isEmpty()) {
            self->background_tasks_->FinishTask(self->rating_task_id_,
                                                result.value("success").toBool()
                                                    ? BackgroundTaskState::Succeeded
                                                    : BackgroundTaskState::Failed,
                                                result.value("message").toString());
            self->rating_task_id_.clear();
          }
          self->rating_batch_running_ = false;
          emit self->ImageRatingsFinished(result);
          emit self->imageRatingsFinished(result);
        },
        Qt::QueuedConnection);
  }).detach();

  result["started"] = true;
  result["taskId"]  = rating_task_id_;
  return result;
}

auto ImageController::ApplyMarkChange(ViewMarks marks, const MarkChange& change) -> ViewMarks {
  if (change.kind_ == MarkChange::Kind::kColorLabel) {
    marks.color_labels_ = WithColorLabel(marks.color_labels_, change.code_, change.on_);
  } else if (change.kind_ == MarkChange::Kind::kDeleteMark) {
    marks.photo_flag_ = PhotoFlagWithDeleteMark(marks.photo_flag_, change.on_);
  } else {
    marks.photo_flag_ = change.flag_;
  }
  return marks;
}

auto ImageController::PrepareMarkBatch(const QVariantList& targetEntries, MarkChange change,
                                       QVariantMap* error_result) -> std::optional<MarkBatch> {
  auto fail = [&](const QString& message, bool show_status) -> std::optional<MarkBatch> {
    if (show_status) {
      status_->SetTaskState(PL_TEXT("%1", message), 0, false);
    }
    error_result->insert("message", message);
    return std::nullopt;
  };

  // A delete of a target, or a mark batch that is still saving, holds EditImageMarks locks. A
  // batch that touches any locked image is refused as a whole.
  if (policy_) {
    const QVariantMap policy = policy_->EvaluateEditImageMarks(targetEntries);
    if (!policy.value(QStringLiteral("allowed")).toBool()) {
      QString reason = policy.value(QStringLiteral("reason")).toString();
      if (reason.isEmpty()) {
        reason = PL_TEXT("These images cannot be marked right now.").Render();
      }
      return fail(reason, true);
    }
  }

  auto& ph = project_->handler();
  if (ph.project_loading()) {
    return fail(PL_TEXT("Project is loading. Please wait.").Render(), true);
  }
  if (!ph.project()) {
    return fail(PL_TEXT("No project is loaded.").Render(), true);
  }
  if (!ph.project()->GetImagePoolService()) {
    return fail(PL_TEXT("Image service is unavailable.").Render(), true);
  }

  MarkBatch batch;
  batch.change_  = change;
  batch.targets_ = ResolveBatchTargets(targetEntries, &batch.unresolved_element_ids_);
  if (batch.targets_.empty()) {
    return fail(PL_TEXT("No valid image was selected.").Render(), true);
  }
  return batch;
}

auto ImageController::ApplyViewMarkChange(const std::vector<RatingTarget>& targets,
                                          const MarkChange&                change)
    -> std::vector<std::optional<ViewMarks>> {
  std::vector<std::optional<ViewMarks>>       previous(targets.size());
  std::unordered_map<sl_element_id_t, size_t> index_by_element;
  std::unordered_map<image_id_t, size_t>      index_by_image;
  for (size_t i = 0; i < targets.size(); ++i) {
    if (targets[i].element_id_ != 0) {
      index_by_element.emplace(targets[i].element_id_, i);
    } else {
      index_by_image.emplace(targets[i].image_id_, i);
    }
  }

  // One pass over the view state for the whole batch.
  for (auto& item : library_->view_state().all_images_) {
    auto index_it = index_by_element.find(item.element_id);
    if (index_it == index_by_element.end()) {
      index_it = index_by_image.find(item.image_id);
      if (index_it == index_by_image.end()) {
        continue;
      }
    }
    const size_t index = index_it->second;
    const ViewMarks current{.color_labels_ = item.color_labels, .photo_flag_ = item.photo_flag};
    if (!previous[index].has_value()) {
      previous[index] = current;
    }
    const ViewMarks next = ApplyMarkChange(current, change);
    item.color_labels    = next.color_labels_;
    item.photo_flag      = next.photo_flag_;
  }
  for (size_t i = 0; i < targets.size(); ++i) {
    if (!previous[i].has_value()) {
      continue;
    }
    const ViewMarks next = ApplyMarkChange(*previous[i], change);
    library_->model().updateMarks(targets[i].element_id_, targets[i].image_id_, next.color_labels_,
                                  next.photo_flag_);
  }
  // The marks control of the selection shows the change with the rows.
  const auto element_ids = TargetElementIds(targets);
  if (change.kind_ == MarkChange::Kind::kColorLabel) {
    library_->selection_marks()->ApplyColorLabel(element_ids, change.code_, change.on_);
  } else if (change.kind_ == MarkChange::Kind::kDeleteMark) {
    library_->selection_marks()->ApplyDeleteMark(element_ids, change.on_);
  } else {
    library_->selection_marks()->ApplyPhotoFlag(element_ids, change.flag_);
  }
  return previous;
}

void ImageController::SetViewMarks(const std::vector<RatingTarget>& targets,
                                   const std::vector<ViewMarks>&    marks) {
  std::unordered_map<sl_element_id_t, size_t> index_by_element;
  std::unordered_map<image_id_t, size_t>      index_by_image;
  for (size_t i = 0; i < targets.size(); ++i) {
    if (targets[i].element_id_ != 0) {
      index_by_element.emplace(targets[i].element_id_, i);
    } else {
      index_by_image.emplace(targets[i].image_id_, i);
    }
  }
  for (auto& item : library_->view_state().all_images_) {
    auto index_it = index_by_element.find(item.element_id);
    if (index_it == index_by_element.end()) {
      index_it = index_by_image.find(item.image_id);
      if (index_it == index_by_image.end()) {
        continue;
      }
    }
    item.color_labels = marks[index_it->second].color_labels_;
    item.photo_flag   = marks[index_it->second].photo_flag_;
  }
  for (size_t i = 0; i < targets.size(); ++i) {
    library_->model().updateMarks(targets[i].element_id_, targets[i].image_id_,
                                  marks[i].color_labels_, marks[i].photo_flag_);
  }
}

auto ImageController::TargetElementIds(const std::vector<RatingTarget>& targets)
    -> std::vector<sl_element_id_t> {
  std::vector<sl_element_id_t> ids;
  ids.reserve(targets.size());
  for (const auto& target : targets) {
    ids.push_back(target.element_id_);
  }
  return ids;
}

auto ImageController::PersistMarkBatch(const std::shared_ptr<ProjectService>& project,
                                       const MarkBatch&                       batch,
                                       const std::function<bool(QString*)>&   save_job)
    -> MarkBatchOutcome {
  MarkBatchOutcome outcome;
  outcome.marked_.assign(batch.targets_.size(), false);
  auto image_pool = project ? project->GetImagePoolService() : nullptr;
  if (!image_pool) {
    return outcome;
  }

  const MarkChange change = batch.change_;
  if (change.kind_ != MarkChange::Kind::kColorLabel) {
    for (size_t index = 0; index < batch.targets_.size(); ++index) {
      try {
        const auto id = batch.targets_[index].image_id_;
        if (change.kind_ == MarkChange::Kind::kPhotoFlag) {
          image_pool->SetPhotoFlag(id, change.flag_);
        } else if (change.on_) {
          image_pool->SetPhotoFlag(id, PhotoFlag::kMarkedForDeletion);
        } else {
          image_pool->SetPhotoFlag(id, PhotoFlag::kUnflagged, PhotoFlag::kMarkedForDeletion);
        }
        outcome.marked_[index] = true;
      } catch (const std::exception& error) {
        outcome.error_ = QString::fromUtf8(error.what());
      }
    }
    if (std::find(outcome.marked_.begin(), outcome.marked_.end(), true) != outcome.marked_.end()) {
      QString save_error;
      try {
        outcome.save_ok_ = save_job ? save_job(&save_error) : true;
      } catch (const std::exception& error) {
        save_error = QString::fromUtf8(error.what());
      }
      if (!outcome.save_ok_ && !save_error.isEmpty()) {
        outcome.error_ = save_error;
      }
    }
    return outcome;
  }
  try {
    // Change every image in memory first (an image whose mark already has the value stays
    // SYNCED). The single SyncWithStorage below writes the changed ones in one transaction.
    for (size_t i = 0; i < batch.targets_.size(); ++i) {
      try {
        image_pool->Write_NoSync<void>(
            batch.targets_[i].image_id_, [change](const std::shared_ptr<Image>& image) {
              if (!image) {
                return;
              }
              image->SetColorLabel(change.code_, change.on_);
            });
        outcome.marked_[i] = true;
      } catch (...) {
      }
    }

    const auto sync_status = image_pool->SyncWithStorage();
    if (!sync_status.failed_images_.empty()) {
      std::unordered_set<image_id_t> sync_failed_image_ids;
      for (const auto& error : sync_status.failed_images_) {
        sync_failed_image_ids.insert(error.image_id_);
      }
      for (size_t i = 0; i < batch.targets_.size(); ++i) {
        if (sync_failed_image_ids.count(batch.targets_[i].image_id_) > 0) {
          outcome.marked_[i] = false;
        }
      }
    }
  } catch (...) {
    outcome.marked_.assign(batch.targets_.size(), false);
    return outcome;
  }

  if (std::find(outcome.marked_.begin(), outcome.marked_.end(), true) != outcome.marked_.end()) {
    QString ignored_error;
    outcome.save_ok_ = save_job ? save_job(&ignored_error) : true;
  }
  return outcome;
}

auto ImageController::FinishMarkBatch(const MarkBatch& batch, const MarkBatchOutcome& outcome)
    -> QVariantMap {
  std::vector<sl_element_id_t> marked_ids;
  std::vector<sl_element_id_t> failed_ids = batch.unresolved_element_ids_;
  std::vector<RatingTarget>    revert_targets;
  std::vector<ViewMarks>       revert_marks;
  std::vector<RatingTarget>    persisted_flags;
  for (size_t i = 0; i < batch.targets_.size(); ++i) {
    const auto& target = batch.targets_[i];
    if (outcome.marked_[i]) {
      marked_ids.push_back(target.element_id_);
      if (batch.change_.kind_ != MarkChange::Kind::kColorLabel) {
        persisted_flags.push_back(target);
      }
      continue;
    }
    failed_ids.push_back(target.element_id_);
    if (i < batch.previous_view_marks_.size() && batch.previous_view_marks_[i].has_value()) {
      revert_targets.push_back(target);
      revert_marks.push_back(*batch.previous_view_marks_[i]);
    }
  }
  // The view already shows the new marks. Put the old ones back where the write failed.
  if (!revert_targets.empty()) {
    SetViewMarks(revert_targets, revert_marks);
  }

  if (!persisted_flags.empty()) {
    (void)ApplyViewMarkChange(persisted_flags, batch.change_);
  }

  QVariantMap result{{"success", false},
                     {"saved", outcome.save_ok_},
                     {"queryWasReplacing", library_->QueryReplacing()},
                     {"markedCount", static_cast<int>(marked_ids.size())},
                     {"failedCount", static_cast<int>(failed_ids.size())},
                     {"markedElementIds", ToVariantIdList(marked_ids)},
                     {"failedElementIds", ToVariantIdList(failed_ids)}};

  if (marked_ids.empty()) {
    // The marks control showed the change; read the stored marks again.
    library_->ScheduleSelectionMarksRead();
    const auto msg = outcome.error_.isEmpty()
                         ? PL_TEXT("Failed to save the image marks.")
                         : PL_TEXT("Failed to save the image marks: %1", outcome.error_);
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  library_->NoteMarksChanged(batch.change_.kind_ == MarkChange::Kind::kColorLabel
                                  ? StatsDimensionId::kColorLabel
                                  : StatsDimensionId::kPhotoFlag);

  const int  count     = static_cast<int>(marked_ids.size());
  const bool color     = batch.change_.kind_ == MarkChange::Kind::kColorLabel;
  auto       msg       = color ? (batch.change_.on_
                                      ? PL_TEXT("Color label added to %1 images.", count)
                                      : PL_TEXT("Color label removed from %1 images.", count))
                               : (batch.change_.on_
                                      ? PL_TEXT("Delete mark set on %1 images.", count)
                                      : PL_TEXT("Delete mark cleared on %1 images.", count));
  if (batch.change_.kind_ == MarkChange::Kind::kPhotoFlag) {
    msg = PL_TEXT("Flag updated on %1 photos.", count);
  }
  if (!failed_ids.empty()) {
    msg = PL_TEXT("%1 %2 images failed.", msg.Render(), static_cast<int>(failed_ids.size()));
  }
  if (!outcome.save_ok_) {
    msg = PL_TEXT("%1 Project state save failed.", msg.Render());
  }
  if (!outcome.error_.isEmpty()) {
    msg = PL_TEXT("%1 %2", msg.Render(), outcome.error_);
  }
  status_->SetServiceMessage(msg);
  status_->SetTaskState(msg, outcome.save_ok_ ? 100 : 0, false);
  if (outcome.save_ok_) {
    status_->ScheduleIdleTaskStateReset(1200);
  }

  result["success"] = true;
  result["message"] = msg.Render();
  return result;
}

auto ImageController::SetImageMarks(const QVariantList& targetEntries, MarkChange change)
    -> QVariantMap {
  QVariantMap error_result{{"success", false},
                           {"message", QString{}},
                           {"markedCount", 0},
                           {"failedCount", 0}};
  auto        batch = PrepareMarkBatch(targetEntries, change, &error_result);
  if (!batch.has_value()) {
    return error_result;
  }
  if (change.kind_ == MarkChange::Kind::kColorLabel) {
    batch->previous_view_marks_ = ApplyViewMarkChange(batch->targets_, batch->change_);
  }
  const auto& ph              = project_->handler();
  const auto  outcome = PersistMarkBatch(ph.project(), *batch, ph.MakeSaveAndPackageJob());
  return FinishMarkBatch(*batch, outcome);
}

auto ImageController::StartSetImageMarks(const QVariantList& targetEntries, MarkChange change)
    -> QVariantMap {
  QVariantMap result{{"started", false}, {"message", QString{}}};
  if (mark_batch_running_) {
    result["message"] = PL_TEXT("Image marks are still being saved.").Render();
    return result;
  }
  auto batch = PrepareMarkBatch(targetEntries, change, &result);
  if (!batch.has_value()) {
    return result;
  }

  // Color labels keep their immediate feedback. Flags are published after the storage write.
  if (change.kind_ == MarkChange::Kind::kColorLabel) {
    batch->previous_view_marks_ = ApplyViewMarkChange(batch->targets_, batch->change_);
  }

  mark_batch_running_ = true;
  if (background_tasks_ != nullptr) {
    const QString          reason = PL_TEXT("Image marks are being saved.").Render();
    const bool             color  = change.kind_ == MarkChange::Kind::kColorLabel;
    BackgroundTaskSnapshot snapshot;
    snapshot.kind_  = BackgroundTaskKind::LibraryMarkUpdate;
    snapshot.state_ = BackgroundTaskState::Running;
    snapshot.title_ = color ? (change.on_ ? PL_TEXT("Adding a color label").Render()
                                          : PL_TEXT("Removing a color label").Render())
                            : (change.on_ ? PL_TEXT("Setting the Delete mark").Render()
                                          : PL_TEXT("Clearing the Delete mark").Render());
    if (change.kind_ == MarkChange::Kind::kPhotoFlag) {
      snapshot.title_ = PL_TEXT("Saving photo flags").Render();
    }
    snapshot.detail_ = PL_TEXT("%1 images", static_cast<int>(batch->targets_.size())).Render();
    snapshot.progress_percent_ = -1;
    snapshot.cancelable_       = false;
    snapshot.shutdown_policy_  = BackgroundTaskShutdownPolicy::WaitForFinish;
    snapshot.locks_            = {
        {InteractionCapability::EditImageMarks, 0, reason},
        {InteractionCapability::CloseProject, 0, reason},
    };
    for (const auto& target : batch->targets_) {
      snapshot.affected_targets_.push_back(static_cast<quint64>(target.element_id_));
      snapshot.locks_.push_back(
          {InteractionCapability::DeleteImages, static_cast<quint64>(target.element_id_), reason});
    }
    mark_task_id_ = background_tasks_->RegisterTask(snapshot);
  }

  const auto&               ph = project_->handler();
  QPointer<ImageController> self(this);
  mark_worker_ = std::thread([self, project = ph.project(), save_job = ph.MakeSaveAndPackageJob(),
                              batch = std::move(*batch)]() mutable {
    auto outcome =
        std::make_shared<MarkBatchOutcome>(PersistMarkBatch(project, batch, save_job));
    auto finished_batch = std::make_shared<MarkBatch>(std::move(batch));
    QMetaObject::invokeMethod(
        self.data(),
        [self, outcome, finished_batch]() {
          if (!self) {
            return;
          }
          self->mark_worker_.join();
          QVariantMap result = self->FinishMarkBatch(*finished_batch, *outcome);
          result["taskId"]   = self->mark_task_id_;
          if (self->background_tasks_ != nullptr && !self->mark_task_id_.isEmpty()) {
            self->background_tasks_->FinishTask(
                self->mark_task_id_,
                result.value("success").toBool() && result.value("saved").toBool()
                    ? BackgroundTaskState::Succeeded
                    : BackgroundTaskState::Failed,
                result.value("message").toString());
            self->mark_task_id_.clear();
          }
          self->mark_batch_running_ = false;
          emit self->ImageMarksFinished(result);
          emit self->imageMarksFinished(result);
        },
        Qt::QueuedConnection);
  });

  result["started"] = true;
  result["taskId"]  = mark_task_id_;
  return result;
}

auto ImageController::SetImageColorLabel(const QVariantList& targetEntries, int code, bool on)
    -> QVariantMap {
  const auto color_label = ColorLabelFromIndex(code);
  if (!color_label.has_value()) {
    return QVariantMap{{"success", false},
                       {"message", PL_TEXT("Unknown color label.").Render()},
                       {"markedCount", 0},
                       {"failedCount", 0}};
  }
  return SetImageMarks(targetEntries, MarkChange{.kind_ = MarkChange::Kind::kColorLabel,
                                                 .code_ = *color_label,
                                                 .on_   = on});
}

auto ImageController::StartSetImageColorLabel(const QVariantList& targetEntries, int code,
                                              bool on) -> QVariantMap {
  const auto color_label = ColorLabelFromIndex(code);
  if (!color_label.has_value()) {
    return QVariantMap{{"started", false}, {"message", PL_TEXT("Unknown color label.").Render()}};
  }
  return StartSetImageMarks(targetEntries, MarkChange{.kind_ = MarkChange::Kind::kColorLabel,
                                                      .code_ = *color_label,
                                                      .on_   = on});
}

auto ImageController::StartSetImagePhotoFlag(const QVariantList& targets, PhotoFlag flag)
    -> QVariantMap {
  return StartSetImageMarks(targets,
                            MarkChange{.kind_ = MarkChange::Kind::kPhotoFlag, .flag_ = flag});
}

auto ImageController::SetImagePhotoFlag(const QVariantList& targets, PhotoFlag flag)
    -> QVariantMap {
  return SetImageMarks(targets, MarkChange{.kind_ = MarkChange::Kind::kPhotoFlag, .flag_ = flag});
}

int ImageController::photoFlagForImage(quint32 imageId) const {
  const auto& project = project_->handler().project();
  if (!project || imageId == 0) {
    return -1;
  }
  try {
    return project->GetImagePoolService()->Read<int>(
        imageId,
        [](const std::shared_ptr<Image>& image) { return static_cast<int>(image->photo_flag_); });
  } catch (const std::exception&) {
    return -1;
  }
}

auto ImageController::SetImageDeleteMark(const QVariantList& targetEntries, bool on)
    -> QVariantMap {
  return SetImageMarks(targetEntries,
                       MarkChange{.kind_ = MarkChange::Kind::kDeleteMark, .on_ = on});
}

auto ImageController::StartSetImageDeleteMark(const QVariantList& targetEntries, bool on)
    -> QVariantMap {
  return StartSetImageMarks(targetEntries,
                            MarkChange{.kind_ = MarkChange::Kind::kDeleteMark, .on_ = on});
}

auto ImageController::SetImageDescription(uint elementId, const QString& caption) -> QVariantMap {
  QVariantMap   result{{"success", false}, {"message", QString{}}, {"caption", QString{}}};
  if (const QString refusal = UserStateChangeRefusal(policy_); !refusal.isEmpty()) {
    result["message"] = refusal;
    return result;
  }

  const QString trimmed_caption = caption.trimmed();
  if (trimmed_caption.isEmpty()) {
    const auto msg    = PL_TEXT("Description cannot be empty.");
    result["message"] = msg.Render();
    return result;
  }

  auto& ph = project_->handler();
  if (ph.project_loading()) {
    const auto msg = PL_TEXT("Project is loading. Please wait.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
  auto project = ph.project();
  if (!project) {
    const auto msg = PL_TEXT("No project is loaded.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  const auto  raw_element_id = static_cast<sl_element_id_t>(elementId);
  const auto* item    = raw_element_id != 0 ? library_->FindAlbumItem(raw_element_id) : nullptr;
  const auto  file_id = item != nullptr && item->file_id != 0 ? item->file_id : raw_element_id;
  if (file_id == 0) {
    const auto msg = PL_TEXT("No valid image was selected.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  auto storage_svc = project->GetStorage();
  if (!storage_svc) {
    const auto msg = PL_TEXT("Image service is unavailable.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  try {
    auto&         ai      = storage_svc->GetAiStore();
    AiDescription updated = ai.GetActiveUnderstanding(file_id).value_or(AiDescription{});
    updated.file_id_      = file_id;
    updated.caption_      = trimmed_caption.toStdString();
    updated.active_       = true;
    FillManualDescriptionIdentity(updated);
    if (!ai.UpsertUnderstanding(updated)) {
      const auto msg    = PL_TEXT("Failed to save image description.");
      result["message"] = msg.Render();
      return result;
    }

    stats_->RebuildThumbnailView();
    bool save_ok = SaveProjectSnapshot();
    auto msg     = PL_TEXT("Description saved.");
    if (!save_ok) {
      msg = PL_TEXT("%1 Project state save failed.", msg.Render());
    }
    status_->SetServiceMessage(msg);
    status_->SetTaskState(msg, save_ok ? 100 : 0, false);
    if (save_ok) {
      status_->ScheduleIdleTaskStateReset(1200);
    }

    result["success"] = true;
    result["caption"] = trimmed_caption;
    result["message"] = msg.Render();
    return result;
  } catch (...) {
    const auto msg = PL_TEXT("Failed to save image description.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
}

auto ImageController::SetImageRatingReasons(uint elementId, const QString& reasons) -> QVariantMap {
  QVariantMap   result{{"success", false}, {"message", QString{}}, {"reasons", QString{}}};
  if (const QString refusal = UserStateChangeRefusal(policy_); !refusal.isEmpty()) {
    result["message"] = refusal;
    return result;
  }

  const QString trimmed_reasons = reasons.trimmed();
  if (trimmed_reasons.isEmpty()) {
    const auto msg    = PL_TEXT("Rating reason cannot be empty.");
    result["message"] = msg.Render();
    return result;
  }

  auto& ph = project_->handler();
  if (ph.project_loading()) {
    const auto msg = PL_TEXT("Project is loading. Please wait.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
  auto project = ph.project();
  if (!project) {
    const auto msg = PL_TEXT("No project is loaded.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  const auto  raw_element_id = static_cast<sl_element_id_t>(elementId);
  const auto* item    = raw_element_id != 0 ? library_->FindAlbumItem(raw_element_id) : nullptr;
  const auto  file_id = item != nullptr && item->file_id != 0 ? item->file_id : raw_element_id;
  if (file_id == 0) {
    const auto msg = PL_TEXT("No valid image was selected.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  auto storage_svc = project->GetStorage();
  if (!storage_svc) {
    const auto msg = PL_TEXT("Image service is unavailable.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }

  try {
    auto&    ai      = storage_svc->GetAiStore();
    AiRating updated = ai.GetActiveRating(file_id).value_or(AiRating{});
    updated.file_id_ = file_id;
    updated.rating_  = 0;
    updated.reasons_ = trimmed_reasons.toStdString();
    updated.active_  = true;
    FillManualRatingIdentity(updated);
    if (!ai.UpsertRatingReasons(updated)) {
      const auto msg    = PL_TEXT("Failed to save rating reason.");
      result["message"] = msg.Render();
      return result;
    }

    bool save_ok = SaveProjectSnapshot();
    auto msg     = PL_TEXT("Rating reason saved.");
    if (!save_ok) {
      msg = PL_TEXT("%1 Project state save failed.", msg.Render());
    }
    status_->SetServiceMessage(msg);
    status_->SetTaskState(msg, save_ok ? 100 : 0, false);
    if (save_ok) {
      status_->ScheduleIdleTaskStateReset(1200);
    }

    result["success"] = true;
    result["reasons"] = trimmed_reasons;
    result["message"] = msg.Render();
    return result;
  } catch (...) {
    const auto msg = PL_TEXT("Failed to save rating reason.");
    status_->SetTaskState(msg, 0, false);
    result["message"] = msg.Render();
    return result;
  }
}

// Phase 7a: the light half of the star-rating path (extracted from `SetImageRating`
// above). `Write_NoSync` sets the image MODIFIED and mutates the in-memory
// `exif_display_.rating_`; the view-state patch + `thumbnail_model_.updateRating` keep
// the UI in sync without a DB round-trip. No `SyncWithStorage`/`SaveProject`/`Package`/
// `NoteRatingsChanged` — the batched AI scoring run flushes once at job end via
// `FlushPendingStarRatings`, so a batch does one DB flush instead of one per image.
// `SetImageRating` (manual single click) is unchanged and still does a full sync+save.
void ImageController::ApplyStarRatingLight(uint elementId, uint imageId, int rating) {
  const RatingTarget target = ResolveRatingTarget(elementId, imageId);
  if (target.image_id_ == 0) {
    return;
  }
  auto proj = project_->handler().project();
  if (!proj) {
    return;
  }
  auto image_pool = proj->GetImagePoolService();
  if (!image_pool) {
    return;
  }
  try {
    image_pool->Write_NoSync<void>(target.image_id_, [rating](const std::shared_ptr<Image>& image) {
      if (!image) {
        return;
      }
      ExifDisplayMetaData metadata;
      if (image->has_exif_display_.load()) {
        metadata = image->exif_display_;
      } else if (image->has_exif_json_.load()) {
        metadata.FromJson(image->exif_json_);
      }
      metadata.rating_ = ExifDisplayMetaData::NormalizeRating(rating);
      image->SetExifDisplayMetaData(std::move(metadata));
    });
    for (auto& item : library_->view_state().all_images_) {
      if ((target.element_id_ != 0 && item.element_id == target.element_id_) ||
          (target.element_id_ == 0 && item.image_id == target.image_id_)) {
        item.rating = rating;
      }
    }
    library_->model().updateRating(target.element_id_, target.image_id_, rating);
  } catch (...) {
    // Best-effort light write: a transient pool failure leaves the prior rating; the
    // batch flush at job end is the durability point. Match `PersistImageHdrFlag`'s
    // swallow-and-return policy for the light path.
  }
}

// Phase 7a: the batched flush half. `SyncWithStorage` flushes every MODIFIED image row
// (the pending star writes from `ApplyStarRatingLight`) in a single transaction;
// `NoteRatingsChanged` re-reads the rating-bucket GROUP BY so star-filter stats reflect the
// new stars, and refreshes the photos only when the presentation reads the rating. No
// `SaveProject`/`Package` — the `.alcd` packaged snapshot is left stale until the next normal
// save/close; the live DB is authoritative (same as any DB change between manual saves).
void ImageController::FlushPendingStarRatings() {
  auto proj = project_->handler().project();
  if (!proj) {
    return;
  }
  try {
    auto image_pool = proj->GetImagePoolService();
    if (image_pool) {
      image_pool->SyncWithStorage();
    }
  } catch (...) {
  }
  library_->NoteRatingsChanged();
}

auto ImageController::GetImageRatingReasons(uint elementId) -> QVariantMap {
  QVariantMap result{
      {QStringLiteral("hasReasons"), false},   {QStringLiteral("reasons"), QString{}},
      {QStringLiteral("provider"), QString{}}, {QStringLiteral("modelId"), QString{}},
      {QStringLiteral("rubricId"), QString{}}, {QStringLiteral("rubricVersion"), QString{}}};
  if (!project_) {
    return result;
  }
  auto project = project_->handler().project();
  if (!project) {
    return result;
  }
  const auto row = project->GetStorage()->GetAiStore().GetActiveRating(elementId);
  if (!row.has_value() || row->reasons_.empty()) {
    return result;
  }
  result[QStringLiteral("hasReasons")]    = true;
  result[QStringLiteral("reasons")]       = QString::fromStdString(row->reasons_);
  result[QStringLiteral("provider")]      = QString::fromStdString(row->provider_id_);
  result[QStringLiteral("modelId")]       = QString::fromStdString(row->model_id_);
  result[QStringLiteral("rubricId")]      = QString::fromStdString(row->rubric_id_);
  result[QStringLiteral("rubricVersion")] = QString::fromStdString(row->rubric_version_);
  return result;
}

auto ImageController::GetImageDescription(uint elementId) -> QVariantMap {
  QVariantMap result{{QStringLiteral("hasDescription"), false},
                     {QStringLiteral("caption"), QString{}},
                     {QStringLiteral("scene"), QString{}},
                     {QStringLiteral("provider"), QString{}},
                     {QStringLiteral("modelId"), QString{}}};
  if (!project_) {
    return result;
  }
  auto project = project_->handler().project();
  if (!project) {
    return result;
  }
  const auto row = project->GetStorage()->GetAiStore().GetActiveUnderstanding(elementId);
  if (!row.has_value() || row->caption_.empty()) {
    return result;
  }
  result[QStringLiteral("hasDescription")] = true;
  result[QStringLiteral("caption")]        = QString::fromStdString(row->caption_);
  result[QStringLiteral("scene")]          = QString::fromStdString(row->scene_);
  result[QStringLiteral("provider")]       = QString::fromStdString(row->provider_id_);
  result[QStringLiteral("modelId")]        = QString::fromStdString(row->model_id_);
  return result;
}

bool ImageController::OpenDirectoryInFileManager(const QString& dirUrlOrPath) {
  const auto dir_path_opt = album_util::InputToPath(dirUrlOrPath);
  if (!dir_path_opt.has_value()) {
    if (status_) {
      status_->SetServiceMessage(PL_TEXT("Source directory is unavailable."));
    }
    return false;
  }
  const std::filesystem::path dir_path = dir_path_opt.value().lexically_normal();
  std::error_code             ec;
  if (!std::filesystem::exists(dir_path, ec) || ec ||
      !std::filesystem::is_directory(dir_path, ec) || ec) {
    if (status_) {
      status_->SetServiceMessage(PL_TEXT("Source directory is unavailable."));
    }
    return false;
  }
  if (!QDesktopServices::openUrl(QUrl::fromLocalFile(album_util::PathToQString(dir_path)))) {
    if (status_) {
      status_->SetServiceMessage(PL_TEXT("Failed to open source directory."));
    }
    return false;
  }
  return true;
}

}  // namespace alcedo::ui

#undef PL_TEXT
