//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/editor_backend_start_override.hpp"

#include <QSettings>
#include <QString>
#include <QSysInfo>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <dxgi.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <vector>
#endif

#ifndef ALCEDO_APP_VERSION
#define ALCEDO_APP_VERSION "0.0.0"
#endif

namespace alcedo::editor_rhi {
namespace {

constexpr auto kCategoryKey       = "gpu/vulkanStartOverride/category";
constexpr auto kDetailKey         = "gpu/vulkanStartOverride/detail";
constexpr auto kDriverIdentityKey = "gpu/vulkanStartOverride/driverIdentity";
constexpr auto kAppVersionKey     = "gpu/vulkanStartOverride/appVersion";
constexpr auto kGroup             = "gpu/vulkanStartOverride";

auto ReadString(QSettings& settings, const char* key) -> std::string {
  return settings.value(QLatin1String(key)).toString().toStdString();
}

#if defined(_WIN32)
// "<description> [<vendor>:<device>] <a>.<b>.<c>.<d>" for each hardware adapter, joined by "; ".
auto DxgiDriverIdentity() -> std::string {
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
    return {};
  }
  std::vector<std::string>              entries;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; factory->EnumAdapters1(index, &adapter) != DXGI_ERROR_NOT_FOUND; ++index) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
      continue;
    }
    // The user-mode driver version; IDXGIDevice is the documented interface of the query.
    LARGE_INTEGER umd_version{};
    std::string   version = "unknown";
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd_version))) {
      char buffer[64];
      std::snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u",
                    static_cast<unsigned>(HIWORD(umd_version.HighPart)),
                    static_cast<unsigned>(LOWORD(umd_version.HighPart)),
                    static_cast<unsigned>(HIWORD(umd_version.LowPart)),
                    static_cast<unsigned>(LOWORD(umd_version.LowPart)));
      version = buffer;
    }
    char ids[32];
    std::snprintf(ids, sizeof(ids), "[%04x:%04x]", static_cast<unsigned>(desc.VendorId),
                  static_cast<unsigned>(desc.DeviceId));
    const std::string entry = QString::fromWCharArray(desc.Description).trimmed().toStdString() +
                              ' ' + ids + ' ' + version;
    // DXGI can list one adapter more than one time (one entry for each output group).
    if (std::find(entries.begin(), entries.end(), entry) == entries.end()) {
      entries.push_back(entry);
    }
  }
  std::string identity;
  for (const std::string& entry : entries) {
    if (!identity.empty()) {
      identity += "; ";
    }
    identity += entry;
  }
  return identity;
}
#endif

}  // namespace

auto ReadVulkanStartOverride(QSettings& settings) -> std::optional<VulkanStartOverride> {
  VulkanStartOverride value;
  value.category = ReadString(settings, kCategoryKey);
  if (value.category.empty()) {
    return std::nullopt;
  }
  value.detail          = ReadString(settings, kDetailKey);
  value.driver_identity = ReadString(settings, kDriverIdentityKey);
  value.app_version     = ReadString(settings, kAppVersionKey);
  return value;
}

void WriteVulkanStartOverride(QSettings& settings, const VulkanStartOverride& value) {
  settings.setValue(QLatin1String(kCategoryKey), QString::fromStdString(value.category));
  settings.setValue(QLatin1String(kDetailKey), QString::fromStdString(value.detail));
  settings.setValue(QLatin1String(kDriverIdentityKey),
                    QString::fromStdString(value.driver_identity));
  settings.setValue(QLatin1String(kAppVersionKey), QString::fromStdString(value.app_version));
  settings.sync();
}

void ClearVulkanStartOverride(QSettings& settings) {
  settings.remove(QLatin1String(kGroup));
  settings.sync();
}

auto CurrentGpuDriverIdentity() -> std::string {
#if defined(_WIN32)
  return DxgiDriverIdentity();
#else
  // macOS: the GPU drivers and MoltenVK's Metal come with the system; Linux has no Vulkan start.
  return QSysInfo::kernelType().toStdString() + ' ' + QSysInfo::kernelVersion().toStdString();
#endif
}

auto CurrentApplicationVersion() -> std::string { return ALCEDO_APP_VERSION; }

auto ResolveVulkanStartOverride(QSettings& settings, const std::string& driver_identity,
                                const std::string& app_version) -> VulkanStartOverrideResolution {
  VulkanStartOverrideResolution resolution;
  resolution.driver_identity = driver_identity;
  resolution.app_version     = app_version;
  resolution.override_value  = ReadVulkanStartOverride(settings);
  resolution.state =
      EvaluateVulkanStartOverride(resolution.override_value, driver_identity, app_version);
  if (resolution.state == VulkanStartOverrideState::EndedByDriver ||
      resolution.state == VulkanStartOverrideState::EndedByAppVersion) {
    ClearVulkanStartOverride(settings);
  }
  return resolution;
}

auto ResolveVulkanStartOverrideForStart(QSettings& settings) -> VulkanStartOverrideResolution {
  return ResolveVulkanStartOverride(settings, CurrentGpuDriverIdentity(),
                                    CurrentApplicationVersion());
}

auto VulkanStartOverrideLogLine(const VulkanStartOverrideResolution& resolution) -> std::string {
  if (!resolution.override_value.has_value()) {
    return {};
  }
  const VulkanStartOverride& stored = *resolution.override_value;
  return std::string("editor.backend.start_override state=") + ToString(resolution.state) +
         " category=" + stored.category + " driver=\"" + resolution.driver_identity +
         "\" stored_driver=\"" + stored.driver_identity + "\" app=" + resolution.app_version +
         " stored_app=" + stored.app_version;
}

}  // namespace alcedo::editor_rhi
