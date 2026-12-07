//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "app/editor_comparison_service.hpp"

#include <utility>

namespace alcedo {

EditorComparisonService::EditorComparisonService(Dependencies dependencies)
    : dependencies_(dependencies) {}

void EditorComparisonService::Open(std::uint64_t operation_id, ImageTarget target,
                                   std::shared_ptr<const PipelineGraphSnapshot> captured_current,
                                   EditorComparisonKind                         kind) {
  Activity activity;
  activity.operation_id     = operation_id;
  activity.target           = target;
  activity.captured_current = std::move(captured_current);
  activity.kind             = kind;
  activity_                 = std::move(activity);
  BuildSelectedPair();
}

auto EditorComparisonService::SelectSources(EditorComparisonKind kind, const EditorComparisonSource& a,
                                            const EditorComparisonSource& b, std::string* error)
    -> bool {
  if (!activity_) {
    if (error != nullptr) *error = "No comparison is open";
    return false;
  }
  if (rendering()) {
    if (error != nullptr) *error = "Wait until the comparison images are rendered";
    return false;
  }
  const bool sources_changed = !(activity_->a == a) || !(activity_->b == b);
  activity_->kind            = kind;
  activity_->a               = a;
  activity_->b               = b;
  if (sources_changed) {
    BuildSelectedPair();
    return true;
  }
  // A kind-only change keeps the pair and its status.
  std::scoped_lock lock(publish_mutex_);
  published_.kind = kind;
  return true;
}

auto EditorComparisonService::Retry(std::string* error) -> bool {
  if (!activity_) {
    if (error != nullptr) *error = "No comparison is open";
    return false;
  }
  if (rendering()) {
    if (error != nullptr) *error = "Wait until the comparison images are rendered";
    return false;
  }
  BuildSelectedPair();
  return true;
}

auto EditorComparisonService::Close() -> bool {
  if (!activity_) {
    return false;
  }
  activity_.reset();
  Publish(EditorComparisonStatus::Inactive, {});
  return true;
}

auto EditorComparisonService::HandleFrameResult(std::uint64_t pair_id, EditorRenderResultKind kind,
                                                FrameRole          frame_role,
                                                const std::string& message) -> bool {
  if (!activity_ || pair_id == 0 || activity_->pair_id != pair_id || !rendering()) {
    // The comparison closed, its selection changed, or the pair is shown already.
    return false;
  }
  switch (kind) {
    case EditorRenderResultKind::FrameReady:
      if (frame_role == FrameRole::DetailPatch) {
        return false;
      }
      Publish(EditorComparisonStatus::Ready, {});
      return true;
    case EditorRenderResultKind::Failed:
      Publish(EditorComparisonStatus::Failed,
              message.empty() ? std::string("Rendering the comparison images failed") : message);
      return true;
    case EditorRenderResultKind::Cancelled:
      Publish(EditorComparisonStatus::Failed,
              message.empty() ? std::string("Rendering the comparison images was cancelled")
                              : message);
      return true;
    case EditorRenderResultKind::RequestAccepted:
    case EditorRenderResultKind::RenderStarted:
    case EditorRenderResultKind::Replaced:
    case EditorRenderResultKind::Reused:
    case EditorRenderResultKind::PresentationSuspended:
      // A replaced frame has a newer frame of the same pair behind it, and a suspended viewport
      // renders the pair again when it is shown.
      return false;
  }
  return false;
}

auto EditorComparisonService::selected_pair() const -> const EditorComparisonInputPair* {
  if (!activity_ || !activity_->pair.has_value()) {
    return nullptr;
  }
  return &*activity_->pair;
}

auto EditorComparisonService::pair_id() const -> std::uint64_t {
  return activity_ ? activity_->pair_id : 0;
}

auto EditorComparisonService::rendering() const -> bool {
  return activity_ && activity_->status == EditorComparisonStatus::Rendering;
}

auto EditorComparisonService::state() const -> EditorComparisonState {
  std::scoped_lock lock(publish_mutex_);
  return published_;
}

void EditorComparisonService::BuildSelectedPair() {
  auto& activity = *activity_;
  activity.pair.reset();
  activity.pair_id = 0;
  if (dependencies_.history == nullptr) {
    Publish(EditorComparisonStatus::Failed, "The image history is not available");
    return;
  }
  EditorComparisonInputPair pair;
  std::string               error;
  if (!dependencies_.history->BuildComparisonInputs(
          activity.target.guard, activity.captured_current, activity.a, activity.b,
          EditorComparisonDevelopSettings::CurrentSensor, &pair, &error)) {
    Publish(EditorComparisonStatus::Failed,
            error.empty() ? "The comparison images could not be prepared" : std::move(error));
    return;
  }
  activity.pair    = std::move(pair);
  activity.pair_id = ++last_pair_id_;
  // A new selection hides the previous pair until both new documents are presented.
  Publish(EditorComparisonStatus::Rendering, {});
}

void EditorComparisonService::Publish(EditorComparisonStatus status, std::string error) {
  EditorComparisonState next;
  next.status = status;
  next.error  = std::move(error);
  if (activity_) {
    activity_->status = status;
    next.kind         = activity_->kind;
    next.a            = activity_->a;
    next.b            = activity_->b;
    next.operation_id = activity_->operation_id;
    next.pair_id      = activity_->pair_id;
  }
  std::scoped_lock lock(publish_mutex_);
  published_ = std::move(next);
}

}  // namespace alcedo
