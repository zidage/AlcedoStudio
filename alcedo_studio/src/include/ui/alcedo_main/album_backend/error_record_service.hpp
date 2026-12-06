//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <deque>
#include <optional>
#include <set>

#include "ui/alcedo_main/album_backend/ui_status_sink.hpp"
#include "ui/alcedo_main/i18n.hpp"
#include "utils/diagnostics/error_record.hpp"

namespace alcedo::ui {

/// The translated title of @p record: one sentence that names the condition. An unclassified
/// record has no title of its own; its title is empty and the caller shows the detail.
[[nodiscard]] auto ErrorRecordTitle(const ErrorRecord& record) -> i18n::LocalizedText;

/**
 * @brief The form of @p record that a path with its own display place gives QML (#1304).
 *
 * Keys: `category`, `scope` (the tokens), `title` (@ref ErrorRecordTitle, or the detail for an
 * unclassified record without a title), `detail`, and `retryPossible`. Each path shows a record
 * from this map, so a condition has one title in each place.
 */
[[nodiscard]] auto ErrorRecordVariant(const ErrorRecord& record) -> QVariantMap;

/// Whether the path that reports a record shows a record with the function scope itself (the
/// AI Denoise alert of the editor, the comparison view, and the task entries of #1304), or leaves
/// it to the service message.
enum class FunctionErrorDisplay : std::uint8_t {
  ServiceMessage,
  ReportingPath,
};

/**
 * @brief The one place that receives error records and selects their display position (#1299).
 *
 * Each record is written to the log with its category as the key (@ref ErrorRecordLogLine). The
 * display position comes from the scope (@ref ErrorDisplayPositionForScope):
 *
 * - photo: the reporting path shows it on the photo (thumbnail icon, editor viewport alert);
 * - function: the reporting path shows it in its task entry, or the service shows it as the
 *   service message (@ref functionErrorReported carries the text for the notice). A record of
 *   the category of the last notice within @ref kFunctionNoticeRepeatMs of it is logged only:
 *   500 thumbnails that fail with one condition give one notice;
 * - backend: the backend error dialog. The dialog shows one time for each category in a session,
 *   from each path that reports it; a second category waits until the first dialog closes. Retry
 *   of a record with a possible retry lets its category show again.
 *
 * The service message receives records with the function scope only.
 *
 * Thread: the GUI thread. The reporting paths queue their results to it before they report.
 */
class ErrorRecordService final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool backendErrorVisible READ backend_error_visible NOTIFY BackendErrorChanged)
  Q_PROPERTY(QString backendErrorCategory READ backend_error_category NOTIFY BackendErrorChanged)
  Q_PROPERTY(QString backendErrorTitle READ backend_error_title NOTIFY BackendErrorChanged)
  Q_PROPERTY(QString backendErrorDetail READ backend_error_detail NOTIFY BackendErrorChanged)
  Q_PROPERTY(
      bool backendErrorRetryPossible READ backend_error_retry_possible NOTIFY BackendErrorChanged)
  /// The application log file of this session, shown in the backend error dialog (#1409).
  Q_PROPERTY(QString logFilePath READ log_file_path NOTIFY BackendErrorChanged)
  /// The release page of the last release with the CUDA, OpenCL, and Metal backends
  /// (kLastMultiBackendReleaseUrl), linked in the backend error dialog (#1409).
  Q_PROPERTY(QString lastMultiBackendReleaseUrl READ last_multi_backend_release_url CONSTANT)

 public:
  /// The time after a notice in which a function record of the same category is logged only.
  static constexpr qint64 kFunctionNoticeRepeatMs = 5000;

  /// @p status receives the service message of a function record; it can be null (tests).
  explicit ErrorRecordService(IUiStatusSink* status, QObject* parent = nullptr);

  /**
   * @brief Logs @p record and shows it at the position of its scope.
   * @return The display position of the record.
   */
  auto Report(const ErrorRecord&   record,
              FunctionErrorDisplay function_display = FunctionErrorDisplay::ServiceMessage)
      -> ErrorDisplayPosition;

  /// The title of the record of the category token @p category with @p detail
  /// (ErrorRecordVariant, #1304): for a path that keeps the category of its error next to the
  /// text, such as the package rows. An unknown token gives @p detail.
  Q_INVOKABLE QString title(const QString& category, const QString& detail) const;

  /// Closes the shown backend dialog; the next waiting category, if any, shows.
  Q_INVOKABLE void   dismissBackendError();
  /// Retry of a record with a possible retry (#1300): closes the shown backend dialog as
  /// @ref dismissBackendError, and a later record of its category shows the dialog again. The
  /// path of the failed work runs it again at its next request. No effect on a record without a
  /// possible retry.
  Q_INVOKABLE void   retryBackendError();

  [[nodiscard]] auto backend_error_visible() const -> bool { return shown_backend_.has_value(); }
  [[nodiscard]] auto backend_error_category() const -> QString;
  [[nodiscard]] auto backend_error_title() const -> QString;
  [[nodiscard]] auto backend_error_detail() const -> QString;
  [[nodiscard]] auto backend_error_retry_possible() const -> bool;
  [[nodiscard]] auto log_file_path() const -> QString;
  [[nodiscard]] auto last_multi_backend_release_url() const -> QString;

  /// The record of the shown backend dialog, or null.
  [[nodiscard]] auto shown_backend_record() const -> const ErrorRecord* {
    return shown_backend_ ? &*shown_backend_ : nullptr;
  }
  /// The backend categories that waited for the shown dialog.
  [[nodiscard]] auto waiting_backend_count() const -> std::size_t {
    return waiting_backend_.size();
  }

 signals:
  void BackendErrorChanged();
  /// A function record went to the service message; @p text is the message. Lower case: QML
  /// runs no handler for a C++ signal whose name starts upper case.
  void functionErrorReported(const QString& text);

 private:
  void                       ShowNextBackendError();

  IUiStatusSink*             status_ = nullptr;
  /// The categories that showed or wait in this session; each shows one time.
  std::set<ErrorCategory>    reported_backend_categories_;
  std::optional<ErrorRecord> shown_backend_;
  std::deque<ErrorRecord>    waiting_backend_;
  /// The category and the time of the last function notice.
  std::optional<ErrorCategory> last_function_category_;
  QElapsedTimer                last_function_notice_;
};

}  // namespace alcedo::ui
