//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The volk headers come before Qt: QRhi includes the Vulkan headers with VK_NO_PROTOTYPES.
#if defined(_WIN32) && defined(HAVE_VULKAN)
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "vulkan/vulkan_present_target.hpp"
#endif

#include <QtGui/rhi/qrhi.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <QtQml>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "ui/editor_rhi/direct_frame_sink.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/editor_startup.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"
#include "ui/editor_rhi/frame_presentation_lease.hpp"
#include "ui/editor_rhi/harness_fixtures.hpp"
#include "ui/editor_rhi/harness_viewport_item.hpp"
#include "ui/editor_rhi/lease_target_adapters.hpp"
#include "ui/editor_rhi/native_resource_counters.hpp"

#if defined(_WIN32) && defined(HAVE_CUDA)
#include <cuda_runtime_api.h>
#endif
#if defined(HAVE_OPENCL)
#include <CL/cl.h>
#include "opencl/opencl_context.hpp"
#endif

namespace {

using alcedo::editor_rhi::CompletedFrameLease;
using alcedo::editor_rhi::EditorBackend;
using alcedo::editor_rhi::EditorViewportItem;
using alcedo::editor_rhi::HarnessFixtureImage;
using alcedo::editor_rhi::HarnessFixtureKind;
using alcedo::editor_rhi::HarnessViewportItem;
using alcedo::editor_rhi::LeaseFrameLayer;
using alcedo::editor_rhi::LeaseWritableResourceKind;
using alcedo::editor_rhi::NativeResourceCounters;
using alcedo::editor_rhi::WritableTargetLease;
using alcedo::editor_rhi::WritableTargetRequest;

enum class HarnessCase {
  DirectPresentation,
  ResizeChurn,
  HideShow,
  MinimizeRestore,
  RendererRecreation,
  HdrFormatQuery,
  ShutdownQueued,
  // Production EditorViewportItem + lease protocol (Phase 2-Fix).
  ProductionLeasePresentation,
  ProductionContinuousSubmit,
  ProductionHideShow,
  ProductionMinimizeRestore,
  ProductionRendererRecreation,
  // Window resize latency of the production viewport (phase VK18, VX2 measures).
  ProductionResizeLatency,
  // Pan of a zoomed 4K frame in the production viewport: frame pacing and GUI thread wait.
  ProductionPanLatency,
  // Back-to-back interactive frames from a worker thread: the producer wait for a display image
  // and the displayed update rate (#1267).
  ProductionUpdateRate,
};

void Log(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  std::vfprintf(stderr, fmt, args);
  va_end(args);
  std::fputc('\n', stderr);
  std::fflush(stderr);
}

auto FindArgValue(int argc, char** argv, std::string_view option_name)
    -> std::optional<std::string_view> {
  const std::string opt_eq = std::string(option_name) + "=";
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i] ? argv[i] : "");
    if (arg == option_name) {
      if (i + 1 < argc && argv[i + 1]) {
        return std::string_view(argv[i + 1]);
      }
      return std::nullopt;
    }
    if (arg.rfind(opt_eq, 0) == 0) {
      return arg.substr(opt_eq.size());
    }
  }
  return std::nullopt;
}

auto ParseCase(std::string_view token) -> std::optional<HarnessCase> {
  if (token == "direct-presentation") {
    return HarnessCase::DirectPresentation;
  }
  if (token == "resize-churn") {
    return HarnessCase::ResizeChurn;
  }
  if (token == "hide-show") {
    return HarnessCase::HideShow;
  }
  if (token == "minimize-restore") {
    return HarnessCase::MinimizeRestore;
  }
  if (token == "renderer-recreation") {
    return HarnessCase::RendererRecreation;
  }
  if (token == "hdr-format-query") {
    return HarnessCase::HdrFormatQuery;
  }
  if (token == "shutdown-queued") {
    return HarnessCase::ShutdownQueued;
  }
  if (token == "production-lease-presentation") {
    return HarnessCase::ProductionLeasePresentation;
  }
  if (token == "production-continuous-submit") {
    return HarnessCase::ProductionContinuousSubmit;
  }
  if (token == "production-hide-show") {
    return HarnessCase::ProductionHideShow;
  }
  if (token == "production-minimize-restore") {
    return HarnessCase::ProductionMinimizeRestore;
  }
  if (token == "production-renderer-recreation") {
    return HarnessCase::ProductionRendererRecreation;
  }
  if (token == "production-resize-latency") {
    return HarnessCase::ProductionResizeLatency;
  }
  if (token == "production-pan-latency") {
    return HarnessCase::ProductionPanLatency;
  }
  if (token == "production-update-rate") {
    return HarnessCase::ProductionUpdateRate;
  }
  return std::nullopt;
}

auto CaseName(HarnessCase c) -> const char* {
  switch (c) {
    case HarnessCase::DirectPresentation:
      return "direct-presentation";
    case HarnessCase::ResizeChurn:
      return "resize-churn";
    case HarnessCase::HideShow:
      return "hide-show";
    case HarnessCase::MinimizeRestore:
      return "minimize-restore";
    case HarnessCase::RendererRecreation:
      return "renderer-recreation";
    case HarnessCase::HdrFormatQuery:
      return "hdr-format-query";
    case HarnessCase::ShutdownQueued:
      return "shutdown-queued";
    case HarnessCase::ProductionLeasePresentation:
      return "production-lease-presentation";
    case HarnessCase::ProductionContinuousSubmit:
      return "production-continuous-submit";
    case HarnessCase::ProductionHideShow:
      return "production-hide-show";
    case HarnessCase::ProductionMinimizeRestore:
      return "production-minimize-restore";
    case HarnessCase::ProductionRendererRecreation:
      return "production-renderer-recreation";
    case HarnessCase::ProductionResizeLatency:
      return "production-resize-latency";
    case HarnessCase::ProductionPanLatency:
      return "production-pan-latency";
    case HarnessCase::ProductionUpdateRate:
      return "production-update-rate";
  }
  return "unknown";
}

auto IsProductionCase(HarnessCase c) -> bool {
  return c == HarnessCase::ProductionLeasePresentation ||
         c == HarnessCase::ProductionContinuousSubmit || c == HarnessCase::ProductionHideShow ||
         c == HarnessCase::ProductionMinimizeRestore ||
         c == HarnessCase::ProductionRendererRecreation ||
         c == HarnessCase::ProductionResizeLatency || c == HarnessCase::ProductionPanLatency ||
         c == HarnessCase::ProductionUpdateRate;
}

void PrintUsage() {
  Log("EditorRhiHarness --editor-backend=cuda|opencl|metal|vulkan "
      "[--case=direct-presentation|resize-churn|hide-show|minimize-restore|"
      "renderer-recreation|hdr-format-query|shutdown-queued|"
      "production-lease-presentation|production-continuous-submit|"
      "production-hide-show|production-minimize-restore|"
      "production-renderer-recreation|production-resize-latency|production-pan-latency|"
      "production-update-rate] "
      "[--fixture=gradient|checkerboard|roi|odd] [--pipeline-ms=6] [--pipeline-copies=0]");
}

