//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <memory>
#include <mutex>

#include "edit/scope/scope_analyzer.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/edit_viewer/frame_sink_tap.hpp"

namespace alcedo {

class FinalDisplayFrameTapSink final : public IFrameSinkTap, public IFinalDisplayFrameProvider {
 public:
  FinalDisplayFrameTapSink(IFrameSink*                     downstream_sink,
                           std::shared_ptr<IScopeAnalyzer> scope_analyzer);

  void               SetDownstreamSink(IFrameSink* downstream_sink) override;
  void               SetScopeRequest(const ScopeRequest& request);
  void               SetScopeActive(bool active);
  /// While @p active, the tap stages the content frames also with an empty scope mask, so the
  /// color probe (#1388) can read them.
  void               SetProbeActive(bool active);
  /// True when a content frame (one that may update the scopes) went by while the tap staged
  /// nothing: the staged frame is older than the photograph on screen.
  [[nodiscard]] auto HasUnstagedScopeFrame() const -> bool;
  void               SetScopeAnalysisDeferred(bool deferred);
  void               SetFrameIdentity(uint64_t image_identity, uint64_t session_epoch);
  auto               GetScopeRequest() const -> ScopeRequest;
  auto               SubmitCurrentDisplayFrameToScope() -> bool;

  [[nodiscard]] auto downstream_sink() const -> IFrameSink*;

  auto               GetCurrentDisplayFrameView() const -> FinalDisplayFrameView override;
  auto               GetCurrentScopeFrameView() const -> FinalDisplayFrameView;

  void               EnsureSize(int width, int height) override;
  auto MapResourceForWrite(FrameMemoryDomain preferred_domain = FrameMemoryDomain::CudaDevice)
      -> FrameWriteMapping override;
  void UnmapResource() override;
  void NotifyFrameReady(const FrameCompletionSubmission& submission) override;
  void BindFrameSubmission(const FrameCompletionSubmission& submission) override;
  void SubmitHostFrame(const ViewerFrame& frame) override;
#ifdef HAVE_METAL
  void SubmitMetalFrame(const ViewerMetalFrame& frame) override;
#endif
  void SubmitFinalDisplayFrame(const FinalDisplayFrameView& frame) override;
  auto GetWidth() const -> int override;
  auto GetHeight() const -> int override;
  auto GetViewportRenderRegion() const -> std::optional<ViewportRenderRegion> override;

  void ObserveFrameSubmission(const FrameCompletionSubmission& submission) override;
  void ObserveFinalDisplayFrame(const FinalDisplayFrameView& frame) override;

 private:
  /// Stamp @p frame with the bound submission, give it to @p downstream (null: to no sink), and
  /// stage its scope copy.
  void PublishFinalDisplayFrame(const FinalDisplayFrameView& frame, IFrameSink* downstream);

  IFrameSink*                     downstream_sink_ = nullptr;
  std::shared_ptr<IScopeAnalyzer> scope_analyzer_  = {};
  mutable std::mutex              mutex_{};
  FinalDisplayFrameView           current_frame_{};
  FinalDisplayFrameView           scope_frame_{};
  ScopeRequest                    scope_request_{};
  FrameCompletionSubmission       bound_submission_{};
  bool                            bound_submission_valid_  = false;
  bool                            scope_active_            = false;
  bool                            scope_analysis_deferred_ = false;
  bool                            probe_active_            = false;
  bool                            unstaged_scope_frame_    = false;
  uint64_t                        image_identity_          = 0;
  uint64_t                        session_epoch_           = 0;
  uint64_t                        next_frame_id_           = 1;
};

}  // namespace alcedo
