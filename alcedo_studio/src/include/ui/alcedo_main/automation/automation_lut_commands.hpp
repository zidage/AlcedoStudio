//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>

#include "ui/alcedo_main/album_backend/application_module_host.hpp"
#include "ui/alcedo_main/automation/automation_command_registry.hpp"

namespace alcedo::automation {

/// Registers `lut.list`. It reads the published inventory of the LutLibraryService of @p host,
/// the owner that the LUT browser reads, and matches a query with the rules of the LUT browser
/// search. @p host must outlive every dispatch. Returns false and writes @p error when a
/// registration fails.
[[nodiscard]] auto RegisterAutomationLutCommands(AutomationCommandRegistry& registry,
                                                 ui::ApplicationModuleHost* host,
                                                 QString* error = nullptr) -> bool;

}  // namespace alcedo::automation
