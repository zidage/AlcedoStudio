//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_eyedropper_controller.hpp"

#include <QMetaObject>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <utility>

#include "edit/operators/models/hls_model.hpp"
#include "utils/logging/log.hpp"

namespace alcedo::ui {
namespace {

auto ToolName(int tool) -> const char* {
  switch (tool) {
    case EditorEyedropperController::DevelopWhiteBalance:
      return "RAW white balance eyedropper";
    case EditorEyedropperController::GradeWhiteBalance:
      return "Color Grade white balance eyedropper";
    case EditorEyedropperController::GradeHsl:
      return "HSL eyedropper";
    default:
      return "eyedropper";
  }
}

auto ToolBit(int tool) -> int { return 1 << tool; }

auto StageOf(int tool) -> alcedo::PipelineSampleStage {
  switch (tool) {
    case EditorEyedropperController::GradeWhiteBalance:
      return alcedo::PipelineSampleStage::GradeInput;
    case EditorEyedropperController::GradeHsl:
      return alcedo::PipelineSampleStage::GradeHlsInput;
    default:
      return alcedo::PipelineSampleStage::DevelopCameraRgb;
  }
}

}  // namespace

/**
 * @brief Sink that the renders call on the render thread. It posts each result to the owner
 *        thread. The owner detaches it in its destructor, so a later result is dropped.
 */
class EditorEyedropperController::Mailbox final : public alcedo::IPipelinePointSampleSink {
 public:
  explicit Mailbox(EditorEyedropperController* owner) : owner_(owner) {}

  void Detach() {
    std::scoped_lock lock(mutex_);
    owner_ = nullptr;
  }

  void PublishPipelinePointSample(alcedo::PipelinePointSample sample) override {
    std::scoped_lock lock(mutex_);
    if (owner_ == nullptr) {
      return;
    }
    // Qt drops the queued call when the owner is destroyed before it runs.
    QMetaObject::invokeMethod(
        owner_, [owner = owner_, sample = std::move(sample)]() { owner->Accept(sample); },
        Qt::QueuedConnection);
  }

  void PublishPipelinePointSampleFailure(alcedo::PipelinePointSampleFailure failure) override {
    std::scoped_lock lock(mutex_);
    if (owner_ == nullptr) {
      return;
    }
    QMetaObject::invokeMethod(
        owner_, [owner = owner_, failure = std::move(failure)]() { owner->AcceptFailure(failure); },
        Qt::QueuedConnection);
  }