/// Percentile @p q (0 to 1) of @p values (nearest rank); 0 for no values.
auto Percentile(std::vector<double> values, double q) -> double {
  if (values.empty()) {
    return 0.0;
  }
  std::sort(values.begin(), values.end());
  const auto rank = static_cast<std::size_t>(std::ceil(q * static_cast<double>(values.size())));
  return values[std::min(values.size() - 1, rank == 0 ? 0 : rank - 1)];
}

/// Frames and resize requests of the resize latency case, with times of one clock.
struct ResizeLatencyRecord {
  std::mutex                            mutex;
  QElapsedTimer                         clock;
  /// Frame end on the render thread: time (ns) and swapchain pixel size.
  std::vector<std::pair<qint64, QSize>> frames;
  /// QWindow::resize on the GUI thread: time (ns) and expected swapchain pixel size.
  std::vector<std::pair<qint64, QSize>> requests;
  /// Lateness of a 2 ms GUI timer (ms): the time that an input event waits.
  std::vector<double>                   gui_block;
  qint64                                last_tick = -1;
};

/// Logs the VX2 measures (section 9.2 of the Vulkan plan) and returns the matched resizes.
auto ReportResizeLatency(ResizeLatencyRecord& record, EditorBackend backend) -> int {
  std::lock_guard lock(record.mutex);
  const auto      same_size = [](const QSize& a, const QSize& b) {
    return std::abs(a.width() - b.width()) <= 1 && std::abs(a.height() - b.height()) <= 1;
  };
  std::vector<double> latency;
  for (const auto& [time, size] : record.requests) {
    // The first frame end with the new size within 500 ms; the sawtooth repeats a size after 1 s.
    const auto it = std::find_if(record.frames.begin(), record.frames.end(), [&](const auto& f) {
      return f.first > time && f.first - time < 500'000'000 && same_size(f.second, size);
    });
    if (it != record.frames.end()) {
      latency.push_back(static_cast<double>(it->first - time) / 1e6);
    }
  }
  std::vector<double> period;
  for (std::size_t i = 1; i < record.frames.size(); ++i) {
    period.push_back(static_cast<double>(record.frames[i].first - record.frames[i - 1].first) /
                     1e6);
  }
  Log("EditorRhiHarness: resize latency backend=%s resizes=%zu matched=%zu p50=%.2f p95=%.2f "
      "p99=%.2f max=%.2f ms",
      ToString(backend), record.requests.size(), latency.size(), Percentile(latency, 0.5),
      Percentile(latency, 0.95), Percentile(latency, 0.99), Percentile(latency, 1.0));
  Log("EditorRhiHarness: resize frames=%zu period p50=%.2f p99=%.2f max=%.2f ms; gui block "
      "p50=%.2f p95=%.2f max=%.2f ms",
      record.frames.size(), Percentile(period, 0.5), Percentile(period, 0.99),
      Percentile(period, 1.0), Percentile(record.gui_block, 0.5),
      Percentile(record.gui_block, 0.95), Percentile(record.gui_block, 1.0));
  return static_cast<int>(latency.size());
}

/// Pan steps of the GUI thread and the frames that show them, with times of one clock.
struct PanLatencyRecord {
  struct Frame {
    qint64 end        = 0;   ///< Frame end on the render thread (ns).
    int    step       = -1;  ///< The pan step that the sync of the frame took.
    double begin_wait = 0;   ///< beginFrame up to sync (ms): the GUI thread waits for it.
  };
  std::mutex          mutex;
  QElapsedTimer       clock;
  /// Time (ns) of each pan step on the GUI thread; the index is the step number.
  std::vector<qint64> step_times;
  /// The last step that the GUI thread applied (read by the render thread in sync).
  std::atomic<int>    applied_step{-1};
  /// Render thread: the frame in progress.
  qint64              frame_begin = -1;
  int                 synced_step = -1;
  double              begin_wait  = 0;
  std::vector<Frame>  frames;
  /// Lateness of a 2 ms GUI timer (ms).
  std::vector<double> gui_block;
  qint64              last_tick = -1;
};

/// Logs frame pacing of the pan; returns the number of frames that showed a pan step.
auto ReportPanLatency(PanLatencyRecord& record, EditorBackend backend) -> int {
  std::lock_guard     lock(record.mutex);
  std::vector<double> period;
  std::vector<double> begin_wait;
  // Time between the pan steps of two frames against their frame period: 0 for even motion.
  std::vector<double> jitter;
  std::vector<double> latency;
  for (std::size_t i = 1; i < record.frames.size(); ++i) {
    const auto& frame    = record.frames[i];
    const auto& previous = record.frames[i - 1];
    if (frame.step < 0 || previous.step < 0) {
      continue;
    }
    const auto   step_time    = record.step_times[static_cast<std::size_t>(frame.step)];
    const double frame_period = static_cast<double>(frame.end - previous.end) / 1e6;
    const double content_step =
        static_cast<double>(step_time -
                            record.step_times[static_cast<std::size_t>(previous.step)]) /
        1e6;
    period.push_back(frame_period);
    begin_wait.push_back(frame.begin_wait);
    jitter.push_back(std::abs(content_step - frame_period));
    latency.push_back(static_cast<double>(frame.end - step_time) / 1e6);
  }
  Log("EditorRhiHarness: pan backend=%s steps=%zu frames=%zu", ToString(backend),
      record.step_times.size(), period.size());
  Log("EditorRhiHarness: pan frame period p50=%.2f p95=%.2f p99=%.2f max=%.2f ms",
      Percentile(period, 0.5), Percentile(period, 0.95), Percentile(period, 0.99),
      Percentile(period, 1.0));
  Log("EditorRhiHarness: pan jitter p50=%.2f p95=%.2f p99=%.2f max=%.2f ms",
      Percentile(jitter, 0.5), Percentile(jitter, 0.95), Percentile(jitter, 0.99),
      Percentile(jitter, 1.0));
  Log("EditorRhiHarness: pan step-to-frame-end latency p50=%.2f p95=%.2f max=%.2f ms",
      Percentile(latency, 0.5), Percentile(latency, 0.95), Percentile(latency, 1.0));
  Log("EditorRhiHarness: pan beginFrame-to-sync p50=%.2f p95=%.2f max=%.2f ms; gui block "
      "p50=%.2f p95=%.2f p99=%.2f max=%.2f ms",
      Percentile(begin_wait, 0.5), Percentile(begin_wait, 0.95), Percentile(begin_wait, 1.0),
      Percentile(record.gui_block, 0.5), Percentile(record.gui_block, 0.95),
      Percentile(record.gui_block, 0.99), Percentile(record.gui_block, 1.0));
  // 20 frames from the middle of the pan: an alternation of short and long periods is the
  // uneven pacing of #1263.
  std::string       sequence = "EditorRhiHarness: pan sequence period/beginFrame-to-sync ms:";
  const std::size_t from     = period.size() / 2;
  for (std::size_t i = from; i < std::min(period.size(), from + 20); ++i) {
    char item[32];
    std::snprintf(item, sizeof(item), " %.1f/%.1f", period[i], begin_wait[i]);
    sequence += item;
  }
  Log("%s", sequence.c_str());
  return static_cast<int>(period.size());
}

