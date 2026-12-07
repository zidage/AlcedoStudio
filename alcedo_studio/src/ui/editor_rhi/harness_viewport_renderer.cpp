//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/harness_viewport_renderer.hpp"

#include <QtGui/rhi/qrhi_platform.h>

#include <QFile>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFunctions>

#include "ui/editor_rhi/native_resource_counters.hpp"

#ifndef GL_RGBA32F
#define GL_RGBA32F 0x8814
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

#include <algorithm>
#include <cstring>

#if defined(__APPLE__) && defined(HAVE_METAL)
#import <Metal/Metal.h>
#endif

namespace alcedo::editor_rhi {
namespace {

constexpr const char* kVertexShaderResource   = ":/shaders/editor_rhi/harness_image.vert.qsb";
constexpr const char* kFragmentShaderResource = ":/shaders/editor_rhi/harness_image.frag.qsb";
[[maybe_unused]] constexpr size_t kRgba32fPixelBytes = sizeof(float) * 4U;

struct Vertex {
  float x, y, u, v;
};

auto LoadShader(const char* resource_path) -> QShader {
  QFile shader_file(QString::fromUtf8(resource_path));
  if (!shader_file.open(QIODevice::ReadOnly)) {
    return {};
  }
  return QShader::fromSerialized(shader_file.readAll());
}

template <typename T>
void DestroyRhi(T*& resource) {
  if (!resource) {
    return;
  }
  resource->destroy();
  delete resource;
  resource = nullptr;
}

}  // namespace

HarnessViewportRenderer::HarnessViewportRenderer() = default;

HarnessViewportRenderer::~HarnessViewportRenderer() {
  releasePipelineResources();
  releaseSharedTarget();
}

void HarnessViewportRenderer::releasePipelineResources() {
  if (imported_texture_) {
    NativeResourceCounters::Instance().OnDestroyImportedQRhiTexture();
  }
  DestroyRhi(pipeline_);
  DestroyRhi(srb_);
  DestroyRhi(sampler_);
  DestroyRhi(ubuf_);
  DestroyRhi(vbuf_);
  DestroyRhi(imported_texture_);
  static_ready_ = false;
}

void HarnessViewportRenderer::releaseSharedTarget() {
#if defined(__APPLE__) && defined(HAVE_METAL)
  if (present_.metal_texture_owner) {
    present_.metal_texture_owner.reset();
    NativeResourceCounters::Instance().OnDestroySharedTexture();
  }
#endif
  present_.width          = 0;
  present_.height         = 0;
  present_.texture_handle = 0;
  present_.lifetime_token.reset();
  completed_lease_ = {};
}

void HarnessViewportRenderer::initialize(QRhiCommandBuffer* /*cb*/) {
  QRhi* r = rhi();
  if (!r) {
    return;
  }
  if (observed_rhi_ != r) {
    // Native imports and their producer textures are device-specific. Destroy
    // the QRhi wrapper first, then release the producer owner.
    releasePipelineResources();
    releaseSharedTarget();
    observed_rhi_ = r;
  }

  releasePipelineResources();
  static_ready_ = false;
}

void HarnessViewportRenderer::synchronize(QQuickRhiItem* item) {
  item_ = qobject_cast<HarnessViewportItem*>(item);
  if (!item_) {
    return;
  }
  backend_          = item_->backend_;
  fixture_kind_     = item_->fixture_kind_;
  expected_         = item_->expected_;
  request_readback_ = item_->request_readback_;

  if (item_->invalidate_request_.exchange(false)) {
    releasePipelineResources();
    releaseSharedTarget();
  }
}

auto HarnessViewportRenderer::ensureSharedTarget(int width, int height) -> bool {
  if (width <= 0 || height <= 0) {
    return false;
  }
  if (present_.width == width && present_.height == height && present_.texture_handle != 0) {
    return true;
  }

  releaseSharedTarget();

  if (backend_ == EditorBackend::Cuda) {
    return false;
  }

  if (backend_ == EditorBackend::OpenCl) {
    return false;
  }

#if defined(__APPLE__) && defined(HAVE_METAL)
  if (backend_ == EditorBackend::Metal) {
    QRhi* r = rhi();
    if (!r || r->backend() != QRhi::Metal) {
      if (item_) {
        item_->setLastError(QStringLiteral("Qt Quick Metal device is unavailable"));
      }
      return false;
    }
    const auto*   native = static_cast<const QRhiMetalNativeHandles*>(r->nativeHandles());
    id<MTLDevice> device = native ? (__bridge id<MTLDevice>)native->dev : nil;
    if (!device) {
      if (item_) {
        item_->setLastError(QStringLiteral("QRhi Metal device handle is unavailable"));
      }
      return false;
    }

    MTLTextureDescriptor* desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                           width:static_cast<NSUInteger>(width)
                                                          height:static_cast<NSUInteger>(height)
                                                       mipmapped:NO];
    desc.usage             = MTLTextureUsageShaderRead;
    desc.storageMode       = MTLStorageModeShared;
    id<MTLTexture> texture = [device newTextureWithDescriptor:desc];
    if (!texture) {
      if (item_) {
        item_->setLastError(QStringLiteral("failed to allocate shared Metal texture"));
      }
      return false;
    }

    // newTextureWithDescriptor returns +1 under this non-ARC translation
    // unit. The shared owner transfers that retain and balances it with
    // CFRelease after the QRhi wrapper is gone.
    void* retained_texture       = (__bridge void*)texture;
    present_.metal_texture_owner = std::shared_ptr<const void>(
        retained_texture, [](const void* ptr) { CFRelease(const_cast<void*>(ptr)); });
    present_.texture_handle = reinterpret_cast<std::uintptr_t>(retained_texture);
    present_.width          = width;
    present_.height         = height;
    present_.lifetime_token = std::make_shared<LeaseLifetimeToken>();
    NativeResourceCounters::Instance().OnCreateSharedTexture();
    return true;
  }
#endif

