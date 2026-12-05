//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/presentation_registry.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <optional>
#include <thread>

#include "edit/frame_presentation_types.hpp"

namespace alcedo::ui {
namespace {

using namespace std::chrono_literals;

class RegionFrameSink : public alcedo::IFrameSink {
 public:
  void EnsureSize(int /*width*/, int /*height*/) override {}
  auto MapResourceForWrite(alcedo::FrameMemoryDomain /*preferred_domain*/)
      -> alcedo::FrameWriteMapping override {
    return {};
  }
  void UnmapResource() override {}
  void NotifyFrameReady(const alcedo::FrameCompletionSubmission& /*submission*/) override {}
  [[nodiscard]] auto GetWidth() const -> int override { return 0; }
  [[nodiscard]] auto GetHeight() const -> int override { return 0; }
  [[nodiscard]] auto GetViewportRenderRegion() const
      -> std::optional<alcedo::ViewportRenderRegion> override {
    return region;
  }

  std::optional<alcedo::ViewportRenderRegion> region;
};

/// A tap that records its downstream sink, as the scope tap forwards to it.
class RecordingTap final : public alcedo::IFrameSinkTap {
 public:
  void SetDownstreamSink(alcedo::IFrameSink* downstream_sink) override {
    downstream = downstream_sink;
  }
  void EnsureSize(int /*width*/, int /*height*/) override {}
  auto MapResourceForWrite(alcedo::FrameMemoryDomain /*preferred_domain*/)
      -> alcedo::FrameWriteMapping override {
    return {};
  }
  void UnmapResource() override {}
  void NotifyFrameReady(const alcedo::FrameCompletionSubmission& /*submission*/) override {}
  [[nodiscard]] auto GetWidth() const -> int override { return 0; }
  [[nodiscard]] auto GetHeight() const -> int override { return 0; }