 private:
  std::mutex                  mutex_;
  EditorEyedropperController* owner_ = nullptr;
};

EditorEyedropperController::EditorEyedropperController(QObject* parent)
    : QObject(parent), mailbox_(std::make_shared<Mailbox>(this)) {}

EditorEyedropperController::~EditorEyedropperController() { mailbox_->Detach(); }

void EditorEyedropperController::SetSampleFunction(SampleFunction function) {
  sample_ = std::move(function);
}

void EditorEyedropperController::SetDevelopSolveFunction(DevelopSolveFunction function) {
  develop_solve_ = std::move(function);
}

auto EditorEyedropperController::IsKnownTool(int tool) -> bool {
  return tool == DevelopWhiteBalance || tool == GradeWhiteBalance || tool == GradeHsl;
}

auto EditorEyedropperController::IsImplementedTool(int tool) -> bool {
  return tool == DevelopWhiteBalance || tool == GradeHsl;
}

auto EditorEyedropperController::CanSample(int tool) const -> bool {
  return tool != GradeHsl || !grade_hsl_node_id_.Empty();
}

bool EditorEyedropperController::arm(int tool) {
  if (!IsImplementedTool(tool) || !toolAvailable(tool) || !CanSample(tool)) {
    return false;
  }
  if (active_tool_ == tool) {
    return true;
  }
  pending_.reset();
  active_tool_ = tool;
  emit ActiveToolChanged();
  return true;
}

void EditorEyedropperController::disarm() {
  pending_.reset();
  if (active_tool_ == None) {
    return;
  }
  active_tool_ = None;
  emit ActiveToolChanged();
}

void EditorEyedropperController::toggle(int tool) {
  if (active_tool_ == tool) {
    disarm();
  } else {
    (void)arm(tool);
  }
}

auto EditorEyedropperController::white_balance_tool() const -> int {
  if (toolAvailable(DevelopWhiteBalance)) {
    return DevelopWhiteBalance;
  }
  if (toolAvailable(GradeWhiteBalance)) {
    return GradeWhiteBalance;
  }
  return None;
}

void EditorEyedropperController::toggleWhiteBalance() {
  if (active_tool_ == DevelopWhiteBalance || active_tool_ == GradeWhiteBalance) {
    disarm();
  } else {
    (void)arm(white_balance_tool());
  }
}

void EditorEyedropperController::setToolAvailable(int tool, bool available) {
  if (!IsKnownTool(tool)) {
    return;
  }
  const int next =
      available ? (available_tools_ | ToolBit(tool)) : (available_tools_ & ~ToolBit(tool));
  if (next == available_tools_) {
    return;
  }
  available_tools_ = next;
  emit AvailableToolsChanged();
  if (!available && active_tool_ == tool) {
    disarm();
  }
}

bool EditorEyedropperController::toolAvailable(int tool) const {
  return IsKnownTool(tool) && (available_tools_ & ToolBit(tool)) != 0;
}

bool EditorEyedropperController::sampleAt(double u, double v) {
  if (active_tool_ == None || !CanSample(active_tool_)) {
    return false;
  }
  const auto in_frame = [](double position) {
    return std::isfinite(position) && position >= 0.0 && position <= 1.0;
  };
  if (!in_frame(u) || !in_frame(v)) {
    return false;
  }
  PendingSample pending;
  pending.tool  = active_tool_;
  pending.stage = StageOf(active_tool_);
  if (active_tool_ == GradeHsl) {
    pending.grade_id = grade_hsl_node_id_;
  }
  pending.u = static_cast<float>(u);
  pending.v = static_cast<float>(v);

  alcedo::PipelinePointSampleRequest request;
  request.stage    = pending.stage;
  request.grade_id = pending.grade_id;
  request.u        = pending.u;
  request.v     = pending.v;
  request.sink  = mailbox_;
  std::string error;
  if (!sample_ || !sample_(request, &error)) {
    pending_.reset();
    Reject(pending.tool, pending.u, pending.v,
           error.empty() ? std::string("the session refused the sample") : error);
    return false;
  }
  // A later click replaces the request in the session too, so only its result is applied.
  pending_ = pending;
  return true;
}

void EditorEyedropperController::SetImageIdentity(std::uint64_t image_identity,
                                                  std::uint64_t session_epoch) {
  if (image_identity == image_identity_ && session_epoch == session_epoch_) {
    return;
  }
  image_identity_ = image_identity;
  session_epoch_  = session_epoch;
  disarm();
}

void EditorEyedropperController::SetGradeHslNodeId(const alcedo::NodeId& node_id) {
  if (node_id == grade_hsl_node_id_) {
    return;
  }
  grade_hsl_node_id_ = node_id;
  if (active_tool_ == GradeHsl) {
    disarm();
  }
}

auto EditorEyedropperController::sink() const -> std::shared_ptr<alcedo::IPipelinePointSampleSink> {
  return mailbox_;
}

auto EditorEyedropperController::Matches(alcedo::PipelineSampleStage stage,
                                         const alcedo::NodeId& grade_id, float u, float v) const
    -> bool {
  if (!pending_.has_value() || pending_->tool != active_tool_ || pending_->stage != stage ||
      pending_->grade_id != grade_id || pending_->u != u || pending_->v != v) {
    return false;
  }
  // The band of a node is applied to the panel of that node only.
  return pending_->tool != GradeHsl || pending_->grade_id == grade_hsl_node_id_;
}

void EditorEyedropperController::Accept(const alcedo::PipelinePointSample& sample) {
  if (!Matches(sample.stage, sample.grade_id, sample.u, sample.v)) {
    return;
  }
  const int tool = pending_->tool;
  pending_.reset();
  if (tool == DevelopWhiteBalance) {
    ApplyDevelopWhiteBalance(sample);
  } else if (tool == GradeHsl) {
    ApplyGradeHsl(sample);
  }
}

void EditorEyedropperController::AcceptFailure(const alcedo::PipelinePointSampleFailure& failure) {
  if (!Matches(failure.stage, failure.grade_id, failure.u, failure.v)) {
    return;
  }
  const int tool = pending_->tool;
  pending_.reset();
  Reject(tool, failure.u, failure.v, failure.reason);
}

void EditorEyedropperController::ApplyDevelopWhiteBalance(
    const alcedo::PipelinePointSample& sample) {
  // A clipped or black point has no usable ratio of camera channels.
  const bool usable = std::all_of(sample.rgb.begin(), sample.rgb.end(), [](float channel) {
    return std::isfinite(channel) && channel > 0.0F;
  });
  if (!usable) {
    Reject(DevelopWhiteBalance, sample.u, sample.v,
           "the camera RGB has a channel that is not finite or not positive");
    return;
  }
  const std::array<double, 3> neutral{static_cast<double>(sample.rgb[0]) / sample.rgb[1], 1.0,
                                      static_cast<double>(sample.rgb[2]) / sample.rgb[1]};
  std::string                 error;
  const auto white = develop_solve_ ? develop_solve_(neutral, &error) : std::nullopt;
  if (!white.has_value()) {
    Reject(DevelopWhiteBalance, sample.u, sample.v,
           error.empty() ? std::string("no white balance makes the sample neutral") : error);
    return;
  }
  emit developWhiteBalanceSolved(white->cct, white->tint);
}

void EditorEyedropperController::ApplyGradeHsl(const alcedo::PipelinePointSample& sample) {
  const bool finite = std::all_of(sample.rgb.begin(), sample.rgb.end(),
                                  [](float channel) { return std::isfinite(channel); });
  if (!finite) {
    Reject(GradeHsl, sample.u, sample.v, "the HLS input has a channel that is not finite");
    return;
  }
  // The kernel hue of the ACEScc AP1 value; a gray point has none and keeps the selection.
  const auto hue = alcedo::HlsHueDegrees(sample.rgb[0], sample.rgb[1], sample.rgb[2]);
  if (!hue.has_value()) {
    Reject(GradeHsl, sample.u, sample.v, "the HLS input has no chroma");
    return;
  }
  emit gradeHslHueSampled(*hue);
}

void EditorEyedropperController::Reject(int tool, float u, float v, const std::string& reason) {
  ALCEDO_LOG_INFO(Editor) << ToolName(tool) << ": no result at (" << u << ", " << v
                          << "): " << reason;
  emit sampleRejected(QString::fromStdString(reason));
}

}  // namespace alcedo::ui
