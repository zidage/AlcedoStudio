//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

/// @file viewport_photo_slots_test.cpp
/// @brief #1326 step 2: the photo slots of EditorViewportItem.
///
/// The regions of the slot arrangements, and the routing of each slot: the frame sink of a slot
/// writes into the present queue of its slot only, a new image session of one slot drops only the
/// frames of that slot, and the presented geometry, render-reference size, and render region
/// belong to the slot. The frames go through the production DirectFrameSink and DirectPresentQueue
/// with shared CUDA targets whose native handles the test publishes, as the render thread does.

#include "ui/editor_rhi/viewport_photo_slots.hpp"

#include <gtest/gtest.h>

#include <QSignalSpy>
#include <cmath>
#include <limits>

#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/editor_rhi/direct_frame_sink.hpp"
#include "ui/editor_rhi/direct_present_queue.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"
#include "ui/editor_rhi/frame_presentation_lease.hpp"

namespace alcedo::editor_rhi {
namespace {

auto Region(int slot, QRect area, QRect visible) -> ViewportSlotRegion {
  return {slot, area, visible};
}

TEST(ViewportSlotRegions, SingleDrawsSlotZeroOverTheWholeTarget) {
  const QRect whole(0, 0, 64, 32);
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(64, 32), {}),
            (std::vector<ViewportSlotRegion>{Region(0, whole, whole)}));
  // swap and the divider position do not apply to one slot.
  ViewportSlotLayout layout;
  layout.swap             = true;
  layout.divider_position = 0.1f;
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(64, 32), layout),
            (std::vector<ViewportSlotRegion>{Region(0, whole, whole)}));
}

TEST(ViewportSlotRegions, DividerGivesBothSlotsTheWholeAreaAndCutsTheVisiblePixels) {
  const QRect        whole(0, 0, 100, 40);
  ViewportSlotLayout layout;
  layout.arrangement      = ViewportSlotArrangement::Divider;
  layout.divider_position = 0.304f;  // round(30.4) = 30
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(100, 40), layout),
            (std::vector<ViewportSlotRegion>{Region(0, whole, QRect(0, 0, 30, 40)),
                                             Region(1, whole, QRect(30, 0, 70, 40))}));
  layout.swap = true;
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(100, 40), layout),
            (std::vector<ViewportSlotRegion>{Region(1, whole, QRect(0, 0, 30, 40)),
                                             Region(0, whole, QRect(30, 0, 70, 40))}));
  layout.swap  = false;
  layout.split = ViewportSlotSplit::TopBottom;
  // round(0.304 × 40) = 12 rows for the top slot.
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(100, 40), layout),
            (std::vector<ViewportSlotRegion>{Region(0, whole, QRect(0, 0, 100, 12)),
                                             Region(1, whole, QRect(0, 12, 100, 28))}));
}

TEST(ViewportSlotRegions, DividerAtAnEdgeLeavesOutTheSlotWithoutPixels) {
  const QRect        whole(0, 0, 50, 20);
  ViewportSlotLayout layout;
  layout.arrangement      = ViewportSlotArrangement::Divider;
  layout.divider_position = 0.0f;
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(50, 20), layout),
            (std::vector<ViewportSlotRegion>{Region(1, whole, whole)}));
  layout.divider_position = 1.0f;
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(50, 20), layout),
            (std::vector<ViewportSlotRegion>{Region(0, whole, whole)}));
  // Out of range positions are clamped; a position that is not finite is the middle.
  layout.divider_position = 7.0f;
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(50, 20), layout),
            (std::vector<ViewportSlotRegion>{Region(0, whole, whole)}));
  layout.divider_position = -3.0f;
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(50, 20), layout),
            (std::vector<ViewportSlotRegion>{Region(1, whole, whole)}));
  layout.divider_position = std::numeric_limits<float>::quiet_NaN();
  EXPECT_EQ(ComputeViewportSlotRegions(QSize(50, 20), layout),
            (std::vector<ViewportSlotRegion>{Region(0, whole, QRect(0, 0, 25, 20)),
                                             Region(1, whole, QRect(25, 0, 25, 20))}));
}

