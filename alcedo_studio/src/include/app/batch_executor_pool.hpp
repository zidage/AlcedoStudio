//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <iterator>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/executor_role.hpp"
#include "edit/runtime/lut_resource_resolver.hpp"
#include "edit/runtime/mask_asset_reader.hpp"

namespace alcedo {

/**
 * @brief Fixed set of batch executors that one service owns for its render workers.
 *
 * Owner: one non-editor render service (ThumbnailService, ExportService). A render takes an idle
 * executor for the whole task and returns it afterwards, so no two renders use one executor at a
 * time. Each owner gives its scheduler one worker per executor, so a take never waits in practice.
 * Executors are created on first take with the accelerator preference captured at construction; a
 * preference whose backend is unavailable fails that render with the real error. Each batch render
 * releases its resources when it ends (ExecutorRole::Batch), so an idle executor holds only its
 * device, and on Vulkan the memory that an export keeps for the next export of its queue until
 * the owner calls ReleaseBindings (#1283). Every executor resolves Color Grade LUT references and
 * reads AI Mask assets through the resolver and the reader given here.
 *
 * Thread: Take and Return are safe to call from any thread.
 */
class BatchExecutorPool {
 public:
  BatchExecutorPool(std::size_t count, AcceleratorBackendPreference preference,
                    std::shared_ptr<const LutResourceResolver> lut_resources = nullptr,
                    std::shared_ptr<const MaskAssetReader>     mask_assets   = nullptr)
      : preference_(preference),
        lut_resources_(std::move(lut_resources)),
        mask_assets_(std::move(mask_assets)),
        slots_(std::max<std::size_t>(1, count)),
        idle_(slots_.size(), true) {}

  [[nodiscard]] auto Size() const -> std::size_t { return slots_.size(); }

  /// Take an idle executor, creating it on first use. Blocks while every executor renders.
  auto               Take() -> std::pair<std::size_t, std::shared_ptr<PipelineExecutor>> {
    std::unique_lock lock(mutex_);
    std::size_t      index = 0;
    cv_.wait(lock, [&] {
      const auto it = std::find(idle_.begin(), idle_.end(), true);
      index         = static_cast<std::size_t>(std::distance(idle_.begin(), it));
      return it != idle_.end();
    });
    if (!slots_[index]) {
      auto executor =
          std::make_shared<PipelineExecutor>(ExecutorRole::Batch, lut_resources_, mask_assets_);
      executor->SetAcceleratorBackendPreference(preference_);
      slots_[index] = std::move(executor);
    }
    idle_[index] = false;
    return {index, slots_[index]};
  }

  /// Return the executor taken at @p index.
  void Return(std::size_t index) {
    {
      std::scoped_lock lock(mutex_);
      idle_[index] = true;
    }
    cv_.notify_one();
  }

  /**
   * @brief Release the binding of each created executor (PipelineExecutor::ReleaseBinding), with
   *        the device memory that the Vulkan exports of a queue keep for the next export (#1283).
   *
   * The owner calls it when its queue ends. Each executor is taken in turn, so the call waits for
   * a render in progress on it. A release error is not reported: the next render releases again.
   */
  void ReleaseBindings() {
    for (std::size_t index = 0; index < slots_.size(); ++index) {
      std::shared_ptr<PipelineExecutor> executor;
      {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [&] { return static_cast<bool>(idle_[index]); });
        if (!slots_[index]) {
          continue;
        }
        idle_[index] = false;
        executor     = slots_[index];
      }
      try {
        std::unique_lock render_lock(executor->GetRenderLock());
        executor->ReleaseBinding();
      } catch (...) {
      }
      Return(index);
    }
  }

 private:
  AcceleratorBackendPreference                   preference_;
  std::shared_ptr<const LutResourceResolver>     lut_resources_;
  std::shared_ptr<const MaskAssetReader>         mask_assets_;
  std::mutex                                     mutex_;
  std::condition_variable                        cv_;
  std::vector<std::shared_ptr<PipelineExecutor>> slots_;
  std::vector<bool>                              idle_;
};

}  // namespace alcedo