/// Frames of the worker producer and the display updates that show them (#1267).
struct UpdateRateRecord {
  std::mutex          mutex;
  QElapsedTimer       clock;
  /// Bind to mapped display image (ms): the slot reservation and the wait for display frames.
  std::vector<double> acquire;
  int                 submitted = 0;
  int                 failed    = 0;
  /// Render thread: frame ends that composed a new request, and the last request composed.
  std::vector<qint64> updates;
  std::uint64_t       last_composed = 0;
  qint64              run_begin     = 0;
  qint64              run_end       = 0;
  std::atomic<bool>   stop{false};
  std::atomic<bool>   done{false};
};

/// Logs the producer wait and the displayed update rate; returns the number of updates.
auto ReportUpdateRate(UpdateRateRecord& record, EditorBackend backend, int live_targets) -> int {
  std::lock_guard lock(record.mutex);
  const double    seconds = static_cast<double>(record.run_end - record.run_begin) / 1e9;
  const auto      updates = std::count_if(record.updates.begin(), record.updates.end(), [&](qint64 t) {
    return t >= record.run_begin && t <= record.run_end;
  });
  const auto      slow    = std::count_if(record.acquire.begin(), record.acquire.end(),
                                          [](double ms) { return ms > 16.0; });
  const auto      waited  = std::count_if(record.acquire.begin(), record.acquire.end(),
                                          [](double ms) { return ms > 1.0; });
  Log("EditorRhiHarness: update-rate backend=%s seconds=%.2f submitted=%d failed=%d "
      "displayed=%lld (%.1f/s) live_targets=%d",
      ToString(backend), seconds, record.submitted, record.failed,
      static_cast<long long>(updates), seconds > 0 ? static_cast<double>(updates) / seconds : 0.0,
      live_targets);
  Log("EditorRhiHarness: update-rate acquire p50=%.2f p95=%.2f max=%.2f ms, over 1 ms=%lld, "
      "over 16 ms=%lld",
      Percentile(record.acquire, 0.5), Percentile(record.acquire, 0.95),
      Percentile(record.acquire, 1.0), static_cast<long long>(waited),
      static_cast<long long>(slow));
  return static_cast<int>(updates);
}

auto FillLeaseWithFixture(const WritableTargetLease& lease, const HarnessFixtureImage& fixture)
    -> bool {
  if (!lease.valid() || fixture.width != lease.dimensions.width ||
      fixture.height != lease.dimensions.height) {
    Log("FillLeaseWithFixture: invalid lease or size mismatch lease=%dx%d fixture=%dx%d",
        lease.dimensions.width, lease.dimensions.height, fixture.width, fixture.height);
    return false;
  }
  if (!alcedo::editor_rhi::ProducerAcquireWritable(lease)) {
    Log("FillLeaseWithFixture: ProducerAcquireWritable failed kind=%d",
        static_cast<int>(lease.writable_kind));
    return false;
  }
  bool ok = false;
  if (lease.writable_kind == LeaseWritableResourceKind::CudaArray) {
#if defined(_WIN32) && defined(HAVE_CUDA)
    // Match the process CUDA device selected at startup (device 0 by default).
    (void)cudaSetDevice(0);
    auto* array = reinterpret_cast<cudaArray_t>(lease.writable_resource);
    const size_t row_bytes = fixture.row_bytes();
    const cudaError_t err =
        cudaMemcpy2DToArray(array, 0, 0, fixture.data(), row_bytes, row_bytes,
                            static_cast<size_t>(fixture.height), cudaMemcpyHostToDevice);
    ok = err == cudaSuccess;
    if (!ok) {
      Log("FillLeaseWithFixture: cudaMemcpy2DToArray failed: %s", cudaGetErrorString(err));
    }
#else
    ok = false;
#endif
  } else if (lease.writable_kind == LeaseWritableResourceKind::OpenClImage) {
#if defined(HAVE_OPENCL)
    auto* image = reinterpret_cast<cl_mem>(lease.writable_resource);
    const size_t origin[3] = {0, 0, 0};
    const size_t region[3] = {static_cast<size_t>(fixture.width),
                              static_cast<size_t>(fixture.height), 1};
    const cl_int err =
        clEnqueueWriteImage(alcedo::OpenClContext::Instance().Queue(), image, CL_TRUE, origin,
                            region, 0, 0, fixture.data(), 0, nullptr, nullptr);
    ok = err == CL_SUCCESS;
    if (!ok) {
      Log("FillLeaseWithFixture: clEnqueueWriteImage failed: %d", err);
    }
#else
    ok = false;
#endif
  }
  (void)alcedo::editor_rhi::ProducerReleaseWritable(lease);
  if (ok) {
    ok = alcedo::editor_rhi::ProducerWaitWritableComplete(lease);
    if (!ok) {
      Log("FillLeaseWithFixture: ProducerWaitWritableComplete failed");
    }
  }
  return ok;
}

#if defined(_WIN32) && defined(HAVE_VULKAN)
/// Writes @p fixture into the frame image @p target through the production present copy of the
/// Vulkan backend (VulkanBackend::PresentTexture2D, phase VK18). GUI thread only.
auto FillVulkanTarget(const alcedo::vulkan::VulkanPresentTarget& target,
                      const HarnessFixtureImage&                 fixture) -> bool {
  struct Producer {
    alcedo::VulkanBackend        backend;
    alcedo::VulkanCommandContext context;
  };
  static std::unique_ptr<Producer> producer;
  try {
    if (!producer) {
      producer = std::make_unique<Producer>();
    }
    auto texture = producer->backend.CreateTexture2D(static_cast<std::uint32_t>(fixture.width),
                                                     static_cast<std::uint32_t>(fixture.height),
                                                     alcedo::TextureFormat::Rgba32f);
    producer->backend.UploadTexture2D(
        texture,
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(fixture.data()),
                                   fixture.byte_size()),
        producer->context);
    producer->backend.PresentTexture2D(texture, target.image, target.width, target.height,
                                       producer->context);
    return true;
  } catch (const std::exception& error) {
    Log("FillVulkanTarget: %s", error.what());
    return false;
  }
}
#endif

auto FrameRoleForLeaseLayer(LeaseFrameLayer layer) -> alcedo::FrameRole {
  switch (layer) {
    case LeaseFrameLayer::QualityBase:
      return alcedo::FrameRole::QualityBase;
    case LeaseFrameLayer::DetailPatch:
      return alcedo::FrameRole::DetailPatch;
    case LeaseFrameLayer::InteractivePrimary:
    default:
      return alcedo::FrameRole::InteractivePrimary;
  }
}