TEST(ViewportSlotRegions, SideBySideGivesEachSlotItsOwnHalf) {
  ViewportSlotLayout layout;
  layout.arrangement      = ViewportSlotArrangement::SideBySide;
  // The first half has width / 2 pixels, rounded down; the divider position does not apply.
  layout.divider_position = 0.9f;
  EXPECT_EQ(
      ComputeViewportSlotRegions(QSize(101, 40), layout),
      (std::vector<ViewportSlotRegion>{Region(0, QRect(0, 0, 50, 40), QRect(0, 0, 50, 40)),
                                       Region(1, QRect(50, 0, 51, 40), QRect(50, 0, 51, 40))}));
  layout.split = ViewportSlotSplit::TopBottom;
  layout.swap  = true;
  EXPECT_EQ(
      ComputeViewportSlotRegions(QSize(101, 40), layout),
      (std::vector<ViewportSlotRegion>{Region(1, QRect(0, 0, 101, 20), QRect(0, 0, 101, 20)),
                                       Region(0, QRect(0, 20, 101, 20), QRect(0, 20, 101, 20))}));
}

TEST(ViewportSlotRegions, EmptyTargetHasNoRegion) {
  ViewportSlotLayout layout;
  EXPECT_TRUE(ComputeViewportSlotRegions(QSize(0, 40), layout).empty());
  layout.arrangement = ViewportSlotArrangement::SideBySide;
  EXPECT_TRUE(ComputeViewportSlotRegions(QSize(40, 0), layout).empty());
}

constexpr std::uint64_t kImageA = 42;
constexpr std::uint64_t kEpochA = 1;
constexpr std::uint64_t kImageB = 77;
constexpr std::uint64_t kEpochB = 5;
constexpr int           kWidth  = 64;
constexpr int           kHeight = 48;

class ViewportPhotoSlotRoutingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Shared targets (CUDA) are the path that maps a write target of a slot queue.
    SetActiveEditorBackend(EditorBackend::Cuda);
    viewport_ = std::make_unique<EditorViewportItem>();
    viewport_->setPhotoSlotImageIdentity(0, kImageA);
    viewport_->setPhotoSlotSessionEpoch(0, kEpochA);
    viewport_->setPhotoSlotImageIdentity(1, kImageB);
    viewport_->setPhotoSlotSessionEpoch(1, kEpochB);
    // Stands in for EditorViewportRenderer::synchronize() on a shown window.
    viewport_->resumePresentation();
    for (int slot = 0; slot < kViewportPhotoSlotCount; ++slot) {
      Queue(slot).SetConsumerAvailable(true);
    }
  }

  auto Queue(int slot) -> DirectPresentQueue& { return *viewport_->photoSlotQueue(slot); }

  /// Publish a target of the slot queue as the render thread does after a size request.
  void PublishTarget(int slot, std::uintptr_t native_handle) {
    const auto epoch    = viewport_->photoSlotSessionEpoch(slot);
    const auto image    = viewport_->photoSlotImageIdentity(slot);
    const auto prepared = Queue(slot).PrepareWrite(kWidth, kHeight, epoch, image);
    ASSERT_TRUE(prepared.ok);
    DirectPresentQueue::SlotNative native{};
    native.backend           = EditorBackend::Cuda;
    native.handle_kind       = LeaseNativeHandleKind::D3D11Texture2D;
    native.writable_kind     = LeaseWritableResourceKind::CudaArray;
    native.native_handle     = native_handle;
    native.writable_resource = native_handle + 1;
    ASSERT_TRUE(
        Queue(slot).PublishCreatedSlot(prepared.slot_index, kWidth, kHeight, native, epoch, image));
  }

  /// One quality frame of @p request_id through the frame sink of @p slot: bind, size, map,
  /// write, unmap, and notify, as FramePresenter does.
  void PresentFrame(int slot, std::uint64_t request_id, Extent2D reference) {
    auto&                     sink = *viewport_->photoSlotFrameSink(slot);
    FrameCompletionSubmission submission;
    submission.metadata.frame_role              = FrameRole::QualityBase;
    submission.metadata.presentation_request_id = request_id;
    submission.metadata.session_epoch           = viewport_->photoSlotSessionEpoch(slot);
    submission.metadata.image_identity          = viewport_->photoSlotImageIdentity(slot);
    submission.mode                             = FramePresentationMode::FullFrame;
    submission.geometry.render_extent           = {kWidth, kHeight};
    submission.geometry.full_reference_extent   = reference;
    sink.BindFrameSubmission(submission);
    sink.EnsureSize(kWidth, kHeight);
    const auto mapping = sink.MapResourceForWrite(FrameMemoryDomain::CudaDevice);
    ASSERT_TRUE(static_cast<bool>(mapping)) << "slot " << slot;
    sink.UnmapResource();
    sink.NotifyFrameReady(submission);
  }

  std::unique_ptr<EditorViewportItem> viewport_;
};

