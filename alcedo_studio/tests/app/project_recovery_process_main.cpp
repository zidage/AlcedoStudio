//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <QCoreApplication>
#include <QFile>
#include <QStringList>
#include <cstdio>
#include <filesystem>
#include <stdexcept>

#include "app/project_package_service.hpp"
#include "app/project_recovery_open.hpp"

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  const auto       args = app.arguments();
  if (args.size() != 4) {
    return 2;
  }
  try {
    const std::filesystem::path root(args[1].toStdWString());
    const std::filesystem::path package(args[2].toStdWString());
    const bool                  reopening = args[3] == QStringLiteral("reopen");
    const auto                  workspace = root / (reopening ? "reopened" : "child");
    std::filesystem::create_directories(workspace);
    auto opened =
        alcedo::OpenProjectWithRecovery(root, package, workspace, QStringLiteral("child"));
    if (!opened.project) {
      throw std::runtime_error("Recovery unexpectedly requires a choice");
    }
    auto& project = *opened.project;
    if (reopening) {
      auto&      images = project.GetStorage()->GetImageStore();
      const auto first  = images.GetImageById(1);
      const auto second = images.GetImageById(2);
      if (!first || !second || first->exif_display_.rating_ != 3 ||
          second->exif_display_.rating_ != 5) {
        throw std::runtime_error("The reopened database did not contain both ratings");
      }
      return 0;
    }
    auto&      recovery = *project.GetRecoveryStore();
    const auto commit   = [&](alcedo::ProjectRatingRecoveryRecord rating) {
      recovery.CommitRating(rating, [&] { project.ReplayRecoveryRating(rating); });
    };
    commit({1, 3});
    if (args[3] == QStringLiteral("append")) {
      QFile file(QString::fromStdWString(recovery.journal_path().wstring()));
      if (!file.open(QIODevice::Append) || file.write("AR", 2) != 2 || !file.flush()) {
        throw std::runtime_error("Could not write the interrupted journal prefix");
      }
    } else if (args[3] == QStringLiteral("replace") || args[3] == QStringLiteral("prepare")) {
      QString    error;
      const auto snapshot = workspace / "capture.db";
      const auto metadata = workspace / "capture.json";
      const auto packages = project.GetProjectPackageService();
      const auto offset   = recovery.Capture([&] {
        if (!packages->CreateLiveDbSnapshot(opened.project, snapshot, &error)) {
          throw std::runtime_error(error.toStdString());
        }
      });
      project.WritePackageMetadata(metadata, snapshot);
      if (!packages->SaveProjectPackage(package, metadata, snapshot, &error,
                                        [&](uint64_t checksum) {
                                          recovery.RecordPrepared({checksum, offset});
                                          commit({2, 5});
                                          if (args[3] == QStringLiteral("prepare")) {
                                            std::puts("ready");
                                            std::fflush(stdout);
                                            app.exec();
                                          }
                                        })) {
        throw std::runtime_error(error.toStdString());
      }
    } else {
      return 2;
    }

    std::puts("ready");
    std::fflush(stdout);
    return app.exec();
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
