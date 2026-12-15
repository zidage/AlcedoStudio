//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "support/editor_slider_to_display_fixture.hpp"

#include <QCoreApplication>
#include <QEventLoop>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <thread>
#include <utility>

#include "app/editor_adjustment_context.hpp"
#include "app/editor_pipeline_command_service.hpp"
#include "app/editor_session_service.hpp"
#include "app/editor_session_types.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "ui/alcedo_main/album_backend/editor_session_controller.hpp"
#include "ui/alcedo_main/album_backend/presentation_registry.hpp"
#include "ui/alcedo_main/album_backend/workspace_router.hpp"
#include "ui/alcedo_main/automation/headless_host.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/editor_interaction_controller.hpp"
#include "utils/diagnostics/preview_performance.hpp"
#include "utils/diagnostics/preview_performance_format.hpp"

namespace alcedo::ui::test {
namespace {

using namespace std::chrono_literals;

/// The editor must stay idle this long before WaitForIdle reports it: between two renders of
/// one edit the owner thread has no render in flight for a moment.
constexpr auto kIdleHold        = 200ms;
/// A debug build decodes and renders a CI RAW file in tens of seconds.
constexpr auto kOpenTimeout     = 5min;
constexpr auto kImportTimeout   = 5min;
constexpr auto kShutdownTimeout = 2min;

auto           NowNs() -> std::int64_t { return diag::PreviewPerformance::NowNs(); }

template <class Predicate>
auto WaitUntil(Predicate&& predicate, std::chrono::milliseconds timeout) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!predicate() && std::chrono::steady_clock::now() < deadline) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    std::this_thread::sleep_for(2ms);
  }
  return predicate();
}

/// Run the event loop for @p duration, as the GUI thread does between two pointer moves.
void PumpEventsFor(std::chrono::milliseconds duration) {
  const auto deadline = std::chrono::steady_clock::now() + duration;
  do {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    std::this_thread::sleep_for(1ms);
  } while (std::chrono::steady_clock::now() < deadline);
}

auto CollectCiRawFiles(std::size_t count) -> std::vector<std::filesystem::path> {
  const std::filesystem::path        root{std::string(TEST_IMG_PATH) + "/ci_rawfiles"};
  std::vector<std::filesystem::path> paths;
  if (std::filesystem::exists(root)) {
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
      if (entry.is_regular_file() && is_supported_file(entry.path())) {
        paths.push_back(entry.path());
      }
    }
  }
  std::sort(paths.begin(), paths.end());
  if (paths.size() > count) {
    paths.resize(count);
  }
  return paths;
}

/// The means of @p image over a regular sample of its pixels.
auto SummarizePixels(const ScopeProbeImage& image) -> DisplayPixelSummary {
  DisplayPixelSummary summary;
  if (image.codes == nullptr || image.width <= 0 || image.height <= 0) {
    return summary;
  }
  constexpr int    kGrid  = kDisplaySummaryGrid;
  constexpr double kScale = 1.0 / 65535.0;
  // About 256 samples on the short edge.
  const int        stride = std::max(1, std::min(image.width, image.height) / 256);
  std::array<std::uint64_t, static_cast<std::size_t>(kGrid * kGrid)> cell_sum{};
  std::array<std::uint64_t, static_cast<std::size_t>(kGrid * kGrid)> cell_count{};
  std::array<std::uint64_t, 3>                                       channel_sum{};
  std::uint64_t                                                      samples = 0;
  for (int y = 0; y < image.height; y += stride) {
    const int cell_y = std::min(kGrid - 1, y * kGrid / image.height);
    for (int x = 0; x < image.width; x += stride) {
      const int            cell_x = std::min(kGrid - 1, x * kGrid / image.width);
      const std::uint16_t* texel =
          image.codes + (static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) +
                         static_cast<std::size_t>(x)) *
                            4U;
      channel_sum[0] += texel[0];
      channel_sum[1] += texel[1];
      channel_sum[2] += texel[2];
      const auto cell = static_cast<std::size_t>(cell_y * kGrid + cell_x);
      cell_sum[cell] += static_cast<std::uint64_t>(texel[0]) + texel[1] + texel[2];
      ++cell_count[cell];
      ++samples;
    }
  }
  if (samples == 0) {
    return summary;
  }
  for (std::size_t channel = 0; channel < 3; ++channel) {
    summary.mean_rgb[channel] = static_cast<float>(static_cast<double>(channel_sum[channel]) *
                                                   kScale / static_cast<double>(samples));
  }
  for (std::size_t cell = 0; cell < cell_sum.size(); ++cell) {
    if (cell_count[cell] != 0) {
      summary.cells[cell] = static_cast<float>(static_cast<double>(cell_sum[cell]) * kScale /
                                               (3.0 * static_cast<double>(cell_count[cell])));
    }
  }
  summary.valid = true;
  return summary;
}

