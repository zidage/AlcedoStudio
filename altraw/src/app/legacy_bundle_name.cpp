//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/legacy_bundle_name.hpp"

#include <QDir>
#include <QFileInfo>

namespace altraw {
namespace {

const QString kLegacyBundleName  = QStringLiteral("AlcedoStudio.app");
const QString kCurrentBundleName = QStringLiteral("AltRaw.app");

}  // namespace

auto LegacyUpdateBackups(const QString& folder) -> QStringList {
  const QDir  directory(folder);
  QStringList backups;
  for (const QString& name :
       directory.entryList({kLegacyBundleName + QStringLiteral(".update-backup-*")},
                           QDir::Dirs | QDir::NoDotAndDotDot)) {
    backups.push_back(directory.absoluteFilePath(name));
  }
  return backups;
}

auto MoveLegacyBundleToCurrentName(const QString&     bundle_path,
                                   const QStringList& standard_folders) -> QString {
  const QFileInfo bundle(QDir::cleanPath(bundle_path));
  if (bundle.fileName() != kLegacyBundleName || !bundle.isDir()) {
    return {};
  }
  QDir          folder       = bundle.dir();
  const QString folder_path  = folder.canonicalPath();
  bool          is_installed = !LegacyUpdateBackups(folder.absolutePath()).isEmpty();
  for (const QString& standard_folder : standard_folders) {
    const QString standard_path = QDir(standard_folder).canonicalPath();
    is_installed = is_installed || (!standard_path.isEmpty() && standard_path == folder_path);
  }
  if (!is_installed || folder.exists(kCurrentBundleName) ||
      !folder.rename(kLegacyBundleName, kCurrentBundleName)) {
    return {};
  }
  return folder.absoluteFilePath(kCurrentBundleName);
}

}  // namespace altraw
