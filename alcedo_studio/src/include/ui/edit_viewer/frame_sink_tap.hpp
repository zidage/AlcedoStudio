//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include "ui/edit_viewer/frame_sink.hpp"

namespace alcedo {

/**
 * @brief An observer of the frames of one presentation target (#1326), such as the scope tap.
 *
 * The presentation registry presents every frame of a target to the frame sink of that target
 * and lets the taps attached to the target observe the frame through @ref ObserveFrameSubmission
 * and @ref ObserveFinalDisplayFrame, which forward nothing. So a frame always reaches the target
 * that its work acquired, also when a tap moves to another target while the frame renders.
 *
 * As a frame sink, a tap also decorates its own downstream sink (@ref SetDownstreamSink): it
 * forwards every call to that sink and observes the frame on the way. Owners that chain a tap in
 * front of one sink, without a registry, use that form.
 */
class IFrameSinkTap : public IFrameSink {
 public:
  /// The sink that receives every call of this tap as a frame sink; null forwards nothing.
  virtual void SetDownstreamSink(IFrameSink* downstream_sink)                      = 0;
  /// Observe the submission of one frame, as BindFrameSubmission does, and forward nothing.
  virtual void ObserveFrameSubmission(const FrameCompletionSubmission& submission) = 0;
  /// Observe the final display frame of a frame, as SubmitFinalDisplayFrame does, and forward
  /// nothing.
  virtual void ObserveFinalDisplayFrame(const FinalDisplayFrameView& frame)        = 0;
};

}  // namespace alcedo
