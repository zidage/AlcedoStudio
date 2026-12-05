//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include "ui/edit_viewer/frame_sink.hpp"

namespace alcedo {

/**
 * @brief An observer of the frames of one presentation target (#1326).
 *
 * A tap is a frame sink that forwards every call to its downstream sink and reads the frames on
 * the way, as the scope tap does. The presentation registry sets the downstream sink when it
 * builds the chain of a target, and clears it when the target goes.
 */
class IFrameSinkTap : public IFrameSink {
 public:
  /// The sink that receives every call of this tap; null leaves the frames without a consumer.
  virtual void SetDownstreamSink(IFrameSink* downstream_sink) = 0;
};

}  // namespace alcedo
