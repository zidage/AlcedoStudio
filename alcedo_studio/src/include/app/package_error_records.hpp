//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QString>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "utils/diagnostics/error_record.hpp"

namespace alcedo {

/// The token of the error category of a package row or of the feed check (#1304), for QML.
[[nodiscard]] inline auto PackageErrorCategoryToken(ErrorCategory category) -> QString {
  const auto token = ErrorCategoryToken(category);
  return QString::fromUtf8(token.data(), static_cast<qsizetype>(token.size()));
}

/**
 * @brief Reports the errors of the LUT and AI model package services as error records (#1304).
 *
 * A service passes the errors that it shows after each state change: the feed check and each
 * package, each under a key. The reporter gives the sink a record for an error whose text differs
 * from the last report of its key, so a state change that keeps an error reports nothing. A key
 * without an error is forgotten; the same error after it reports again.
 *
 * Thread: the thread of the service.
 */
class PackageErrorRecords {
 public:
  using Sink = std::function<void(const ErrorRecord& record)>;

  struct Error {
    QString       key;
    ErrorCategory category = ErrorCategory::Unclassified;
    QString       detail;
  };

  void SetSink(Sink sink) { sink_ = std::move(sink); }

  void Update(const std::vector<Error>& errors) {
    std::map<QString, QString> shown;
    for (const Error& error : errors) {
      if (error.detail.isEmpty()) {
        continue;
      }
      shown.emplace(error.key, error.detail);
      const auto reported = reported_.find(error.key);
      if (reported != reported_.end() && reported->second == error.detail) {
        continue;
      }
      if (sink_) {
        sink_(MakeErrorRecord(error.category, error.detail.toStdString()));
      }
    }
    reported_ = std::move(shown);
  }

 private:
  Sink                       sink_;
  std::map<QString, QString> reported_;
};

}  // namespace alcedo