auto Summarize(std::vector<std::int64_t> durations) -> DurationSummary {
  DurationSummary summary;
  summary.count = durations.size();
  if (!durations.empty()) {
    summary.median_ns = diag::PreviewQuantileNs(durations, 0.50);
    summary.p95_ns    = diag::PreviewQuantileNs(std::move(durations), 0.95);
  }
  return summary;
}

}  // namespace

auto MaxCellDifference(const DisplayPixelSummary& a, const DisplayPixelSummary& b) -> float {
  if (!a.valid || !b.valid) {
    return 1.0F;
  }
  float difference = 0.0F;
  for (std::size_t cell = 0; cell < a.cells.size(); ++cell) {
    difference = std::max(difference, std::abs(a.cells[cell] - b.cells[cell]));
  }
  return difference;
}

DisplayRecordingSink::DisplayRecordingSink(std::shared_ptr<IScopeAnalyzer> pixel_analyzer)
    : pixel_analyzer_(std::move(pixel_analyzer)) {}

void DisplayRecordingSink::EnsureSize(int width, int height) { image_.EnsureSize(width, height); }

auto DisplayRecordingSink::MapResourceForWrite(FrameMemoryDomain preferred_domain)
    -> FrameWriteMapping {
  return image_.MapResourceForWrite(preferred_domain);
}

void DisplayRecordingSink::UnmapResource() { image_.UnmapResource(); }

void DisplayRecordingSink::BindFrameSubmission(const FrameCompletionSubmission& submission) {
  image_.BindFrameSubmission(submission);
  staged_ = {};
}

void DisplayRecordingSink::SubmitFinalDisplayFrame(const FinalDisplayFrameView& frame) {
  if (!pixel_analyzer_) {
    return;
  }
  // The copy of the color probe: no scope output, no rate limit.
  ScopeRequest request;
  request.enabled_mask = 0U;
  request.target_fps   = 0;
  staged_              = pixel_analyzer_->StageFrame(frame, request);
}

void DisplayRecordingSink::NotifyFrameReady(const FrameCompletionSubmission& submission) {
  DisplayedFrame frame;
  frame.displayed_ns  = NowNs();
  frame.request_id    = submission.metadata.presentation_request_id;
  frame.role          = submission.metadata.frame_role;
  frame.mode          = submission.mode;
  frame.source_roi    = submission.metadata.source_roi_norm;
  frame.session_epoch = submission.metadata.session_epoch;
  frame.width         = image_.GetWidth();
  frame.height        = image_.GetHeight();
  frame.edit_width    = static_cast<int>(submission.geometry.edit_extent.width);
  frame.edit_height   = static_cast<int>(submission.geometry.edit_extent.height);
  // The frame is on the display now: complete its performance record, as a window does at the
  // frame swap.
  diag::PreviewPerformance::NoteProducerReady(frame.request_id);
  diag::PreviewPerformance::NoteDisplayed(frame.request_id);
  if (pixel_analyzer_ && staged_) {
    if (const auto host_copy = pixel_analyzer_->ReadProbeImage(staged_)) {
      frame.pixels = SummarizePixels(*host_copy);
    }
  }
  staged_ = {};
  image_.NotifyFrameReady(submission);
  std::scoped_lock lock(mutex_);
  frames_.push_back(frame);
}