  alcedo::IFrameSink* downstream = nullptr;
};

class CoverageSink final : public alcedo::IMaskCoverageSink {
 public:
  auto MapCoverageTarget(const alcedo::MaskCoveragePresentation& /*presentation*/, int /*width*/,
                         int /*height*/, alcedo::FrameMemoryDomain /*preferred_domain*/)
      -> alcedo::FrameWriteMapping override {
    return {};
  }
  void UnmapCoverageTarget() override {}
  auto PublishCoverage() -> alcedo::MaskCoveragePublication override {
    return alcedo::MaskCoveragePublication::Published;
  }
  void AbandonCoverageTarget() override {}
  void ClearCoverage() override {}
#ifdef HAVE_METAL
  auto SubmitMetalCoverage(const alcedo::MaskCoveragePresentation& /*presentation*/,
                           const alcedo::MaskCoverageMetalFrame& /*frame*/)
      -> alcedo::MaskCoveragePublication override {
    return alcedo::MaskCoveragePublication::Published;
  }
#endif
};

// A lease names the target of its id; another id, an unknown id, and id 0 name nothing.
TEST(PresentationRegistryTest, LeaseNamesTheTargetOfItsId) {
  PresentationRegistry registry;
  RegionFrameSink      sink_a;
  RegionFrameSink      sink_b;
  CoverageSink         coverage;
  CoverageSink         detail_coverage;
  ASSERT_TRUE(registry.Register(1, PresentationTarget{.frame_sink                = &sink_a,
                                                      .mask_coverage_sink        = &coverage,
                                                      .detail_mask_coverage_sink = &detail_coverage}));
  ASSERT_TRUE(registry.Register(2, PresentationTarget{.frame_sink = &sink_b}));
  EXPECT_FALSE(registry.Register(0, PresentationTarget{.frame_sink = &sink_a}));
  EXPECT_FALSE(registry.Register(3, PresentationTarget{}));

  const auto lease_a = registry.Acquire(1);
  ASSERT_TRUE(lease_a);
  EXPECT_EQ(lease_a.frame_sink(), &sink_a);
  EXPECT_EQ(lease_a.mask_coverage_sink(), &coverage);
  EXPECT_EQ(lease_a.detail_mask_coverage_sink(), &detail_coverage);
  const auto lease_b = registry.Acquire(2);
  ASSERT_TRUE(lease_b);
  EXPECT_EQ(lease_b.frame_sink(), &sink_b);
  EXPECT_EQ(lease_b.mask_coverage_sink(), nullptr);
  EXPECT_FALSE(registry.Acquire(0));
  EXPECT_FALSE(registry.Acquire(3));
  EXPECT_EQ(registry.FrameSink(3), nullptr);
}

// A tap sits in front of the frame sink of its target; it follows the target it was last added
// to, and its downstream sink is cleared when its target goes.
TEST(PresentationRegistryTest, TapObservesOneTargetAndLeavesWithIt) {
  PresentationRegistry registry;
  RegionFrameSink      sink_a;
  RegionFrameSink      sink_b;
  RecordingTap         tap;
  ASSERT_TRUE(registry.Register(1, PresentationTarget{.frame_sink = &sink_a}));
  ASSERT_TRUE(registry.Register(2, PresentationTarget{.frame_sink = &sink_b}));
  EXPECT_FALSE(registry.AddTap(3, &tap));

  ASSERT_TRUE(registry.AddTap(1, &tap));
  EXPECT_EQ(tap.downstream, &sink_a);
  EXPECT_EQ(registry.FrameSink(1), &tap);
  EXPECT_EQ(registry.Acquire(1).frame_sink(), &tap);
  EXPECT_EQ(registry.FrameSink(2), &sink_b);

  ASSERT_TRUE(registry.AddTap(2, &tap));
  EXPECT_EQ(tap.downstream, &sink_b);
  EXPECT_EQ(registry.FrameSink(1), &sink_a);
  EXPECT_EQ(registry.FrameSink(2), &tap);

  registry.Unregister(2);
  EXPECT_EQ(tap.downstream, nullptr);
  EXPECT_FALSE(registry.Contains(2));
  EXPECT_EQ(registry.FrameSink(1), &sink_a);
}

// Two taps of one target form a chain in the order they were added.
TEST(PresentationRegistryTest, TapsChainInTheOrderTheyWereAdded) {
  PresentationRegistry registry;
  RegionFrameSink      sink;
  RecordingTap         first;
  RecordingTap         second;
  ASSERT_TRUE(registry.Register(1, PresentationTarget{.frame_sink = &sink}));
  ASSERT_TRUE(registry.AddTap(1, &first));
  ASSERT_TRUE(registry.AddTap(1, &second));
  EXPECT_EQ(registry.FrameSink(1), &first);
  EXPECT_EQ(first.downstream, &second);
  EXPECT_EQ(second.downstream, &sink);

  registry.RemoveTap(&first);
  EXPECT_EQ(first.downstream, nullptr);
  EXPECT_EQ(registry.FrameSink(1), &second);
  EXPECT_EQ(second.downstream, &sink);
}

// Unregister returns only after the last lease of the target ended; no new lease names it while
// it waits.
TEST(PresentationRegistryTest, UnregisterWaitsForTheLeaseInFlight) {
  PresentationRegistry registry;
  RegionFrameSink      sink;
  ASSERT_TRUE(registry.Register(1, PresentationTarget{.frame_sink = &sink}));
  auto lease = registry.Acquire(1);
  ASSERT_TRUE(lease);
  auto copy = lease;

  std::atomic<bool> unregistered{false};
  std::thread       owner([&registry, &unregistered] {
    registry.Unregister(1);
    unregistered.store(true, std::memory_order_release);
  });
  // The target leaves the registry at once; the owner waits for the two copies of the lease.
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (registry.Contains(1) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(1ms);
  }
  EXPECT_FALSE(registry.Contains(1));
  EXPECT_FALSE(registry.Acquire(1));
  std::this_thread::sleep_for(50ms);
  EXPECT_FALSE(unregistered.load(std::memory_order_acquire));
  lease = {};
  std::this_thread::sleep_for(50ms);
  EXPECT_FALSE(unregistered.load(std::memory_order_acquire));
  copy = {};
  owner.join();
  EXPECT_TRUE(unregistered.load(std::memory_order_acquire));
}

// The primary target names the coverage target; it goes with its target, and a replaced target
// keeps it and its taps.
TEST(PresentationRegistryTest, PrimaryTargetFollowsItsRegistration) {
  PresentationRegistry registry;
  RegionFrameSink      sink;
  RegionFrameSink      replacement;
  RecordingTap         tap;
  EXPECT_FALSE(registry.AcquirePrimary());
  registry.SetPrimaryTarget(5);
  EXPECT_EQ(registry.primary_target(), 0u);

  ASSERT_TRUE(registry.Register(5, PresentationTarget{.frame_sink = &sink}));
  ASSERT_TRUE(registry.AddTap(5, &tap));
  registry.SetPrimaryTarget(5);
  EXPECT_EQ(registry.primary_target(), 5u);
  EXPECT_EQ(registry.AcquirePrimary().frame_sink(), &tap);

  ASSERT_TRUE(registry.Register(5, PresentationTarget{.frame_sink = &replacement}));
  EXPECT_EQ(registry.primary_target(), 5u);
  EXPECT_EQ(registry.FrameSink(5), &tap);
  EXPECT_EQ(tap.downstream, &replacement);

  registry.Unregister(5);
  EXPECT_EQ(registry.primary_target(), 0u);
  EXPECT_FALSE(registry.AcquirePrimary());
}

// The render region of a target comes from its region source, or from its frame sink without one.
TEST(PresentationRegistryTest, RenderRegionComesFromTheRegionSource) {
  PresentationRegistry registry;
  RegionFrameSink      sink;
  RegionFrameSink      source;
  sink.region   = alcedo::ViewportRenderRegion{.x_ = 1, .y_ = 2};
  source.region = alcedo::ViewportRenderRegion{.x_ = 30, .y_ = 40};
  ASSERT_TRUE(registry.Register(1, PresentationTarget{.frame_sink = &sink}));
  ASSERT_TRUE(
      registry.Register(2, PresentationTarget{.frame_sink = &sink, .region_source = &source}));

  const auto own = registry.ViewportRenderRegion(1);
  ASSERT_TRUE(own.has_value());
  EXPECT_EQ(own->x_, 1);
  EXPECT_EQ(own->y_, 2);
  const auto sourced = registry.ViewportRenderRegion(2);
  ASSERT_TRUE(sourced.has_value());
  EXPECT_EQ(sourced->x_, 30);
  EXPECT_EQ(sourced->y_, 40);
  EXPECT_FALSE(registry.ViewportRenderRegion(3).has_value());
}

}  // namespace
}  // namespace alcedo::ui
