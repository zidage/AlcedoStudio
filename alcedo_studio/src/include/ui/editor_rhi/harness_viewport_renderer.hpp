//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QtGui/rhi/qrhi.h>
#include <QtGui/rhi/qshader.h>

#include <QQuickRhiItem>
#include <cstdint>
#include <memory>
#include <vector>

#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/frame_presentation_lease.hpp"
#include "ui/editor_rhi/harness_fixtures.hpp"
#include "ui/editor_rhi/harness_viewport_item.hpp"

namespace alcedo::editor_rhi {

class HarnessViewportRenderer final : public QQuickRhiItemRenderer {
 public:
  HarnessViewportRenderer();
  ~HarnessViewportRenderer() override;

 protected:
  void initialize(QRhiCommandBuffer* cb) override;
  void synchronize(QQuickRhiItem* item) override;
  void render(QRhiCommandBuffer* cb) override;

 private:
  struct SharedPresentTarget {
    int                                 width          = 0;
    int                                 height         = 0;
    std::uintptr_t                      texture_handle = 0;
    std::shared_ptr<LeaseLifetimeToken> lifetime_token{};

#if defined(__APPLE__) && defined(HAVE_METAL)
    std::shared_ptr<const void> metal_texture_owner{};
#endif
  };

  void                        releaseSharedTarget();
  void                        releasePipelineResources();
  auto                        ensureSharedTarget(int width, int height) -> bool;
  auto                        fillSharedTargetWithFixture() -> bool;
  auto                        ensureImportedTexture() -> bool;
  auto                        ensureDrawPipeline(QRhiRenderTarget* rt) -> bool;
  void                        requestReadbackIfNeeded(QRhiCommandBuffer* cb);

  HarnessViewportItem*        item_         = nullptr;
  EditorBackend               backend_      = EditorBackend::Cuda;
  HarnessFixtureKind          fixture_kind_ = HarnessFixtureKind::Fp32Gradient;
  HarnessFixtureImage         expected_{};
  bool                        request_readback_ = true;
  bool                        readback_queued_  = false;
  bool                        readback_done_    = false;

  SharedPresentTarget         present_;
  CompletedFrameLease         completed_lease_{};

  QRhiTexture*                imported_texture_ = nullptr;
  QRhiBuffer*                 vbuf_             = nullptr;
  QRhiBuffer*                 ubuf_             = nullptr;
  QRhiSampler*                sampler_          = nullptr;
  QRhiShaderResourceBindings* srb_              = nullptr;
  QRhiGraphicsPipeline*       pipeline_         = nullptr;
  QShader                     vs_;
  QShader                     fs_;
  bool                        static_ready_ = false;
  QRhi*                       observed_rhi_ = nullptr;

};

}  // namespace alcedo::editor_rhi
