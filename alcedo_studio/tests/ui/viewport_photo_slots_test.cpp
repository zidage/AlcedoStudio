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

#include "edit/geometry/render_geometry_resolver.hpp"
#include "edit/geometry/source_geometry.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/edit_viewer/viewport_mapper.hpp"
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

// #1326 step 3: the view of slot 1 follows the view of slot 0 through the geometry of both frames.

/// Real renderer geometry of a render of a 4000 x 3000 source with @p crop and @p rotation, at a
/// long edge of at most @p max_edge.
auto SlotGeometry(NormalizedRect crop, float rotation_degrees, std::uint32_t max_edge)
    -> ResolvedRenderGeometry {
  ImageGeometryParams image;
  image.crop_rect        = crop;
  image.rotation_degrees = rotation_degrees;
  ResolutionRequest resolution;
  resolution.max_edge = max_edge;
  return ResolveRenderGeometry(MakeSourceGeometry(Extent2D{4000, 3000}, Extent2D{4000, 3000}),
                               image, ViewRequest{}, resolution, SamplingFootprint{});
}

auto ViewState(float zoom, QVector2D pan) -> ViewerViewState {
  ViewerViewState state;
  state.snapshot.view_transform.zoom = zoom;
  state.snapshot.view_transform.pan  = pan;
  state.allow_detail_patch           = zoom > 1.0f;
  state.prefer_interactive_primary   = zoom > 1.0f;
  return state;
}

/// Logical area position at which the frame of @p geometry, under @p state, draws the reference
/// point @p reference.
auto AreaPointOfReference(const ViewerViewState& state, const ResolvedRenderGeometry& geometry,
                          const ViewportWidgetInfo& area, Vector2 reference) -> QPointF {
  const auto render = TransformPoint(geometry.reference_to_render, reference);
  const QPointF uv(render.x / static_cast<double>(geometry.render_extent.width),
                   render.y / static_cast<double>(geometry.render_extent.height));
  const ViewportImageInfo image{static_cast<int>(geometry.render_extent.width),
                                static_cast<int>(geometry.render_extent.height)};
  return ViewportMapper::ImageUvToWidgetPoint(uv, area, image, state.snapshot.view_transform.zoom,
                                              state.snapshot.view_transform.pan,
                                              /*clamp_uv=*/false)
      .value_or(QPointF(std::numeric_limits<double>::quiet_NaN(), 0.0));
}

TEST(ViewportSlotViewMapping, CropAndRenderScaleLineUpEveryReferencePoint) {
  const ViewportWidgetInfo area{800, 500, 1.5f};
  // Side A: the whole source at the preview size. Side B: the right half, cropped, at another size.
  const auto a = SlotGeometry(NormalizedRect{0.0f, 0.0f, 1.0f, 1.0f}, 0.0f, 2560);
  const auto b = SlotGeometry(NormalizedRect{0.5f, 0.0f, 0.5f, 1.0f}, 0.0f, 1800);
  ASSERT_NE(a.render_extent, b.render_extent);

  for (const auto& source_state :
       {ViewState(1.0f, QVector2D(0.0f, 0.0f)), ViewState(4.0f, QVector2D(-1.2f, 0.4f))}) {
    const auto mapped = MapPhotoSlotViewState(source_state, a, b, area);
    EXPECT_EQ(mapped.snapshot.render_reference_width, static_cast<int>(b.render_extent.width));
    EXPECT_EQ(mapped.allow_detail_patch, source_state.allow_detail_patch);
    for (const auto reference : {Vector2{2600.0f, 1500.0f}, Vector2{3900.0f, 100.0f},
                                 Vector2{2100.0f, 2800.0f}}) {
      const auto on_a = AreaPointOfReference(source_state, a, area, reference);
      const auto on_b = AreaPointOfReference(mapped, b, area, reference);
      EXPECT_NEAR(on_a.x(), on_b.x(), 0.05) << "reference " << reference.x << "," << reference.y;
      EXPECT_NEAR(on_a.y(), on_b.y(), 0.05) << "reference " << reference.x << "," << reference.y;
    }
    // The render region of B is the part of B under the mapped view.
    ASSERT_TRUE(mapped.snapshot.viewport_render_region_cache.has_value());
    EXPECT_EQ(mapped.snapshot.viewport_render_region_cache->reference_width_,
              static_cast<int>(b.render_extent.width));
  }
}

TEST(ViewportSlotViewMapping, RotatedFrameLinesUpAtTheCenterOfTheArea) {
  const ViewportWidgetInfo area{900, 600, 1.0f};
  const auto a            = SlotGeometry(NormalizedRect{0.0f, 0.0f, 1.0f, 1.0f}, 0.0f, 2560);
  const auto b            = SlotGeometry(NormalizedRect{0.1f, 0.1f, 0.8f, 0.8f}, 5.0f, 2560);
  const auto source_state = ViewState(3.0f, QVector2D(0.6f, -0.3f));
  const auto mapped       = MapPhotoSlotViewState(source_state, a, b, area);

  // The reference point at the center of the area of A is at the center in B too.
  const ViewportImageInfo a_image{static_cast<int>(a.render_extent.width),
                                  static_cast<int>(a.render_extent.height)};
  const auto center_uv = ViewportMapper::WidgetPointToImageUv(
      QPointF(450.0, 300.0), area, a_image, source_state.snapshot.view_transform.zoom,
      source_state.snapshot.view_transform.pan);
  ASSERT_TRUE(center_uv.has_value());
  const auto reference = TransformPoint(
      a.render_to_reference,
      Vector2{static_cast<float>(center_uv->x() * a.render_extent.width),
              static_cast<float>(center_uv->y() * a.render_extent.height)});
  const auto on_b = AreaPointOfReference(mapped, b, area, reference);
  EXPECT_NEAR(on_b.x(), 450.0, 0.05);
  EXPECT_NEAR(on_b.y(), 300.0, 0.05);
}

TEST(ViewportSlotViewMapping, FramesOfDifferentSourcesKeepTheSourceView) {
  const ViewportWidgetInfo area{800, 500, 1.0f};
  const auto               a = SlotGeometry(NormalizedRect{0.0f, 0.0f, 1.0f, 1.0f}, 0.0f, 2560);
  const auto other = ResolveRenderGeometry(MakeSourceGeometry(Extent2D{6000, 4000}, Extent2D{6000, 4000}),
                                           ImageGeometryParams{}, ViewRequest{},
                                           ResolutionRequest{}, SamplingFootprint{});
  const auto source_state = ViewState(2.0f, QVector2D(0.5f, 0.0f));
  const auto mapped       = MapPhotoSlotViewState(source_state, a, other, area);
  EXPECT_EQ(mapped.snapshot.view_transform.zoom, source_state.snapshot.view_transform.zoom);
  EXPECT_EQ(mapped.snapshot.view_transform.pan, source_state.snapshot.view_transform.pan);
  // An empty geometry (no frame presented yet) keeps the source view too.
  const auto unmapped = MapPhotoSlotViewState(source_state, a, ResolvedRenderGeometry{}, area);
  EXPECT_EQ(unmapped.snapshot.view_transform.zoom, source_state.snapshot.view_transform.zoom);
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