auto DisplayRecordingSink::GetWidth() const -> int { return image_.GetWidth(); }

auto DisplayRecordingSink::GetHeight() const -> int { return image_.GetHeight(); }

auto DisplayRecordingSink::GetViewportRenderRegion() const -> std::optional<ViewportRenderRegion> {
  std::scoped_lock lock(mutex_);
  return region_;
}

auto DisplayRecordingSink::id() const -> PresentationSinkId {
  return static_cast<PresentationSinkId>(
      reinterpret_cast<std::uintptr_t>(static_cast<const IFrameSink*>(this)));
}

void DisplayRecordingSink::SetViewportRegion(std::optional<ViewportRenderRegion> region) {
  std::scoped_lock lock(mutex_);
  region_ = region;
}

auto DisplayRecordingSink::frame_count() const -> std::size_t {
  std::scoped_lock lock(mutex_);
  return frames_.size();
}

auto DisplayRecordingSink::frames() const -> std::vector<DisplayedFrame> {
  std::scoped_lock lock(mutex_);
  return frames_;
}

auto DisplayRecordingSink::last_frame() const -> std::optional<DisplayedFrame> {
  std::scoped_lock lock(mutex_);
  if (frames_.empty()) {
    return std::nullopt;
  }
  return frames_.back();
}

auto SliderDragTrace::WriteAt(std::int64_t write_ns) const -> const SliderWrite* {
  for (const auto& write : writes) {
    if (write_ns >= write.begin_ns && write_ns <= write.end_ns) {
      return &write;
    }
  }
  return nullptr;
}

auto SliderDragTrace::FinalValue() const -> double {
  return writes.empty() ? start_value : writes.back().value;
}

void EditorSliderToDisplayFixture::SetUp() {
  ApplicationModuleHostTestFixture::SetUp();
  if (!editor_rhi::IsVulkanEditorAvailableInThisBuild()) {
    GTEST_SKIP() << "this build has no Vulkan";
  }
  const auto raw_files = CollectCiRawFiles(ImageCount());
  ASSERT_EQ(raw_files.size(), ImageCount())
      << "the CI RAW files are missing under " << TEST_IMG_PATH;
  const QString backend_error = automation::StartHeadlessEditorBackend();
  ASSERT_TRUE(backend_error.isEmpty()) << backend_error.toStdString();

  diag::PreviewPerformance::ResetForTesting();
  diag::PreviewPerformance::SetMode(diag::PreviewPerformanceMode::Detail);
  diag::PreviewPerformance::InstallRecordSink([this](const diag::PreviewRequestRecord& record) {
    std::scoped_lock lock(records_mutex_);
    records_[record.request_id] = record;
  });

  if (RecordsPixels()) {
    pixel_analyzer_ = CreateVulkanScopeAnalyzer();
  }
  main_display_ = std::make_unique<DisplayRecordingSink>(pixel_analyzer_);
  host_         = std::make_unique<ApplicationModuleHost>();
  host_->project()->SetRuntimeAcceleratorPreference(AcceleratorBackendPreference::Vulkan);
  ASSERT_TRUE(host_->editor_session()->BindHeadlessPresentationSink(
      main_display_.get(), MainDisplayWidth(), MainDisplayHeight()));
  nodes_ = std::make_unique<EditorNodeController>();
  nodes_->set_editor_session(host_->editor_session());
  ASSERT_TRUE(CreateTestProject(*host_));

  host_->import_export()->StartImport(PathsToQStringList(raw_files));
  ASSERT_TRUE(WaitUntil([&] { return !host_->import_export()->ImportRunning(); }, kImportTimeout));
  ASSERT_EQ(host_->import_export()->ImportFailed(), 0);
  const auto image_count = static_cast<qsizetype>(ImageCount());
  ASSERT_TRUE(
      WaitUntil([&] { return host_->library()->Thumbnails().size() >= image_count; }, 1min));
  const auto thumbnails = host_->library()->Thumbnails();
  for (qsizetype index = 0; index < image_count; ++index) {
    const QVariantMap item = thumbnails.at(index).toMap();
    ImportedImage     image;
    image.element_id = item.value("elementId").toUInt();
    image.image_id   = item.value("imageId").toUInt();
    ASSERT_NE(image.element_id, 0U);
    ASSERT_NE(image.image_id, 0U);
    images_.push_back(image);
  }
}

