//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

// clang-format off
#include <volk.h>
// clang-format on

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace alcedo {

/// The kind of work that a band of the export split divides (plan section 4.2, phase VK17).
enum class VulkanBandKind : std::uint32_t {
  Dispatch = 1,  ///< A kernel dispatch; the unit is one row of workgroups on the split axis.
  Download = 2,  ///< An image copy to host memory; the unit is @ref kVulkanDownloadBandRows rows.
  Upload   = 3,  ///< A copy from host memory to a buffer; the unit is @ref kVulkanUploadBandBytes.
};

/// Rows of one unit of a banded download.
inline constexpr std::uint32_t kVulkanDownloadBandRows = 16;
/// Bytes of one unit of a banded upload.
inline constexpr std::uint32_t kVulkanUploadBandBytes  = std::uint32_t{1} << 20;

/**
 * @brief The work whose time per unit the export split measures: the kernel (its pipeline) or
 * the copy, and the size (the workgroup count, or the width and the texel bytes).
 */
struct VulkanBandKey {
  VulkanBandKind kind      = VulkanBandKind::Dispatch;
  std::uint64_t  operation = 0;
  std::uint64_t  shape     = 0;

  friend auto    operator==(const VulkanBandKey&, const VulkanBandKey&) -> bool = default;
};

struct VulkanBandKeyHash {
  auto operator()(const VulkanBandKey& key) const noexcept -> std::size_t {
    std::uint64_t value = key.operation * 0x9E3779B97F4A7C15ULL;
    value ^= key.shape + 0x7F4A7C159E3779B9ULL + (value << 6) + (value >> 2);
    value ^= static_cast<std::uint64_t>(key.kind) << 61;
    return static_cast<std::size_t>(value);
  }
};

/// The units of one band, and whether the band measures work of no known time.
struct VulkanBandPlan {
  std::uint32_t units = 0;
  bool          probe = false;
};

/**
 * @brief The timestamps and the time table of the export split (plan section 4.2, VX3).
 *
 * An export render goes to the pipeline queue in submissions of at most @ref kBudgetNs of GPU
 * time, one at a time. The estimate of a band is its unit count times the time per unit of the
 * same key, from the timestamps of the earlier submissions of this command context. Work of no
 * known time runs one unit first (the probe); its submission gives the time per unit.
 *
 * Each recording of the split has a query pool: timestamp 0 after the first barrier, one
 * timestamp before and one after each band (so the time of a band has no earlier command of the
 * recording in it), and one before the end of the recording. A batch keeps its pool until its
 * fence signals; @ref ReadCompleted then reads it, updates the time table, and records the
 * measured time of the submission.
 *
 * Not thread-safe; the thread of the command context uses it.
 */
class VulkanSubmissionSplit {
 public:
  /// Plan section 4.2: the most GPU time of one export submission (VX3).
  static constexpr double        kBudgetNs         = 8.0e6;
  /// The estimated GPU time that a submission is filled to: the rest of @ref kBudgetNs absorbs
  /// the variation of the measured time per unit.
  static constexpr double        kFillNs           = 5.0e6;
  /// The estimate of one unit of work of no known time.
  static constexpr double        kUnknownUnitNs    = 1.0e6;
  /// Timestamps of one recording.
  static constexpr std::uint32_t kQueryCapacity    = 256;
  /// The least estimate of a copy between host memory and the device, per MiB (10 GB/s). A short
  /// copy measures a bandwidth that a long one does not reach (on the RTX 3080 Laptop GPU a 1 MiB
  /// upload took 0.004 ms, an 88 MiB upload 7.1 ms).
  static constexpr double        kHostCopyNsPerMiB = 1.0e5;
  /// A band of a key has at most this many times the units of its largest measured band. The cost
  /// of a row depends on the rows of some kernels (highlight reconstruction, the diffusion decode),
  /// so an estimate from one row can be low for the next hundred (Iris Xe: 2.4 times).
  static constexpr std::uint32_t kBandGrowth       = 4;
  /// The largest @ref Slowdown.
  static constexpr double        kMaxSlowdown      = 4.0;

  VulkanSubmissionSplit(const VolkDeviceTable& functions, VkDevice device, double period_ns,
                        std::uint32_t valid_bits);
  ~VulkanSubmissionSplit();
  VulkanSubmissionSplit(const VulkanSubmissionSplit&)                                  = delete;
  auto               operator=(const VulkanSubmissionSplit&) -> VulkanSubmissionSplit& = delete;

  /// Takes a query pool for the new recording @p command_buffer and writes timestamp 0.
  void               OpenRecording(VkCommandBuffer command_buffer);
  /// True when the open recording has a query pool.
  [[nodiscard]] auto RecordingIsTimed() const -> bool { return recording_pool_ != VK_NULL_HANDLE; }
  /// Writes the last timestamp; the returned pool belongs to the batch of the recording.
  [[nodiscard]] auto CloseRecording(VkCommandBuffer command_buffer) -> VkQueryPool;
  /// Gives the pool of a recording that was not submitted back.
  void               DiscardRecording() noexcept;
  /**
   * @brief Reads the timestamps of the completed batch of @p pool, updates the time table, and
   * records the time of the submission. The pool returns for reuse.
   */
  void               ReadCompleted(VkQueryPool pool) noexcept;
  /// Gives the pool of a batch that will not be read (a lost device) back.
  void               ReleasePool(VkQueryPool pool) noexcept;

  /// The time per unit of @p key, when a submission measured it; for a host copy at least
  /// @ref kHostCopyNsPerMiB.
  [[nodiscard]] auto UnitNs(const VulkanBandKey& key) const -> std::optional<double>;
  /**
   * @brief The measured band time of the recent submissions over their estimate, at least 1.
   *
   * The time per unit of a key comes from earlier submissions; a GPU that lowers its clock
   * between submissions (Iris Xe) then runs every key slower than its table entry. The planning
   * multiplies each estimate by this value.
   */
  [[nodiscard]] auto Slowdown() const -> double { return slowdown_; }
  /// The units of the largest measured band of @p key, or 0.
  [[nodiscard]] auto MeasuredUnits(const VulkanBandKey& key) const -> std::uint32_t;
  /// The estimated GPU time of the bands of the open recording.
  [[nodiscard]] auto RecordedEstimateNs() const -> double { return recorded_estimate_ns_; }
  /// True when the open recording has room for the two timestamps of a band and the last one.
  [[nodiscard]] auto HasTimestampRoom() const -> bool { return next_query_ + 3 <= kQueryCapacity; }
  /// Writes the timestamp before a band; the commands of the band follow.
  void               BeginBand(VkCommandBuffer command_buffer);
  /// Writes the timestamp after a band of @p units units of @p key, and adds its estimate.
  /// @p label names the work in the log of a submission above the budget.
  void EndBand(VkCommandBuffer command_buffer, const VulkanBandKey& key, std::uint32_t units,
               std::string_view label);

  /// The measured GPU time of each submission since @ref ClearMeasurements, in milliseconds.
  [[nodiscard]] auto SubmissionMilliseconds() const -> const std::vector<double>& {
    return submission_ms_;
  }
  void               ClearMeasurements() { submission_ms_.clear(); }
  /// Query pools that this split created.
  [[nodiscard]] auto QueryPoolCreateCount() const -> std::uint64_t { return pool_create_count_; }

 private:
  struct Slot {
    VulkanBandKey key;
    std::uint32_t units                = 0;
    std::uint32_t begin                = 0;      ///< query before the band
    std::uint32_t end                  = 0;      ///< query after the band
    double        estimate_ns          = 0.0;    ///< the estimate when the band was recorded
    bool          estimated_from_table = false;  ///< false for a probe
    std::string   label;
  };
  struct SubmittedRecording {
    std::vector<Slot> bands;  ///< not `slots`: Qt defines that name as a macro
    std::uint32_t     query_count = 0;
  };

  [[nodiscard]] auto                                           AcquirePool() -> VkQueryPool;

  const VolkDeviceTable*                                       functions_;
  VkDevice                                                     device_;
  double                                                       period_ns_;
  std::uint64_t                                                valid_mask_;
  VkQueryPool                                                  recording_pool_ = VK_NULL_HANDLE;
  std::vector<Slot>                                            recording_slots_;
  std::uint32_t                                                next_query_           = 0;
  /// The query before the band in progress, or 0.
  std::uint32_t                                                band_begin_           = 0;
  double                                                       recorded_estimate_ns_ = 0.0;
  std::unordered_map<VkQueryPool, SubmittedRecording>          submitted_;
  std::vector<VkQueryPool>                                     free_pools_;
  std::vector<VkQueryPool>                                     all_pools_;
  std::unordered_map<VulkanBandKey, double, VulkanBandKeyHash> unit_ns_;
  std::unordered_map<VulkanBandKey, std::uint32_t, VulkanBandKeyHash> measured_units_;
  double                                                              slowdown_ = 1.0;
  std::vector<double>                                                 submission_ms_;
  std::uint64_t                                                       pool_create_count_ = 0;
};

}  // namespace alcedo

#endif  // HAVE_VULKAN
