//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file viewport_coverage_composite_test.cpp
/// @brief SM8.6: the one viewport composite of the photo and the Mask coverage.
///
/// Each test draws the production ViewportCompositePass (the editor_viewport shaders and the
/// uniforms of BuildViewportCompositeUniforms) on the real QRhi of one backend, with coverage
/// frames from the production coverage channel (PresentMaskCoverage, the viewport coverage sink,
/// and ViewportMaskCoverageLayer) and, where named, photo frames from the production photo path
/// (the photo DAG on the same device, FramePresenter, DirectFrameSink, and the photo queue). The
/// expected pixels and sample positions are computed by the test from the composite equation and
/// the ResolveRenderGeometry matrices, without the shader or the uniform builder.

#include <QColor>
#include <QSize>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "../edit/geometry/perspective_frame_test_support.hpp"
#include "../edit/graph/test_camera_profile.hpp"
#include "../edit/input/prepared_raw_test_support.hpp"
#include "app/editor_mask_coverage_port.hpp"
#include "app/editor_mask_coverage_preview.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/scope/final_display_frame_tap.hpp"
#include "viewport_coverage_composite_test_support.hpp"

namespace alcedo::editor_rhi {
namespace {

using namespace coverage_test;

/// Coverage port of the preview owner that queues its jobs and clears in call order. The test runs
/// each one through the coverage channel of the fixture, as EditorSessionRenderSchedulerPort runs
/// them on the editor worker.
class QueuedCoveragePort final : public IEditorMaskCoveragePort {
 public:
  struct Job {
    EditorMaskCoverageRequest       request;
    EditorMaskCoverageJobCompletion on_complete;
  };
  /// A job, or std::monostate for a clear.
  using Work = std::variant<std::monostate, Job>;

  auto ScheduleMaskCoverage(EditorMaskCoverageRequest       request,
                            EditorMaskCoverageJobCompletion on_complete, std::string* /*error*/)
      -> std::uint64_t override {
    work.emplace_back(Job{std::move(request), std::move(on_complete)});
    return ++next_id;
  }
  void             ClearMaskCoverage() override { work.emplace_back(std::monostate{}); }

  std::deque<Work> work;
  std::uint64_t    next_id = 0;
};

class ViewportCoverageCompositeTest : public ViewportCompositeFixture {
 protected:
  /// A blue photo frame of the geometry of @p display, like sky or water; its pixels go to
  /// @p rgba.
  auto BluePhoto(const MaskCoverageDisplayRequest& display, std::vector<float>& rgba)
      -> ImportedPhoto {
    const auto extent = display.geometry.render_extent;
    rgba.assign(static_cast<std::size_t>(extent.width) * extent.height * 4, 0.0f);
    for (std::uint32_t y = 0; y < extent.height; ++y) {
      for (std::uint32_t x = 0; x < extent.width; ++x) {
        const std::size_t i = (static_cast<std::size_t>(y) * extent.width + x) * 4;
        rgba[i]             = 0.2f + 0.3f * static_cast<float>(x) / extent.width;
        rgba[i + 1]         = 0.6f;
        rgba[i + 2]         = 0.9f - 0.3f * static_cast<float>(y) / extent.height;
        rgba[i + 3]         = 1.0f;
      }
    }
    ImportedPhoto photo;
    photo.texture  = Upload(static_cast<int>(extent.width), static_cast<int>(extent.height), rgba);
    photo.width    = static_cast<int>(extent.width);
    photo.height   = static_cast<int>(extent.height);
    photo.geometry = display.geometry;
    return photo;
  }

