//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>

namespace altraw {

/// Fraction of the physical memory that the thumbnail pixels of the process may use (#1549).
inline constexpr std::uint64_t kThumbnailMemoryFractionDivisor = 32;
/// Lower limit of the thumbnail memory limit.
inline constexpr std::uint64_t kThumbnailMemoryLowerLimitBytes = 128ull << 20;
/// Hard upper limit of the thumbnail memory limit. It never goes above 1.5 GiB; a change of it
/// or of the fraction needs a measurement with the baseline script of #1544.
inline constexpr std::uint64_t kThumbnailMemoryUpperLimitBytes = 1ull << 30;

/**
 * @brief The thumbnail memory limit of a computer with @p physical_bytes of physical memory:
 *        1/32 of it, between 128 MiB and 1 GiB.
 */
[[nodiscard]] constexpr auto ThumbnailMemoryLimitBytes(std::uint64_t physical_bytes)
    -> std::uint64_t {
  const std::uint64_t fraction = physical_bytes / kThumbnailMemoryFractionDivisor;
  return fraction < kThumbnailMemoryLowerLimitBytes   ? kThumbnailMemoryLowerLimitBytes
         : fraction > kThumbnailMemoryUpperLimitBytes ? kThumbnailMemoryUpperLimitBytes
                                                      : fraction;
}

/// The physical memory of the computer in bytes; 0 when the system does not report it.
[[nodiscard]] auto PhysicalMemoryBytes() -> std::uint64_t;

/**
 * @brief One byte limit for all thumbnail pixels of the process (#1549).
 *
 * The memory cache of a ThumbnailService owns the budget and counts its own entries. Other
 * holders of thumbnail pixels (the image store of the Library, ThumbnailImageStore) report
 * their bytes with @ref AddHeldBytes. A photo that is in both counts two times.
 *
 * When the held bytes grow, the budget calls the trim handler of the owner, which removes
 * unpinned entries of the least recent use until the total is at or below the limit.
 *
 * Thread: any thread. The trim handler runs on the thread that reports the bytes, with no lock
 * of the budget held.
 */
class ThumbnailMemoryBudget {
 public:
  explicit ThumbnailMemoryBudget(std::size_t limit_bytes) : limit_bytes_(limit_bytes) {}

  ThumbnailMemoryBudget(const ThumbnailMemoryBudget&)                    = delete;
  auto operator=(const ThumbnailMemoryBudget&) -> ThumbnailMemoryBudget& = delete;

  [[nodiscard]] auto LimitBytes() const -> std::size_t {
    return limit_bytes_.load(std::memory_order_relaxed);
  }
  /**
   * @brief Set another limit and trim to it. The owner computes the limit one time at its
   *        start; tests set a smaller one.
   */
  void               SetLimitBytes(std::size_t limit_bytes);

  /// Bytes that the other holders report.
  [[nodiscard]] auto HeldBytes() const -> std::size_t {
    return held_bytes_.load(std::memory_order_relaxed);
  }
  /// Add @p delta to the held bytes. A growth calls the trim handler.
  void               AddHeldBytes(std::ptrdiff_t delta);

  /// Set the function that trims the owner's entries to the limit. Null removes it.
  void               SetTrimHandler(std::function<void()> handler);

 private:
  void Trim();

  std::atomic<std::size_t> limit_bytes_;
  std::atomic<std::size_t> held_bytes_{0};
  std::mutex               handler_mutex_;
  std::function<void()>    trim_handler_;
};

}  // namespace altraw
