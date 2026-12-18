//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>
#include <QStringList>

namespace altraw {

// The update helpers of 0.3.3 to 0.3.8 install an update only when the app in the update ZIP has
// the file name of the installed app, so the ZIP keeps the app name of those releases
// (AlcedoStudio.app). The app gives itself the current name at its first start (#1602).

// The backups that the update helpers left next to an app with the earlier name.
[[nodiscard]] auto LegacyUpdateBackups(const QString& folder) -> QStringList;

// Renames an app bundle with the earlier name to AltRaw.app in its folder. Returns the new path,
// or an empty string when the bundle stays as it is.
//
// The rename applies to an installed app only: the bundle is in one of `standard_folders`, or an
// update backup is next to it. A bundle in a build tree keeps its name. An AltRaw.app that is
// already in the folder stays, and so does the bundle.
[[nodiscard]] auto MoveLegacyBundleToCurrentName(const QString&     bundle_path,
                                                 const QStringList& standard_folders) -> QString;

}  // namespace altraw
