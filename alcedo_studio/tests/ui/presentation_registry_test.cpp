//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/presentation_registry.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "edit/frame_presentation_types.hpp"
#include "edit/scope/scope_analyzer.hpp"

namespace alcedo::ui {
namespace {

using namespace std::chrono_literals;

/// A frame sink that counts the frames it receives and reports a render region.
class RegionFrameSink : public alcedo::IFrameSink {
 public:
  void EnsureSize(int /*width*/, int /*height*/) override {}
  auto MapResourceForWrite(alcedo::FrameMemoryDomain /*preferred_domain*/)
      -> alcedo::FrameWriteMapping override {
    return {};
  }
  void UnmapResource() override {}
  void BindFrameSubmission(const alcedo::FrameCompletionSubmission& submission) override {
    bound_request_id = submission.metadata.presentation_request_id;
  }
  void NotifyFrameReady(const alcedo::FrameCompletionSubmission& submission) override {
    ++ready_count;
    ready_request_id = submission.metadata.presentation_request_id;
  }
  [[nodiscard]] auto GetWidth() const -> int override { return 0; }
  [[nodiscard]] auto GetHeight() const -> int override { return 0; }
  [[nodiscard]] auto GetViewportRenderRegion() const
      -> std::optional<alcedo::ViewportRenderRegion> override {
    return region;
  }

  std::optional<alcedo::ViewportRenderRegion> region;
  std::uint64_t                               bound_request_id = 0;
  std::uint64_t                               ready_request_id = 0;
  int                                         ready_count      = 0;
};

/// A tap that records the frames it observes, by request id, in a log shared with other taps.
class RecordingTap final : public alcedo::IFrameSinkTap {
 public:
  RecordingTap(std::string tap_name, std::vector<std::string>* shared_log)
      : name(std::move(tap_name)), log(shared_log) {}

  void SetDownstreamSink(alcedo::IFrameSink* /*downstream_sink*/) override {}
  void ObserveFrameSubmission(const alcedo::FrameCompletionSubmission& submission) override {
    observed_submissions.push_back(submission.metadata.presentation_request_id);
    if (log != nullptr) {
      log->push_back(name);
    }
  }
  void ObserveFinalDisplayFrame(const alcedo::FinalDisplayFrameView& frame) override {
    observed_frames.push_back(frame.display_generation);
  }
  void EnsureSize(int /*width*/, int /*height*/) override {}
  auto MapResourceForWrite(alcedo::FrameMemoryDomain /*preferred_domain*/)
      -> alcedo::FrameWriteMapping override {
    return {};
  }
  void UnmapResource() override {}
  void NotifyFrameReady(const alcedo::FrameCompletionSubmission& /*submission*/) override {}
  [[nodiscard]] auto         GetWidth() const -> int override { return 0; }
  [[nodiscard]] auto         GetHeight() const -> int override { return 0; }

