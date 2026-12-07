//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVector>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "app/download_service.hpp"
#include "app/lut_library_service.hpp"
#include "app/lut_package_manifest.hpp"
#include "app/package_archive_download.hpp"
#include "app/package_error_records.hpp"
#include "app/signed_feed_fetch.hpp"

namespace alcedo {

/// Persistent LUT feed trust state, separate from the software-update sequence.
class LutPackagePreferences {
 public:
  virtual ~LutPackagePreferences()                                  = default;
  /// Highest feed sequence accepted so far; 1 before the first check.
  [[nodiscard]] virtual auto LoadTrustedSequence() const -> quint64 = 0;
  virtual void               SaveTrustedSequence(quint64 sequence)  = 0;
};

/// QSettings-backed preferences (`lut/packages/highestTrustedSequence`).
class SettingsLutPackagePreferences final : public LutPackagePreferences {
 public:
  [[nodiscard]] auto LoadTrustedSequence() const -> quint64 override;
  void               SaveTrustedSequence(quint64 sequence) override;
};

struct LutPackageServiceOptions {
  /// Signed feed URL (`ALCEDO_LUT_PACKAGE_FEED_URL`). Empty disables packages.
  QUrl                                      feed_url;
  /// 32-byte Ed25519 public key (the software-update key).
  QByteArray                                public_key;
  /// Defaults to an HTTPS GET restricted to the feed host.
  FeedFileFetch                             fetch;
  /// Required.
  std::unique_ptr<PackageArchiveDownloader> downloader;
  /// Defaults to SettingsLutPackagePreferences.
  std::unique_ptr<LutPackagePreferences>    preferences;