TEST_F(ViewportPhotoSlotRoutingTest, SlotSinkPresentsOnlyIntoTheQueueOfItsSlot) {
  EXPECT_EQ(viewport_->photoSlotFrameSink(0), viewport_->frameSink());
  EXPECT_EQ(viewport_->photoSlotFrameSink(1)->photo_slot(), 1);
  EXPECT_NE(viewport_->photoSlotQueue(1), viewport_->present_queue());
  PublishTarget(1, 0x2000);
  QSignalSpy slot_size_spy(viewport_.get(), &EditorViewportItem::photoSlotTargetSizeRequested);
  QSignalSpy editor_size_spy(viewport_.get(), &EditorViewportItem::targetSizeRequested);
  QSignalSpy slot_geometry_spy(viewport_.get(), &EditorViewportItem::PresentedFrameGeometryChanged);
  QSignalSpy mask_geometry_spy(viewport_.get(), &EditorViewportItem::PresentedMaskGeometryChanged);

  PresentFrame(1, 9, {640, 480});

  EXPECT_TRUE(Queue(1).HasReadyFrame());
  EXPECT_FALSE(Queue(0).HasReadyFrame());
  const auto frame = Queue(1).ConsumeNewestReady(FrameRole::QualityBase, kEpochB, kImageB);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->slot.preview_metadata.presentation_request_id, 9u);
  EXPECT_EQ(frame->slot.native.native_handle, 0x2000u);
  // The size and geometry of the frame belong to slot 1, not to the editor slot.
  ASSERT_EQ(slot_size_spy.count(), 1);
  EXPECT_EQ(slot_size_spy.at(0).at(0).toInt(), 1);
  EXPECT_EQ(slot_size_spy.at(0).at(1).toInt(), kWidth);
  EXPECT_EQ(slot_size_spy.at(0).at(2).toInt(), kHeight);
  EXPECT_EQ(editor_size_spy.count(), 0);
  ASSERT_EQ(slot_geometry_spy.count(), 1);
  EXPECT_EQ(slot_geometry_spy.at(0).at(0).toInt(), 1);
  EXPECT_EQ(mask_geometry_spy.count(), 0);
  EXPECT_EQ(viewport_->presentedFrameGeometry(1).full_reference_extent, (Extent2D{640, 480}));
  EXPECT_TRUE(viewport_->presentedMaskGeometry().full_reference_extent.Empty());
}

