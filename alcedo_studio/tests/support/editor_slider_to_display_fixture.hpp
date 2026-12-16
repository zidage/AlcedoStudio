//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file editor_slider_to_display_fixture.hpp
/// @brief Test fixture of the whole path from a slider drag to the frame on a display target.
///
/// The fixture runs the production editor without a window: ApplicationModuleHost, the editor
/// session with its owner thread, the render coordinator, the render scheduler port, and the
/// Vulkan pipeline on a CI RAW file. Two ends are replaced:
/// - The pointer. A test drags a slider through EditorAdjustmentValueModel (beginDrag, updateDrag,
///   finishDrag), the object that AdjustmentSlider.qml calls. No QML input is sent.
/// - The display. Each presentation target is a DisplayRecordingSink. It records every frame that
///   the pipeline presents to the target, with the time, the role, the region, and a summary of
///   the display-encoded pixels.
///
/// The preview performance records of the run join the two ends: the record of a frame names the
/// slider write that the frame shows, the passes that ran, and the device memory.

#include <gtest/gtest.h>

#include <QString>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "edit/frame_presentation_types.hpp"
#include "edit/scope/scope_analyzer.hpp"
#include "json.hpp"
#include "ui/album_backend_test_fixture.hpp"
#include "ui/alcedo_main/album_backend/editor_adjustment_models.hpp"
#include "ui/alcedo_main/album_backend/editor_node_controller.hpp"
#include "ui/alcedo_main/automation/headless_frame_sink.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "utils/diagnostics/preview_performance_record.hpp"

namespace alcedo::ui::test {

/// Cells on each side of the pixel summary grid.
inline constexpr int kDisplaySummaryGrid = 8;

/// The display-encoded pixels of one frame, reduced to means. Every value is in [0, 1]: the
/// summary reads the host copy of the color probe, which clamps as the scopes do.
struct DisplayPixelSummary {
  /// False when the target records no pixels, or the frame could not be read.
  bool                 valid = false;
  /// Mean R, G, B of the frame.
  std::array<float, 3> mean_rgb{};
  /// Mean of (R + G + B) / 3 in each cell, row-major from the top-left cell.
  std::array<float, static_cast<std::size_t>(kDisplaySummaryGrid* kDisplaySummaryGrid)> cells{};

  /// Mean of the three channel means.
  [[nodiscard]] auto MeanLevel() const -> float {
    return (mean_rgb[0] + mean_rgb[1] + mean_rgb[2]) / 3.0F;
  }
};

/// The largest difference between two cells of the same position. 1 when either summary is not
/// valid, so a missing summary never compares as "the same picture".
[[nodiscard]] auto MaxCellDifference(const DisplayPixelSummary& a, const DisplayPixelSummary& b)
    -> float;

/// One frame that the pipeline presented to a display target.
struct DisplayedFrame {
  /// The render request of the frame (EditorRenderRequest::request_id).
  std::uint64_t         request_id = 0;
  FrameRole             role       = FrameRole::InteractivePrimary;
  FramePresentationMode mode       = FramePresentationMode::FullFrame;
  /// The part of the image that the pixels cover.
  FrameRoiRect          source_roi{};
  std::uint64_t         session_epoch = 0;
  int                   width         = 0;
  int                   height        = 0;
  /// The edit frame of the photo in full-resolution pixels (ResolvedRenderGeometry::edit_extent).
  int                   edit_width    = 0;
  int                   edit_height   = 0;
  /// Time of NotifyFrameReady on the clock of diag::PreviewPerformance.
  std::int64_t          displayed_ns  = 0;
  DisplayPixelSummary   pixels{};
};

/**
 * @brief The display of one presentation target: a frame sink that records what it shows.
 *
 * The frame image is the one of automation::HeadlessFrameSink. The sink completes the preview
 * performance record of each frame (NoteDisplayed), as a window does at the frame swap.
 *
 * With an analyzer, the sink stages each frame and reads its host copy for the pixel summary.
 * The read waits for the device on the pipeline worker, so it lengthens the time between frames.
 * A run that measures latency passes a null analyzer.
 *
 * The pipeline worker calls the IFrameSink members. Any thread calls the others.
 */
class DisplayRecordingSink final : public IFrameSink {
 public:
  explicit DisplayRecordingSink(std::shared_ptr<IScopeAnalyzer> pixel_analyzer);

  void EnsureSize(int width, int height) override;
  auto MapResourceForWrite(FrameMemoryDomain preferred_domain = FrameMemoryDomain::HostVisible)
      -> FrameWriteMapping override;
  void               UnmapResource() override;
  void               BindFrameSubmission(const FrameCompletionSubmission& submission) override;
  void               SubmitFinalDisplayFrame(const FinalDisplayFrameView& frame) override;
  void               NotifyFrameReady(const FrameCompletionSubmission& submission) override;
  [[nodiscard]] auto GetWidth() const -> int override;
  [[nodiscard]] auto GetHeight() const -> int override;
  [[nodiscard]] auto GetViewportRenderRegion() const
      -> std::optional<ViewportRenderRegion> override;