  /// Run the work of @p port on the render thread, deliver the completions of @p owner_tasks on
  /// this (owner) thread, and display the result as the viewport render thread does, until no
  /// work is left.
  void RunPreviewWork(QueuedCoveragePort& port, std::deque<std::function<void()>>& owner_tasks,
                      const MaskCoverageDisplayRequest& display) {
    while (!port.work.empty() || !owner_tasks.empty()) {
      while (!port.work.empty()) {
        auto work = std::move(port.work.front());
        port.work.pop_front();
        if (auto* job = std::get_if<QueuedCoveragePort::Job>(&work)) {
          const auto publication =
              Present(job->request.selection,
                      {display.geometry, job->request.mask.invert, job->request.mask.opacity},
                      Identity(job->request.request_id));
          job->on_complete({publication == MaskCoveragePublication::Published
                                ? EditorMaskCoverageJobStatus::Presented
                                : EditorMaskCoverageJobStatus::Failed,
                            {}});
        } else {
          render_thread_.Post([this] { viewport_->maskCoverageSink()->ClearCoverage(); }).get();
        }
      }
      while (!owner_tasks.empty()) {
        auto task = std::move(owner_tasks.front());
        owner_tasks.pop_front();
        task();
      }
    }
    (void)layer_.ApplyClear();
    (void)Consume();
  }
};

TEST(ViewportCoverageMapping, PhotoUvMapsToCoverageUvThroughTheReferenceSpace) {
  const auto full = MakePhotoGeometry(1.0f);
  // The same frame: identity.
  const auto same = MapPhotoUvToCoverageUv(full, full);
  ASSERT_TRUE(same.has_value());
  EXPECT_NEAR(same->u_row[0], 1.0f, 1e-5f);
  EXPECT_NEAR(same->u_row[1], 0.0f, 1e-5f);
  EXPECT_NEAR(same->u_row[2], 0.0f, 1e-5f);
  EXPECT_NEAR(same->v_row[0], 0.0f, 1e-5f);
  EXPECT_NEAR(same->v_row[1], 1.0f, 1e-5f);
  EXPECT_NEAR(same->v_row[2], 0.0f, 1e-5f);

  // A ROI photo frame maps each of its corners to the reference point of that corner.
  const ViewRequest roi_view{NormalizedRect{0.3f, 0.25f, 0.4f, 0.5f}, Extent2D{64, 48}};
  const auto        roi = MakePhotoGeometry(1.0f, roi_view);
  const auto        map = MapPhotoUvToCoverageUv(roi, full);
  ASSERT_TRUE(map.has_value());
  for (const auto& [u, v] :
       std::array<std::pair<float, float>, 3>{{{0.0f, 0.0f}, {1.0f, 0.0f}, {0.4f, 0.8f}}}) {
    const auto reference = TransformPoint(
        roi.render_to_reference, Vector2{u * static_cast<float>(roi.render_extent.width),
                                         v * static_cast<float>(roi.render_extent.height)});
    const auto expected = TransformPoint(full.reference_to_render, reference);
    EXPECT_NEAR((map->u_row[0] * u + map->u_row[1] * v + map->u_row[2]) * full.render_extent.width,
                expected.x, 1e-3f);
    EXPECT_NEAR((map->v_row[0] * u + map->v_row[1] * v + map->v_row[2]) * full.render_extent.height,
                expected.y, 1e-3f);
  }

  // Frames of different source images have no common reference space.
  auto other                  = full;
  other.full_reference_extent = Extent2D{128, 96};
  EXPECT_FALSE(MapPhotoUvToCoverageUv(full, other).has_value());
  EXPECT_FALSE(MapPhotoUvToCoverageUv(ResolvedRenderGeometry{}, full).has_value());
}

TEST(ViewportCoverageMapping, OrientedPhotoUvMapsThroughTheOrientedReferenceSpace) {
  const auto oriented = [](FrameOrientation orientation, float render_scale) {
    ImageGeometryParams image;
    image.orientation = orientation;
    ResolutionRequest resolution;
    resolution.render_scale = render_scale;
    return ResolveRenderGeometry(MakeSourceGeometry(kAnalysis, kAnalysis), image, {}, resolution,
                                 SamplingFootprint{});
  };
  const auto photo = oriented(FrameOrientation::Rotate90Clockwise, 1.0f);
  ASSERT_EQ(photo.render_extent, (Extent2D{kAnalysis.height, kAnalysis.width}));

  // The same orientation at another render scale: identity.
  const auto half =
      MapPhotoUvToCoverageUv(photo, oriented(FrameOrientation::Rotate90Clockwise, 0.5f));
  ASSERT_TRUE(half.has_value());
  EXPECT_NEAR(half->u_row[0], 1.0f, 1e-5f);
  EXPECT_NEAR(half->u_row[1], 0.0f, 1e-5f);
  EXPECT_NEAR(half->u_row[2], 0.0f, 1e-5f);
  EXPECT_NEAR(half->v_row[0], 0.0f, 1e-5f);
  EXPECT_NEAR(half->v_row[1], 1.0f, 1e-5f);
  EXPECT_NEAR(half->v_row[2], 0.0f, 1e-5f);

  // An upright coverage frame: the top-left photo corner is the bottom-left source corner, and
  // the photo u axis runs up the source.
  const auto upright = MapPhotoUvToCoverageUv(photo, oriented(FrameOrientation::Identity, 1.0f));
  ASSERT_TRUE(upright.has_value());
  EXPECT_NEAR(upright->u_row[0], 0.0f, 1e-5f);
  EXPECT_NEAR(upright->u_row[1], 1.0f, 1e-5f);
  EXPECT_NEAR(upright->u_row[2], 0.0f, 1e-5f);
  EXPECT_NEAR(upright->v_row[0], -1.0f, 1e-5f);
  EXPECT_NEAR(upright->v_row[1], 0.0f, 1e-5f);
  EXPECT_NEAR(upright->v_row[2], 1.0f, 1e-5f);
}

TEST_F(ViewportCoverageCompositeTest, CandidateAndCommittedCoverageUseSameComposite) {
  const auto                 pixels = MakeCandidatePixels(0);
  const auto                 asset  = WholeImageAsset(pixels);
  const AiMaskEdgeAdjustment edge{1.5f, 1};
  auto                       reader = std::make_shared<ai_mask_test::InMemoryMaskAssetReader>();
  reader->Put(asset);
  render_thread_.Post([&] { producer_->SetMaskAssets(reader); }).get();
  const auto committed = std::get<AiSegmentationMaskSource>(
      ai_mask_test::MakeAiMask(asset, kAnalysis, "mask.ai", edge).source);

  const MaskCoverageDisplayRequest request{MakePhotoGeometry(1.0f), false, 1.0f};
  const auto                       extent = request.geometry.render_extent;
  // A photo frame of the coverage frame's geometry with values in [0, 1].
  std::vector<float> photo_rgba(static_cast<std::size_t>(extent.width) * extent.height * 4);
  for (std::uint32_t y = 0; y < extent.height; ++y) {
    for (std::uint32_t x = 0; x < extent.width; ++x) {
      const std::size_t i = (static_cast<std::size_t>(y) * extent.width + x) * 4;
      photo_rgba[i]       = static_cast<float>(x) / extent.width;
      photo_rgba[i + 1]   = static_cast<float>(y) / extent.height;
      photo_rgba[i + 2]   = 0.5f;
      photo_rgba[i + 3]   = 1.0f;
    }
  }
  ImportedPhoto photo;
  photo.texture =
      Upload(static_cast<int>(extent.width), static_cast<int>(extent.height), photo_rgba);
  photo.width    = static_cast<int>(extent.width);
  photo.height   = static_cast<int>(extent.height);
  photo.geometry = request.geometry;

  ASSERT_EQ(Present(Candidate(pixels, edge), request, Identity(71)),
            MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  const auto candidate_texels = ReadBack(layer_.Texture());
  const auto candidate        = CompositeFor(photo, kTint);

  ASSERT_EQ(Present(MaskCoverageSelection{committed}, request, Identity(72)),
            MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  EXPECT_EQ(layer_.Presentation().identity.request_id, 72u);
  const auto committed_composite = CompositeFor(photo, kTint);

  // Identical effective coverage gives identical viewport pixels.
  ASSERT_EQ(candidate.size(), photo_rgba.size());
  ASSERT_EQ(committed_composite.size(), candidate.size());
  EXPECT_EQ(
      std::memcmp(candidate.data(), committed_composite.data(), candidate.size() * sizeof(float)),
      0)
      << "the candidate and the committed Mask composite differently";

  // Both follow the composite equation at every pixel of the 1:1 draw.
  int tinted   = 0;
  int failures = 0;
  for (std::size_t i = 0; i < candidate.size() / 4 && failures < 8; ++i) {
    const auto expected =
        ExpectedComposite(PhotoPixel(photo_rgba, i), candidate_texels[i * 4], kTint);
    for (int c = 0; c < 4; ++c) {
      if (std::abs(candidate[i * 4 + c] - expected[c]) > 1e-5) {
        ADD_FAILURE() << "pixel " << i << " channel " << c << " = " << candidate[i * 4 + c]
                      << ", expected " << expected[c];
        ++failures;
      }
    }
    tinted += candidate_texels[i * 4] > 0.5f ? 1 : 0;
  }
  EXPECT_GT(tinted, 100) << "the coverage must cover a part of the frame";
}

// The texture that the viewport imports holds the pixels that FramePresenter::Download gives for
// the same render (the export bytes), on every backend (phase VK18 of #1036 for Vulkan).
TEST_F(ViewportCoverageCompositeTest, PresentedPhotoEqualsTheDownloadedPixels) {
  const auto document = MakePhotoDocument();
  const auto input    = MakePhotoInput();
  const auto render =
      RenderPhoto(document, input, RenderRequest{}, *viewport_->frameSink(), PhotoSubmission(71));
  auto& photo = ImportPhoto();
  ASSERT_NE(photo.texture, nullptr) << "the photo frame did not reach the viewport";
  ASSERT_EQ(photo.width, static_cast<int>(render.extent.width));
  ASSERT_EQ(photo.height, static_cast<int>(render.extent.height));
  const auto presented = ReadBack(photo.texture);
  ASSERT_EQ(presented.size(), render.rgba.size());
  std::size_t different = 0;
  float       largest   = 0.0f;
  for (std::size_t i = 0; i < presented.size(); ++i) {
    if (presented[i] != render.rgba[i]) {
      ++different;
      largest = std::max(largest, std::abs(presented[i] - render.rgba[i]));
    }
  }
  EXPECT_EQ(different, 0u) << "largest difference " << largest << " of " << presented.size()
                           << " values";
  ReleasePhoto(photo);
}

TEST_F(ViewportCoverageCompositeTest, PerspectivePhotoSamplesCoverageAtLabeledSourcePositions) {
  const auto                       source = MakeSourceGeometry(kAnalysis, kAnalysis);
  const MaskCoverageDisplayRequest coverage{ResolveRenderGeometry(source, {}, {}, {}, {}), false,
                                            1.0f};
  const MaskCoverageDisplayRequest tilted{
      ResolveRenderGeometry(source, gpu_dag_test::kTiltedFrame, {}, {}, {}), false, 1.0f};
  ASSERT_EQ(Present(Candidate(MakeCandidatePixels(0)), coverage, Identity(73)),
            MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  const auto         texels = ReadBack(layer_.Texture());
  std::vector<float> photo_pixels;
  const auto         photo    = BluePhoto(tilted, photo_pixels);
  const auto         composed = CompositeFor(photo, kTint);
  ASSERT_EQ(composed.size(), photo_pixels.size());
  ASSERT_EQ(texels.size(), photo_pixels.size());
  for (const auto& point : gpu_dag_test::kTiltedFrameProbes) {
    const auto        ref = gpu_dag_test::InverseTiltedPosition(kAnalysis, point.x, point.y);
    const std::size_t index =
        static_cast<std::size_t>(point.y) * kAnalysis.width + static_cast<std::size_t>(point.x);
    const auto expected = ExpectedComposite(
        PhotoPixel(photo_pixels, index),
        SampleCoverage(texels, kAnalysis, ref.x / kAnalysis.width, ref.y / kAnalysis.height),
        kTint);
    for (int channel = 0; channel < 4; ++channel) {
      EXPECT_NEAR(composed[index * 4 + channel], expected[channel], 2.0e-4);
    }
  }
}

TEST_F(ViewportCoverageCompositeTest, OverlayToggleDoesNotExecutePhotoDag) {
  const auto document = MakePhotoDocument();
  const auto input    = MakePhotoInput();
  const auto render =
      RenderPhoto(document, input, RenderRequest{}, *viewport_->frameSink(), PhotoSubmission(81));
  auto& photo = ImportPhoto();
  ASSERT_NE(photo.texture, nullptr) << "the photo frame did not reach the viewport";
  // The photo layer carries the geometry of its frame to the render thread.
  EXPECT_EQ(photo.geometry.render_extent, render.geometry.render_extent);
  EXPECT_EQ(photo.geometry.full_reference_extent, render.geometry.full_reference_extent);

  const MaskCoverageDisplayRequest request{photo.geometry, false, 1.0f};
  ASSERT_EQ(Present(Candidate(MakeCandidatePixels(1)), request, Identity(82)),
            MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  const auto coverage_texels = ReadBack(layer_.Texture());
  const auto photo_pixels    = ReadBack(photo.texture);

  viewport_->setMaskCoverageColor(QColor::fromRgbF(0.9f, 0.2f, 0.1f));
  viewport_->setMaskCoverageOpacity(0.5);
  int style_changes = 0;
  QObject::connect(viewport_.get(), &EditorViewportItem::MaskCoverageStyleChanged,
                   [&] { ++style_changes; });

  const auto pass_before =
      PassCounters(render_thread_.Post([this] { return producer_->PassStats(); }).get());
  const auto producer_before    = Counters();
  const auto frames_before      = viewport_->frameSink()->submitted_frame_count();
  const auto adjustments_before = viewport_->adjustmentFrameRequestCount();
  const auto photo_diag_before  = viewport_->present_queue()->DiagnosticsSnapshot();

  const auto shown              = CompositeFor(photo, viewport_->maskCoverageStyle());
  viewport_->setMaskCoverageVisible(false);
  const auto hidden = CompositeFor(photo, viewport_->maskCoverageStyle());
  viewport_->setMaskCoverageVisible(true);
  viewport_->setMaskCoverageVisible(true);  // No change: no notification.
  const auto shown_again = CompositeFor(photo, viewport_->maskCoverageStyle());
  QCoreApplication::processEvents();

  EXPECT_EQ(style_changes, 2);
  // Hidden coverage leaves the photo pixels exactly.
  ASSERT_EQ(hidden.size(), photo_pixels.size());
  EXPECT_EQ(std::memcmp(hidden.data(), photo_pixels.data(), hidden.size() * sizeof(float)), 0);
  EXPECT_EQ(std::memcmp(shown.data(), shown_again.data(), shown.size() * sizeof(float)), 0);
  const MaskCoverageDisplayStyle style = viewport_->maskCoverageStyle();
  EXPECT_FLOAT_EQ(style.opacity, 0.5f);
  int tinted = 0;
  for (std::size_t i = 0; i < shown.size() / 4; ++i) {
    const auto expected =
        ExpectedComposite(PhotoPixel(photo_pixels, i), coverage_texels[i * 4], style);
    for (int c = 0; c < 4; ++c) {
      EXPECT_NEAR(shown[i * 4 + c], expected[c], 1e-5) << "pixel " << i << " channel " << c;
    }
    tinted += coverage_texels[i * 4] > 0.5f ? 1 : 0;
  }
  EXPECT_GT(tinted, 50);

  // No photo DAG pass, render, transfer, or photo frame happened for the style changes.
  EXPECT_EQ(PassCounters(render_thread_.Post([this] { return producer_->PassStats(); }).get()),
            pass_before);
  const auto producer_after = Counters();
  EXPECT_EQ(producer_after.host_to_device, producer_before.host_to_device);
  EXPECT_EQ(producer_after.device_to_host, producer_before.device_to_host);
  EXPECT_EQ(producer_after.display_target_create, producer_before.display_target_create);
  EXPECT_EQ(viewport_->frameSink()->submitted_frame_count(), frames_before);
  EXPECT_EQ(viewport_->adjustmentFrameRequestCount(), adjustments_before);
  const auto photo_diag_after = viewport_->present_queue()->DiagnosticsSnapshot();
  EXPECT_EQ(photo_diag_after.ready_count, 0u);
  EXPECT_EQ(photo_diag_after.live_target_count, photo_diag_before.live_target_count);
  EXPECT_TRUE(viewport_->present_queue()->DrainSizeRequests().empty());
  EXPECT_EQ(viewport_->maskCoverageQueue()->DiagnosticsSnapshot().ready_count, 0u);
}

TEST_F(ViewportCoverageCompositeTest, CoverageFollowsCropRotationZoomAndDetailRoi) {
  const auto                       pixels = MakeDiscPixels(30.0, 22.0);
  // Coverage on the full-scale frame; the photo frames use other grids of the same image.
  const MaskCoverageDisplayRequest request{MakePhotoGeometry(1.0f), false, 1.0f};
  ASSERT_EQ(Present(Candidate(pixels), request, Identity(91)), MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  const auto                     coverage_texels = ReadBack(layer_.Texture());
  const auto                     coverage_extent = layer_.Presentation().geometry.render_extent;
  const auto                     coverage_geom   = layer_.Presentation().geometry;

  constexpr std::array<float, 4> kBase           = {0.3f, 0.3f, 0.3f, 1.0f};
  constexpr std::array<float, 4> kDetail         = {0.7f, 0.1f, 0.5f, 1.0f};
  const QSize                    target(96, 80);

  struct Case {
    std::string                 label;
    ResolvedRenderGeometry      photo;
    FramePresentationMode       mode;
    float                       zoom;
    float                       pan_x;
    float                       pan_y;
    std::optional<FrameRoiRect> detail;
  };
  const std::vector<Case> cases = {
      {"half-scale full frame, zoom 1.6, pan, detail ROI", MakePhotoGeometry(0.5f),
       FramePresentationMode::FullFrame, 1.6f, 0.2f, -0.15f,
       FrameRoiRect{0.35f, 0.3f, 0.3f, 0.35f}},
      {"viewport ROI frame",
       MakePhotoGeometry(1.0f,
                         ViewRequest{NormalizedRect{0.3f, 0.25f, 0.4f, 0.5f}, Extent2D{96, 80}}),
       FramePresentationMode::RoiFrame, 2.5f, 0.4f, 0.3f, std::nullopt},
  };
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.label);
    const auto         photo_extent = test_case.photo.render_extent;
    std::vector<float> base_rgba(static_cast<std::size_t>(photo_extent.width) *
                                 photo_extent.height * 4);
    for (std::size_t i = 0; i < base_rgba.size(); i += 4) {
      std::copy(kBase.begin(), kBase.end(), base_rgba.begin() + static_cast<std::ptrdiff_t>(i));
    }
    auto* base = Upload(static_cast<int>(photo_extent.width), static_cast<int>(photo_extent.height),
                        base_rgba);
    std::vector<float> detail_rgba(16 * 16 * 4);
    for (std::size_t i = 0; i < detail_rgba.size(); i += 4) {
      std::copy(kDetail.begin(), kDetail.end(),
                detail_rgba.begin() + static_cast<std::ptrdiff_t>(i));
    }
    auto* detail = test_case.detail.has_value() ? Upload(16, 16, detail_rgba) : nullptr;

    ViewportCompositeLayout layout;
    layout.target_size = target;
    layout.primary = {static_cast<int>(photo_extent.width), static_cast<int>(photo_extent.height),
                      test_case.mode, test_case.photo};
    layout.zoom    = test_case.zoom;
    layout.pan_x   = test_case.pan_x;
    layout.pan_y   = test_case.pan_y;
    layout.detail_roi        = test_case.detail;
    layout.coverage_geometry = &coverage_geom;
    layout.coverage_style    = kTint;
    const auto output =
        Composite(target, {base, detail, layer_.Texture()}, BuildViewportCompositeUniforms(layout));
    ASSERT_EQ(output.size(), static_cast<std::size_t>(target.width()) * target.height() * 4);

    // Independent mapping: target pixel -> quad position -> photo UV -> photo render pixel ->
    // reference -> coverage render pixel -> coverage UV.
    const double aspect_target = static_cast<double>(target.width()) / target.height();
    const double aspect_photo  = static_cast<double>(photo_extent.width) / photo_extent.height;
    const double letter_x      = aspect_photo > aspect_target ? 1.0 : aspect_photo / aspect_target;
    const double letter_y      = aspect_photo > aspect_target ? aspect_target / aspect_photo : 1.0;
    const bool   roi_frame     = test_case.mode == FramePresentationMode::RoiFrame;
    const double zoom          = roi_frame ? 1.0 : test_case.zoom;
    const double pan_x         = roi_frame ? 0.0 : test_case.pan_x;
    const double pan_y         = roi_frame ? 0.0 : test_case.pan_y;
    int          checked = 0, tinted = 0, untinted = 0, failures = 0;
    for (int py = 0; py < target.height(); ++py) {
      for (int px = 0; px < target.width(); ++px) {
        const double ndc_x = (px + 0.5) / target.width() * 2.0 - 1.0;
        const double ndc_y = 1.0 - (py + 0.5) / target.height() * 2.0;
        const double qx    = (ndc_x - pan_x) / (letter_x * zoom);
        const double qy    = (ndc_y - pan_y) / (letter_y * zoom);
        const auto   index = static_cast<std::size_t>(py) * target.width() + px;
        if (std::abs(qx) > 0.999 || std::abs(qy) > 0.999) {
          if (std::abs(qx) > 1.001 || std::abs(qy) > 1.001) {
            // Outside the photo quad: the cleared target.
            EXPECT_EQ(output[index * 4 + 0], 0.0f);
            EXPECT_EQ(output[index * 4 + 3], 1.0f);
          }
          continue;
        }
        const double u           = (qx + 1.0) / 2.0;
        const double v           = (1.0 - qy) / 2.0;
        auto         photo_color = kBase;
        if (test_case.detail.has_value()) {
          const auto&  roi = *test_case.detail;
          const double du = u - roi.x, dv = v - roi.y;
          const bool   near_edge = std::abs(du) < 1e-3 || std::abs(dv) < 1e-3 ||
                                 std::abs(du - roi.width) < 1e-3 ||
                                 std::abs(dv - roi.height) < 1e-3;
          if (near_edge) {
            continue;
          }
          if (du > 0.0 && dv > 0.0 && du < roi.width && dv < roi.height) {
            photo_color = kDetail;
          }
        }
        const auto   reference   = TransformPoint(test_case.photo.render_to_reference,
                                                  Vector2{static_cast<float>(u * photo_extent.width),
                                                      static_cast<float>(v * photo_extent.height)});
        const auto   at_coverage = TransformPoint(coverage_geom.reference_to_render, reference);
        const double cu          = at_coverage.x / coverage_extent.width;
        const double cv          = at_coverage.y / coverage_extent.height;
        if (std::abs(cu) < 1e-3 || std::abs(cv) < 1e-3 || std::abs(cu - 1.0) < 1e-3 ||
            std::abs(cv - 1.0) < 1e-3) {
          continue;  // On the edge of the coverage frame.
        }
        const double coverage = SampleCoverage(coverage_texels, coverage_extent, cu, cv);
        const auto   expected = ExpectedComposite(photo_color, coverage, kTint);
        ++checked;
        tinted += coverage > 0.5 ? 1 : 0;
        untinted += coverage == 0.0 ? 1 : 0;
        for (int c = 0; c < 4 && failures < 10; ++c) {
          if (std::abs(output[index * 4 + c] - expected[c]) > 0.01) {
            ADD_FAILURE() << "target pixel (" << px << ", " << py << ") channel " << c << " = "
                          << output[index * 4 + c] << ", expected " << expected[c]
                          << " (coverage UV " << cu << ", " << cv << ")";
            ++failures;
          }
        }
      }
    }
    EXPECT_GT(checked, 1000);
    EXPECT_GT(tinted, 100) << "covered pixels must be checked";
    EXPECT_GT(untinted, 100) << "uncovered pixels must be checked";
  }
}

/// Mask ranges D10: inside a visible DetailPatch ROI the composite samples the detail coverage
/// frame; elsewhere, and without a visible DetailPatch, the base coverage frame.
TEST_F(ViewportCoverageCompositeTest, DetailCoverageIsSampledInsideTheDetailRoi) {
  const FrameRoiRect roi{0.3f, 0.25f, 0.4f, 0.5f};
  const auto         photo_geometry  = MakePhotoGeometry(1.0f);
  const auto         detail_geometry = MakePhotoGeometry(
      1.0f, ViewRequest{NormalizedRect{roi.x, roi.y, roi.width, roi.height}, Extent2D{64, 48}});
  // Distinct coverage per channel: a disc on the left half in the base frame, a disc on the right
  // half in the detail frame.
  ASSERT_EQ(
      Present(Candidate(MakeDiscPixels(24.0, 24.0)), {photo_geometry, false, 1.0f}, Identity(201)),
      MaskCoveragePublication::Published);
  ASSERT_EQ(Present(Candidate(MakeDiscPixels(40.0, 24.0)), {detail_geometry, false, 1.0f},
                    Identity(202), viewport_->detailMaskCoverageSink()),
            MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  ASSERT_TRUE(ConsumeDetail());
  const auto                     base_texels   = ReadBack(layer_.Texture());
  const auto                     detail_texels = ReadBack(detail_layer_.Texture());
  const auto                     base_geometry = layer_.Presentation().geometry;
  const auto                     detail_frame  = detail_layer_.Presentation().geometry;

  constexpr std::array<float, 4> kPhoto        = {0.3f, 0.3f, 0.3f, 1.0f};
  const auto                     extent        = photo_geometry.render_extent;
  std::vector<float>             rgba(static_cast<std::size_t>(extent.width) * extent.height * 4);
  for (std::size_t i = 0; i < rgba.size(); i += 4) {
    std::copy(kPhoto.begin(), kPhoto.end(), rgba.begin() + static_cast<std::ptrdiff_t>(i));
  }
  auto* primary = Upload(static_cast<int>(extent.width), static_cast<int>(extent.height), rgba);
  std::vector<float> detail_rgba(16 * 16 * 4);
  for (std::size_t i = 0; i < detail_rgba.size(); i += 4) {
    std::copy(kPhoto.begin(), kPhoto.end(), detail_rgba.begin() + static_cast<std::ptrdiff_t>(i));
  }
  auto*       detail = Upload(16, 16, detail_rgba);
  const QSize target(static_cast<int>(extent.width), static_cast<int>(extent.height));

  const auto coverage_at = [](const std::vector<float>& texels, const ResolvedRenderGeometry& frame,
                              const ResolvedRenderGeometry& photo, double u, double v,
                              bool* inside) {
    const auto reference = TransformPoint(
        photo.render_to_reference, Vector2{static_cast<float>(u * photo.render_extent.width),
                                           static_cast<float>(v * photo.render_extent.height)});
    const auto   at = TransformPoint(frame.reference_to_render, reference);
    const double cu = at.x / frame.render_extent.width;
    const double cv = at.y / frame.render_extent.height;
    *inside         = cu > 1e-3 && cv > 1e-3 && cu < 1.0 - 1e-3 && cv < 1.0 - 1e-3;
    return SampleCoverage(texels, frame.render_extent, cu, cv);
  };

  for (const bool detail_visible : {true, false}) {
    SCOPED_TRACE(detail_visible ? "visible DetailPatch" : "no DetailPatch");
    ViewportCompositeLayout layout;
    layout.target_size       = target;
    layout.primary           = {target.width(), target.height(), FramePresentationMode::FullFrame,
                                photo_geometry};
    layout.detail_roi        = detail_visible ? std::optional<FrameRoiRect>(roi) : std::nullopt;
    layout.coverage_geometry = &base_geometry;
    layout.detail_coverage_geometry = &detail_frame;
    layout.coverage_style           = kTint;
    const auto output               = Composite(
        target,
        {primary, detail_visible ? detail : nullptr, layer_.Texture(), detail_layer_.Texture()},
        BuildViewportCompositeUniforms(layout));
    ASSERT_EQ(output.size(), static_cast<std::size_t>(target.width()) * target.height() * 4);
    int from_detail = 0, differs = 0, failures = 0;
    for (int py = 0; py < target.height(); ++py) {
      for (int px = 0; px < target.width(); ++px) {
        const double u  = (px + 0.5) / target.width();
        const double v  = (py + 0.5) / target.height();
        const double du = u - roi.x, dv = v - roi.y;
        if (std::abs(du) < 1e-2 || std::abs(dv) < 1e-2 || std::abs(du - roi.width) < 1e-2 ||
            std::abs(dv - roi.height) < 1e-2) {
          continue;  // On the ROI edge.
        }
        const bool   in_roi      = du > 0.0 && dv > 0.0 && du < roi.width && dv < roi.height;
        bool         base_inside = false, detail_inside = false;
        const double base_value =
            coverage_at(base_texels, base_geometry, photo_geometry, u, v, &base_inside);
        const double detail_value =
            coverage_at(detail_texels, detail_frame, photo_geometry, u, v, &detail_inside);
        if (!base_inside || (in_roi && !detail_inside)) {
          continue;
        }
        const bool   use_detail = detail_visible && in_roi;
        const double coverage   = use_detail ? detail_value : base_value;
        from_detail += use_detail ? 1 : 0;
        differs += use_detail && std::abs(detail_value - base_value) > 0.5 ? 1 : 0;
        const auto expected = ExpectedComposite(kPhoto, coverage, kTint);
        const auto index    = static_cast<std::size_t>(py) * target.width() + px;
        for (int c = 0; c < 4 && failures < 10; ++c) {
          if (std::abs(output[index * 4 + c] - expected[c]) > 0.01) {
            ADD_FAILURE() << "pixel (" << px << ", " << py << ") channel " << c << " = "
                          << output[index * 4 + c] << ", expected " << expected[c]
                          << (use_detail ? " (detail coverage)" : " (base coverage)");
            ++failures;
          }
        }
      }
    }
    if (detail_visible) {
      EXPECT_GT(from_detail, 200);
      EXPECT_GT(differs, 50) << "the two coverage frames must differ inside the ROI";
    } else {
      EXPECT_EQ(from_detail, 0);
    }
  }
}

TEST_F(ViewportCoverageCompositeTest, CoverageTintNeverAppearsInExportOrScopes) {
  const auto pixels = MakeCandidatePixels(0);
  const auto asset  = WholeImageAsset(pixels);
  auto       reader = std::make_shared<ai_mask_test::InMemoryMaskAssetReader>();
  reader->Put(asset);
  render_thread_.Post([&] { producer_->SetMaskAssets(reader); }).get();
  const auto               input = MakePhotoInput();

  FinalDisplayFrameTapSink tap(viewport_->frameSink(), nullptr);
  tap.SetFrameIdentity(kImage, kEpoch);

  // Without the Mask: the reference for the Mask effect.
  auto       document = MakePhotoDocument();
  const auto unmasked = RenderPhoto(document, input, RenderRequest{}, tap, PhotoSubmission(101));
  ReleasePhoto(ImportPhoto());

  // The Mask restricts the exposure of the Grade.
  const auto mask = ai_mask_test::MakeAiMask(asset, kAnalysis, "mask.ai");
  grade_mask_test::AddMask(*document.PrimaryGrade(), mask);
  document.MarkTopologyChanged();
  const auto first       = RenderPhoto(document, input, RenderRequest{}, tap, PhotoSubmission(102));
  const auto scope_first = tap.GetCurrentDisplayFrameView();
  ASSERT_TRUE(static_cast<bool>(scope_first));
  auto& photo = ImportPhoto();
  ASSERT_NE(photo.texture, nullptr);
  ASSERT_EQ(first.rgba.size(), unmasked.rgba.size());
  EXPECT_NE(first.rgba, unmasked.rgba) << "export must apply the Mask to the photo";

  // The committed Mask is displayed with a visible tint.
  const auto& source = std::get<AiSegmentationMaskSource>(mask.source);
  ASSERT_EQ(Present(MaskCoverageSelection{source}, {photo.geometry, false, 1.0f}, Identity(103)),
            MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  const auto coverage_texels = ReadBack(layer_.Texture());
  const auto composite       = CompositeFor(photo, kTint);
  int        tinted          = 0;
  for (std::size_t i = 0; i < composite.size() / 4; ++i) {
    if (coverage_texels[i * 4] > 0.5f) {
      float difference = 0.0f;
      for (int c = 0; c < 3; ++c) {
        difference += std::abs(composite[i * 4 + c] - first.rgba[i * 4 + c]);
      }
      tinted += difference > 0.05f ? 1 : 0;
    }
  }
  EXPECT_GT(tinted, 50) << "the viewport must show the tint";

  // The next export of the same document is byte-identical, and the photo input of the viewport
  // and of the scopes is the untinted display output.
  const auto second = RenderPhoto(document, input, RenderRequest{}, tap, PhotoSubmission(104));
  ASSERT_EQ(second.rgba.size(), first.rgba.size());
  EXPECT_EQ(std::memcmp(second.rgba.data(), first.rgba.data(), first.rgba.size() * sizeof(float)),
            0)
      << "the export pixels changed after the coverage display";
  const auto scope_second = tap.GetCurrentDisplayFrameView();
  ASSERT_TRUE(static_cast<bool>(scope_second));
  EXPECT_NE(scope_second.frame_id, scope_first.frame_id);
  EXPECT_EQ(scope_second.width, static_cast<int>(second.extent.width));
  EXPECT_EQ(scope_second.height, static_cast<int>(second.extent.height));
  EXPECT_EQ(scope_second.image_identity, kImage);
  ReleasePhoto(photo);
  auto& second_photo = ImportPhoto();
  ASSERT_NE(second_photo.texture, nullptr);
  const auto viewport_photo = ReadBack(second_photo.texture);
  ASSERT_EQ(viewport_photo.size(), second.rgba.size());
  EXPECT_EQ(
      std::memcmp(viewport_photo.data(), second.rgba.data(), second.rgba.size() * sizeof(float)), 0)
      << "the photo frame of the viewport must be the untinted display output";
}

// #516: the Commit of an AI Mask edit without a committed selection shows the photo without the
// coverage tint. The production preview owner ends the candidate; its clear reaches the viewport
// through the coverage channel, and the composite draws the photo pixels unchanged.
TEST_F(ViewportCoverageCompositeTest, CommitWithoutSelectionShowsPhotoWithoutTint) {
  const MaskCoverageDisplayRequest display{MakePhotoGeometry(1.0f), false, 1.0f};
  std::vector<float>                photo_rgba;
  const auto                        photo = BluePhoto(display, photo_rgba);

  auto                              port = std::make_shared<QueuedCoveragePort>();
  std::deque<std::function<void()>> owner_tasks;
  EditorMaskCoveragePreview         preview(
      port, [&owner_tasks](std::function<void()> task) { owner_tasks.push_back(std::move(task)); });
  const auto run = [&] { RunPreviewWork(*port, owner_tasks, display); };
  const EditorMaskCoveragePreview::ImageTarget target{kImage, kImage, {}};
  std::vector<EditorMaskCoverageOutcome>       outcomes;

  // The candidate of the edit is displayed with the tint of the AppTheme roles (the default style
  // of the viewport).
  const auto                                   pixels = MakeCandidatePixels(0);
  preview.UpdateCandidate(
      target, MaskCoverageCandidateSelection{pixels, kAnalysis, {}}, {}, 1,
      [&outcomes](EditorMaskCoverageResult result) { outcomes.push_back(result.outcome); });
  run();
  ASSERT_EQ(outcomes, std::vector{EditorMaskCoverageOutcome::Presented});
  ASSERT_NE(layer_.Texture(), nullptr);
  const auto coverage_texels = ReadBack(layer_.Texture());
  const auto candidate       = CompositeFor(photo, MaskCoverageDisplayStyle{});
  ASSERT_EQ(candidate.size(), photo_rgba.size());
  int tinted = 0;
  for (std::size_t i = 0; i < candidate.size() / 4; ++i) {
    if (coverage_texels[i * 4] > 0.9f) {
      // Full coverage moves the photo halfway to the light red: a large change on blue pixels.
      float difference = 0.0f;
      for (int c = 0; c < 3; ++c) {
        difference = std::max(difference, std::abs(candidate[i * 4 + c] - photo_rgba[i * 4 + c]));
      }
      tinted += difference > 0.2f ? 1 : 0;
    }
  }
  EXPECT_GT(tinted, 50) << "the candidate tint must be visible on the blue photo";

  // Commit without a committed selection: the preview hides the coverage.
  const auto asset = WholeImageAsset(pixels);
  const auto mask  = ai_mask_test::MakeAiMask(asset, kAnalysis, "mask.ai");
  preview.EndCandidateAfterCommit(
      target,
      EditorMaskCoveragePreview::CommittedMask{NodeId("grade.primary"), mask.id,
                                               std::get<AiSegmentationMaskSource>(mask.source)},
      2);
  run();
  EXPECT_EQ(preview.State().source, EditorMaskCoveragePreviewSource::None);
  EXPECT_EQ(preview.State().status, EditorMaskCoveragePreviewStatus::Hidden);
  EXPECT_EQ(layer_.Texture(), nullptr);
  const auto committed = CompositeFor(photo, MaskCoverageDisplayStyle{});
  ASSERT_EQ(committed.size(), photo_rgba.size());
  EXPECT_EQ(std::memcmp(committed.data(), photo_rgba.data(), committed.size() * sizeof(float)), 0)
      << "after the Commit the viewport must show the photo pixels without the tint";
}

// #514: the viewport releases its QRhi resources (device recreation, for example when the window
// moves to another display) while the candidate coverage is displayed. The release drops the
// coverage, and the viewport reports that loss once. Presenting the newest request again, as the
// session does on that report, displays the same coverage pixels with the preview state Current.
TEST_F(ViewportCoverageCompositeTest, CoverageLostWithTheQRhiIsPresentedAgain) {
  const MaskCoverageDisplayRequest  display{MakePhotoGeometry(1.0f), false, 1.0f};
  std::vector<float>                photo_rgba;
  const auto                        photo = BluePhoto(display, photo_rgba);

  auto                              port  = std::make_shared<QueuedCoveragePort>();
  std::deque<std::function<void()>> owner_tasks;
  EditorMaskCoveragePreview         preview(
      port, [&owner_tasks](std::function<void()> task) { owner_tasks.push_back(std::move(task)); });
  const auto run = [&] { RunPreviewWork(*port, owner_tasks, display); };
  const EditorMaskCoveragePreview::ImageTarget target{kImage, kImage, {}};
  std::vector<EditorMaskCoverageOutcome>       outcomes;
  const auto record = [&outcomes](EditorMaskCoverageResult result) {
    outcomes.push_back(result.outcome);
  };
  int reported_losses = 0;
  QObject::connect(viewport_.get(), &EditorViewportItem::MaskCoverageDisplayLost, viewport_.get(),
                   [&reported_losses] { ++reported_losses; });

  // Nothing is lost while no coverage was published.
  layer_.ReleaseWithDevice(adapter_.get());
  viewport_->reportLostMaskCoverage();
  QCoreApplication::processEvents();
  EXPECT_EQ(reported_losses, 0);

  const auto pixels = MakeCandidatePixels(0);
  preview.UpdateCandidate(target, MaskCoverageCandidateSelection{pixels, kAnalysis, {1.5f, 1}}, {},
                          1, record);
  run();
  ASSERT_EQ(outcomes, std::vector{EditorMaskCoverageOutcome::Presented});
  ASSERT_NE(layer_.Texture(), nullptr);
  const auto coverage_texels = ReadBack(layer_.Texture());
  const auto displayed       = CompositeFor(photo, MaskCoverageDisplayStyle{});
  ASSERT_EQ(displayed.size(), photo_rgba.size());
  ASSERT_NE(std::memcmp(displayed.data(), photo_rgba.data(), displayed.size() * sizeof(float)), 0)
      << "the candidate tint must be visible before the release";

  // The QRhi release of EditorViewportRenderer::releaseResources: the coverage and its native
  // targets go, and the viewport shows the photo alone.
  layer_.ReleaseWithDevice(adapter_.get());
  detail_layer_.ReleaseWithDevice(adapter_.get());
  EXPECT_EQ(layer_.Texture(), nullptr);
  EXPECT_EQ(layer_.NativeTargetCount(), 0u);
  const auto released = CompositeFor(photo, MaskCoverageDisplayStyle{});
  ASSERT_EQ(released.size(), photo_rgba.size());
  EXPECT_EQ(std::memcmp(released.data(), photo_rgba.data(), released.size() * sizeof(float)), 0)
      << "after the release the viewport shows the photo without the coverage";

  // The next synchronize() reports the loss once, on the GUI thread.
  viewport_->reportLostMaskCoverage();
  QCoreApplication::processEvents();
  EXPECT_EQ(reported_losses, 1);
  viewport_->reportLostMaskCoverage();
  QCoreApplication::processEvents();
  EXPECT_EQ(reported_losses, 1);

  // The session presents the newest request again; new native targets carry it.
  ASSERT_TRUE(preview.PresentAgain(2, record));
  EXPECT_EQ(preview.State().status, EditorMaskCoveragePreviewStatus::Pending);
  run();
  ASSERT_EQ(outcomes, (std::vector{EditorMaskCoverageOutcome::Presented,
                                   EditorMaskCoverageOutcome::Presented}));
  EXPECT_EQ(preview.State().status, EditorMaskCoveragePreviewStatus::Current);
  EXPECT_EQ(preview.State().source, EditorMaskCoveragePreviewSource::Candidate);
  ASSERT_NE(layer_.Texture(), nullptr);
  EXPECT_EQ(layer_.Presentation().identity.request_id, 2u);
  EXPECT_EQ(ReadBack(layer_.Texture()), coverage_texels);
  const auto restored = CompositeFor(photo, MaskCoverageDisplayStyle{});
  ASSERT_EQ(restored.size(), displayed.size());
  EXPECT_EQ(std::memcmp(restored.data(), displayed.data(), restored.size() * sizeof(float)), 0)
      << "the coverage presented again must composite as before the release";
}

TEST_F(ViewportCoverageCompositeTest, UncoveredHdrPixelsStayUnchanged) {
  const auto                       pixels = MakeDiscPixels(28.0, 24.0);
  const MaskCoverageDisplayRequest request{MakePhotoGeometry(1.0f), false, 1.0f};
  ASSERT_EQ(Present(Candidate(pixels), request, Identity(111)), MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  const auto                     coverage_texels = ReadBack(layer_.Texture());
  const auto                     extent          = request.geometry.render_extent;

  // Negative, zero, above-one, and large values with a non-one alpha.
  constexpr std::array<float, 6> kValues         = {-0.75f, 0.0f, 0.5f, 1.0f, 2.5f, 16.0f};
  std::vector<float> photo_rgba(static_cast<std::size_t>(extent.width) * extent.height * 4);
  for (std::size_t i = 0; i < photo_rgba.size() / 4; ++i) {
    photo_rgba[i * 4]     = kValues[i % kValues.size()];
    photo_rgba[i * 4 + 1] = kValues[(i + 2) % kValues.size()];
    photo_rgba[i * 4 + 2] = -kValues[(i + 4) % kValues.size()];
    photo_rgba[i * 4 + 3] = 0.5f;
  }
  ImportedPhoto photo;
  photo.texture =
      Upload(static_cast<int>(extent.width), static_cast<int>(extent.height), photo_rgba);
  photo.width       = static_cast<int>(extent.width);
  photo.height      = static_cast<int>(extent.height);
  photo.geometry    = request.geometry;
  // Nearest-equivalent 1:1 draw: every fragment samples its own texel center.
  const auto output = CompositeFor(photo, kTint);
  ASSERT_EQ(output.size(), photo_rgba.size());

  // A pixel is uncovered when its texel and the neighbors that a sample can reach are zero.
  const auto zero_around = [&](std::size_t i) {
    const auto x = static_cast<int>(i % extent.width);
    const auto y = static_cast<int>(i / extent.width);
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        const int nx = std::clamp(x + dx, 0, static_cast<int>(extent.width) - 1);
        const int ny = std::clamp(y + dy, 0, static_cast<int>(extent.height) - 1);
        if (coverage_texels[(static_cast<std::size_t>(ny) * extent.width + nx) * 4] != 0.0f) {
          return false;
        }
      }
    }
    return true;
  };
  int uncovered = 0, covered = 0, failures = 0;
  for (std::size_t i = 0; i < output.size() / 4 && failures < 8; ++i) {
    const float coverage = coverage_texels[i * 4];
    if (coverage == 0.0f) {
      if (!zero_around(i)) {
        continue;
      }
      ++uncovered;
      // Equal values: the Metal draw returns +0 for a -0 texel, so the sign of zero is not
      // compared.
      const bool unchanged =
          output[i * 4] == photo_rgba[i * 4] && output[i * 4 + 1] == photo_rgba[i * 4 + 1] &&
          output[i * 4 + 2] == photo_rgba[i * 4 + 2] && output[i * 4 + 3] == photo_rgba[i * 4 + 3];
      if (!unchanged) {
        ADD_FAILURE() << "uncovered pixel " << i << " changed: (" << output[i * 4] << ", "
                      << output[i * 4 + 1] << ", " << output[i * 4 + 2] << ", " << output[i * 4 + 3]
                      << ")";
        ++failures;
      }
      continue;
    }
    ++covered;
    const auto expected = ExpectedComposite(PhotoPixel(photo_rgba, i), coverage, kTint);
    for (int c = 0; c < 4; ++c) {
      if (std::abs(output[i * 4 + c] - expected[c]) > 1e-5 * std::max(1.0, std::abs(expected[c]))) {
        ADD_FAILURE() << "covered pixel " << i << " channel " << c << " = " << output[i * 4 + c]
                      << ", expected " << expected[c];
        ++failures;
      }
    }
    EXPECT_EQ(output[i * 4 + 3], 0.5f) << "the composite must keep the photo alpha";
  }
  EXPECT_GT(uncovered, 100);
  EXPECT_GT(covered, 100);
}

TEST_F(ViewportCoverageCompositeTest, ShaderLoadFailureReportsDisplayError) {
  const auto                       pixels = MakeCandidatePixels(0);
  const MaskCoverageDisplayRequest request{MakePhotoGeometry(1.0f), false, 1.0f};
  ASSERT_EQ(Present(Candidate(pixels), request, Identity(121)), MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  const auto    extent = request.geometry.render_extent;
  ImportedPhoto photo;
  photo.texture =
      Upload(static_cast<int>(extent.width), static_cast<int>(extent.height),
             std::vector<float>(static_cast<std::size_t>(extent.width) * extent.height * 4, 0.8f));
  photo.width    = static_cast<int>(extent.width);
  photo.height   = static_cast<int>(extent.height);
  photo.geometry = request.geometry;

  ViewportCompositePass    broken(QStringLiteral(":/shaders/editor_rhi/missing.vert.qsb"),
                                  QStringLiteral(":/shaders/editor_rhi/missing.frag.qsb"));
  ViewportCompositeOutcome outcome = ViewportCompositeOutcome::Drawn;
  const auto               output =
      Composite(QSize(photo.width, photo.height), {photo.texture, nullptr, layer_.Texture()},
                UniformsFor(photo, kTint), &outcome, &broken);
  EXPECT_EQ(outcome, ViewportCompositeOutcome::Failed);
  EXPECT_NE(broken.LastError().find("could not be loaded"), std::string::npos)
      << broken.LastError();
  // Nothing was drawn: the target holds the clear color, not a photo or a coverage preview.
  for (std::size_t i = 0; i < output.size() / 4; ++i) {
    ASSERT_EQ(output[i * 4], 0.0f) << "pixel " << i;
    ASSERT_EQ(output[i * 4 + 3], 1.0f) << "pixel " << i;
  }
  broken.Release();

  // The production pass draws the same inputs.
  ViewportCompositeOutcome production = ViewportCompositeOutcome::Failed;
  (void)Composite(QSize(photo.width, photo.height), {photo.texture, nullptr, layer_.Texture()},
                  UniformsFor(photo, kTint), &production);
  EXPECT_EQ(production, ViewportCompositeOutcome::Drawn) << pass_.LastError();
  EXPECT_TRUE(pass_.LastError().empty());
}

// Windows display ICC plan W3: the display table is the last step of the composite. The tables of
// these tests are synthetic and non-linear, so that trilinear sampling differs from the node
// function between nodes; the expected values are the table nodes and a host trilinear sample.

using DisplayColor = std::array<double, 3>;

/// A table of @p edge nodes whose node at coordinate (r, g, b) is @p function(r, g, b).
template <class Function>
auto MakeDisplayTable(int edge, float input_exponent, Function function)
    -> std::shared_ptr<const DisplayTransformLut> {
  auto lut            = std::make_shared<DisplayTransformLut>();
  lut->edge           = edge;
  lut->input_exponent = input_exponent;
  lut->rgba.reserve(static_cast<std::size_t>(edge) * edge * edge * 4);
  for (int b = 0; b < edge; ++b) {
    for (int g = 0; g < edge; ++g) {
      for (int r = 0; r < edge; ++r) {
        const auto node = function(static_cast<double>(r) / (edge - 1),
                                   static_cast<double>(g) / (edge - 1),
                                   static_cast<double>(b) / (edge - 1));
        for (const double value : node) {
          lut->rgba.push_back(static_cast<float>(value));
        }
        lut->rgba.push_back(1.0f);
      }
    }
  }
  return lut;
}

/// A non-linear display conversion with channel crosstalk, inside [0, 1].
auto CalibrationLikeTable(int edge, float input_exponent = 1.0f)
    -> std::shared_ptr<const DisplayTransformLut> {
  return MakeDisplayTable(edge, input_exponent, [](double r, double g, double b) {
    return DisplayColor{0.7 * r * r + 0.2 * g + 0.1 * b, 0.1 * r + 0.8 * std::pow(g, 1.5) + 0.1 * b,
                        0.05 * r + 0.15 * g + 0.8 * std::sqrt(b)};
  });
}

auto TableNode(const DisplayTransformLut& lut, int r, int g, int b) -> DisplayColor {
  const auto i = ((static_cast<std::size_t>(b) * lut.edge + g) * lut.edge + r) * 4;
  return {lut.rgba[i], lut.rgba[i + 1], lut.rgba[i + 2]};
}

/// Host trilinear sample of @p lut at the code value @p rgb, as the shader samples it.
auto SampleDisplayTable(const DisplayTransformLut& lut, DisplayColor rgb) -> DisplayColor {
  std::array<int, 3>    base{};
  std::array<double, 3> fraction{};
  for (int c = 0; c < 3; ++c) {
    const double coordinate =
        std::pow(std::clamp(rgb[c], 0.0, 1.0), static_cast<double>(lut.input_exponent)) *
        (lut.edge - 1);
    base[c]     = std::min(static_cast<int>(std::floor(coordinate)), lut.edge - 2);
    fraction[c] = coordinate - base[c];
  }
  DisplayColor result{};
  for (int corner = 0; corner < 8; ++corner) {
    const int    dr     = corner & 1;
    const int    dg     = (corner >> 1) & 1;
    const int    db     = (corner >> 2) & 1;
    const double weight = (dr ? fraction[0] : 1.0 - fraction[0]) *
                          (dg ? fraction[1] : 1.0 - fraction[1]) *
                          (db ? fraction[2] : 1.0 - fraction[2]);
    const auto   node   = TableNode(lut, base[0] + dr, base[1] + dg, base[2] + db);
    for (int c = 0; c < 3; ++c) {
      result[c] += weight * node[c];
    }
  }
  return result;
}

class ViewportDisplayTableTest : public ViewportCoverageCompositeTest {
 protected:
  /// Draw an RGBA32F photo of @p rgba 1:1 without coverage.
  auto DrawPhoto(int width, int height, const std::vector<float>& rgba,
                 ViewportCompositeOutcome* outcome = nullptr) -> std::vector<float> {
    auto*                   texture = Upload(width, height, rgba);
    ViewportCompositeLayout layout;
    layout.target_size = QSize(width, height);
    layout.primary     = {width, height, FramePresentationMode::FullFrame, {}};
    return Composite(QSize(width, height), {texture, nullptr, nullptr},
                     BuildViewportCompositeUniforms(layout), outcome);
  }

  /// A photo whose pixel (g * edge + r, b) has the code value of node (r, g, b) of an @p edge
  /// table, mapped through @p code.
  template <class Code>
  static auto NodeColorPhoto(int edge, Code code) -> std::vector<float> {
    std::vector<float> rgba;
    rgba.reserve(static_cast<std::size_t>(edge) * edge * edge * 4);
    for (int b = 0; b < edge; ++b) {
      for (int g = 0; g < edge; ++g) {
        for (int r = 0; r < edge; ++r) {
          rgba.push_back(code(static_cast<float>(r) / (edge - 1)));
          rgba.push_back(code(static_cast<float>(g) / (edge - 1)));
          rgba.push_back(code(static_cast<float>(b) / (edge - 1)));
          rgba.push_back(1.0f);
        }
      }
    }
    return rgba;
  }

  /// Compare the drawn node-color photo of @p edge nodes with the nodes of @p lut at
  /// @p stride * index.
  static void ExpectNodeValues(const std::vector<float>& output, int edge,
                               const DisplayTransformLut& lut, int stride, double tolerance) {
    ASSERT_EQ(output.size(), static_cast<std::size_t>(edge) * edge * edge * 4);
    int failures = 0;
    for (int b = 0; b < edge && failures < 8; ++b) {
      for (int g = 0; g < edge && failures < 8; ++g) {
        for (int r = 0; r < edge && failures < 8; ++r) {
          const auto i        = ((static_cast<std::size_t>(b) * edge + g) * edge + r) * 4;
          const auto expected = TableNode(lut, r * stride, g * stride, b * stride);
          bool       ok       = output[i + 3] == 1.0f;
          for (int c = 0; c < 3; ++c) {
            ok = ok && std::abs(output[i + c] - expected[c]) <= tolerance;
          }
          if (!ok) {
            ADD_FAILURE() << "node (" << r << ", " << g << ", " << b << ") drawn ("
                          << output[i] << ", " << output[i + 1] << ", " << output[i + 2] << ", "
                          << output[i + 3] << "), table (" << expected[0] << ", " << expected[1]
                          << ", " << expected[2] << ")";
            ++failures;
          }
        }
      }
    }
  }
};

TEST_F(ViewportDisplayTableTest, DisplayTableConvertsThePhotoAtNodeColors) {
  constexpr int edge  = 9;
  const auto    table = CalibrationLikeTable(edge);
  pass_.SetDisplayTransform(table);
  ViewportCompositeOutcome outcome = ViewportCompositeOutcome::Failed;
  const auto output = DrawPhoto(edge * edge, edge, NodeColorPhoto(edge, [](float c) { return c; }),
                                &outcome);
  ASSERT_EQ(outcome, ViewportCompositeOutcome::Drawn) << pass_.LastError();
  ExpectNodeValues(output, edge, *table, 1, 1e-4);
}

TEST_F(ViewportDisplayTableTest, DisplayTableInterpolatesBetweenNodes) {
  const auto table = CalibrationLikeTable(kDisplayTransformLutEdge);
  pass_.SetDisplayTransform(table);
  constexpr int      width  = 64;
  constexpr int      height = 32;
  std::vector<float> rgba;
  std::uint32_t      state = 0x9E3779B9u;
  for (int i = 0; i < width * height; ++i) {
    for (int c = 0; c < 3; ++c) {
      state = state * 1664525u + 1013904223u;
      rgba.push_back(static_cast<float>(state >> 8) / static_cast<float>(1u << 24));
    }
    rgba.push_back(1.0f);
  }
  const auto output = DrawPhoto(width, height, rgba);
  ASSERT_EQ(output.size(), rgba.size());
  int    failures   = 0;
  double max_error  = 0.0;
  double max_change = 0.0;
  for (std::size_t i = 0; i < output.size() / 4 && failures < 8; ++i) {
    const auto expected =
        SampleDisplayTable(*table, {rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2]});
    for (int c = 0; c < 3; ++c) {
      const double error = std::abs(output[i * 4 + c] - expected[c]);
      max_error          = std::max(max_error, error);
      max_change         = std::max(max_change, std::abs(expected[c] - rgba[i * 4 + c]));
      if (error > 1e-3) {
        ADD_FAILURE() << "pixel " << i << " channel " << c << " = " << output[i * 4 + c]
                      << ", host trilinear sample " << expected[c];
        ++failures;
      }
    }
  }
  std::cout << "largest difference to the host trilinear sample: " << max_error << "\n";
  EXPECT_GT(max_change, 0.1) << "the table must change the photo";
}

TEST_F(ViewportDisplayTableTest, DisplayTableConvertsTheCoverageTint) {
  const auto                       pixels = MakeDiscPixels(28.0, 24.0);
  const MaskCoverageDisplayRequest request{MakePhotoGeometry(1.0f), false, 1.0f};
  ASSERT_EQ(Present(Candidate(pixels), request, Identity(131)), MaskCoveragePublication::Published);
  ASSERT_TRUE(Consume());
  const auto coverage_texels = ReadBack(layer_.Texture());
  const auto extent          = request.geometry.render_extent;
  const auto table           = CalibrationLikeTable(kDisplayTransformLutEdge);
  pass_.SetDisplayTransform(table);

  std::vector<float> photo_rgba(static_cast<std::size_t>(extent.width) * extent.height * 4);
  for (std::size_t i = 0; i < photo_rgba.size() / 4; ++i) {
    photo_rgba[i * 4]     = 0.25f + 0.5f * static_cast<float>(i % extent.width) / extent.width;
    photo_rgba[i * 4 + 1] = 0.6f;
    photo_rgba[i * 4 + 2] = 0.35f;
    photo_rgba[i * 4 + 3] = 1.0f;
  }
  ImportedPhoto photo;
  photo.texture =
      Upload(static_cast<int>(extent.width), static_cast<int>(extent.height), photo_rgba);
  photo.width       = static_cast<int>(extent.width);
  photo.height      = static_cast<int>(extent.height);
  photo.geometry    = request.geometry;
  const auto output = CompositeFor(photo, kTint);
  ASSERT_EQ(output.size(), photo_rgba.size());

  int covered = 0, failures = 0;
  for (std::size_t i = 0; i < output.size() / 4 && failures < 8; ++i) {
    const auto tinted = ExpectedComposite(PhotoPixel(photo_rgba, i), coverage_texels[i * 4], kTint);
    const auto expected = SampleDisplayTable(*table, {tinted[0], tinted[1], tinted[2]});
    if (coverage_texels[i * 4] > 0.5f) {
      ++covered;
    }
    for (int c = 0; c < 3; ++c) {
      if (std::abs(output[i * 4 + c] - expected[c]) > 1e-3) {
        ADD_FAILURE() << "pixel " << i << " (coverage " << coverage_texels[i * 4] << ") channel "
                      << c << " = " << output[i * 4 + c] << ", expected " << expected[c];
        ++failures;
      }
    }
  }
  EXPECT_GT(covered, 100);
}

TEST_F(ViewportDisplayTableTest, NoDisplayTableKeepsPhotoValues) {
  constexpr int                  width   = 24;
  constexpr int                  height  = 8;
  constexpr std::array<float, 6> kValues = {-0.75f, 0.0f, 0.5f, 1.0f, 2.5f, 16.0f};
  std::vector<float>             rgba(static_cast<std::size_t>(width) * height * 4);
  for (std::size_t i = 0; i < rgba.size() / 4; ++i) {
    rgba[i * 4]     = kValues[i % kValues.size()];
    rgba[i * 4 + 1] = kValues[(i + 2) % kValues.size()];
    rgba[i * 4 + 2] = -kValues[(i + 4) % kValues.size()];
    rgba[i * 4 + 3] = 0.5f;
  }
  pass_.SetDisplayTransform(CalibrationLikeTable(9));
  const auto converted = DrawPhoto(width, height, rgba);
  ASSERT_EQ(converted.size(), rgba.size());
  for (std::size_t i = 0; i < converted.size() / 4; ++i) {
    for (int c = 0; c < 3; ++c) {
      ASSERT_GE(converted[i * 4 + c], 0.0f) << "a table value is inside [0, 1]";
      ASSERT_LE(converted[i * 4 + c], 1.0f) << "a table value is inside [0, 1]";
    }
    EXPECT_EQ(converted[i * 4 + 3], 0.5f) << "the table keeps the photo alpha";
  }

  pass_.SetDisplayTransform(nullptr);
  ViewportCompositeOutcome outcome = ViewportCompositeOutcome::Failed;
  const auto               output  = DrawPhoto(width, height, rgba, &outcome);
  ASSERT_EQ(outcome, ViewportCompositeOutcome::Drawn) << pass_.LastError();
  ASSERT_EQ(output.size(), rgba.size());
  for (std::size_t i = 0; i < output.size(); ++i) {
    // Equal values: the Metal draw returns +0 for a -0 texel, so the sign of zero is not compared.
    ASSERT_EQ(output[i], rgba[i]) << "value " << i;
  }
}

TEST_F(ViewportDisplayTableTest, ReplacedDisplayTableIsUploaded) {
  // The 5 node coordinates j / 4 are the coordinates 2j / 8 of the 9-node table.
  constexpr int edge   = 5;
  const auto    photo  = NodeColorPhoto(edge, [](float c) { return c; });
  const auto    first  = CalibrationLikeTable(9);
  const auto    second = MakeDisplayTable(edge, 1.0f, [](double r, double g, double b) {
    return DisplayColor{1.0 - 0.6 * b, 0.3 + 0.5 * r * g, 0.9 * g * g};
  });
  pass_.SetDisplayTransform(first);
  ExpectNodeValues(DrawPhoto(edge * edge, edge, photo), edge, *first, 2, 1e-4);
  pass_.SetDisplayTransform(second);
  ExpectNodeValues(DrawPhoto(edge * edge, edge, photo), edge, *second, 1, 1e-4);
  pass_.SetDisplayTransform(first);
  ExpectNodeValues(DrawPhoto(edge * edge, edge, photo), edge, *first, 2, 1e-4);
}

TEST_F(ViewportDisplayTableTest, LinearEncodingTableUsesInputExponent) {
  constexpr int edge  = 9;
  const auto    table = CalibrationLikeTable(edge, 1.0f / 2.2f);
  pass_.SetDisplayTransform(table);
  // The linear code value c ^ 2.2 has the table coordinate c.
  const auto output = DrawPhoto(edge * edge, edge,
                                NodeColorPhoto(edge, [](float c) { return std::pow(c, 2.2f); }));
  ExpectNodeValues(output, edge, *table, 1, 1e-4);
}

// #1326 step 2: one render pass draws the photo slots of the viewport. Each slot photo has the
// size of the area of its slot, so it is drawn 1:1; the expected pixels are the photo texels.

class ViewportPhotoSlotCompositeTest : public ViewportCoverageCompositeTest {
 protected:
  /// The texel values of a slot photo: red is the column fraction (x + 0.5) / width, so a pixel
  /// tells which photo column it shows; green and blue name the slot.
  struct SlotColor {
    float green = 0.0f;
    float blue  = 0.0f;
  };
  static constexpr SlotColor kSlotA{0.2f, 0.1f};
  static constexpr SlotColor kSlotB{0.7f, 0.9f};

  auto                       ColumnPhoto(QSize size, SlotColor color) -> QRhiTexture* {
    std::vector<float> rgba;
    rgba.reserve(static_cast<std::size_t>(size.width()) * size.height() * 4);
    for (int y = 0; y < size.height(); ++y) {
      for (int x = 0; x < size.width(); ++x) {
        rgba.push_back((static_cast<float>(x) + 0.5f) / static_cast<float>(size.width()));
        rgba.push_back(color.green);
        rgba.push_back(color.blue);
        rgba.push_back(1.0f);
      }
    }
    return Upload(size.width(), size.height(), rgba);
  }

  /// The draws of @p layout on a target of @p size, as EditorViewportRenderer::render builds
  /// them: slot i shows @p photos[i] (null: no photo) of the size of the area of the slot.
  static auto SlotDraws(QSize size, const ViewportSlotLayout& layout,
                        std::array<QRhiTexture*, kViewportPhotoSlotCount> photos)
      -> std::vector<ViewportCompositePass::SlotDraw> {
    std::vector<ViewportCompositePass::SlotDraw> draws;
    for (const auto& region : ComputeViewportSlotRegions(size, layout)) {
      ViewportCompositeLayout slot_layout;
      slot_layout.target_size = region.area.size();
      slot_layout.primary     = {
          region.area.width(), region.area.height(), FramePresentationMode::FullFrame, {}};
      draws.push_back({{photos[static_cast<std::size_t>(region.slot)], nullptr, nullptr, nullptr},
                       BuildViewportCompositeUniforms(slot_layout),
                       region.area,
                       region.visible});
    }
    return draws;
  }

  /// Compare pixel (@p x, @p y) of @p output (@p width columns) with the texel of column
  /// @p column of a photo of @p photo_width columns in @p color, or with black when @p color is
  /// empty.
  static void ExpectPixel(const std::vector<float>& output, int width, int x, int y,
                          std::optional<SlotColor> color, int column, int photo_width,
                          int& failures) {
    if (failures >= 8) {
      return;
    }
    const auto  i        = (static_cast<std::size_t>(y) * width + x) * 4;
    const float fraction = (static_cast<float>(column) + 0.5f) / static_cast<float>(photo_width);
    const float red      = color.has_value() ? fraction : 0.0f;
    const float green    = color.has_value() ? color->green : 0.0f;
    const float blue     = color.has_value() ? color->blue : 0.0f;
    const bool  matching = std::abs(output[i] - red) <= 1e-4f &&
                          std::abs(output[i + 1] - green) <= 1e-4f &&
                          std::abs(output[i + 2] - blue) <= 1e-4f && output[i + 3] == 1.0f;
    if (!matching) {
      ADD_FAILURE() << "pixel (" << x << ", " << y << ") drawn (" << output[i] << ", "
                    << output[i + 1] << ", " << output[i + 2] << ", " << output[i + 3]
                    << "), expected (" << red << ", " << green << ", " << blue << ", 1)";
      ++failures;
    }
  }
};

TEST_F(ViewportPhotoSlotCompositeTest, DividerShowsEachSlotOnItsSideOfTheDividerColumn) {
  const QSize size(64, 16);
  auto*       photo_a = ColumnPhoto(size, kSlotA);
  auto*       photo_b = ColumnPhoto(size, kSlotB);
  for (const bool swap : {false, true}) {
    ViewportSlotLayout layout;
    layout.arrangement      = ViewportSlotArrangement::Divider;
    layout.split            = ViewportSlotSplit::LeftRight;
    layout.divider_position = 0.25f;
    layout.swap             = swap;
    const auto draws        = SlotDraws(size, layout, {photo_a, photo_b});
    ASSERT_EQ(draws.size(), 2u);
    ViewportCompositeOutcome outcome = ViewportCompositeOutcome::Failed;
    const auto               output  = CompositeSlots(size, draws, &outcome);
    ASSERT_EQ(outcome, ViewportCompositeOutcome::Drawn) << pass_.LastError();
    ASSERT_EQ(output.size(), static_cast<std::size_t>(size.width()) * size.height() * 4);
    // Both slots fill the whole viewport with the same view: each pixel shows its own column of
    // the photo of its side. The divider is at column round(0.25 × 64) = 16.
    const SlotColor left     = swap ? kSlotB : kSlotA;
    const SlotColor right    = swap ? kSlotA : kSlotB;
    int             failures = 0;
    for (int y = 0; y < size.height(); ++y) {
      for (int x = 0; x < size.width(); ++x) {
        ExpectPixel(output, size.width(), x, y, x < 16 ? left : right, x, size.width(), failures);
      }
    }
  }
}

TEST_F(ViewportPhotoSlotCompositeTest, TopBottomDividerShowsTheFirstSlotInTheTopRows) {
  const QSize        size(16, 40);
  auto*              photo_a = ColumnPhoto(size, kSlotA);
  auto*              photo_b = ColumnPhoto(size, kSlotB);
  ViewportSlotLayout layout;
  layout.arrangement               = ViewportSlotArrangement::Divider;
  layout.split                     = ViewportSlotSplit::TopBottom;
  layout.divider_position          = 0.7f;
  ViewportCompositeOutcome outcome = ViewportCompositeOutcome::Failed;
  const auto output = CompositeSlots(size, SlotDraws(size, layout, {photo_a, photo_b}), &outcome);
  ASSERT_EQ(outcome, ViewportCompositeOutcome::Drawn) << pass_.LastError();
  // The divider is at row round(0.7 × 40) = 28, counted from the top on every graphics API.
  int failures = 0;
  for (int y = 0; y < size.height(); ++y) {
    for (int x = 0; x < size.width(); ++x) {
      ExpectPixel(output, size.width(), x, y, y < 28 ? kSlotA : kSlotB, x, size.width(), failures);
    }
  }
}

TEST_F(ViewportPhotoSlotCompositeTest, SideBySideDrawsEachSlotPhotoInItsOwnHalf) {
  const QSize        size(64, 16);
  const QSize        half(32, 16);
  auto*              photo_a = ColumnPhoto(half, kSlotA);
  auto*              photo_b = ColumnPhoto(half, kSlotB);
  ViewportSlotLayout layout;
  layout.arrangement               = ViewportSlotArrangement::SideBySide;
  layout.split                     = ViewportSlotSplit::LeftRight;
  ViewportCompositeOutcome outcome = ViewportCompositeOutcome::Failed;
  const auto output = CompositeSlots(size, SlotDraws(size, layout, {photo_a, photo_b}), &outcome);
  ASSERT_EQ(outcome, ViewportCompositeOutcome::Drawn) << pass_.LastError();
  // Each half shows the whole photo of its slot: column x of the right half is photo column
  // x - 32.
  int failures = 0;
  for (int y = 0; y < size.height(); ++y) {
    for (int x = 0; x < size.width(); ++x) {
      if (x < 32) {
        ExpectPixel(output, size.width(), x, y, kSlotA, x, half.width(), failures);
      } else {
        ExpectPixel(output, size.width(), x, y, kSlotB, x - 32, half.width(), failures);
      }
    }
  }
}

TEST_F(ViewportPhotoSlotCompositeTest, SlotWithoutPhotoKeepsTheClearColor) {
  const QSize        size(64, 16);
  auto*              photo_a = ColumnPhoto(size, kSlotA);
  ViewportSlotLayout layout;
  layout.arrangement               = ViewportSlotArrangement::Divider;
  layout.divider_position          = 0.5f;
  ViewportCompositeOutcome outcome = ViewportCompositeOutcome::Failed;
  const auto output = CompositeSlots(size, SlotDraws(size, layout, {photo_a, nullptr}), &outcome);
  ASSERT_EQ(outcome, ViewportCompositeOutcome::Drawn) << pass_.LastError();
  int failures = 0;
  for (int y = 0; y < size.height(); ++y) {
    for (int x = 0; x < size.width(); ++x) {
      ExpectPixel(output, size.width(), x, y,
                  x < 32 ? std::optional<SlotColor>(kSlotA) : std::nullopt, x, size.width(),
                  failures);
    }
  }
  // Without any photo the pass reports NoPhoto and draws nothing.
  (void)CompositeSlots(size, SlotDraws(size, layout, {nullptr, nullptr}), &outcome);
  EXPECT_EQ(outcome, ViewportCompositeOutcome::NoPhoto);
}

}  // namespace
}  // namespace alcedo::editor_rhi

int main(int argc, char** argv) {
  return alcedo::editor_rhi::coverage_test::RunCoverageChannelTests(argc, argv);
}