void EditorSliderToDisplayFixture::TearDown() {
  sliders_.clear();
  if (nodes_) {
    nodes_->set_editor_session(nullptr);
    nodes_.reset();
  }
  if (host_) {
    if (auto* editor = host_->editor_session(); editor != nullptr && editor->has_image()) {
      (void)WaitUntil([&] { return !editor->render_busy(); }, kShutdownTimeout);
      editor->Finalize(false);
      (void)WaitUntil([&] { return !editor->has_image(); }, kShutdownTimeout);
    }
    if (auto* editor = host_->editor_session(); editor != nullptr) {
      for (const auto& display : extra_displays_) {
        editor->presentation_registry()->Unregister(display->id());
      }
    }
    host_->Shutdown();
    host_.reset();
  }
  diag::PreviewPerformance::InstallRecordSink({});
  diag::PreviewPerformance::ResetForTesting();
  diag::PreviewPerformance::SetMode(diag::PreviewPerformanceMode::Off);
  extra_displays_.clear();
  main_display_.reset();
  if (pixel_analyzer_) {
    pixel_analyzer_->ReleaseResources();
    pixel_analyzer_.reset();
  }
  ApplicationModuleHostTestFixture::TearDown();
}

auto EditorSliderToDisplayFixture::session() -> EditorSessionController* {
  return host_->editor_session();
}

auto EditorSliderToDisplayFixture::OpenImage(std::size_t index) -> ::testing::AssertionResult {
  if (index >= images_.size()) {
    return ::testing::AssertionFailure()
           << "image " << index << " of " << images_.size() << " imported images";
  }
  const auto frames_before = main_display_->frame_count();
  host_->workspace_router()->OpenEditor(images_[index].element_id, images_[index].image_id);
  const bool interactive = WaitUntil(
      [&] {
        return host_->editor_session_service()->state() == EditorSessionState::Interactive &&
               session()->can_edit() && main_display_->frame_count() > frames_before &&
               nodes_->has_snapshot() && !nodes_->selected_node_id_string().isEmpty();
      },
      kOpenTimeout);
  if (!interactive) {
    return ::testing::AssertionFailure()
           << "the editor did not show image " << index << ": state "
           << EditorSessionStateName(host_->editor_session_service()->state()) << ", "
           << main_display_->frame_count() - frames_before << " frames, selected node '"
           << nodes_->selected_node_id_string().toStdString() << "', last error "
           << session()->last_error().toStdString();
  }
  if (!WaitForIdle(kOpenTimeout)) {
    return ::testing::AssertionFailure() << "the editor did not become idle after the open";
  }
  return ::testing::AssertionSuccess();
}

auto EditorSliderToDisplayFixture::Slider(const QString& field_key) -> EditorAdjustmentValueModel& {
  auto& slider = sliders_[field_key];
  if (!slider) {
    slider = std::make_unique<EditorAdjustmentValueModel>();
    slider->setSubmitter(session());
    slider->setFieldKey(field_key);
  }
  return *slider;
}

auto EditorSliderToDisplayFixture::DragSlider(const SliderDragPlan& plan) -> SliderDragTrace {
  SliderDragTrace trace;
  trace.field_key          = plan.field_key;
  trace.main_frames_before = main_display_->frame_count();
  auto& slider             = Slider(plan.field_key);
  // The panel load: the slider shows the value of the working document and sends no write.
  slider.loadFromSnapshot(session()->adjustment_snapshot());
  trace.start_value = slider.value();
  slider.beginDrag();
  pressed_slider_ = plan.field_key;
  const int steps = std::max(1, plan.steps);
  for (int step = 1; step <= steps; ++step) {
    const double target = trace.start_value + (plan.to - trace.start_value) * step / steps;
    const double before = slider.value();
    SliderWrite  write;
    write.begin_ns = NowNs();
    slider.updateDrag(target);
    write.end_ns = NowNs();
    write.value  = slider.value();
    // A move inside one step of the slider changes no value and sends no write.
    if (write.value != before) {
      trace.writes.push_back(write);
    }
    PumpEventsFor(plan.period);
  }
  if (plan.release) {
    ReleaseSlider(&trace);
  }
  return trace;
}

