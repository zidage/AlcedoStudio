//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <QDir>
#include <QTemporaryDir>

#include "app/legacy_bundle_name.hpp"

namespace altraw::test {
namespace {

const QString kLegacy  = QStringLiteral("AlcedoStudio.app");
const QString kCurrent = QStringLiteral("AltRaw.app");
const QString kBackup  = QStringLiteral("AlcedoStudio.app.update-backup-20261218010203");

}  // namespace

TEST(LegacyBundleNameTests, InstalledAppInAStandardFolderGetsTheCurrentName) {
  QTemporaryDir root;
  ASSERT_TRUE(root.isValid());
  QDir folder(root.path());
  ASSERT_TRUE(folder.mkpath(kLegacy + QStringLiteral("/Contents/MacOS")));

  const QString moved = MoveLegacyBundleToCurrentName(folder.filePath(kLegacy), {root.path()});

  EXPECT_EQ(moved, folder.absoluteFilePath(kCurrent));
  EXPECT_FALSE(folder.exists(kLegacy));
  EXPECT_TRUE(folder.exists(kCurrent + QStringLiteral("/Contents/MacOS")));
}

TEST(LegacyBundleNameTests, UpdatedAppInAnotherFolderGetsTheCurrentName) {
  QTemporaryDir root;
  ASSERT_TRUE(root.isValid());
  QDir folder(root.path());
  ASSERT_TRUE(folder.mkpath(kLegacy));
  ASSERT_TRUE(folder.mkpath(kBackup));

  EXPECT_EQ(LegacyUpdateBackups(root.path()), QStringList{folder.absoluteFilePath(kBackup)});
  EXPECT_EQ(MoveLegacyBundleToCurrentName(folder.filePath(kLegacy), {}),
            folder.absoluteFilePath(kCurrent));
  EXPECT_TRUE(folder.exists(kBackup));
}

TEST(LegacyBundleNameTests, BundleOfABuildTreeKeepsItsName) {
  QTemporaryDir root;
  QTemporaryDir applications;
  ASSERT_TRUE(root.isValid());
  ASSERT_TRUE(applications.isValid());
  QDir folder(root.path());
  ASSERT_TRUE(folder.mkpath(kLegacy));

  EXPECT_TRUE(
      MoveLegacyBundleToCurrentName(folder.filePath(kLegacy), {applications.path()}).isEmpty());
  EXPECT_TRUE(folder.exists(kLegacy));
}

TEST(LegacyBundleNameTests, ExistingAppWithTheCurrentNameStays) {
  QTemporaryDir root;
  ASSERT_TRUE(root.isValid());
  QDir folder(root.path());
  ASSERT_TRUE(folder.mkpath(kLegacy));
  ASSERT_TRUE(folder.mkpath(kCurrent));

  EXPECT_TRUE(MoveLegacyBundleToCurrentName(folder.filePath(kLegacy), {root.path()}).isEmpty());
  EXPECT_TRUE(folder.exists(kLegacy));
}

TEST(LegacyBundleNameTests, AppWithTheCurrentNameStays) {
  QTemporaryDir root;
  ASSERT_TRUE(root.isValid());
  QDir folder(root.path());
  ASSERT_TRUE(folder.mkpath(kCurrent));

  EXPECT_TRUE(MoveLegacyBundleToCurrentName(folder.filePath(kCurrent), {root.path()}).isEmpty());
  EXPECT_TRUE(folder.exists(kCurrent));
}

}  // namespace altraw::test
