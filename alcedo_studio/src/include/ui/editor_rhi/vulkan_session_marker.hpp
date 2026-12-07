//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "ui/editor_rhi/editor_backend.hpp"

class QSettings;

namespace alcedo::editor_rhi {

// The Vulkan session marker (#1303). A GUI start on Vulkan writes it to the application settings,
// under gpu/vulkanSessionMarker/, before it creates the Vulkan context. The session removes it when
// the first editor frame shows, and at a clean exit of a session that opened no photo. A start that
// finds it knows that the last Vulkan session ended in a crash or a hang of the GPU driver before
// that point: the start writes the Vulkan start override with the category
// `previous_session_crashed` and starts on the fallback backend.
//
// The headless host and alcedo-cli sessions write no marker (a script can stop them at any time)
// and leave a stored one for the next GUI start.
struct VulkanSessionMarker {
  // CurrentGpuDriverIdentity() and CurrentApplicationVersion() of the session that wrote it.
  std::string   driver_identity;
  std::string   app_version;
  // The start time of that session, ISO 8601 UTC, and its process id: the detail of the record.
  std::string   started_at;
  std::uint64_t process_id = 0;
};

// The stored marker, or nullopt when none is stored. A marker without a driver identity is not a
// marker.
[[nodiscard]] auto ReadVulkanSessionMarker(QSettings& settings)
    -> std::optional<VulkanSessionMarker>;
void WriteVulkanSessionMarker(QSettings& settings, const VulkanSessionMarker& value);
void ClearVulkanSessionMarker(QSettings& settings);

enum class VulkanSessionMarkerState {
  None,               // no marker is stored
  Crashed,            // the last Vulkan session of this driver and version did not end cleanly
  EndedByDriver,      // the GPU driver identity changed: the marker is removed
  EndedByAppVersion,  // the application version changed: the marker is removed
};

// The state of @p stored for the current driver identity and application version. A driver change
// is checked first, as for the Vulkan start override.
[[nodiscard]] auto EvaluateVulkanSessionMarker(const std::optional<VulkanSessionMarker>& stored,
                                               std::string_view current_driver_identity,
                                               std::string_view current_app_version)
    -> VulkanSessionMarkerState;

[[nodiscard]] auto ToString(VulkanSessionMarkerState state) -> const char*;

// What a GUI start did with the stored marker.
enum class VulkanSessionMarkerAction {
  None,         // no marker is stored
  Removed,      // the marker ended (driver, version), or the start is not a Vulkan start
  Kept,         // a start with --editor-backend: the marker stays for the next start
  UseFallback,  // the start uses the fallback backend; the start override is written
};

[[nodiscard]] auto ToString(VulkanSessionMarkerAction action) -> const char*;

struct VulkanSessionMarkerResolution {
  VulkanSessionMarkerState           state  = VulkanSessionMarkerState::None;
  VulkanSessionMarkerAction          action = VulkanSessionMarkerAction::None;
  std::optional<VulkanSessionMarker> marker;  // the stored value, also when it was removed
  // The Vulkan start override that the start wrote (action UseFallback).
  std::optional<VulkanStartOverride> written_override;
};

// The detail text of the `previous_session_crashed` record of @p marker.
[[nodiscard]] auto PreviousSessionCrashedDetail(const VulkanSessionMarker& marker) -> std::string;

// The marker rule of a GUI start, after ChooseEditorBackendForStart:
// - an ended marker (EvaluateVulkanSessionMarker) is removed;
// - a Crashed marker and a start without --editor-backend whose choice is Vulkan with a fallback
//   backend: the start writes the Vulkan start override (category `previous_session_crashed`,
//   detail PreviousSessionCrashedDetail, this driver identity and version), removes the marker,
//   and uses the fallback backend (UseFallback);
// - a Crashed marker and another start without --editor-backend (an active start override, a
//   saved backend that is not Vulkan) removes the marker: that start is not on Vulkan;
// - a start with --editor-backend keeps it (a Vulkan start writes its own marker over it).
[[nodiscard]] auto ResolveVulkanSessionMarker(QSettings&                      settings,
                                              const EditorBackendStartChoice& choice,
                                              const std::string&              driver_identity,
                                              const std::string&              app_version)
    -> VulkanSessionMarkerResolution;

// The log line of a start with a stored marker: `editor.backend.session_marker state=<state>
// action=<action> started_at=<time> pid=<id> driver="<identity>" stored_driver="<identity>"
// app=<version> stored_app=<version>`; empty when no marker is stored.
[[nodiscard]] auto VulkanSessionMarkerLogLine(const VulkanSessionMarkerResolution& resolution,
                                              const std::string&                   driver_identity,
                                              const std::string& app_version) -> std::string;

// The marker of a session of this process that starts now.
[[nodiscard]] auto VulkanSessionMarkerForThisProcess(const std::string& driver_identity,
                                                     const std::string& app_version)
    -> VulkanSessionMarker;

// The end of a GUI session: the marker is removed at a clean exit (exit code 0) of a session that
// opened no photo. Returns true when it removed the marker. A session that opened a photo removed
// it at its first frame; when no frame showed, the marker stays.
auto ClearVulkanSessionMarkerAtExit(QSettings& settings, int exit_code, bool photo_opened) -> bool;

}  // namespace alcedo::editor_rhi