void EditorSliderToDisplayFixture::ReleaseSlider(SliderDragTrace* trace) {
  if (pressed_slider_.isEmpty()) {
    return;
  }
  auto&       slider = Slider(pressed_slider_);
  SliderWrite write;
  write.release  = true;
  write.begin_ns = NowNs();
  slider.finishDrag();
  write.end_ns = NowNs();
  write.value  = slider.value();
  pressed_slider_.clear();
  // finishDrag sends the settled write only after a move.
  if (trace != nullptr && !trace->writes.empty()) {
    trace->writes.push_back(write);
  }
}

auto EditorSliderToDisplayFixture::WaitForIdle(std::chrono::milliseconds timeout) -> bool {
  const auto idle_now = [&] {
    return !session()->render_busy() &&
           host_->editor_session_service()->PeekPendingInput().sequences.empty();
  };
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (!WaitUntil(idle_now, std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now()))) {
      return false;
    }
    const auto hold_until = std::chrono::steady_clock::now() + kIdleHold;
    bool       held       = true;
    while (std::chrono::steady_clock::now() < hold_until) {
      PumpEventsFor(10ms);
      if (!idle_now()) {
        held = false;
        break;
      }
    }
    if (held) {
      diag::PreviewPerformance::FlushWriter();
      return true;
    }
  }
  return false;
}

auto EditorSliderToDisplayFixture::WaitForFrameAfter(const DisplayRecordingSink& display,
                                                     std::size_t                 frame_count,
                                                     std::chrono::milliseconds   timeout) -> bool {
  return WaitUntil([&] { return display.frame_count() > frame_count; }, timeout);
}

void EditorSliderToDisplayFixture::ShowMainRegion(std::optional<ViewportRenderRegion> region) {
  main_display_->SetViewportRegion(region);
  session()->submitViewChange(
      static_cast<int>(editor_rhi::EditorInteractionController::ViewChangeKind::DetailRefresh));
}

auto EditorSliderToDisplayFixture::AddDisplayTarget() -> DisplayRecordingSink& {
  auto display = std::make_unique<DisplayRecordingSink>(pixel_analyzer_);
  EXPECT_TRUE(session()->presentation_registry()->Register(
      display->id(), PresentationTarget{.frame_sink = display.get()}));
  extra_displays_.push_back(std::move(display));
  return *extra_displays_.back();
}

auto EditorSliderToDisplayFixture::NewDisplay() -> DisplayRecordingSink& {
  extra_displays_.push_back(std::make_unique<DisplayRecordingSink>(pixel_analyzer_));
  return *extra_displays_.back();
}

auto EditorSliderToDisplayFixture::ImageRegion(float left, float top, float fraction,
                                               int target_width) -> ViewportRenderRegion {
  ViewportRenderRegion region;
  const auto           frame = main_display_->last_frame();
  if (!frame.has_value() || frame->width <= 0 || frame->height <= 0) {
    ADD_FAILURE() << "the main display has no frame to take the image size from";
    return region;
  }
  region.reference_width_  = frame->width;
  region.reference_height_ = frame->height;
  region.x_                = static_cast<int>(std::lround(left * static_cast<float>(frame->width)));
  region.y_                = static_cast<int>(std::lround(top * static_cast<float>(frame->height)));
  region.scale_x_          = fraction;
  region.scale_y_          = fraction;
  region.target_width_     = target_width;
  region.target_height_ =
      std::max(1, static_cast<int>(std::lround(static_cast<double>(target_width) * frame->height /
                                               frame->width)));
  return region;
}

