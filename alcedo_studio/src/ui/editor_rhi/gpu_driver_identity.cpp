//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/gpu_driver_identity.hpp"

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

// The settings group of the Vulkan start override of older versions (#1300).
constexpr auto kRetiredStartOverrideGroup = "gpu/vulkanStartOverride";
// The settings group of the Vulkan session marker of older versions (#1303).
constexpr auto kRetiredSessionKeysGroup = "gpu/vulkanSessionMarker";
// The backend choice of Settings > Acceleration of older versions (#1417).
constexpr auto kRetiredBackendChoiceKey = "gpu/acceleratorBackend";

// Removes the keys of @p group. Returns true when the group held a key.
auto RemoveSettingsGroup(QSettings& settings, const char* group) -> bool {
  settings.beginGroup(QLatin1String(group));
  const bool stored = !settings.allKeys().isEmpty();
  settings.endGroup();
  if (!stored) {
    return false;
  }
  settings.remove(QLatin1String(group));
  settings.sync();
  return true;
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

auto CurrentGpuDriverIdentity() -> std::string {
#if defined(_WIN32)
  return DxgiDriverIdentity();
#else
  // macOS: the GPU drivers and MoltenVK's Metal come with the system. Linux: the kernel version.
  return QSysInfo::kernelType().toStdString() + ' ' + QSysInfo::kernelVersion().toStdString();
#endif
}

auto CurrentApplicationVersion() -> std::string { return ALCEDO_APP_VERSION; }

auto RemoveRetiredVulkanStartOverride(QSettings& settings) -> bool {
  return RemoveSettingsGroup(settings, kRetiredStartOverrideGroup);
}

auto RemoveRetiredVulkanSessionKeys(QSettings& settings) -> bool {
  return RemoveSettingsGroup(settings, kRetiredSessionKeysGroup);
}

auto RemoveRetiredBackendChoice(QSettings& settings) -> bool {
  if (!settings.contains(QLatin1String(kRetiredBackendChoiceKey))) {
    return false;
  }
  settings.remove(QLatin1String(kRetiredBackendChoiceKey));
  settings.sync();
  return true;
}

}  // namespace alcedo::editor_rhi
