//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QSize>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/frame_presentation_lease.hpp"

class QRhi;

namespace alcedo::editor_rhi {

// Native target creation is intentionally isolated behind this interface. It
// is called only by EditorViewportRenderer on the scene-graph render thread.
class ILeaseTargetAdapter {
 public:
  virtual ~ILeaseTargetAdapter() = default;

  [[nodiscard]] virtual auto backend() const -> EditorBackend = 0;
  [[nodiscard]] virtual auto CreateTarget(QRhi* rhi, const QSize& size,
                                          TargetGeneration generation,
                                          LeaseFrameLayer layer = LeaseFrameLayer::InteractivePrimary)
      -> std::optional<WritableTargetLease> = 0;
  // Destroy only after both producer and renderer have released the lease, or
  // after a cancelled target with no active write.
  virtual void DestroyTarget(const WritableTargetLease& lease) = 0;

  // Producer-side OpenCL GL acquire/release. No-ops for backends that do not
  // require explicit interop acquire. Returns false on failure.
  [[nodiscard]] virtual auto AcquireForProducerWrite(const WritableTargetLease& lease) -> bool {
    (void)lease;
    return true;
  }
  [[nodiscard]] virtual auto ReleaseAfterProducerWrite(const WritableTargetLease& lease) -> bool {
    (void)lease;
    return true;
  }

  // Wait until the producer GPU write is ordered before Qt Quick samples.
  // CUDA: stream/device sync. OpenCL: clFinish after release. Returns false on error.
  [[nodiscard]] virtual auto WaitProducerWriteComplete(const WritableTargetLease& lease) -> bool {
    (void)lease;
    return true;
  }

  // ---- Renderer side of a target (render thread). No-ops except for Vulkan (phase VK18). ----

  /// The layout that `QRhiTexture::createFrom` and `setNativeLayout` get for an imported target.
  /// Vulkan: `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`; 0 elsewhere.
  [[nodiscard]] virtual auto ImportedNativeLayout() const -> int { return 0; }
  /// The renderer imports the completed frame of the target @p native_handle and samples it in
  /// the next QRhi frame. Vulkan: submits the ownership acquire of the image on the display
  /// queue before that frame. Returns false on failure (lastError()).
  [[nodiscard]] virtual auto NoteRendererImport(std::uintptr_t native_handle) -> bool {
    (void)native_handle;
    return true;
  }
  /// The renderer samples the target @p native_handle no more (before CompleteRendererRead).
  /// Vulkan: the producer writes the target again only after the QRhi frames that sampled it.
  virtual void NoteRendererRelease(std::uintptr_t native_handle) { (void)native_handle; }
  /// A QRhi frame of the renderer was submitted (QQuickWindow::afterFrameEnd). Vulkan: counts
  /// the frame on the display queue and destroys the targets that no frame uses now.
  virtual void NoteRendererFrameSubmitted() {}

  [[nodiscard]] virtual auto lastError() const -> const std::string& = 0;
};

class CudaD3D11LeaseAdapter final : public ILeaseTargetAdapter {
 public:
  CudaD3D11LeaseAdapter();
  ~CudaD3D11LeaseAdapter() override;

  [[nodiscard]] auto backend() const -> EditorBackend override { return EditorBackend::Cuda; }
  [[nodiscard]] auto CreateTarget(QRhi* rhi, const QSize& size, TargetGeneration generation,
                                  LeaseFrameLayer layer) -> std::optional<WritableTargetLease> override;
  void DestroyTarget(const WritableTargetLease& lease) override;
  [[nodiscard]] auto WaitProducerWriteComplete(const WritableTargetLease& lease) -> bool override;
  [[nodiscard]] auto lastError() const -> const std::string& override { return last_error_; }

 private:
  struct State;
  std::unique_ptr<State> state_;
  std::string last_error_;
};

class OpenClOpenGlLeaseAdapter final : public ILeaseTargetAdapter {
 public:
  OpenClOpenGlLeaseAdapter();
  ~OpenClOpenGlLeaseAdapter() override;

  [[nodiscard]] auto backend() const -> EditorBackend override { return EditorBackend::OpenCl; }
  [[nodiscard]] auto CreateTarget(QRhi* rhi, const QSize& size, TargetGeneration generation,
                                  LeaseFrameLayer layer) -> std::optional<WritableTargetLease> override;
  void DestroyTarget(const WritableTargetLease& lease) override;
  [[nodiscard]] auto AcquireForProducerWrite(const WritableTargetLease& lease) -> bool override;
  [[nodiscard]] auto ReleaseAfterProducerWrite(const WritableTargetLease& lease) -> bool override;
  [[nodiscard]] auto WaitProducerWriteComplete(const WritableTargetLease& lease) -> bool override;
  [[nodiscard]] auto lastError() const -> const std::string& override { return last_error_; }