void EditorSliderToDisplayFixture::ShowRegion(DisplayRecordingSink&       display,
                                              const ViewportRenderRegion& region) {
  display.SetViewportRegion(region);
  session()->ShowDetailRegion(display.id(), region);
}

void EditorSliderToDisplayFixture::CloseDisplayTarget(DisplayRecordingSink& display) {
  session()->CloseDetailRegion(display.id());
  session()->presentation_registry()->Unregister(display.id());
}

auto EditorSliderToDisplayFixture::RecordOf(std::uint64_t request_id)
    -> std::optional<diag::PreviewRequestRecord> {
  diag::PreviewPerformance::FlushWriter();
  std::scoped_lock lock(records_mutex_);
  const auto       found = records_.find(request_id);
  if (found == records_.end()) {
    return std::nullopt;
  }
  return found->second;
}

auto EditorSliderToDisplayFixture::ShownValue(const DisplayedFrame&  frame,
                                              const SliderDragTrace& trace)
    -> std::optional<double> {
  const auto record = RecordOf(frame.request_id);
  if (!record.has_value() || record->qml_latest_write_ns <= 0) {
    return std::nullopt;
  }
  const auto* write = trace.WriteAt(record->qml_latest_write_ns);
  if (write == nullptr) {
    return std::nullopt;
  }
  return write->value;
}

auto EditorSliderToDisplayFixture::Measure(const DisplayRecordingSink& display,
                                           std::size_t first_frame) -> DisplayTargetMeasurement {
  DisplayTargetMeasurement  measurement;
  std::vector<std::int64_t> write_to_display;
  const auto                frames = display.frames();
  for (std::size_t index = first_frame; index < frames.size(); ++index) {
    const auto& frame = frames[index];
    ++measurement.displayed_frames;
    const auto record = RecordOf(frame.request_id);
    if (!record.has_value() || record->incomplete) {
      continue;
    }
    ++measurement.recorded_frames;
    if (record->has_user_input && record->qml_latest_write_ns > 0) {
      write_to_display.push_back(frame.displayed_ns - record->qml_latest_write_ns);
    }
    for (const auto& pass : record->passes) {
      auto& counts = measurement.passes[diag::PreviewPassKindName(pass.kind)];
      if (pass.state == diag::PreviewExecutionState::Executed) {
        ++counts.executed;
      } else {
        ++counts.reused;
      }
    }
    for (const auto& allocation : record->texture_allocations) {
      measurement.texture_allocations += allocation.count;
    }
    if (record->has_resources) {
      measurement.peak_texture_bytes =
          std::max(measurement.peak_texture_bytes, record->resources.texture_peak_used_bytes);
      measurement.peak_scene_work_bytes =
          std::max(measurement.peak_scene_work_bytes, record->resources.scene_work_peak_used_bytes);
      if (record->resources.device_memory_valid) {
        measurement.peak_device_used_bytes =
            std::max(measurement.peak_device_used_bytes, record->resources.device_used_bytes);
      }
    }
  }
  measurement.write_to_display = Summarize(std::move(write_to_display));
  return measurement;
}

auto EditorSliderToDisplayFixture::DocumentParameter(const std::string& field_key,
                                                     nlohmann::json*    json)
    -> ::testing::AssertionResult {
  const auto document = session()->pipeline_document();
  if (!document) {
    return ::testing::AssertionFailure() << "the session has no working document";
  }
  std::string error;
  const auto  target = CompleteSelectedNodeParameterTarget(
      *document, PanelWriteOwnerNode(*document, session()->selected_node_id(), field_key),
      field_key, &error);
  if (!target.has_value()) {
    return ::testing::AssertionFailure() << field_key << ": " << error;
  }
  if (!ReadEditorParameterJson(*document, *target, json, &error)) {
    return ::testing::AssertionFailure() << field_key << ": " << error;
  }
  return ::testing::AssertionSuccess();
}

}  // namespace alcedo::ui::test
