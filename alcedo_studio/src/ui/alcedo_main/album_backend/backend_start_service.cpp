//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/backend_start_service.hpp"

#include <QByteArray>
#include <QSettings>
#include <string>

#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "ui/editor_rhi/editor_backend_start_override.hpp"
#include "utils/diagnostics/app_logging.hpp"
#include "utils/diagnostics/error_record.hpp"

namespace alcedo::ui {
namespace {

constexpr auto kAcceleratorBackendKey = "gpu/acceleratorBackend";

// The saved Settings choice that this build can host, as the start reads it.
auto ReadSavedBackend() -> std::optional<editor_rhi::EditorBackend> {
  const QByteArray token = QSettings{}
                               .value(QLatin1String(kAcceleratorBackendKey))
                               .toString()
                               .trimmed()
                               .toLower()
                               .toUtf8();
  const auto parsed = editor_rhi::ParseEditorBackendToken(
      std::string_view(token.constData(), static_cast<std::size_t>(token.size())));
  if (!parsed.has_value() || !editor_rhi::IsBackendAvailableInThisBuild(*parsed)) {
    return std::nullopt;
  }
  return parsed;
}

auto IsArgument(const QString& argument, std::string_view name) -> bool {
  return argument == QLatin1String(name.data(), static_cast<qsizetype>(name.size()));
}

auto IsArgumentWithValue(const QString& argument, std::string_view name) -> bool {
  const QString prefix =
      QLatin1String(name.data(), static_cast<qsizetype>(name.size())) + QLatin1Char('=');
  return argument.startsWith(prefix);
}

}  // namespace

BackendStartService::BackendStartService(ErrorRecordService* error_records, QObject* parent)
    : QObject(parent), error_records_(error_records) {
  ReloadOverride();
  if (error_records_ != nullptr) {
    // The Settings fallback can change during the session; the dialog reads the name again.
    connect(error_records_, &ErrorRecordService::BackendErrorChanged, this,
            &BackendStartService::OtherBackendChanged);
  }
  // The reason is a translated title.
  connect(&i18n::TranslationNotifier::Instance(), &i18n::TranslationNotifier::LanguageChanged, this,
          &BackendStartService::OverrideChanged);
}

auto BackendStartService::other_backend() const -> std::optional<editor_rhi::EditorBackend> {
  if (!editor_rhi::HasActiveEditorBackend()) {
    return std::nullopt;
  }
  return editor_rhi::OtherBackendForSession(editor_rhi::ActiveEditorBackend(), ReadSavedBackend());
}

auto BackendStartService::other_backend_name() const -> QString {
  const auto backend = other_backend();
  return backend.has_value() ? BackendDisplayName(*backend) : QString{};
}

auto BackendStartService::override_reason() const -> QString {
  if (!override_category_.has_value()) {
    return {};
  }
  const QByteArray token    = override_category_->toUtf8();
  const auto       category = ErrorCategoryFromToken(
      std::string_view(token.constData(), static_cast<std::size_t>(token.size())));
  if (category.has_value()) {
    const QString title =
        ErrorRecordTitle(MakeErrorRecord(*category, override_detail_.toStdString())).Render();
    if (!title.isEmpty()) {
      return title;
    }
  }
  // A category of a later release, or one without a title: the original error text.
  return override_detail_.isEmpty() ? *override_category_ : override_detail_;
}

bool BackendStartService::useOtherBackend() {
  const auto backend = other_backend();
  const auto* record = error_records_ != nullptr ? error_records_->shown_backend_record() : nullptr;
  if (!backend.has_value() || record == nullptr) {
    return false;
  }
  editor_rhi::VulkanStartOverride value;
  value.category        = std::string(ErrorCategoryToken(record->category));
  value.detail          = record->detail;
  value.driver_identity = editor_rhi::CurrentGpuDriverIdentity();
  value.app_version     = editor_rhi::CurrentApplicationVersion();
  QString settings_file;
  {
    QSettings settings;
    editor_rhi::WriteVulkanStartOverride(settings, value);
    settings_file = settings.fileName();
  }
  // A fresh read is the check: status() of the writer reports AccessError for the first write into
  // a new settings folder although the file is written.
  QSettings  check;
  const auto stored = editor_rhi::ReadVulkanStartOverride(check);
  if (!stored.has_value() || stored->category != value.category ||
      stored->driver_identity != value.driver_identity) {
    qCWarning(diag::gpuLog).noquote()
        << QStringLiteral("editor.backend.start_override.write_failed file=%1").arg(settings_file);
    return false;
  }
  qCInfo(diag::gpuLog).noquote()
      << QStringLiteral("editor.backend.start_override.written category=%1 backend=%2 driver=\"%3\" "
                        "app=%4")
             .arg(QString::fromStdString(value.category),
                  QLatin1String(editor_rhi::ToString(*backend)),
                  QString::fromStdString(value.driver_identity),
                  QString::fromStdString(value.app_version));
  ReloadOverride();
  return true;
}

void BackendStartService::requestRestart() { restart_requested_ = true; }

void BackendStartService::tryVulkanAgain() {
  QSettings settings;
  editor_rhi::ClearVulkanStartOverride(settings);
  qCInfo(diag::gpuLog) << "editor.backend.start_override.cleared";
  restart_needed_ = editor_rhi::HasActiveEditorBackend() &&
                    editor_rhi::ActiveEditorBackend() != editor_rhi::EditorBackend::Vulkan;
  ReloadOverride();
}

void BackendStartService::ReloadOverride() {
  QSettings  settings;
  const auto stored = editor_rhi::ReadVulkanStartOverride(settings);
  if (stored.has_value()) {
    override_category_ = QString::fromStdString(stored->category);
    override_detail_   = QString::fromStdString(stored->detail);
  } else {
    override_category_.reset();
    override_detail_.clear();
  }
  emit OverrideChanged();
}

auto BackendStartService::RestartArguments(const QStringList& arguments) -> QStringList {
  QStringList result;
  for (qsizetype index = 1; index < arguments.size(); ++index) {
    const QString& argument = arguments.at(index);
    bool           dropped  = false;
    for (const std::string_view name : {std::string_view("--editor-backend"),
                                        kTestErrorRecordArgument}) {
      if (IsArgument(argument, name)) {
        ++index;  // the value
        dropped = true;
        break;
      }
      if (IsArgumentWithValue(argument, name)) {
        dropped = true;
        break;
      }
    }
    if (!dropped) {
      result.push_back(argument);
    }
  }
  return result;
}

auto BackendStartService::BackendDisplayName(editor_rhi::EditorBackend backend) -> QString {
  switch (backend) {
    case editor_rhi::EditorBackend::Cuda:
      return QStringLiteral("CUDA");
    case editor_rhi::EditorBackend::OpenCl:
      return QStringLiteral("OpenCL");
    case editor_rhi::EditorBackend::Metal:
      return QStringLiteral("Metal");
    case editor_rhi::EditorBackend::Vulkan:
      return QStringLiteral("Vulkan");
  }
  return {};
}

}  // namespace alcedo::ui
