//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QStringList>

namespace alcedo::cli {

/// Exit codes of `alcedo-cli`.
enum class CliExitCode : int {
  Success               = 0,
  CommandError          = 1,
  SessionSelectionError = 2,
  ConnectionError       = 3,
  UsageError            = 4,
};

/// Runs one `alcedo-cli` invocation. @p arguments excludes the program name. Writes to stdout
/// and stderr and returns the process exit code.
auto RunAlcedoCli(const QStringList& arguments) -> int;

}  // namespace alcedo::cli