  if (item_) {
    item_->setLastError(QStringLiteral("selected shared-texture backend is unavailable"));
  }
  return false;
}

auto HarnessViewportRenderer::fillSharedTargetWithFixture() -> bool {
  if (!present_.texture_handle || expected_.pixels.empty()) {
    return false;
  }

  if (backend_ == EditorBackend::Cuda) {
    return false;
  }

  if (backend_ == EditorBackend::OpenCl) {
    return false;
  }
#if defined(__APPLE__) && defined(HAVE_METAL)
  if (backend_ == EditorBackend::Metal) {
    id<MTLTexture> texture =
        present_.metal_texture_owner
            ? (__bridge id<MTLTexture>)const_cast<void*>(present_.metal_texture_owner.get())
            : nil;
    if (!texture) {
      return false;
    }
    const MTLRegion region = MTLRegionMake2D(0, 0, static_cast<NSUInteger>(expected_.width),
                                             static_cast<NSUInteger>(expected_.height));
    [texture replaceRegion:region
               mipmapLevel:0
                 withBytes:expected_.data()
               bytesPerRow:expected_.row_bytes()];
    return true;
  }
#endif
  return false;
}

auto HarnessViewportRenderer::ensureImportedTexture() -> bool {
  QRhi* r = rhi();
  if (!r || present_.texture_handle == 0) {
    return false;
  }

  if (imported_texture_ &&
      imported_texture_->pixelSize() == QSize(present_.width, present_.height)) {
    // recreate if handle changed
  }

  if (imported_texture_) {
    NativeResourceCounters::Instance().OnDestroyImportedQRhiTexture();
    DestroyRhi(imported_texture_);
    DestroyRhi(srb_);
  }

  imported_texture_ =
      r->newTexture(QRhiTexture::RGBA32F, QSize(present_.width, present_.height), 1);
  if (!imported_texture_->createFrom({static_cast<quint64>(present_.texture_handle), 0})) {
    if (item_) {
      item_->setLastError(QStringLiteral("QRhiTexture::createFrom failed for native handle"));
    }
    DestroyRhi(imported_texture_);
    return false;
  }
  NativeResourceCounters::Instance().OnCreateImportedQRhiTexture();
  return true;
}

