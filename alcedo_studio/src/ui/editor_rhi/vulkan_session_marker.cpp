//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/vulkan_session_marker.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QSettings>
#include <QString>

#include "ui/editor_rhi/editor_backend_start_override.hpp"
#include "utils/diagnostics/error_record.hpp"

namespace alcedo::editor_rhi {
namespace {

constexpr auto kDriverIdentityKey = "gpu/vulkanSessionMarker/driverIdentity";
constexpr auto kAppVersionKey     = "gpu/vulkanSessionMarker/appVersion";
constexpr auto kStartedAtKey      = "gpu/vulkanSessionMarker/startedAt";
constexpr auto kProcessIdKey      = "gpu/vulkanSessionMarker/processId";
constexpr auto kGroup             = "gpu/vulkanSessionMarker";

auto           ReadString(QSettings& settings, const char* key) -> std::string {
  return settings.value(QLatin1String(key)).toString().toStdString();
}

}  // namespace

auto ReadVulkanSessionMarker(QSettings& settings) -> std::optional<VulkanSessionMarker> {
  VulkanSessionMarker value;
  value.driver_identity = ReadString(settings, kDriverIdentityKey);
  value.app_version     = ReadString(settings, kAppVersionKey);
  if (value.driver_identity.empty() && value.app_version.empty()) {
    return std::nullopt;
  }
  value.started_at = ReadString(settings, kStartedAtKey);
  value.process_id = settings.value(QLatin1String(kProcessIdKey)).toULongLong();
  return value;
}

void WriteVulkanSessionMarker(QSettings& settings, const VulkanSessionMarker& value) {
  settings.setValue(QLatin1String(kDriverIdentityKey),
                    QString::fromStdString(value.driver_identity));
  settings.setValue(QLatin1String(kAppVersionKey), QString::fromStdString(value.app_version));
  settings.setValue(QLatin1String(kStartedAtKey), QString::fromStdString(value.started_at));
  settings.setValue(QLatin1String(kProcessIdKey),
                    QVariant::fromValue<qulonglong>(value.process_id));
  // The marker must be on disk before the Vulkan context exists: a driver crash ends the process.
  settings.sync();
}

void ClearVulkanSessionMarker(QSettings& settings) {
  settings.remove(QLatin1String(kGroup));
  settings.sync();
}

auto EvaluateVulkanSessionMarker(const std::optional<VulkanSessionMarker>& stored,
                                 std::string_view                          current_driver_identity,
                                 std::string_view current_app_version) -> VulkanSessionMarkerState {
  if (!stored.has_value()) {
    return VulkanSessionMarkerState::None;
  }
  if (stored->driver_identity != current_driver_identity) {
    return VulkanSessionMarkerState::EndedByDriver;
  }
  if (stored->app_version != current_app_version) {
    return VulkanSessionMarkerState::EndedByAppVersion;
  }
  return VulkanSessionMarkerState::Crashed;
}

auto ToString(VulkanSessionMarkerState state) -> const char* {
  switch (state) {
    case VulkanSessionMarkerState::None:
      return "none";
    case VulkanSessionMarkerState::Crashed:
      return "crashed";
    case VulkanSessionMarkerState::EndedByDriver:
      return "ended_by_driver";
    case VulkanSessionMarkerState::EndedByAppVersion:
      return "ended_by_app_version";
  }
  return "unknown";
}

auto ToString(VulkanSessionMarkerAction action) -> const char* {
  switch (action) {
    case VulkanSessionMarkerAction::None:
      return "none";
    case VulkanSessionMarkerAction::Removed:
      return "removed";
    case VulkanSessionMarkerAction::Kept:
      return "kept";
    case VulkanSessionMarkerAction::UseFallback:
      return "use_fallback";
  }
  return "unknown";
}

auto PreviousSessionCrashedDetail(const VulkanSessionMarker& marker) -> std::string {
  return "The Vulkan session that started at " +
         (marker.started_at.empty() ? std::string("an unknown time") : marker.started_at) +
         " (process " + std::to_string(marker.process_id) +
         ") ended without a clean exit before its first editor frame showed. GPU driver: " +
         marker.driver_identity + ". Application version: " + marker.app_version + ".";
}

auto ResolveVulkanSessionMarker(QSettings& settings, const EditorBackendStartChoice& choice,
                                const std::string& driver_identity, const std::string& app_version)
    -> VulkanSessionMarkerResolution {
  VulkanSessionMarkerResolution resolution;
  resolution.marker = ReadVulkanSessionMarker(settings);
  resolution.state  = EvaluateVulkanSessionMarker(resolution.marker, driver_identity, app_version);
  switch (resolution.state) {
    case VulkanSessionMarkerState::None:
      return resolution;
    case VulkanSessionMarkerState::EndedByDriver:
    case VulkanSessionMarkerState::EndedByAppVersion:
      ClearVulkanSessionMarker(settings);
      resolution.action = VulkanSessionMarkerAction::Removed;
      return resolution;
    case VulkanSessionMarkerState::Crashed:
      break;
  }
  if (choice.source == EditorBackendSource::CommandLine) {
    resolution.action = VulkanSessionMarkerAction::Kept;
    return resolution;
  }
  if (choice.backend == EditorBackend::Vulkan && choice.vulkan_fallback.has_value()) {
    VulkanStartOverride value;
    value.category        = std::string(ErrorCategoryToken(ErrorCategory::PreviousSessionCrashed));
    value.detail          = PreviousSessionCrashedDetail(*resolution.marker);
    value.driver_identity = driver_identity;
    value.app_version     = app_version;
    WriteVulkanStartOverride(settings, value);
    resolution.written_override = std::move(value);
    resolution.action           = VulkanSessionMarkerAction::UseFallback;
  } else {
    resolution.action = VulkanSessionMarkerAction::Removed;
  }
  ClearVulkanSessionMarker(settings);
  return resolution;
}

auto VulkanSessionMarkerLogLine(const VulkanSessionMarkerResolution& resolution,
                                const std::string& driver_identity, const std::string& app_version)
    -> std::string {
  if (!resolution.marker.has_value()) {
    return {};
  }
  const VulkanSessionMarker& stored = *resolution.marker;
  return std::string("editor.backend.session_marker state=") + ToString(resolution.state) +
         " action=" + ToString(resolution.action) + " started_at=" + stored.started_at +
         " pid=" + std::to_string(stored.process_id) + " driver=\"" + driver_identity +
         "\" stored_driver=\"" + stored.driver_identity + "\" app=" + app_version +
         " stored_app=" + stored.app_version;
}

auto VulkanSessionMarkerForThisProcess(const std::string& driver_identity,
                                       const std::string& app_version) -> VulkanSessionMarker {
  VulkanSessionMarker marker;
  marker.driver_identity = driver_identity;
  marker.app_version     = app_version;
  marker.started_at      = QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString();
  marker.process_id      = static_cast<std::uint64_t>(QCoreApplication::applicationPid());
  return marker;
}

auto ClearVulkanSessionMarkerAtExit(QSettings& settings, int exit_code, bool photo_opened) -> bool {
  if (exit_code != 0 || photo_opened || !ReadVulkanSessionMarker(settings).has_value()) {
    return false;
  }
  ClearVulkanSessionMarker(settings);
  return true;
}

}  // namespace alcedo::editor_rhi