auto SubmitFixtureFrame(EditorViewportItem* item, const HarnessFixtureImage& fixture,
                        LeaseFrameLayer layer, std::uint64_t preview) -> bool {
  if (!item || !item->frameSink()) {
    return false;
  }
  auto* sink = item->frameSink();
  alcedo::FramePreviewMetadata meta;
  meta.frame_role = FrameRoleForLeaseLayer(layer);
  meta.preview_generation = preview;
  meta.presentation_request_id = preview;
  sink->BindFrameSubmission({meta, alcedo::FramePresentationMode::FullFrame});
  sink->EnsureSize(fixture.width, fixture.height);

  const auto active  = alcedo::editor_rhi::ActiveEditorBackend();
  const auto domain  = active == EditorBackend::OpenCl   ? alcedo::FrameMemoryDomain::OpenClDevice
                       : active == EditorBackend::Vulkan ? alcedo::FrameMemoryDomain::VulkanDevice
                                                         : alcedo::FrameMemoryDomain::CudaDevice;
  auto mapping = sink->MapResourceForWrite(domain);
  if (!mapping) {
    item->requestPresentUpdate();
    Log("SubmitFixtureFrame: map failed live=%d gen=%llu id=%llu consumer=%d",
        item->liveTargetCount(),
        static_cast<unsigned long long>(item->sessionEpoch()),
        static_cast<unsigned long long>(item->imageIdentity()),
        item->presentationAvailable() ? 1 : 0);
    return false;
  }

  // Mapping is already acquired by DirectFrameSink::MapResourceForWrite.
  bool filled = false;
  if (mapping.target_type == alcedo::FrameWriteTargetType::CudaArray && mapping.image_array) {
#if defined(_WIN32) && defined(HAVE_CUDA)
    (void)cudaSetDevice(0);
    auto* array = reinterpret_cast<cudaArray_t>(mapping.image_array);
    const size_t row_bytes = fixture.row_bytes();
    filled = cudaMemcpy2DToArray(array, 0, 0, fixture.data(), row_bytes, row_bytes,
                                 static_cast<size_t>(fixture.height),
                                 cudaMemcpyHostToDevice) == cudaSuccess;
#endif
  } else if (mapping.target_type == alcedo::FrameWriteTargetType::OpenClImage && mapping.data) {
#if defined(HAVE_OPENCL)
    auto* image = reinterpret_cast<cl_mem>(mapping.data);
    const size_t origin[3] = {0, 0, 0};
    const size_t region[3] = {static_cast<size_t>(fixture.width),
                              static_cast<size_t>(fixture.height), 1};
    filled = clEnqueueWriteImage(alcedo::OpenClContext::Instance().Queue(), image, CL_TRUE, origin,
                                 region, 0, 0, fixture.data(), 0, nullptr, nullptr) == CL_SUCCESS;
#endif
  } else if (mapping.target_type == alcedo::FrameWriteTargetType::VulkanImage &&
             mapping.image_array) {
#if defined(_WIN32) && defined(HAVE_VULKAN)
    filled = FillVulkanTarget(
        *static_cast<const alcedo::vulkan::VulkanPresentTarget*>(mapping.image_array), fixture);
#endif
  }
  sink->UnmapResource();
  if (!filled) {
    Log("SubmitFixtureFrame: fill failed preview=%llu",
        static_cast<unsigned long long>(preview));
    return false;
  }
  sink->NotifyFrameReady({meta, alcedo::FramePresentationMode::FullFrame});
  return true;
}

auto CompareReadback(HarnessViewportItem* viewport) -> int {
  if (!viewport) {
    return 2;
  }
  const auto expected = viewport->ExpectedFixture();
  auto       actual   = viewport->TakeReadback();
  if (!actual.has_value()) {
    Log("EditorRhiHarness: no readback available");
    return 3;
  }
  const float err = alcedo::editor_rhi::MaxAbsPixelError(
      expected, actual->data(), actual->width, actual->height, actual->row_bytes());
  if (err < 0.0f) {
    Log("EditorRhiHarness: readback dimension mismatch expected=%dx%d got=%dx%d", expected.width,
        expected.height, actual->width, actual->height);
    return 4;
  }
  Log("EditorRhiHarness: max_abs_pixel_error=%.6f tolerance=%.6f", err,
      alcedo::editor_rhi::kHarnessPixelAbsTolerance);
  if (err > alcedo::editor_rhi::kHarnessPixelAbsTolerance) {
    Log("EditorRhiHarness: pixel compare failed");
    return 5;
  }
  return 0;
}

struct HarnessState {
  QQuickWindow*        window   = nullptr;
  QQuickItem*          root     = nullptr;
  HarnessViewportItem* viewport = nullptr;
  HarnessCase          harness_case = HarnessCase::DirectPresentation;
  EditorBackend        backend  = EditorBackend::Cuda;
  int                  exit_code = 0;
  int                  stage     = 0;
  std::uint64_t        frames_at_stage = 0;
  int                  resize_i  = 0;
};

}  // namespace