auto HarnessViewportRenderer::ensureDrawPipeline(QRhiRenderTarget* rt) -> bool {
  QRhi* r = rhi();
  if (!r || !rt || !imported_texture_) {
    return false;
  }

  if (!vs_.isValid() || !fs_.isValid()) {
    vs_ = LoadShader(kVertexShaderResource);
    fs_ = LoadShader(kFragmentShaderResource);
    if (!vs_.isValid() || !fs_.isValid()) {
      if (item_) {
        item_->setLastError(QStringLiteral("failed to load harness shaders"));
      }
      return false;
    }
  }

  if (!vbuf_) {
    vbuf_ = r->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, sizeof(Vertex) * 4);
    if (!vbuf_->create()) {
      DestroyRhi(vbuf_);
      return false;
    }
  }

  if (!sampler_) {
    sampler_ = r->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None,
                             QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    if (!sampler_->create()) {
      DestroyRhi(sampler_);
      return false;
    }
  }

  if (!srb_) {
    srb_ = r->newShaderResourceBindings();
    srb_->setBindings({QRhiShaderResourceBinding::sampledTexture(
        0, QRhiShaderResourceBinding::FragmentStage, imported_texture_, sampler_)});
    if (!srb_->create()) {
      DestroyRhi(srb_);
      return false;
    }
  }

  if (!pipeline_) {
    pipeline_ = r->newGraphicsPipeline();
    QRhiVertexInputLayout input_layout;
    input_layout.setBindings({QRhiVertexInputBinding(sizeof(Vertex))});
    input_layout.setAttributes(
        {QRhiVertexInputAttribute(0, 0, QRhiVertexInputAttribute::Float2, 0),
         QRhiVertexInputAttribute(0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float))});
    pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    pipeline_->setCullMode(QRhiGraphicsPipeline::None);
    pipeline_->setSampleCount(rt->sampleCount());
    pipeline_->setShaderStages({QRhiShaderStage(QRhiShaderStage::Vertex, vs_),
                                QRhiShaderStage(QRhiShaderStage::Fragment, fs_)});
    pipeline_->setVertexInputLayout(input_layout);
    pipeline_->setShaderResourceBindings(srb_);
    pipeline_->setRenderPassDescriptor(rt->renderPassDescriptor());
    if (!pipeline_->create()) {
      DestroyRhi(pipeline_);
      return false;
    }
  }
  static_ready_ = true;
  return true;
}

void HarnessViewportRenderer::requestReadbackIfNeeded(QRhiCommandBuffer* cb) {
  if (!request_readback_ || readback_done_ || !item_) {
    return;
  }
  QRhiTexture* color = colorTexture();
  if (!color || !rhi()) {
    return;
  }

  QRhiReadbackDescription desc(color);
  QRhiReadbackResult*     result = new QRhiReadbackResult;
  result->completed              = [this, result]() {
    if (!item_ || result->data.isEmpty()) {
      delete result;
      return;
    }
    HarnessFixtureImage image;
    image.width  = result->pixelSize.width();
    image.height = result->pixelSize.height();
    const auto pixel_count =
        static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height);
    image.pixels.resize(pixel_count);
    const auto expected_bytes = pixel_count * sizeof(Rgba32fPixel);
    const auto copy_bytes = std::min(expected_bytes, static_cast<std::size_t>(result->data.size()));
    std::memcpy(image.data(), result->data.constData(), copy_bytes);
    item_->publishReadback(std::move(image));
    readback_done_ = true;
    delete result;
  };

  QRhiResourceUpdateBatch* batch = rhi()->nextResourceUpdateBatch();
  batch->readBackTexture(desc, result);
  cb->resourceUpdate(batch);
  readback_queued_ = true;
}