TEST_F(ViewportPhotoSlotRoutingTest, NewSessionOfOneSlotDropsOnlyTheFramesOfThatSlot) {
  PublishTarget(0, 0x1000);
  PublishTarget(1, 0x2000);
  PresentFrame(0, 3, {640, 480});
  PresentFrame(1, 4, {800, 600});
  ASSERT_TRUE(Queue(0).HasReadyFrame());
  ASSERT_TRUE(Queue(1).HasReadyFrame());
  QSignalSpy editor_epoch_spy(viewport_.get(), &EditorViewportItem::SessionEpochChanged);
  QSignalSpy editor_image_spy(viewport_.get(), &EditorViewportItem::ImageIdentityChanged);

  // Slot 1 opens another image.
  viewport_->setPhotoSlotImageIdentity(1, kImageB + 1);
  viewport_->setPhotoSlotSessionEpoch(1, kEpochB + 1);

  EXPECT_FALSE(Queue(1).HasReadyFrame());
  EXPECT_FALSE(
      Queue(1).ConsumeNewestReady(FrameRole::QualityBase, kEpochB + 1, kImageB + 1).has_value());
  EXPECT_TRUE(viewport_->presentedFrameGeometry(1).full_reference_extent.Empty());
  // The editor slot keeps its frame, its geometry, and its session.
  const auto frame = Queue(0).ConsumeNewestReady(FrameRole::QualityBase, kEpochA, kImageA);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->slot.preview_metadata.presentation_request_id, 3u);
  EXPECT_EQ(viewport_->presentedMaskGeometry().full_reference_extent, (Extent2D{640, 480}));
  EXPECT_EQ(viewport_->sessionEpoch(), kEpochA);
  EXPECT_EQ(viewport_->imageIdentity(), kImageA);
  EXPECT_EQ(editor_epoch_spy.count(), 0);
  EXPECT_EQ(editor_image_spy.count(), 0);
}

TEST_F(ViewportPhotoSlotRoutingTest, SlotSinkReportsTheRenderRegionOfItsSlot) {
  ViewerViewState state;
  state.snapshot.viewport_render_region_cache =
      ViewportRenderRegion{10, 20, 0.5f, 0.25f, 640, 480, 320, 120};
  viewport_->setPhotoSlotViewState(1, state);
  const auto region = viewport_->photoSlotFrameSink(1)->GetViewportRenderRegion();
  ASSERT_TRUE(region.has_value());
  EXPECT_EQ(region->x_, 10);
  EXPECT_EQ(region->target_width_, 320);
  EXPECT_FALSE(viewport_->frameSink()->GetViewportRenderRegion().has_value());

  // The viewport has one view transform: every slot gets it, and slot 1 keeps its region.
  viewport_->setViewTransform(2.0f, 0.1f, -0.2f);
  for (int slot = 0; slot < kViewportPhotoSlotCount; ++slot) {
    const auto transform = viewport_->photoSlotFrameSink(slot)->ViewState().snapshot.view_transform;
    EXPECT_FLOAT_EQ(transform.zoom, 2.0f) << "slot " << slot;
    EXPECT_FLOAT_EQ(transform.pan.x(), 0.1f) << "slot " << slot;
    EXPECT_FLOAT_EQ(transform.pan.y(), -0.2f) << "slot " << slot;
  }
  EXPECT_TRUE(viewport_->photoSlotFrameSink(1)->GetViewportRenderRegion().has_value());
}

TEST_F(ViewportPhotoSlotRoutingTest, SlotLayoutIsViewportStateThatStartsAsSingle) {
  EXPECT_EQ(viewport_->photoSlotLayout(), ViewportSlotLayout{});
  ViewportSlotLayout layout;
  layout.arrangement      = ViewportSlotArrangement::Divider;
  layout.split            = ViewportSlotSplit::TopBottom;
  layout.divider_position = 0.4f;
  layout.swap             = true;
  viewport_->setPhotoSlotLayout(layout);
  EXPECT_EQ(viewport_->photoSlotLayout(), layout);
}

}  // namespace
}  // namespace alcedo::editor_rhi