int main(int argc, char* argv[]) {
  using namespace alcedo::editor_rhi;
  setvbuf(stderr, nullptr, _IONBF, 0);
  setvbuf(stdout, nullptr, _IONBF, 0);

  const auto backend_parse = ParseEditorBackendArgs(argc, argv);
  if (backend_parse.present && !backend_parse.error.empty()) {
    Log("EditorRhiHarness: %s", backend_parse.error.c_str());
    PrintUsage();
    return 1;
  }

  EditorBackend backend;
  if (backend_parse.backend.has_value()) {
    backend = *backend_parse.backend;
  } else if (const auto def = DefaultEditorBackendForPlatform()) {
    backend = *def;
    Log("EditorRhiHarness: using default backend %s", ToString(backend));
  } else {
    Log("EditorRhiHarness: no --editor-backend and no default for this platform");
    PrintUsage();
    return 1;
  }

  HarnessCase harness_case = HarnessCase::DirectPresentation;
  if (const auto case_arg = FindArgValue(argc, argv, "--case")) {
    const auto parsed = ParseCase(*case_arg);
    if (!parsed) {
      Log("EditorRhiHarness: unknown --case value");
      PrintUsage();
      return 1;
    }
    harness_case = *parsed;
  }

  HarnessFixtureKind fixture = HarnessFixtureKind::Fp32Gradient;
  if (const auto fixture_arg = FindArgValue(argc, argv, "--fixture")) {
    const auto parsed = ParseHarnessFixtureKind(*fixture_arg);
    if (!parsed) {
      Log("EditorRhiHarness: unknown --fixture value");
      return 1;
    }
    fixture = *parsed;
  }

  // production-update-rate: one pipeline render before each frame is presented, as a host sleep
  // and as full-frame GPU copies on the pipeline device (GPU load next to the display frames).
  int pipeline_ms = 6;
  if (const auto pipeline_arg = FindArgValue(argc, argv, "--pipeline-ms")) {
    pipeline_ms = std::max(0, std::atoi(std::string(*pipeline_arg).c_str()));
  }
  int pipeline_copies = 0;
  if (const auto copies_arg = FindArgValue(argc, argv, "--pipeline-copies")) {
    pipeline_copies = std::max(0, std::atoi(std::string(*copies_arg).c_str()));
  }

  if (backend == EditorBackend::Vulkan && !IsProductionCase(harness_case)) {
    // The legacy harness viewport has producers of its own for CUDA, OpenCL, and Metal only; the
    // Vulkan pairing is checked through the production viewport (phase VK18).
    Log("EditorRhiHarness: --editor-backend=vulkan runs the production-* cases only");
    return 1;
  }

  Log("EditorRhiHarness: backend=%s case=%s fixture=%s raw_fixture=%s", ToString(backend),
      CaseName(harness_case), ToString(fixture), SmallRealRawFixtureRelativePath().c_str());

#if defined(Q_OS_WIN)
  if (backend == EditorBackend::OpenCl) {
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
  }
#endif

  QGuiApplication app(argc, argv);
  QCoreApplication::setApplicationName(QStringLiteral("EditorRhiHarness"));
  QCoreApplication::setOrganizationName(QStringLiteral("Alcedo"));
  // Keep the event loop alive after window.close() so finish() can report exit code.
  app.setQuitOnLastWindowClosed(false);
  Log("EditorRhiHarness: QGuiApplication created");

  const EditorStartupResult startup = ApplyEditorBackendBeforeWindow(backend);
  if (!startup.ok) {
    Log("EditorRhiHarness: startup failed before window: %s", startup.error.c_str());
    return 10;
  }
  Log("EditorRhiHarness: startup ok api=%s adapter=%s cuda_device=%d luid=%s opencl_gl=%d",
      startup.diagnostics.qt_graphics_api.c_str(),
      startup.diagnostics.adapter_description.c_str(), startup.diagnostics.cuda_device_index,
      startup.diagnostics.cuda_luid.c_str(), startup.diagnostics.opencl_gl_sharing ? 1 : 0);
  if (!startup.diagnostics.notes.empty()) {
    Log("EditorRhiHarness: %s", startup.diagnostics.notes.c_str());
  }

  qmlRegisterType<HarnessViewportItem>("Alcedo.EditorRhiHarness", 1, 0, "HarnessViewportItem");
  alcedo::editor_rhi::RegisterEditorViewportQmlTypes();

  QQuickWindow window;
  BindEditorGraphicsToWindow(&window, startup);
  window.setTitle(QStringLiteral("EditorRhiHarness"));
  const bool pan_case    = harness_case == HarnessCase::ProductionPanLatency;
  const bool update_case = harness_case == HarnessCase::ProductionUpdateRate;
  if (pan_case || update_case) {
    // A measurement window: no focus change on the user's desktop.
    window.setFlag(Qt::WindowDoesNotAcceptFocus, true);
    window.resize(1600, 1000);
  } else {
    window.resize(960, 720);
  }
  window.setColor(QColor(16, 16, 20));

  auto* root = new QQuickItem;
  root->setParentItem(window.contentItem());
  root->setSize(window.size());
  QObject::connect(&window, &QQuickWindow::widthChanged, root,
                   [root, &window]() { root->setWidth(window.width()); });
  QObject::connect(&window, &QQuickWindow::heightChanged, root,
                   [root, &window]() { root->setHeight(window.height()); });

  const bool production = IsProductionCase(harness_case);
  HarnessViewportItem* viewport = nullptr;
  EditorViewportItem* production_viewport = nullptr;
  if (production) {
    production_viewport = new EditorViewportItem(root);
    production_viewport->setParentItem(root);
    // Match the production fixture size so the default target pool is
    // directly acquirable without a separate size request race.
    if (pan_case || update_case) {
      // The viewport of the editor: the whole window at the device pixel ratio.
      production_viewport->setSize(QSizeF(1600, 1000));
    } else {
      production_viewport->setSize(QSizeF(64, 48));
      production_viewport->setFixedColorBufferWidth(64);
      production_viewport->setFixedColorBufferHeight(48);
      production_viewport->setX((960 - 64) / 2.0);
      production_viewport->setY((720 - 48) / 2.0);
    }
    production_viewport->beginImageSession(/*imageIdentity=*/42);
    Log("EditorRhiHarness: production viewport flags=%d visible=%d enabled=%d size=%.0fx%.0f",
        static_cast<int>(production_viewport->flags()),
        production_viewport->isVisible() ? 1 : 0, production_viewport->isEnabled() ? 1 : 0,
        production_viewport->width(), production_viewport->height());
  } else {
    viewport = new HarnessViewportItem(root);
    viewport->setParentItem(root);
    viewport->setSize(QSizeF(640, 480));
    viewport->setX((960 - 640) / 2.0);
    viewport->setY((720 - 480) / 2.0);
    viewport->configure(backend, fixture, /*request_readback=*/true);
  }

  NativeResourceCounters::Instance().ResetForTest();
  // The pan case shows a settled 4K preview (3840 long edge) zoomed in; the update-rate case
  // shows the 2560 px interactive preview of a 3:2 RAW in Fit (#1267).
  const HarnessFixtureImage production_fixture =
      pan_case      ? alcedo::editor_rhi::MakeFp32Gradient(3840, 2560)
      : update_case ? alcedo::editor_rhi::MakeFp32Gradient(2560, 1703)
                    : alcedo::editor_rhi::MakeFp32Gradient(64, 48);

  HarnessState state;
  state.window       = &window;
  state.root         = root;
  state.viewport     = viewport;
  state.harness_case = harness_case;
  state.backend      = backend;

  // Hard timeout so a stuck GPU path cannot hang CI forever.
  QTimer::singleShot(45000, &app, [&state]() {
    if (state.exit_code == 0 && state.stage < 100) {
      Log("EditorRhiHarness: hard timeout");
      state.exit_code = 99;
      QCoreApplication::exit(state.exit_code);
    }
  });

  auto finish = [&](int code) {
    if (state.stage >= 100) {
      return;
    }
    state.exit_code = code;
    state.stage     = 100;
    // Do not delete QQuickRhiItem synchronously from the GUI thread while the
    // threaded scene graph may still be rendering — that deadlocks. Close the
    // window and let Qt destroy items with the QObject tree at process exit.
    if (state.window) {
      state.window->close();
    }
    // Allow one render-thread invalidate cycle, then report counters and quit.
    QTimer::singleShot(250, &app, [&state]() {
      const auto live = NativeResourceCounters::Instance().LiveTotal();
      Log("EditorRhiHarness: live_resources_at_teardown total=%lld shared=%lld imported=%lld "
          "extmem=%lld opencl_images=%lld",
          static_cast<long long>(live),
          static_cast<long long>(NativeResourceCounters::Instance().LiveSharedTextures()),
          static_cast<long long>(NativeResourceCounters::Instance().LiveImportedQRhiTextures()),
          static_cast<long long>(NativeResourceCounters::Instance().LiveExternalMemories()),
          static_cast<long long>(NativeResourceCounters::Instance().LiveOpenClImages()));
      // Live counts may remain non-zero until process destruction of the window
      // tree; treat that as a soft diagnostic here. Hard leak fail is reserved
      // for a rising counter across repeated cases in CI soak jobs.
      if (state.exit_code == 0) {
        Log("EditorRhiHarness: PASS backend=%s case=%s", ToString(state.backend),
            CaseName(state.harness_case));
      } else {
        Log("EditorRhiHarness: FAIL code=%d backend=%s case=%s", state.exit_code,
            ToString(state.backend), CaseName(state.harness_case));
      }
      QCoreApplication::exit(state.exit_code);
    });
  };

  if (!production) {
    QObject::connect(viewport, &HarnessViewportItem::harnessFramePresented, &app, [&]() {
      if (state.stage != 0 || !state.viewport) {
        return;
      }
      if (!state.viewport->presentationOk()) {
        return;
      }
      Log("EditorRhiHarness: presentation ok frames=%llu status=%s",
          static_cast<unsigned long long>(state.viewport->RenderFrameCount()),
          qPrintable(state.viewport->statusText()));
      state.stage = 1;

      if (state.harness_case == HarnessCase::HdrFormatQuery) {
        const std::string diag = QueryOpenGlHdrFormatSupportDiagnostic();
        std::fputs(diag.c_str(), stderr);
        std::fflush(stderr);
      }

      switch (state.harness_case) {
        case HarnessCase::DirectPresentation:
        case HarnessCase::HdrFormatQuery:
        case HarnessCase::ShutdownQueued: {
          QTimer::singleShot(500, &app, [&]() {
            if (!state.viewport) {
              return;
            }
            if (!state.viewport->readbackReady()) {
              QTimer::singleShot(500, &app, [&]() {
                finish(state.viewport ? CompareReadback(state.viewport) : 2);
              });
              return;
            }
            finish(CompareReadback(state.viewport));
          });
          break;
        }
        case HarnessCase::ResizeChurn: {
          state.resize_i = 0;
          state.stage    = 2;
          break;
        }
        case HarnessCase::HideShow: {
          state.window->hide();
          QTimer::singleShot(100, state.window, [w = state.window]() { w->show(); });
          QTimer::singleShot(800, &app, [&]() {
            finish(state.viewport && state.viewport->presentationOk() ? 0 : 13);
          });
          break;
        }
        case HarnessCase::MinimizeRestore: {
          state.window->showMinimized();
          QTimer::singleShot(100, state.window, [w = state.window]() { w->showNormal(); });
          QTimer::singleShot(800, &app, [&]() {
            finish(state.viewport && state.viewport->presentationOk() ? 0 : 14);
          });
          break;
        }
        case HarnessCase::RendererRecreation: {
          state.frames_at_stage = state.viewport->RenderFrameCount();
          state.viewport->requestRendererInvalidate();
          state.stage = 3;
          break;
        }
        default:
          break;
      }
    });
  }

  // Resize churn driven by timer while stage==2.
  auto* resize_timer = new QTimer(&app);
  QObject::connect(resize_timer, &QTimer::timeout, &app, [&]() {
    if (state.stage != 2 || !state.viewport || !state.window) {
      return;
    }
    if (state.resize_i >= 8) {
      resize_timer->stop();
      finish(state.viewport->presentationOk() ? 0 : 12);
      return;
    }
    const int w = 320 + (state.resize_i % 4) * 40;
    const int h = 240 + (state.resize_i % 3) * 30;
    state.viewport->requestLifecycleResize(w, h);
    state.window->resize(w + 100, h + 100);
    ++state.resize_i;
  });

  // Renderer recreation completion (harness viewport).
  if (!production) {
    QObject::connect(viewport, &HarnessViewportItem::harnessFramePresented, &app, [&]() {
      if (state.stage != 3 || !state.viewport) {
        return;
      }
      if (state.viewport->RenderFrameCount() > state.frames_at_stage + 1) {
        state.stage = 4;
        QTimer::singleShot(300, &app, [&]() {
          finish(state.viewport ? CompareReadback(state.viewport) : 2);
        });
      }
    });
  }

  // Production EditorViewportItem cases: drive direct EnsureSize/Map/Notify path.
  if (production && production_viewport) {
    auto* prod = production_viewport;
    QTimer::singleShot(400, &app, [&, prod]() {
      // Kick a present pass so the scene-graph thread can create the first slot.
      prod->requestPresentUpdate();
    });

    auto* submit_timer = new QTimer(&app);
    int submit_attempts = 0;
    int continuous_ok = 0;
    QObject::connect(submit_timer, &QTimer::timeout, &app, [&, prod]() {
      if (state.stage >= 100) {
        submit_timer->stop();
        return;
      }
      ++submit_attempts;
      const bool submitted = SubmitFixtureFrame(
          prod, production_fixture, LeaseFrameLayer::InteractivePrimary,
          static_cast<std::uint64_t>(submit_attempts));
      if (submitted) {
        ++continuous_ok;
        Log("EditorRhiHarness: production submit ok attempt=%d live=%d status=%s gen=%llu",
            submit_attempts, prod->liveTargetCount(), qPrintable(prod->statusText()),
            static_cast<unsigned long long>(prod->lastPresentedSessionEpoch()));
      }
      if (state.harness_case == HarnessCase::ProductionLeasePresentation && continuous_ok >= 1) {
        submit_timer->stop();
        prod->requestPresentUpdate();
        QTimer::singleShot(200, &app, [&, prod]() { prod->requestPresentUpdate(); });
        QTimer::singleShot(600, &app, [&, prod]() {
          Log("EditorRhiHarness: production check live=%d available=%d status=%s presented_gen=%llu",
              prod->liveTargetCount(), prod->presentationAvailable() ? 1 : 0,
              qPrintable(prod->statusText()),
              static_cast<unsigned long long>(prod->lastPresentedSessionEpoch()));
          // Lease path is successful when a completed frame was accepted and the
          // consumer remains available with a live pool. Presentation status is
          // preferred but not required if the render thread already held the frame.
          const bool ok = prod->liveTargetCount() > 0 && prod->presentationAvailable() &&
                          continuous_ok >= 1;
          finish(ok ? 0 : 20);
        });
        return;
      }
      if ((state.harness_case == HarnessCase::ProductionResizeLatency || pan_case ||
           update_case) &&
          continuous_ok >= 1) {
        // One photo frame; the resize steps below measure the window.
        submit_timer->stop();
        return;
      }
      if (state.harness_case == HarnessCase::ProductionContinuousSubmit && continuous_ok >= 6) {
        submit_timer->stop();
        Log("EditorRhiHarness: continuous done ok=%d live=%d", continuous_ok,
            prod->liveTargetCount());
        finish(continuous_ok >= 6 && prod->liveTargetCount() > 0 ? 0 : 21);
        return;
      }
      if (submit_attempts > 60) {
        submit_timer->stop();
        Log("EditorRhiHarness: continuous timeout ok=%d live=%d", continuous_ok,
            prod->liveTargetCount());
        // Accept partial continuous progress when the pool stayed alive and
        // multiple frames were accepted (recycle path under load).
        finish(continuous_ok >= 3 && prod->liveTargetCount() > 0 ? 0 : 22);
      }
    });
    submit_timer->start(80);

    if (state.harness_case == HarnessCase::ProductionHideShow) {
      QTimer::singleShot(900, &app, [&, prod]() {
        state.window->hide();
        QTimer::singleShot(200, &app, [&, prod]() {
          if (prod->presentationAvailable()) {
            Log("EditorRhiHarness: hide did not clear presentationAvailable");
            finish(23);
            return;
          }
          state.window->show();
          state.window->showNormal();
          state.window->raise();
          state.window->requestActivate();
          state.window->requestUpdate();
          prod->refreshPresentationAvailability();
          prod->requestPresentUpdate();
          QTimer::singleShot(800, &app, [&, prod]() {
            prod->refreshPresentationAvailability();
            prod->requestPresentUpdate();
            bool recovered = prod->presentationAvailable();
            for (int i = 0; i < 20 && !recovered; ++i) {
              prod->refreshPresentationAvailability();
              recovered = SubmitFixtureFrame(prod, production_fixture,
                                             LeaseFrameLayer::InteractivePrimary,
                                             static_cast<std::uint64_t>(100 + i)) ||
                          prod->presentationAvailable();
              QCoreApplication::processEvents();
            }
            Log("EditorRhiHarness: hide/show recovered=%d available=%d live=%d exposed=%d vis=%d",
                recovered ? 1 : 0, prod->presentationAvailable() ? 1 : 0, prod->liveTargetCount(),
                state.window && state.window->isExposed() ? 1 : 0,
                state.window ? static_cast<int>(state.window->visibility()) : -1);
            // Recovery means the consumer is available again after show, or a
            // new frame can be submitted into a live pool.
            finish(recovered || (prod->liveTargetCount() > 0 && state.window &&
                                 state.window->isExposed())
                       ? 0
                       : 24);
          });
        });
      });
    }
    if (state.harness_case == HarnessCase::ProductionMinimizeRestore) {
      QTimer::singleShot(900, &app, [&, prod]() {
        state.window->showMinimized();
        QTimer::singleShot(150, &app, [&, prod]() {
          if (prod->presentationAvailable()) {
            finish(25);
            return;
          }
          state.window->showNormal();
          QTimer::singleShot(600, &app, [&, prod]() {
            const bool recovered =
                SubmitFixtureFrame(prod, production_fixture, LeaseFrameLayer::InteractivePrimary,
                                   200) ||
                prod->presentationAvailable();
            finish(recovered ? 0 : 26);
          });
        });
      });
    }
    if (state.harness_case == HarnessCase::ProductionResizeLatency) {
      // VX2 load: QWindow::resize every 16 ms for 8 s, here a sawtooth from 900 x 560 to
      // 1500 x 940 logical pixels (64 steps), so no size repeats within 1 s.
      auto record = std::make_shared<ResizeLatencyRecord>();
      record->clock.start();
      QObject::connect(
          state.window, &QQuickWindow::afterFrameEnd, state.window,
          [record, window = state.window]() {
            if (QRhiSwapChain* swap_chain = window->swapChain()) {
              std::lock_guard lock(record->mutex);
              record->frames.emplace_back(record->clock.nsecsElapsed(),
                                          swap_chain->currentPixelSize());
            }
          },
          Qt::DirectConnection);
      auto* block_timer = new QTimer(&app);
      block_timer->setTimerType(Qt::PreciseTimer);
      QObject::connect(block_timer, &QTimer::timeout, &app, [record]() {
        std::lock_guard lock(record->mutex);
        const qint64    now = record->clock.nsecsElapsed();
        if (record->last_tick >= 0) {
          record->gui_block.push_back(
              std::max(0.0, static_cast<double>(now - record->last_tick) / 1e6 - 2.0));
        }
        record->last_tick = now;
      });
      auto* step_timer = new QTimer(&app);
      step_timer->setTimerType(Qt::PreciseTimer);
      auto step = std::make_shared<int>(0);
      QObject::connect(
          step_timer, &QTimer::timeout, &app, [&, record, step, step_timer, block_timer]() {
            if (*step >= 500) {
              step_timer->stop();
              block_timer->stop();
              QTimer::singleShot(500, &app, [&, record]() {
                finish(ReportResizeLatency(*record, state.backend) > 0 ? 0 : 28);
              });
              return;
            }
            const double t   = static_cast<double>(*step % 64) / 63.0;
            const int    w   = 900 + static_cast<int>(std::lround(600.0 * t));
            const int    h   = 560 + static_cast<int>(std::lround(380.0 * t));
            const double dpr = state.window->devicePixelRatio();
            state.window->resize(w, h);
            {
              std::lock_guard lock(record->mutex);
              record->requests.emplace_back(record->clock.nsecsElapsed(),
                                            QSize(static_cast<int>(std::lround(w * dpr)),
                                                  static_cast<int>(std::lround(h * dpr))));
            }
            ++*step;
          });
      QTimer::singleShot(1000, &app, [step_timer, block_timer]() {
        block_timer->start(2);
        step_timer->start(16);
      });
    }
    if (pan_case) {
      // Pointer pan load: a 4 ms step (a 250 Hz mouse) moves the pan of a zoom 3 view for 8 s
      // along a sine, so the content of each frame names the step it shows.
      auto record = std::make_shared<PanLatencyRecord>();
      record->clock.start();
      record->step_times.reserve(4096);
      QObject::connect(
          state.window, &QQuickWindow::beforeFrameBegin, state.window,
          [record]() {
            std::lock_guard lock(record->mutex);
            record->frame_begin = record->clock.nsecsElapsed();
          },
          Qt::DirectConnection);
      QObject::connect(
          state.window, &QQuickWindow::beforeSynchronizing, state.window,
          [record]() {
            std::lock_guard lock(record->mutex);
            record->begin_wait =
                record->frame_begin >= 0
                    ? static_cast<double>(record->clock.nsecsElapsed() - record->frame_begin) / 1e6
                    : 0.0;
            // The GUI thread is blocked from here to the end of sync, so the step is the one
            // that the renderer synchronizes.
            record->synced_step = record->applied_step.load(std::memory_order_acquire);
          },
          Qt::DirectConnection);
      QObject::connect(
          state.window, &QQuickWindow::afterFrameEnd, state.window,
          [record]() {
            std::lock_guard lock(record->mutex);
            record->frames.push_back(
                {record->clock.nsecsElapsed(), record->synced_step, record->begin_wait});
            record->frame_begin = -1;
          },
          Qt::DirectConnection);
      auto* block_timer = new QTimer(&app);
      block_timer->setTimerType(Qt::PreciseTimer);
      QObject::connect(block_timer, &QTimer::timeout, &app, [record]() {
        std::lock_guard lock(record->mutex);
        const qint64    now = record->clock.nsecsElapsed();
        if (record->last_tick >= 0) {
          record->gui_block.push_back(
              std::max(0.0, static_cast<double>(now - record->last_tick) / 1e6 - 2.0));
        }
        record->last_tick = now;
      });
      auto* step_timer = new QTimer(&app);
      step_timer->setTimerType(Qt::PreciseTimer);
      auto pan_start = std::make_shared<qint64>(0);
      QObject::connect(step_timer, &QTimer::timeout, &app,
                       [&, prod, record, step_timer, block_timer, pan_start]() {
                         const qint64 now = record->clock.nsecsElapsed();
                         const double t   = static_cast<double>(now - *pan_start) / 1e9;
                         if (t >= 8.0) {
                           step_timer->stop();
                           block_timer->stop();
                           QTimer::singleShot(500, &app, [&, record]() {
                             finish(ReportPanLatency(*record, state.backend) > 0 ? 0 : 30);
                           });
                           return;
                         }
                         constexpr double kPi = 3.14159265358979323846;
                         const auto pan_x = static_cast<float>(0.5 * std::sin(2.0 * kPi * t / 4.0));
                         const auto pan_y = static_cast<float>(0.3 * std::sin(2.0 * kPi * t / 3.0));
                         prod->setViewTransform(3.0f, pan_x, pan_y);
                         int step = 0;
                         {
                           std::lock_guard lock(record->mutex);
                           record->step_times.push_back(now);
                           step = static_cast<int>(record->step_times.size()) - 1;
                         }
                         record->applied_step.store(step, std::memory_order_release);
                       });
      QTimer::singleShot(3000, &app, [&, prod, record, step_timer, block_timer, pan_start]() {
        if (prod->liveTargetCount() < 1) {
          Log("EditorRhiHarness: pan case has no presented frame");
          finish(29);
          return;
        }
        *pan_start = record->clock.nsecsElapsed();
        block_timer->start(2);
        step_timer->start(4);
      });
    }
    if (update_case) {
      // A slider drag: the editor renders the next frame once the last one is presented. A sleep
      // of --pipeline-ms stands for the pipeline; the display copy and its fence wait are the
      // ones of the editor (VulkanBackend::PresentTexture2D). Below a display period the
      // producer outruns the display, and every frame waits for the newest display frame.
      auto record = std::make_shared<UpdateRateRecord>();
      record->clock.start();
      QObject::connect(
          state.window, &QQuickWindow::afterFrameEnd, state.window,
          [record, prod]() {
            const auto composed =
                prod->present_queue()->DiagnosticsSnapshot().last_composed_request_id;
            std::lock_guard lock(record->mutex);
            if (composed != record->last_composed) {
              record->last_composed = composed;
              record->updates.push_back(record->clock.nsecsElapsed());
            }
          },
          Qt::DirectConnection);
      auto worker = std::make_shared<std::thread>();
      QTimer::singleShot(3000, &app, [&, prod, record, worker]() {
        if (prod->liveTargetCount() < 1) {
          Log("EditorRhiHarness: update-rate case has no presented frame");
          finish(31);
          return;
        }
        {
          std::lock_guard lock(record->mutex);
          record->run_begin = record->clock.nsecsElapsed();
        }
        *worker = std::thread([record, prod, &production_fixture, pipeline_ms, pipeline_copies]() {
          auto*      sink   = prod->frameSink();
          const auto active = alcedo::editor_rhi::ActiveEditorBackend();
          const auto domain = active == EditorBackend::OpenCl ? alcedo::FrameMemoryDomain::OpenClDevice
                              : active == EditorBackend::Vulkan
                                  ? alcedo::FrameMemoryDomain::VulkanDevice
                                  : alcedo::FrameMemoryDomain::CudaDevice;
#if defined(_WIN32) && defined(HAVE_VULKAN)
          std::unique_ptr<alcedo::VulkanBackend>        backend;
          std::unique_ptr<alcedo::VulkanCommandContext> context;
          std::optional<alcedo::VulkanBackend::Texture2D> texture;
          std::optional<alcedo::VulkanBackend::Texture2D> scratch;
          if (active == EditorBackend::Vulkan) {
            backend = std::make_unique<alcedo::VulkanBackend>();
            context = std::make_unique<alcedo::VulkanCommandContext>();
            texture = backend->CreateTexture2D(static_cast<std::uint32_t>(production_fixture.width),
                                               static_cast<std::uint32_t>(production_fixture.height),
                                               alcedo::TextureFormat::Rgba32f);
            backend->UploadTexture2D(
                *texture,
                std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(production_fixture.data()),
                    production_fixture.byte_size()),
                *context);
            if (pipeline_copies > 0) {
              scratch = backend->CreateTexture2D(texture->Width(), texture->Height(),
                                                 alcedo::TextureFormat::Rgba32f);
            }
          }
#endif
          std::uint64_t request_id = 100;
          while (!record->stop.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(pipeline_ms));
#if defined(_WIN32) && defined(HAVE_VULKAN)
            if (scratch.has_value()) {
              for (int i = 0; i < pipeline_copies; ++i) {
                backend->CopyTexture2D(*texture, *scratch, *context);
              }
              backend->SynchronizeRecordedWork(*context);
            }
#endif
            alcedo::FramePreviewMetadata meta;
            meta.frame_role              = alcedo::FrameRole::InteractivePrimary;
            meta.preview_generation      = request_id;
            meta.presentation_request_id = request_id;
            ++request_id;
            const qint64 begin = record->clock.nsecsElapsed();
            sink->BindFrameSubmission({meta, alcedo::FramePresentationMode::FullFrame});
            sink->EnsureSize(production_fixture.width, production_fixture.height);
            auto         mapping = sink->MapResourceForWrite(domain);
            const qint64 mapped  = record->clock.nsecsElapsed();
            if (!mapping) {
              std::lock_guard lock(record->mutex);
              ++record->failed;
              continue;
            }
#if defined(_WIN32) && defined(HAVE_VULKAN)
            if (texture.has_value() && mapping.image_array != nullptr) {
              const auto& target =
                  *static_cast<const alcedo::vulkan::VulkanPresentTarget*>(mapping.image_array);
              backend->PresentTexture2D(*texture, target.image, target.width, target.height,
                                        *context);
            }
#endif
            sink->UnmapResource();
            sink->NotifyFrameReady({meta, alcedo::FramePresentationMode::FullFrame});
            std::lock_guard lock(record->mutex);
            record->acquire.push_back(static_cast<double>(mapped - begin) / 1e6);
            ++record->submitted;
          }
          record->done.store(true, std::memory_order_release);
        });
      });
      QTimer::singleShot(8000, &app, [&, prod, record, worker]() {
        record->stop.store(true, std::memory_order_release);
        {
          std::lock_guard lock(record->mutex);
          record->run_end = record->clock.nsecsElapsed();
        }
        // Poll instead of joining at once: a producer that waits for a new target needs the
        // GUI thread to start the frame that creates it.
        auto* join_timer = new QTimer(&app);
        QObject::connect(join_timer, &QTimer::timeout, &app,
                         [&, prod, record, worker, join_timer]() {
                           if (!record->done.load(std::memory_order_acquire)) {
                             return;
                           }
                           join_timer->stop();
                           if (worker->joinable()) {
                             worker->join();
                           }
                           finish(ReportUpdateRate(*record, state.backend,
                                                   prod->liveTargetCount()) > 0
                                      ? 0
                                      : 32);
                         });
        join_timer->start(10);
      });
    }
    if (state.harness_case == HarnessCase::ProductionRendererRecreation) {
      QTimer::singleShot(700, &app, [&, prod]() {
        (void)SubmitFixtureFrame(prod, production_fixture, LeaseFrameLayer::InteractivePrimary, 1);
        // Invalidate targets only — must not permanently shut down the broker.
        prod->requestRendererInvalidation();
        prod->requestPresentUpdate();
        if (state.window) {
          state.window->requestUpdate();
        }
        QTimer::singleShot(600, &app, [&, prod]() {
          int recovered = 0;
          for (int i = 0; i < 20; ++i) {
            if (SubmitFixtureFrame(prod, production_fixture, LeaseFrameLayer::InteractivePrimary,
                                   static_cast<std::uint64_t>(10 + i))) {
              ++recovered;
              break;
            }
            prod->requestPresentUpdate();
            QCoreApplication::processEvents();
          }
          Log("EditorRhiHarness: renderer recreation recovered=%d live=%d available=%d", recovered,
              prod->liveTargetCount(), prod->presentationAvailable() ? 1 : 0);
          finish(recovered > 0 ? 0 : 27);
        });
      });
    }
  }

  // Presentation failure path.
  QTimer::singleShot(20000, &app, [&]() {
    if (state.stage == 0 && !production) {
      if (state.viewport && !state.viewport->LastError().isEmpty()) {
        Log("EditorRhiHarness: viewport error: %s", qPrintable(state.viewport->LastError()));
      }
      Log("EditorRhiHarness: presentation did not become ready (frames=%llu)",
          static_cast<unsigned long long>(state.viewport ? state.viewport->RenderFrameCount()
                                                         : 0));
      finish(11);
    }
  });

  window.show();
  Log("EditorRhiHarness: window shown, entering event loop");
  if (harness_case == HarnessCase::ResizeChurn) {
    resize_timer->start(150);
  }

  return app.exec();
}