void HarnessViewportRenderer::render(QRhiCommandBuffer* cb) {
  QRhiRenderTarget* rt = renderTarget();
  QRhi*             r  = rhi();
  if (!cb || !rt || !r || !item_) {
    return;
  }

  const QSize pixel_size = rt->pixelSize();
  const int   width      = expected_.width > 0 ? expected_.width : std::max(1, pixel_size.width());
  const int   height = expected_.height > 0 ? expected_.height : std::max(1, pixel_size.height());

  if (!ensureSharedTarget(width, height)) {
    item_->setPresentationOk(false);
    item_->setStatusText(QStringLiteral("shared target failed"));
    cb->beginPass(rt, Qt::black, {1.0f, 0});
    cb->endPass();
    return;
  }

  if (!fillSharedTargetWithFixture()) {
    item_->setPresentationOk(false);
    item_->setStatusText(QStringLiteral("fixture fill failed"));
    cb->beginPass(rt, Qt::black, {1.0f, 0});
    cb->endPass();
    return;
  }

  // Publish completed lease (producer side done).
  completed_lease_.target.backend       = backend_;
  completed_lease_.target.handle_kind   = LeaseHandleKindForBackend(backend_);
  completed_lease_.target.writable_kind = LeaseWritableKindForBackend(backend_);
  completed_lease_.target.pixel_format  = LeasePixelFormat::Rgba32f;
  completed_lease_.target.dimensions    = {present_.width, present_.height};
  completed_lease_.target.generation    = {1, 1, 1, 1};
  completed_lease_.target.native_handle = present_.texture_handle;
  completed_lease_.target.writable_resource =
                                        present_.texture_handle;
  completed_lease_.target.lifetime_token = present_.lifetime_token;
  completed_lease_.generation            = completed_lease_.target.generation;
  completed_lease_.producer_complete     = true;

  if (!ensureImportedTexture() || !ensureDrawPipeline(rt)) {
    item_->setPresentationOk(false);
    item_->setStatusText(QStringLiteral("import/pipeline failed"));
    cb->beginPass(rt, Qt::black, {1.0f, 0});
    cb->endPass();
    return;
  }

  // UV: OpenGL import is bottom-up in RHI sampling space for GL textures; D3D11
  // is top-down. Flip V for OpenCL/OpenGL so pre-composition readback matches
  // the host fixture row order used by MaxAbsPixelError.
  const bool   flip_v   = (backend_ == EditorBackend::OpenCl);
  const float  v0       = flip_v ? 0.0f : 1.0f;
  const float  v1       = flip_v ? 1.0f : 0.0f;
  const Vertex kVerts[] = {
      {-1.0f, -1.0f, 0.0f, v0},
      {1.0f, -1.0f, 1.0f, v0},
      {-1.0f, 1.0f, 0.0f, v1},
      {1.0f, 1.0f, 1.0f, v1},
  };

  QRhiResourceUpdateBatch* updates = r->nextResourceUpdateBatch();
  updates->updateDynamicBuffer(vbuf_, 0, sizeof(kVerts), kVerts);

  cb->beginPass(rt, Qt::black, {1.0f, 0}, updates);
  if (pipeline_ && srb_ && vbuf_) {
    const QRhiCommandBuffer::VertexInput vinput[] = {{vbuf_, 0}};
    cb->setGraphicsPipeline(pipeline_);
    cb->setViewport(QRhiViewport(0, 0, pixel_size.width(), pixel_size.height()));
    cb->setShaderResources(srb_);
    cb->setVertexInput(0, 1, vinput);
    cb->draw(4);
  }
  cb->endPass();

  // Dual-sided release bookkeeping: producer already complete; renderer complete after draw.
  LeaseReleaseState release;
  release.target_generation = completed_lease_.generation.target_generation;
  release.producer_complete = true;
  release.renderer_complete = true;
  release.lifetime_token    = present_.lifetime_token;
  (void)release.can_destroy();  // target remains for subsequent frames until teardown

  item_->setPresentationOk(true);
  item_->setStatusText(QStringLiteral("presented"));
  item_->noteFramePresented();

  requestReadbackIfNeeded(cb);
  update();
}

}  // namespace alcedo::editor_rhi