  /// The identity of the target in the presentation registry: the address of the sink, as the
  /// editor names a viewport.
  [[nodiscard]] auto id() const -> PresentationSinkId;
  /// The region that a detail frame of this target renders; nullopt shows the whole image.
  void               SetViewportRegion(std::optional<ViewportRenderRegion> region);
  [[nodiscard]] auto frame_count() const -> std::size_t;
  /// The frames in the order they arrived.
  [[nodiscard]] auto frames() const -> std::vector<DisplayedFrame>;
  /// The last frame, or nullopt before the first one.
  [[nodiscard]] auto last_frame() const -> std::optional<DisplayedFrame>;

 private:
  automation::HeadlessFrameSink       image_;
  std::shared_ptr<IScopeAnalyzer>     pixel_analyzer_;
  /// The staged copy of the frame between SubmitFinalDisplayFrame and NotifyFrameReady. Only
  /// the pipeline worker touches it.
  FinalDisplayFrameView               staged_{};
  mutable std::mutex                  mutex_;
  std::optional<ViewportRenderRegion> region_;
  std::vector<DisplayedFrame>         frames_;
};

/// One call of the slider model that sent a write.
struct SliderWrite {
  /// The value of the model after the call, in UI units.
  double       value    = 0.0;
  /// The call ran in [begin_ns, end_ns] on the clock of diag::PreviewPerformance.
  std::int64_t begin_ns = 0;
  std::int64_t end_ns   = 0;
  /// True for the settled write of finishDrag.
  bool         release  = false;
};

/// A drag of one slider: equal steps from the value that the slider shows to @ref to, then the
/// release. The slider shows the value of the working document, as in the panel.
struct SliderDragPlan {
  /// Field key of EditorParameterCatalog, for example "exposure".
  QString                   field_key;
  /// The value under the pointer at the release, in UI units.
  double                    to      = 0.0;
  /// Pointer moves after the press.
  int                       steps   = 20;
  /// Time between two pointer moves. The event loop runs during it.
  std::chrono::milliseconds period  = std::chrono::milliseconds(8);
  /// False keeps the pointer down: the caller ends the drag with ReleaseSlider.
  bool                      release = true;
};

struct SliderDragTrace {
  QString                  field_key;
  /// The value that the slider showed at the press, in UI units.
  double                   start_value = 0.0;
  std::vector<SliderWrite> writes;
  /// Frames of the main display before the press.
  std::size_t              main_frames_before = 0;

  /// The write that was sent at @p write_ns, or null.
  [[nodiscard]] auto       WriteAt(std::int64_t write_ns) const -> const SliderWrite*;
  /// The value of the last write; the start value for a trace without a write.
  [[nodiscard]] auto       FinalValue() const -> double;
};

/// Median and 95th percentile of a set of durations.
struct DurationSummary {
  std::size_t  count     = 0;
  std::int64_t median_ns = 0;
  std::int64_t p95_ns    = 0;
};

/// Pass states of one pass kind over a set of frames.
struct PassCounts {
  std::uint64_t executed = 0;
  /// Skipped, aliased, or disabled: the pass did no work for the frame.
  std::uint64_t reused   = 0;
};

/// What one display target cost over a range of its frames.
struct DisplayTargetMeasurement {
  std::size_t                       displayed_frames = 0;
  /// Frames with a complete performance record.
  std::size_t                       recorded_frames  = 0;
  /// From the last slider write that a frame shows to NotifyFrameReady of that frame. Frames
  /// that show no slider write are left out.
  DurationSummary                   write_to_display{};
  /// Keyed by diag::PreviewPassKindName.
  std::map<std::string, PassCounts> passes;
  std::uint64_t                     texture_allocations    = 0;
  std::size_t                       peak_texture_bytes     = 0;
  std::size_t                       peak_scene_work_bytes  = 0;
  std::size_t                       peak_device_used_bytes = 0;
};

/**
 * @brief The production editor on one or more CI RAW files, with recording displays.
 *
 * SetUp starts the Vulkan backend, creates a project in the temporary directory, imports the
 * first ImageCount() CI RAW files, and binds the main display. A test then opens an image and
 * drags sliders. The test executable needs a QCoreApplication (AlcedoInProcessTestMain).
 *
 * A build without Vulkan skips. A missing device or a missing RAW file fails SetUp.
 */
class EditorSliderToDisplayFixture : public ApplicationModuleHostTestFixture {
 protected:
  /// CI RAW files to import.
  [[nodiscard]] virtual auto ImageCount() const -> std::size_t { return 1; }
  /// Pixel size of the main display.
  [[nodiscard]] virtual auto MainDisplayWidth() const -> int { return 1280; }
  [[nodiscard]] virtual auto MainDisplayHeight() const -> int { return 720; }
  /// False records no pixel summaries, for a run that measures latency.
  [[nodiscard]] virtual auto RecordsPixels() const -> bool { return true; }

