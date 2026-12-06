//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/error_record_service.hpp"

#include <utility>

#include "alcedo_version.hpp"
#include "utils/diagnostics/app_logging.hpp"

namespace alcedo::ui {

#define PL_TEXT(text, ...)                     \
  i18n::MakeLocalizedText(ALCEDO_I18N_CONTEXT, \
                          QT_TRANSLATE_NOOP(ALCEDO_I18N_CONTEXT, text) __VA_OPT__(, ) __VA_ARGS__)

auto ErrorRecordTitle(const ErrorRecord& record) -> i18n::LocalizedText {
  switch (record.category) {
    case ErrorCategory::KernelMissing:
      return PL_TEXT("GPU kernels are missing");
    case ErrorCategory::PipelineCompileFailed:
      return PL_TEXT("The GPU driver cannot compile a kernel");
    case ErrorCategory::DeviceCreateFailed:
      return PL_TEXT("The GPU device cannot be started");
    case ErrorCategory::DeviceLost:
      return PL_TEXT("The GPU device was lost");
    case ErrorCategory::OutOfDeviceMemory:
      return PL_TEXT("The GPU is out of memory");
    case ErrorCategory::OutOfHostMemory:
      return PL_TEXT("The computer is out of memory");
    case ErrorCategory::GpuCallFailed:
      return PL_TEXT("A GPU operation failed");
    case ErrorCategory::PreviousSessionCrashed:
      return PL_TEXT("The last session ended unexpectedly");
    case ErrorCategory::StartCheckFailed:
      return PL_TEXT("The GPU start check failed");
    case ErrorCategory::AiDenoiseModelNotInstalled:
      return PL_TEXT("AI Denoise model not installed");
    case ErrorCategory::AiDenoiseDeviceTooSlow:
      return PL_TEXT("This GPU is too slow for AI Denoise");
    case ErrorCategory::AiDenoiseRunFailed:
      return PL_TEXT("AI Denoise failed");
    case ErrorCategory::AiDenoiseSensorNotSupported:
      return PL_TEXT("AI Denoise does not support this sensor");
    case ErrorCategory::ColorTransformFailed:
      return PL_TEXT("The color profile of this photo cannot be applied");
    case ErrorCategory::SourceFileMissing:
      return PL_TEXT("The source file of this photo is missing");
    case ErrorCategory::ExportFailed:
      return PL_TEXT("The photo cannot be exported");
    case ErrorCategory::FileWriteFailed:
      return PL_TEXT("The output file cannot be written");
    case ErrorCategory::ImportFailed:
      return PL_TEXT("The import cannot start");
    case ErrorCategory::ImportFilesFailed:
      return PL_TEXT("Some files cannot be imported");
    case ErrorCategory::ProjectSaveFailed:
      return PL_TEXT("The project cannot be saved");
    case ErrorCategory::AiRuntimeUnavailable:
      return PL_TEXT("The AI runtime cannot start");
    case ErrorCategory::AiMaskFailed:
      return PL_TEXT("AI Mask failed");
    case ErrorCategory::SemanticLabelsFailed:
      return PL_TEXT("AI labels cannot be generated");
    case ErrorCategory::PackageCheckFailed:
      return PL_TEXT("The package list cannot be checked");
    case ErrorCategory::PackageInstallFailed:
      return PL_TEXT("The package cannot be installed");
    case ErrorCategory::PackageRemoveFailed:
      return PL_TEXT("The package cannot be removed");
    case ErrorCategory::MountFolderUnreachable:
      return PL_TEXT("The mounted folder cannot be reached");
    case ErrorCategory::MountOperationRefused:
      return PL_TEXT("The folder operation cannot be done");
    case ErrorCategory::StorageFailed:
      return PL_TEXT("The project storage failed");
    case ErrorCategory::ProjectFileUnreadable:
      return PL_TEXT("The project file cannot be opened");
    case ErrorCategory::Unclassified:
      break;
  }
  if (record.scope == ErrorScope::Photo) {
    return PL_TEXT("This photo cannot be rendered");
  }
  return {};
}

auto ErrorRecordVariant(const ErrorRecord& record) -> QVariantMap {
  const auto token = [](std::string_view text) {
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
  };
  const QString detail = QString::fromStdString(record.detail);
  QString       title  = ErrorRecordTitle(record).Render();
  if (title.isEmpty()) {
    title = detail;
  }
  return {
      {QStringLiteral("category"), token(ErrorCategoryToken(record.category))},
      {QStringLiteral("scope"), token(ErrorScopeToken(record.scope))},
      {QStringLiteral("title"), title},
      {QStringLiteral("detail"), detail},
      {QStringLiteral("retryPossible"), record.retry_possible},
  };
}

ErrorRecordService::ErrorRecordService(IUiStatusSink* status, QObject* parent)
    : QObject(parent), status_(status) {
  // The dialog title is translated at each read; a language change reads it again.
  connect(&i18n::TranslationNotifier::Instance(), &i18n::TranslationNotifier::LanguageChanged, this,
          [this] {
            if (shown_backend_.has_value()) {
              emit BackendErrorChanged();
            }
          });
}

auto ErrorRecordService::Report(const ErrorRecord& record, FunctionErrorDisplay function_display)
    -> ErrorDisplayPosition {
  const QString line = QString::fromStdString(ErrorRecordLogLine(record));
  if (record.scope == ErrorScope::Backend) {
    qCWarning(alcedo::diag::gpuLog).noquote() << line;
  } else {
    qCWarning(alcedo::diag::renderLog).noquote() << line;
  }

  const auto position = ErrorDisplayPositionForScope(record.scope);
  switch (position) {
    case ErrorDisplayPosition::OnPhoto:
      break;
    case ErrorDisplayPosition::TaskOrServiceMessage: {
      if (function_display == FunctionErrorDisplay::ReportingPath) {
        break;
      }
      if (last_function_category_ == record.category && last_function_notice_.isValid() &&
          last_function_notice_.elapsed() < kFunctionNoticeRepeatMs) {
        break;
      }
      last_function_category_ = record.category;
      last_function_notice_.start();
      i18n::LocalizedText message = ErrorRecordTitle(record);
      if (message.IsEmpty()) {
        message = PL_TEXT("%1", record.detail);
      }
      if (status_ != nullptr) {
        status_->SetServiceMessage(message);
      }
      emit functionErrorReported(message.Render());
      break;
    }
    case ErrorDisplayPosition::BackendDialog: {
      if (!reported_backend_categories_.insert(record.category).second) {
        break;
      }
      waiting_backend_.push_back(record);
      if (!shown_backend_.has_value()) {
        ShowNextBackendError();
      }
      break;
    }
  }
  return position;
}

auto ErrorRecordService::title(const QString& category, const QString& detail) const -> QString {
  const auto parsed = ErrorCategoryFromToken(category.toStdString());
  if (!parsed.has_value()) {
    return detail;
  }
  return ErrorRecordVariant(MakeErrorRecord(*parsed, detail.toStdString()))
      .value(QStringLiteral("title"))
      .toString();
}

void ErrorRecordService::dismissBackendError() {
  if (!shown_backend_.has_value()) {
    return;
  }
  shown_backend_.reset();
  ShowNextBackendError();
  if (!shown_backend_.has_value()) {
    emit BackendErrorChanged();
  }
}

void ErrorRecordService::retryBackendError() {
  if (!shown_backend_.has_value() || !shown_backend_->retry_possible) {
    return;
  }
  reported_backend_categories_.erase(shown_backend_->category);
  dismissBackendError();
}

void ErrorRecordService::ShowNextBackendError() {
  if (waiting_backend_.empty()) {
    return;
  }
  shown_backend_ = std::move(waiting_backend_.front());
  waiting_backend_.pop_front();
  emit BackendErrorChanged();
}

auto ErrorRecordService::backend_error_category() const -> QString {
  if (!shown_backend_.has_value()) {
    return {};
  }
  const auto token = ErrorCategoryToken(shown_backend_->category);
  return QString::fromUtf8(token.data(), static_cast<qsizetype>(token.size()));
}

auto ErrorRecordService::backend_error_title() const -> QString {
  return shown_backend_.has_value() ? ErrorRecordTitle(*shown_backend_).Render() : QString{};
}

auto ErrorRecordService::backend_error_detail() const -> QString {
  return shown_backend_.has_value() ? QString::fromStdString(shown_backend_->detail) : QString{};
}

auto ErrorRecordService::backend_error_retry_possible() const -> bool {
  return shown_backend_.has_value() && shown_backend_->retry_possible;
}

auto ErrorRecordService::log_file_path() const -> QString { return diag::CurrentLogFilePath(); }

auto ErrorRecordService::last_multi_backend_release_url() const -> QString {
  return QString::fromLatin1(kLastMultiBackendReleaseUrl);
}

}  // namespace alcedo::ui
