//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/thumbnail_memory_budget.hpp"

#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/types.h>
#else
#include <unistd.h>
#endif

namespace altraw {

auto PhysicalMemoryBytes() -> std::uint64_t {
#if defined(_WIN32)
  // The installed memory: a computer with 16 GiB reports 16 GiB, not the part that the firmware
  // keeps.
  ULONGLONG installed_kib = 0;
  if (GetPhysicallyInstalledSystemMemory(&installed_kib) && installed_kib > 0) {
    return static_cast<std::uint64_t>(installed_kib) * 1024u;
  }
  MEMORYSTATUSEX status{};
  status.dwLength = sizeof(status);
  if (GlobalMemoryStatusEx(&status)) {
    return static_cast<std::uint64_t>(status.ullTotalPhys);
  }
  return 0;
#elif defined(__APPLE__)
  std::uint64_t bytes = 0;
  std::size_t   size  = sizeof(bytes);
  if (sysctlbyname("hw.memsize", &bytes, &size, nullptr, 0) != 0) {
    return 0;
  }
  return bytes;
#else
  const long pages     = sysconf(_SC_PHYS_PAGES);
  const long page_size = sysconf(_SC_PAGE_SIZE);
  if (pages <= 0 || page_size <= 0) {
    return 0;
  }
  return static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(page_size);
#endif
}

void ThumbnailMemoryBudget::SetLimitBytes(std::size_t limit_bytes) {
  limit_bytes_.store(limit_bytes, std::memory_order_relaxed);
  Trim();
}

void ThumbnailMemoryBudget::AddHeldBytes(std::ptrdiff_t delta) {
  if (delta == 0) {
    return;
  }
  // Two's complement: a negative delta subtracts.
  held_bytes_.fetch_add(static_cast<std::size_t>(delta), std::memory_order_relaxed);
  if (delta > 0) {
    Trim();
  }
}

void ThumbnailMemoryBudget::SetTrimHandler(std::function<void()> handler) {
  std::lock_guard lock(handler_mutex_);
  trim_handler_ = std::move(handler);
}

void ThumbnailMemoryBudget::Trim() {
  std::function<void()> handler;
  {
    std::lock_guard lock(handler_mutex_);
    handler = trim_handler_;
  }
  if (handler) {
    handler();
  }
}

}  // namespace altraw