  void                       SetUp() override;
  void                       TearDown() override;

  [[nodiscard]] auto         host() -> ApplicationModuleHost& { return *host_; }
  [[nodiscard]] auto         session() -> EditorSessionController*;
  [[nodiscard]] auto         main_display() -> DisplayRecordingSink& { return *main_display_; }
  /// The node selection of the editor, as the node graph panel binds it. An opened image has its
  /// default Color Grade selected, so a slider write goes to that node.
  [[nodiscard]] auto         nodes() -> EditorNodeController& { return *nodes_; }

  /// Open the imported image @p index in the editor and wait for its first frame and an idle
  /// renderer.
  [[nodiscard]] auto         OpenImage(std::size_t index) -> ::testing::AssertionResult;

  /// The slider model of @p field_key, bound to the editor session. Ranges and steps come from
  /// the parameter catalog, as in the panel.
  [[nodiscard]] auto         Slider(const QString& field_key) -> EditorAdjustmentValueModel&;
  /// Press, move, and (by default) release the slider of @p plan.
  auto                       DragSlider(const SliderDragPlan& plan) -> SliderDragTrace;
  /// Release a slider that a plan with `release = false` left pressed, and add the settled
  /// write to @p trace.
  void                       ReleaseSlider(SliderDragTrace* trace);

  /// Wait until no render runs, no input waits, and every performance record is written.
  [[nodiscard]] auto WaitForIdle(std::chrono::milliseconds timeout = std::chrono::minutes(2))
      -> bool;
  /// Run the event loop until @p display has more than @p frame_count frames.
  [[nodiscard]] auto WaitForFrameAfter(const DisplayRecordingSink& display, std::size_t frame_count,
                                       std::chrono::milliseconds timeout = std::chrono::minutes(2))
      -> bool;

  /// Show @p region in the main display, as a zoomed view does, and request its detail frame.
  /// nullopt returns to the whole image.
  void               ShowMainRegion(std::optional<ViewportRenderRegion> region);
  /// Register another display target in the presentation registry of the session. The session
  /// presents to it only through a render intent that names its id.
  [[nodiscard]] auto AddDisplayTarget() -> DisplayRecordingSink&;
  /// A display that is not in the presentation registry, for an owner that registers it itself
  /// (EditorDetailInspector::AttachSink). It outlives the host, as the other displays do.
  [[nodiscard]] auto NewDisplay() -> DisplayRecordingSink&;
  /// A region of the open image for another display target: @p fraction of each side, with its
  /// left top corner at (@p left, @p top) as fractions of the image, rendered to
  /// @p target_width pixels. The reference size is the last frame of the main display.
  [[nodiscard]] auto ImageRegion(float left, float top, float fraction, int target_width)
      -> ViewportRenderRegion;
  /// Show @p region of the open image in @p display (EditorSessionController::ShowDetailRegion).
  void               ShowRegion(DisplayRecordingSink& display, const ViewportRenderRegion& region);
  /// Close the region of @p display and remove the display from the presentation registry.
  /// Its recorded frames stay readable.
  void               CloseDisplayTarget(DisplayRecordingSink& display);

  /// The performance record of @p request_id, or nullopt when the request has none yet.
  [[nodiscard]] auto RecordOf(std::uint64_t request_id)
      -> std::optional<diag::PreviewRequestRecord>;
  /// The slider value that @p frame shows: the last write of @p trace that its render read.
  /// nullopt when the frame shows no write of the trace.
  [[nodiscard]] auto ShownValue(const DisplayedFrame& frame, const SliderDragTrace& trace)
      -> std::optional<double>;
  /// Latency, pass states, and memory of the frames of @p display from @p first_frame on.
  [[nodiscard]] auto Measure(const DisplayRecordingSink& display, std::size_t first_frame = 0)
      -> DisplayTargetMeasurement;

  /// The parameters of @p field_key in the published working document, resolved against the
  /// selected node as a panel write is.
  [[nodiscard]] auto DocumentParameter(const std::string& field_key, nlohmann::json* json)
      -> ::testing::AssertionResult;

 private:
  struct ImportedImage {
    uint element_id = 0;
    uint image_id   = 0;
  };

  std::shared_ptr<IScopeAnalyzer>                                pixel_analyzer_;
  /// The displays outlive the host: its shutdown waits for the frame in flight.
  std::unique_ptr<DisplayRecordingSink>                          main_display_;
  std::vector<std::unique_ptr<DisplayRecordingSink>>             extra_displays_;
  std::unique_ptr<ApplicationModuleHost>                         host_;
  std::unique_ptr<EditorNodeController>                          nodes_;
  std::vector<ImportedImage>                                     images_;
  std::map<QString, std::unique_ptr<EditorAdjustmentValueModel>> sliders_;
  QString                                                        pressed_slider_;
  std::mutex                                                     records_mutex_;
  std::map<std::uint64_t, diag::PreviewRequestRecord>            records_;
};

}  // namespace alcedo::ui::test