 private:
  struct State;
  std::unique_ptr<State> state_;
  std::string last_error_;
};

/**
 * @brief The Vulkan pairing of the editor viewport (#1036, phase VK18, plan section 4.2).
 *
 * A target is a `vulkan::VulkanSharedFrameImage`: an RGBA32F image of the pipeline device with
 * exported memory, and an image of the display device (the device of Qt Quick) on the same
 * memory. `native_handle` is the display `VkImage`; `writable_resource` is the
 * `vulkan::VulkanPresentTarget` of the pipeline image.
 *
 * Ownership and layout: the producer writes the whole pipeline image and releases it to
 * `VK_QUEUE_FAMILY_EXTERNAL` in `SHADER_READ_ONLY_OPTIMAL` (`VulkanBackend::PresentTexture2D`).
 * `NoteRendererImport` acquires it on the display queue in the same layout before the QRhi frame
 * that samples it. `CreateTarget` moves a new display image from `UNDEFINED` to
 * `SHADER_READ_ONLY_OPTIMAL` and waits for it, so the first import has the layout that the
 * acquire names.
 *
 * Reuse: the two devices have no common queue, so a write of the pipeline device is not ordered
 * after a QRhi frame of the display device that still samples the image. After each QRhi frame
 * the adapter signals the next value of a timeline semaphore on the display queue
 * (`NoteRendererFrameSubmitted`); a released target records the value of the last submitted
 * frame, and `ProducerAcquireWritable` waits on the host until the semaphore reaches it.
 *
 * Threads: every member function runs on the thread of the QRhi (the scene-graph render thread),
 * the only thread that submits to the display queue. The producer thread reads a target only
 * through `ProducerAcquireWritable`.
 *
 * macOS (phase VK24, vulkan_metal_lease_adapter.cpp): Qt Quick renders with Metal on the
 * `MTLDevice` of the Vulkan context, and the QRhi is a Metal QRhi. A target is the pipeline image
 * with its Metal texture (`VulkanSharedFrameImage::metal_texture`); `native_handle` is the
 * `id<MTLTexture>` (handle kind `MetalTexture`), imported with layout 0. The producer waits on the
 * host for its copy, so an import needs no acquire. Reuse: after each QRhi frame the adapter
 * commits an empty command buffer on the queue of Qt Quick; its completion handler advances a
 * frame counter, which `ProducerAcquireWritable` waits for, as the timeline semaphore on Windows.
 */
class VulkanLeaseAdapter final : public ILeaseTargetAdapter {
 public:
  VulkanLeaseAdapter();
  ~VulkanLeaseAdapter() override;

  [[nodiscard]] auto backend() const -> EditorBackend override { return EditorBackend::Vulkan; }
  [[nodiscard]] auto CreateTarget(QRhi* rhi, const QSize& size, TargetGeneration generation,
                                  LeaseFrameLayer layer)
      -> std::optional<WritableTargetLease> override;
  void               DestroyTarget(const WritableTargetLease& lease) override;
  [[nodiscard]] auto ImportedNativeLayout() const -> int override;
  [[nodiscard]] auto NoteRendererImport(std::uintptr_t native_handle) -> bool override;
  void               NoteRendererRelease(std::uintptr_t native_handle) override;
  void               NoteRendererFrameSubmitted() override;
  [[nodiscard]] auto lastError() const -> const std::string& override { return last_error_; }

 private:
  struct State;
  std::unique_ptr<State> state_;
  std::string            last_error_;
};

class UnsupportedLeaseTargetAdapter final : public ILeaseTargetAdapter {
 public:
  explicit UnsupportedLeaseTargetAdapter(EditorBackend backend) : backend_(backend) {}

  [[nodiscard]] auto backend() const -> EditorBackend override { return backend_; }
  [[nodiscard]] auto CreateTarget(QRhi*, const QSize&, TargetGeneration, LeaseFrameLayer)
      -> std::optional<WritableTargetLease> override {
    last_error_ = "native lease adapter is not implemented for this backend";
    return std::nullopt;
  }
  void DestroyTarget(const WritableTargetLease&) override {}
  [[nodiscard]] auto lastError() const -> const std::string& override { return last_error_; }

 private:
  EditorBackend backend_;
  std::string last_error_;
};

[[nodiscard]] auto MakeLeaseTargetAdapter(EditorBackend backend)
    -> std::unique_ptr<ILeaseTargetAdapter>;

// Shared helpers used by DirectFrameSink (pipeline worker) without owning the
// adapter instance. These look up resources from lease fields only. Vulkan:
// ProducerAcquireWritable waits until the QRhi frames that sampled the target are complete
// (VulkanLeaseAdapter), at most 5 s; it returns false after that time.
[[nodiscard]] auto ProducerAcquireWritable(const WritableTargetLease& lease) -> bool;
[[nodiscard]] auto ProducerReleaseWritable(const WritableTargetLease& lease) -> bool;
[[nodiscard]] auto ProducerWaitWritableComplete(const WritableTargetLease& lease) -> bool;
// Vulkan: waits on the host until the QRhi frames that sampled the target of @p writable_resource
// (a VulkanLeaseAdapter target) are complete, at most 5 s. Called by ProducerAcquireWritable.
[[nodiscard]] auto VulkanProducerWaitReusable(std::uintptr_t writable_resource) -> bool;
// True when ProducerAcquireWritable would not wait for display frames: the frames that sampled
// a Vulkan target are complete. Every other kind is idle. Does not block. DirectPresentQueue
// prefers an idle target for the next write (#1267).
[[nodiscard]] auto ProducerWritableIdle(LeaseWritableResourceKind kind,
                                        std::uintptr_t            writable_resource) -> bool;
[[nodiscard]] auto VulkanProducerWritableIdle(std::uintptr_t writable_resource) -> bool;

// OpenCL/GL sharing: every GL command that samples or deletes a shared texture
// must complete before the next clEnqueueAcquireGLObjects. Call on the render
// thread with the QRhi OpenGL context current, before CompleteRendererRead or
// glDeleteTextures. No-op when no OpenGL context is current (worker thread).
void FinishOpenGlBeforeOpenClSharedTextureReuse();

}  // namespace alcedo::editor_rhi