  /// Feed URL and key from this build's compile definitions.
  [[nodiscard]] static auto                 FromBuildConfiguration() -> LutPackageServiceOptions;
};

/// Per-package state shown by Settings.
enum class LutPackageStatus {
  kNotInstalled,
  kCurrent,
  kUpdateAvailable,
  kRepairRequired,
  kChecking,
  kDownloading,
  kVerifying,
  kInstalling,
  /// The installed package is being removed (LutLibraryService::RemovePackage).
  kRemoving,
  kError
};

/// Comparison of one signed descriptor with the local installation.
struct LutPackageComparison {
  LutPackageStatus status           = LutPackageStatus::kNotInstalled;
  /// Installed LUT count and canonical digest computed from the published inventory.
  std::uint64_t    local_file_count = 0;
  std::string      local_inventory_sha256;
  /// False when the inventory is incomplete: an old summary is not proof of
  /// current on-disk integrity (plan 4.4).
  bool             local_verification_complete = false;
};

/// The one package action Settings offers for a package row.
enum class LutPackageAction { kNone, kInstall, kUpdate, kRepair, kRetry };

/// Action offered for a package in @p status. Current, Checking, and the transfer
/// stages offer none; Error offers Retry, which starts the same installation again.
[[nodiscard]] auto      LutPackageActionFor(LutPackageStatus status) -> LutPackageAction;

/// Compare @p descriptor with the installed package, using only the published
/// inventory of @p library (no file is read or hashed).
///
/// Not installed: no receipt. Update available: the receipt's verified digest
/// differs from the descriptor. Current: the installed entries produce the
/// descriptor's count and digest. Repair required: the receipt matches but the
/// installed entries do not (changed bytes, missing files, or a file whose
/// declared origin changed). Pure function of its inputs.
[[nodiscard]] auto      CompareLutPackage(const LutPackageDescriptor& descriptor,
                                          const LutLibraryService&    library) -> LutPackageComparison;

/// Owner of the signed LUT package feed state and the per-package check,
/// download, update, and repair actions
/// (docs/roadmap/alcedo_studio/ui/lut_library_and_package_management_plan.md L3).
///
/// Nothing runs at construction: the feed is fetched only by CheckPackages()
/// (Settings opening or an explicit retry), and an archive is downloaded only by
/// InstallPackage(). The download uses the shared transfer admission; extraction
/// and activation run as a LutLibraryService operation, so the library owner
/// serializes them with refresh, import, and root changes.
///
/// Thread affinity: all methods and signals on the owner (GUI) thread.
class LutPackageService final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool enabled READ enabled CONSTANT)
  Q_PROPERTY(bool checking READ checking NOTIFY StateChanged)
  Q_PROPERTY(bool checked READ checked NOTIFY StateChanged)
  Q_PROPERTY(QString lastError READ last_error NOTIFY StateChanged)
  /// The category token of lastError (#1304): `package_check_failed`, or "" without an error.
  Q_PROPERTY(QString lastErrorCategory READ last_error_category NOTIFY StateChanged)
  Q_PROPERTY(QVariantList packages READ packages NOTIFY StateChanged)

 public:
  struct PackageState {
    LutPackageDescriptor descriptor;
    LutPackageComparison comparison;
    /// Effective status: a transfer stage while an action runs, else the comparison.
    LutPackageStatus     status   = LutPackageStatus::kNotInstalled;
    double               progress = 0.0;
    QString              error;
  };

  LutPackageService(LutPackageServiceOptions options, LutLibraryService& library,
                    QObject* parent = nullptr);
  ~LutPackageService() override;

  LutPackageService(const LutPackageService&)            = delete;
  LutPackageService& operator=(const LutPackageService&) = delete;

  [[nodiscard]] auto enabled() const -> bool;
  [[nodiscard]] auto checking() const -> bool { return checking_; }
  [[nodiscard]] auto checked() const -> bool { return !feed_manifest_.isEmpty(); }
  [[nodiscard]] auto last_error() const -> QString { return last_error_; }
  [[nodiscard]] auto last_error_category() const -> QString {
    return last_error_.isEmpty() ? QString()
                                 : PackageErrorCategoryToken(ErrorCategory::PackageCheckFailed);
  }
  /// The sink of the error record of each new error of the check and the packages (#1304).
  void SetErrorRecordSink(PackageErrorRecords::Sink sink) {
    error_records_.SetSink(std::move(sink));
  }
  /// One map per listed package for Settings: `id`, `name` (feed name, else the ID),
  /// `revision`, `installedRevision`, `fileCount`, `installedFileCount`, `archiveBytes`,
  /// `status` (LutPackageStatus name), `action` ("", "install", "update", "repair",
  /// "retry"), `busy` (a transfer stage or the removal runs), `cancelable`, `removable`
  /// (installed and no package action or check runs), `localVerificationComplete`,
  /// `progress` (0-1, download), `error`, and `errorCategory` (`package_install_failed`,
  /// `package_remove_failed`, or "", #1304). Installed packages the feed does not list
  /// (the feed was not checked, failed, or dropped them) follow with status `installed`,
  /// so they can still be removed.
  [[nodiscard]] auto packages() const -> QVariantList;
  /// Scoped const read of one package; nullptr when the feed does not list it.
  [[nodiscard]] auto Package(const QString& package_id) const -> const PackageState*;
  [[nodiscard]] auto Packages() const -> const std::vector<PackageState>& { return packages_; }

  /// Fetch and verify the signed feed, then compare every listed package with
  /// the local inventory. Never downloads an archive. Requests one inventory
  /// refresh when the local verification is incomplete. Returns false when
  /// disabled, already checking, or while a package action runs.
  auto               CheckPackages() -> bool;
  /// Download, verify, and activate @p package_id from the last verified feed.
  /// Returns false (with the package error set) when the package is unknown or
  /// busy, or when the shared transfer admission rejects the download.
  auto               InstallPackage(const QString& package_id) -> bool;
  /// Cancel a download or a pre-commit installation of @p package_id.
  auto               CancelInstall(const QString& package_id) -> bool;
  /// Remove the installed package @p package_id through the library
  /// (LutLibraryService::RemovePackage). Works without a feed check. Returns false (with the
  /// package error set) while another package action, a check, or a library operation runs.
  auto               RemovePackage(const QString& package_id) -> bool;
  /// Cancel an active download and ignore later completions. Idempotent.
  void               Shutdown();

  Q_INVOKABLE bool   checkPackages() { return CheckPackages(); }
  Q_INVOKABLE bool   installPackage(const QString& id) { return InstallPackage(id); }
  Q_INVOKABLE bool   cancelInstall(const QString& id) { return CancelInstall(id); }
  Q_INVOKABLE bool   removePackage(const QString& id) { return RemovePackage(id); }

 signals:
  void StateChanged();
  void PackageChanged(const QString& package_id);

 private:
  void FetchSmallFile(const QUrl& url, qint64 maximum_bytes,
                      std::function<void(QByteArray, QString)> done);
  void HandleFeed(QByteArray manifest_bytes, QByteArray signature_text);
  void FailCheck(QString message);
  void RecomputeComparisons();
  void StartActivation(const QString& package_id);
  void OnLibraryOperationFinished(LutLibraryService::Operation operation,
                                  LutLibraryService::Status    status);
  void SetPackageStatus(const QString& package_id, LutPackageStatus status, QString error = {});
  [[nodiscard]] auto        MutablePackage(const QString& package_id) -> PackageState*;
  [[nodiscard]] auto        ArchivePath(const PackageState& package) const -> std::filesystem::path;
  [[nodiscard]] auto        ActionRunning() const -> bool { return !active_package_id_.isEmpty(); }

  LutPackageServiceOptions  options_;
  LutLibraryService&        library_;
  QNetworkAccessManager     network_;
  std::vector<PackageState> packages_;
  quint64                   feed_sequence_ = 0;
  /// Exact bytes of the last verified feed and its signature (install evidence).
  QByteArray                feed_manifest_;
  QByteArray                feed_signature_;
  QString                   last_error_;
  PackageErrorRecords       error_records_;
  /// Reports each new error of the check and the packages (#1304).
  void                      ReportErrors();
  /// The single package action (download or activation) that is running.
  QString                   active_package_id_;
  QString                   active_request_id_;
  bool                      activation_pending_ = false;
  bool                      activating_         = false;
  /// The active package action is a removal, not an installation.
  bool                      removing_           = false;
  /// Last failed removal. Kept apart from PackageState::error, whose Error status offers
  /// Retry (a reinstallation); a removal failure leaves the package's status as it was.
  QString                   removal_error_package_id_;
  QString                   removal_error_;
  bool                      checking_           = false;
  bool                      shut_down_          = false;
};

}  // namespace alcedo