  std::string                name;
  std::vector<std::string>*  log = nullptr;
  std::vector<std::uint64_t> observed_submissions;
  std::vector<std::uint64_t> observed_frames;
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

/// Present one frame with @p request_id through @p sink, as a renderer does.
void PresentFrame(alcedo::IFrameSink* sink, std::uint64_t request_id) {
  ASSERT_NE(sink, nullptr);
  alcedo::FrameCompletionSubmission submission;
  submission.metadata.presentation_request_id = request_id;
  sink->BindFrameSubmission(submission);
  alcedo::FinalDisplayFrameView frame;
  frame.display_generation = request_id;
  sink->SubmitFinalDisplayFrame(frame);
  sink->NotifyFrameReady(submission);
}

// A lease names the target of its id; another id, an unknown id, and id 0 name nothing.
TEST(PresentationRegistryTest, LeaseNamesTheTargetOfItsId) {
  PresentationRegistry registry;
  RegionFrameSink      sink_a;
  RegionFrameSink      sink_b;
  CoverageSink         coverage;
  CoverageSink         detail_coverage;
  ASSERT_TRUE(
      registry.Register(1, PresentationTarget{.frame_sink                = &sink_a,
                                              .mask_coverage_sink        = &coverage,
                                              .detail_mask_coverage_sink = &detail_coverage}));
  ASSERT_TRUE(registry.Register(2, PresentationTarget{.frame_sink = &sink_b}));
  EXPECT_FALSE(registry.Register(0, PresentationTarget{.frame_sink = &sink_a}));
  EXPECT_FALSE(registry.Register(3, PresentationTarget{}));

  const auto lease_a = registry.Acquire(1);
  ASSERT_TRUE(lease_a);
  EXPECT_EQ(lease_a.frame_sink(), registry.FrameSink(1));
  EXPECT_EQ(lease_a.mask_coverage_sink(), &coverage);
  EXPECT_EQ(lease_a.detail_mask_coverage_sink(), &detail_coverage);
  PresentFrame(lease_a.frame_sink(), 11);
  EXPECT_EQ(sink_a.ready_count, 1);
  EXPECT_EQ(sink_a.bound_request_id, 11u);
  EXPECT_EQ(sink_b.ready_count, 0);

  const auto lease_b = registry.Acquire(2);
  ASSERT_TRUE(lease_b);
  EXPECT_EQ(lease_b.mask_coverage_sink(), nullptr);
  PresentFrame(lease_b.frame_sink(), 12);
  EXPECT_EQ(sink_b.ready_count, 1);
  EXPECT_EQ(sink_a.ready_count, 1);
  // The frame sink of a target is one object for every lease of it.
  EXPECT_EQ(registry.Acquire(1).frame_sink(), lease_a.frame_sink());

  EXPECT_FALSE(registry.Acquire(0));
  EXPECT_FALSE(registry.Acquire(3));
  EXPECT_EQ(registry.FrameSink(3), nullptr);

  // The sink a target registered stays readable behind its route, as the automation reads the
  // source size of the headless sink.
  EXPECT_EQ(registry.TargetFrameSink(1), &sink_a);
  EXPECT_EQ(registry.TargetFrameSink(2), &sink_b);
  EXPECT_EQ(registry.TargetFrameSink(3), nullptr);
}

// A tap observes the frames of the one target it was last added to, and none after its target
// goes.
TEST(PresentationRegistryTest, TapObservesOneTargetAndLeavesWithIt) {
  PresentationRegistry registry;
  RegionFrameSink      sink_a;
  RegionFrameSink      sink_b;
  RecordingTap         tap("tap", nullptr);
  ASSERT_TRUE(registry.Register(1, PresentationTarget{.frame_sink = &sink_a}));
  ASSERT_TRUE(registry.Register(2, PresentationTarget{.frame_sink = &sink_b}));
  EXPECT_FALSE(registry.AddTap(3, &tap));

  ASSERT_TRUE(registry.AddTap(1, &tap));
  PresentFrame(registry.FrameSink(1), 1);
  PresentFrame(registry.FrameSink(2), 2);
  EXPECT_EQ(tap.observed_submissions, (std::vector<std::uint64_t>{1}));
  EXPECT_EQ(tap.observed_frames, (std::vector<std::uint64_t>{1}));

  ASSERT_TRUE(registry.AddTap(2, &tap));
  PresentFrame(registry.FrameSink(1), 3);
  PresentFrame(registry.FrameSink(2), 4);
  EXPECT_EQ(tap.observed_submissions, (std::vector<std::uint64_t>{1, 4}));
  EXPECT_EQ(tap.observed_frames, (std::vector<std::uint64_t>{1, 4}));
  EXPECT_EQ(sink_a.ready_count, 2);
  EXPECT_EQ(sink_b.ready_count, 2);

  registry.Unregister(2);
  EXPECT_FALSE(registry.Contains(2));
  PresentFrame(registry.FrameSink(1), 5);
  EXPECT_EQ(tap.observed_submissions, (std::vector<std::uint64_t>{1, 4}));
}

// A frame whose work acquired a target before the tap of the target moved to another target
// still goes to its own target, and the tap observes only the frames of the target it is attached
// to (#1326 step 3: side A of the first comparison frame went to the slot of side B).
TEST(PresentationRegistryTest, LeaseKeepsItsTargetWhenTheTapMovesWhileTheFrameRenders) {
  PresentationRegistry registry;
  RegionFrameSink      editor;
  RegionFrameSink      side_b;
  RecordingTap         scope("scope", nullptr);
  ASSERT_TRUE(registry.Register(1, PresentationTarget{.frame_sink = &editor}));
  ASSERT_TRUE(registry.Register(2, PresentationTarget{.frame_sink = &side_b}));
  ASSERT_TRUE(registry.AddTap(1, &scope));

  // The comparison frame acquires both targets while the scope still observes the editor.
  const auto lease_a = registry.Acquire(1);
  const auto lease_b = registry.Acquire(2);
  ASSERT_TRUE(lease_a && lease_b);
  // The comparison shows: the scope follows side B before the frame presents.
  ASSERT_TRUE(registry.AddTap(2, &scope));

  PresentFrame(lease_a.frame_sink(), 21);
  PresentFrame(lease_b.frame_sink(), 21);
  EXPECT_EQ(editor.ready_count, 1);
  EXPECT_EQ(editor.ready_request_id, 21u);
  EXPECT_EQ(side_b.ready_count, 1);
  EXPECT_EQ(side_b.ready_request_id, 21u);
  // The scope saw side B only.
  EXPECT_EQ(scope.observed_submissions, (std::vector<std::uint64_t>{21}));
  EXPECT_EQ(scope.observed_frames, (std::vector<std::uint64_t>{21}));
  ASSERT_EQ(side_b.bound_request_id, 21u);
}

// Two taps of one target observe each frame in the order they were added.
TEST(PresentationRegistryTest, TapsObserveInTheOrderTheyWereAdded) {
  PresentationRegistry     registry;
  RegionFrameSink          sink;
  std::vector<std::string> log;
  RecordingTap             first("first", &log);
  RecordingTap             second("second", &log);
  ASSERT_TRUE(registry.Register(1, PresentationTarget{.frame_sink = &sink}));
  ASSERT_TRUE(registry.AddTap(1, &first));
  ASSERT_TRUE(registry.AddTap(1, &second));
  PresentFrame(registry.FrameSink(1), 1);
  EXPECT_EQ(log, (std::vector<std::string>{"first", "second"}));

  registry.RemoveTap(&first);
  PresentFrame(registry.FrameSink(1), 2);
  EXPECT_EQ(log, (std::vector<std::string>{"first", "second", "second"}));
  EXPECT_EQ(sink.ready_count, 2);
}

// Unregister returns only after the last lease of the target ended; no new lease names it while
// it waits.
TEST(PresentationRegistryTest, UnregisterWaitsForTheLeaseInFlight) {
  PresentationRegistry registry;
  RegionFrameSink      sink;
  ASSERT_TRUE(registry.Register(1, PresentationTarget{.frame_sink = &sink}));
  auto lease = registry.Acquire(1);
  ASSERT_TRUE(lease);
  auto              copy = lease;

  std::atomic<bool> unregistered{false};
  std::thread       owner([&registry, &unregistered] {
    registry.Unregister(1);
    unregistered.store(true, std::memory_order_release);
  });
  // The target leaves the registry at once; the owner waits for the two copies of the lease.
  const auto        deadline = std::chrono::steady_clock::now() + 5s;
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
  RecordingTap         tap("tap", nullptr);
  EXPECT_FALSE(registry.AcquirePrimary());
  registry.SetPrimaryTarget(5);
  EXPECT_EQ(registry.primary_target(), 0u);

  ASSERT_TRUE(registry.Register(5, PresentationTarget{.frame_sink = &sink}));
  ASSERT_TRUE(registry.AddTap(5, &tap));
  registry.SetPrimaryTarget(5);
  EXPECT_EQ(registry.primary_target(), 5u);
  PresentFrame(registry.AcquirePrimary().frame_sink(), 1);
  EXPECT_EQ(sink.ready_count, 1);

  ASSERT_TRUE(registry.Register(5, PresentationTarget{.frame_sink = &replacement}));
  EXPECT_EQ(registry.primary_target(), 5u);
  PresentFrame(registry.AcquirePrimary().frame_sink(), 2);
  EXPECT_EQ(replacement.ready_count, 1);
  EXPECT_EQ(sink.ready_count, 1);
  EXPECT_EQ(tap.observed_submissions, (std::vector<std::uint64_t>{1, 2}));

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
  // The frame sink of a target reads the region of the target's frame sink.
  const auto routed = registry.FrameSink(1)->GetViewportRenderRegion();
  ASSERT_TRUE(routed.has_value());
  EXPECT_EQ(routed->x_, 1);
}

}  // namespace
}  // namespace alcedo::ui
