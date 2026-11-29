//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Benchmark of the neural network layers (#1036, phase VK15): the GPU time of each convolution
// layer of one DemosaicNet tile in its product size on Vulkan, OpenCL, and CUDA on the same GPU.
// Not a ctest test: run it by hand on an idle GPU (a Release build, so the CUDA kernels have no
// -G). Each layer runs on the three backends one after the other, so a clock or temperature change
// reaches each backend the same way.
//
// Times are the medians of kRepetitions dispatches after kWarmups dispatches, from GPU timestamps:
// Vulkan timestamp queries (NnStageProfiler), OpenCL profiling events, CUDA events. The values of
// the tensors are random: the benchmark measures time; VulkanNnLayersTest checks the values.
//
// Output: one line per layer and backend, the tile sums, and, when ALCEDO_NN_BENCHMARK_JSON names
// a file, the same data as JSON.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>  // NOLINT: std::getenv
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "vulkan/nn/vulkan_nn_convolution.hpp"
#include "vulkan/nn/vulkan_nn_stage_profiler.hpp"
#include "vulkan_nn_test_support.hpp"
#include "vulkan_test_device.hpp"

#ifdef HAVE_OPENCL
#include "decoders/processor/operators/gpu/opencl_demosaicnet_programs.hpp"
#include "opencl/nn/convolution.hpp"
#include "opencl/nn/device_buffer.hpp"
#include "opencl/opencl_backend_program_registry.hpp"
#include "opencl/opencl_program_library.hpp"
#include "vulkan_opencl_comparison.hpp"
#endif

#ifdef ALCEDO_VULKAN_NN_BENCHMARK_CUDA
#include <cuda_runtime.h>

#include "cuda/nn/conv2d.hpp"
#include "cuda/nn/cutlass_conv2d.hpp"
#include "cuda/nn/demosaicnet_nhwc.hpp"
#include "cuda/nn/fused_post_output.hpp"
#include "cuda/nn/layout.hpp"
#include "cuda/nn/tensor.hpp"
#include "cuda/nn/workspace.hpp"
#endif

namespace alcedo {
namespace {

using namespace vulkan_nn_test;  // NOLINT(google-build-using-namespace)

/// The value of environment variable @p name; empty when it is not set.
auto EnvValue(const char* name) -> std::string {
#ifdef _WIN32
  char*       value  = nullptr;
  std::size_t length = 0;
  std::string result;
  if (_dupenv_s(&value, &length, name) == 0 && value != nullptr) result = value;
  std::free(value);
  return result;
#else
  const char* value = std::getenv(name);
  return value != nullptr ? std::string(value) : std::string();
#endif
}

constexpr int kWarmups     = 5;
constexpr int kRepetitions = 30;

enum class LayerKind { Trunk3x3, Residual1x1, PostOutput };

struct Layer {
  std::string name;
  LayerKind   kind  = LayerKind::Trunk3x3;
  int         size  = 0;  ///< input height and width
  int         in_c  = 0;
  int         out_c = 0;  ///< the post width for PostOutput
};

/// The convolution layers of one product tile: Bayer packs 1086 to 543 (C4), X-Trans packs 1048
/// to 524 (C12); the trunk shrinks 2 per layer; the post layer runs at twice the trunk end.
auto TileLayers(bool xtrans) -> std::vector<Layer> {
  const int          depth  = xtrans ? 4 : 8;
  const int          width  = xtrans ? 32 : 24;
  int                size   = xtrans ? 524 : 543;
  const int          pack_c = xtrans ? 12 : 4;
  std::vector<Layer> layers;
  for (int i = 0; i < depth; ++i) {
    layers.push_back(
        {"trunk" + std::to_string(i), LayerKind::Trunk3x3, size, i == 0 ? pack_c : width, width});
    size -= 2;
  }
  layers.push_back({"residual", LayerKind::Residual1x1, size, width, 12});
  layers.push_back({"post_output", LayerKind::PostOutput, size * 2, 6, width});
  return layers;
}

auto Median(std::vector<double> values) -> double {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  return values[values.size() / 2];
}

struct Result {
  std::string network;
  std::string layer;
  std::string backend;
  double      median_ms = 0.0;
  double      min_ms    = 0.0;
};

class VulkanNnBenchmark : public vulkan::test_support::VulkanContextTestBase {
 protected:
  void SetUp() override {
    VulkanContextTestBase::SetUp();
    auto options                    = vulkan::test_support::OptionsOfThisRun();
    options.enable_validation_layer = false;  // timing without the layer
    vulkan::VulkanContext::Create(options);
    backend_         = std::make_unique<VulkanBackend>();
    command_context_ = std::make_unique<VulkanCommandContext>();
  }
  void TearDown() override {
    command_context_.reset();
    backend_.reset();
    VulkanContextTestBase::TearDown();
  }

  auto Backend() -> VulkanBackend& { return *backend_; }
  auto Context() -> VulkanCommandContext& { return *command_context_; }

  /// Times @p record kWarmups + kRepetitions times: one submission and one wait for each, as the
  /// OpenCL and CUDA timings wait for each dispatch, so the time slices of another process on the
  /// GPU (Wallpaper Engine on this computer) reach the three backends the same way.
  void TimeVulkan(const std::string& network, const std::string& layer, const std::string& backend,
                  const std::function<void()>& record) {
    vulkan::nn::NnStageProfiler profiler(1);
    std::vector<double>         times;
    for (int r = 0; r < kWarmups + kRepetitions; ++r) {
      profiler.BeginSession(Backend(), Context());
      profiler.BeginStage("rep", Backend(), Context());
      record();
      profiler.EndStage(Backend(), Context());
      Backend().Wait(Context());
      profiler.Collect();
      if (r >= kWarmups) times.push_back(profiler.TotalDeviceMs());
    }
    Add(network, layer, backend, times);
  }

  void Add(const std::string& network, const std::string& layer, const std::string& backend,
           const std::vector<double>& times) {
    Result result{network, layer, backend, Median(times),
                  times.empty() ? 0.0 : *std::min_element(times.begin(), times.end())};
    std::printf("[bench] %-7s %-12s %-14s median %8.3f ms  min %8.3f ms\n", network.c_str(),
                layer.c_str(), backend.c_str(), result.median_ms, result.min_ms);
    results_.push_back(result);
  }

  void RunVulkan(const std::string& network, const Layer& layer) {
    if (layer.kind == LayerKind::Trunk3x3) {
      const int in_b  = vulkan::nn::ChannelBlocks(layer.in_c);
      const int out   = layer.size - 2;
      auto      input = Up(MakeHostNhwc4(1, layer.size, layer.size, layer.in_c, in_b, 1));
      auto      w     = Up(vulkan::nn::PackConv3x3Weights(
          MakeHostOihw(layer.out_c, layer.in_c, 3, 3, 2).data(), layer.out_c, layer.in_c));
      auto      b     = Up(MakeHostBias(layer.out_c, 3));
      auto      o     = Filled(Backend(), Context(),
                               std::size_t(out) * out * vulkan::nn::ChannelBlocks(layer.out_c) * 4, 0.0F);
      auto      vin   = View(input, 1, layer.size, layer.size, layer.in_c);
      auto      vout  = View(o, 1, out, out, layer.out_c);
      vulkan::nn::Conv3x3Dispatch d{&vin, &vout, Range(w), b.Address(), b.Bytes(), 0, 0};
      TimeVulkan(network, layer.name, "vulkan",
                 [&] { vulkan::nn::RecordConv3x3Nhwc4(Backend(), Context(), d); });
    } else if (layer.kind == LayerKind::Residual1x1) {
      const int in_b  = vulkan::nn::ChannelBlocks(layer.in_c);
      auto      input = Up(MakeHostNhwc4(1, layer.size, layer.size, layer.in_c, in_b, 1));
      auto      w     = Up(vulkan::nn::PackConv1x1Weights(
          MakeHostOihw(layer.out_c, layer.in_c, 1, 1, 2).data(), layer.out_c, layer.in_c));
      auto      b     = Up(MakeHostBias(layer.out_c, 3));
      auto      o     = Filled(
          Backend(), Context(),
          std::size_t(layer.size) * layer.size * vulkan::nn::ChannelBlocks(layer.out_c) * 4, 0.0F);
      auto                        vin  = View(input, 1, layer.size, layer.size, layer.in_c);
      auto                        vout = View(o, 1, layer.size, layer.size, layer.out_c);
      vulkan::nn::Conv1x1Dispatch d{&vin, &vout, Range(w), b.Address(), b.Bytes(), true};
      TimeVulkan(network, layer.name, "vulkan",
                 [&] { vulkan::nn::RecordConv1x1Nhwc4(Backend(), Context(), d); });
    } else {
      const int width = layer.out_c;
      const int out   = layer.size - 2;
      auto      input = Up(MakeHostNhwc4(1, layer.size, layer.size, 6, 2, 1));
      auto      pw =
          Up(vulkan::nn::PackConv3x3Weights(MakeHostOihw(width, 6, 3, 3, 2).data(), width, 6));
      auto pb = Up(MakeHostBias(width, 3));
      auto ow =
          Up(vulkan::nn::PackConv1x1Weights(MakeHostOihw(3, width, 1, 1, 4).data(), 3, width));
      auto ob    = Up(MakeHostBias(3, 5));
      auto post  = Filled(Backend(), Context(),
                          std::size_t(out) * out * vulkan::nn::ChannelBlocks(width) * 4, 0.0F);
      auto rgb   = Filled(Backend(), Context(), std::size_t(out) * out * 4, 0.0F);
      auto vin   = BlockedView(input, 1, layer.size, layer.size, 6, 2);
      auto vpost = View(post, 1, out, out, width);
      auto vrgb  = View(rgb, 1, out, out, 3);
      vulkan::nn::PostOutputDispatch fused;
      fused.input             = &vin;
      fused.output            = &vrgb;
      fused.post_channels     = width;
      fused.post_weights      = Range(pw);
      fused.post_bias         = pb.Address();
      fused.post_bias_bytes   = pb.Bytes();
      fused.output_weights    = Range(ow);
      fused.output_bias       = ob.Address();
      fused.output_bias_bytes = ob.Bytes();
      TimeVulkan(network, layer.name, "vulkan",
                 [&] { vulkan::nn::RecordPostOutputNhwc4(Backend(), Context(), fused); });
      // The two layers as OpenCL runs them.
      vulkan::nn::Conv3x3Dispatch c6{&vin, &vpost, Range(pw), pb.Address(), pb.Bytes(), 0, 0};
      vulkan::nn::Conv1x1Dispatch out3{&vpost, &vrgb, Range(ow), ob.Address(), ob.Bytes(), false};
      TimeVulkan(network, layer.name, "vulkan_2layers", [&] {
        vulkan::nn::RecordConv3x3C6Nhwc4(Backend(), Context(), c6);
        vulkan::nn::RecordConv1x1Out3Nhwc4(Backend(), Context(), out3);
      });
    }
  }

#ifdef HAVE_OPENCL
  static auto OpenClProgram(int blocks) -> cl_program {
    return OpenClProgramLibrary::Instance().GetProgram(
        blocks > 6 ? OpenCL::DemosaicNet::kConvXTransProgramName
                   : OpenCL::DemosaicNet::kConvBayerProgramName);
  }

  void RunOpenCl(const std::string& network, const Layer& layer) {
    namespace ocl = opencl::nn;
    auto&  ctx    = OpenClContext::Instance();
    cl_int err    = CL_SUCCESS;
#pragma warning(suppress : 4996)
    cl_command_queue queue =
        clCreateCommandQueue(ctx.Context(), ctx.Device(), CL_QUEUE_PROFILING_ENABLE, &err);
    ocl::CheckOpenCl(err, "clCreateCommandQueue");
    auto upload = [&](const std::vector<float>& host) {
      auto buffer = ocl::DeviceBuffer::Floats(host.size());
      buffer.UploadFloats(host, queue);
      return buffer;
    };
    auto time = [&](const std::string& backend, const std::function<void(cl_event*)>& enqueue,
                    int events_per_rep) {
      std::vector<double> times;
      for (int r = 0; r < kWarmups + kRepetitions; ++r) {
        double ms = 0.0;
        for (int e = 0; e < events_per_rep; ++e) {
          cl_event event = nullptr;
          enqueue(&event);
          ocl::WaitEvent(event);
          ms += static_cast<double>(ocl::EventDurationNs(event)) * 1e-6;
          clReleaseEvent(event);
        }
        if (r >= kWarmups) times.push_back(ms);
      }
      Add(network, layer.name, backend, times);
    };
    auto kernel_of = [](cl_program program, const char* name) {
      cl_int    e = CL_SUCCESS;
      cl_kernel k = clCreateKernel(program, name, &e);
      ocl::CheckOpenCl(e, "clCreateKernel");
      return k;
    };

    if (layer.kind == LayerKind::Trunk3x3) {
      const int in_b  = ocl::ChannelBlocks(layer.in_c);
      const int out   = layer.size - 2;
      auto      input = upload(MakeHostNhwc4(1, layer.size, layer.size, layer.in_c, in_b, 1));
      auto      w     = upload(ocl::PackOhwi4o4iFromOihw(
          MakeHostOihw(layer.out_c, layer.in_c, 3, 3, 2).data(), layer.out_c, layer.in_c, 3, 3));
      auto      b     = upload(MakeHostBias(layer.out_c, 3));
      auto      o =
          ocl::DeviceBuffer::Floats(std::size_t(out) * out * ocl::ChannelBlocks(layer.out_c) * 4);
      auto vin =
          ocl::Nhwc4TensorView::Contiguous(input.get(), 1, layer.size, layer.size, layer.in_c);
      auto      vout = ocl::Nhwc4TensorView::Contiguous(o.get(), 1, out, out, layer.out_c);
      cl_kernel k    = kernel_of(OpenClProgram(ocl::ChannelBlocks(layer.out_c)),
                                 OpenCL::DemosaicNet::kConv3x3KernelName);
      ocl::Conv3x3Dispatch d;
      d.kernel  = k;
      d.input   = &vin;
      d.output  = &vout;
      d.weights = w.get();
      d.bias    = b.get();
      time("opencl", [&](cl_event* e) { ocl::EnqueueConv3x3Nhwc4(d, queue, {e}); }, 1);
      clReleaseKernel(k);
    } else if (layer.kind == LayerKind::Residual1x1) {
      const int in_b  = ocl::ChannelBlocks(layer.in_c);
      auto      input = upload(MakeHostNhwc4(1, layer.size, layer.size, layer.in_c, in_b, 1));
      auto      w     = upload(ocl::PackOhwi4o4iFromOihw(
          MakeHostOihw(layer.out_c, layer.in_c, 1, 1, 2).data(), layer.out_c, layer.in_c, 1, 1));
      auto      b     = upload(MakeHostBias(layer.out_c, 3));
      auto      o     = ocl::DeviceBuffer::Floats(std::size_t(layer.size) * layer.size *
                                                  ocl::ChannelBlocks(layer.out_c) * 4);
      auto      vin =
          ocl::Nhwc4TensorView::Contiguous(input.get(), 1, layer.size, layer.size, layer.in_c);
      auto vout = ocl::Nhwc4TensorView::Contiguous(o.get(), 1, layer.size, layer.size, layer.out_c);
      cl_kernel k = kernel_of(OpenClProgram(in_b), OpenCL::DemosaicNet::kConv1x1KernelName);
      ocl::Conv1x1Dispatch d;
      d.kernel     = k;
      d.input      = &vin;
      d.output     = &vout;
      d.weights    = w.get();
      d.bias       = b.get();
      d.apply_relu = 1;
      time("opencl", [&](cl_event* e) { ocl::EnqueueConv1x1Nhwc4(d, queue, {e}); }, 1);
      clReleaseKernel(k);
    } else {
      const int width = layer.out_c;
      const int out   = layer.size - 2;
      const int wb    = ocl::ChannelBlocks(width);
      auto      input = upload(MakeHostNhwc4(1, layer.size, layer.size, 6, 2, 1));
      auto      pw =
          upload(ocl::PackOhwi4o4iFromOihw(MakeHostOihw(width, 6, 3, 3, 2).data(), width, 6, 3, 3));
      auto pb = upload(MakeHostBias(width, 3));
      auto ow =
          upload(ocl::PackOhwi4o4iFromOihw(MakeHostOihw(3, width, 1, 1, 4).data(), 3, width, 1, 1));
      auto ob   = upload(MakeHostBias(3, 5));
      auto post = ocl::DeviceBuffer::Floats(std::size_t(out) * out * wb * 4);
      auto rgb  = ocl::DeviceBuffer::Floats(std::size_t(out) * out * 4);
      auto vin =
          ocl::Nhwc4TensorView::ContiguousBlocked(input.get(), 1, layer.size, layer.size, 6, 2);
      auto       vpost   = ocl::Nhwc4TensorView::Contiguous(post.get(), 1, out, out, width);
      auto       vrgb    = ocl::Nhwc4TensorView::Contiguous(rgb.get(), 1, out, out, 3);
      cl_program program = OpenClProgram(wb);
      cl_kernel  k_post  = kernel_of(program, OpenCL::DemosaicNet::kConv3x3C6KernelName);
      cl_kernel  k_out   = kernel_of(program, OpenCL::DemosaicNet::kConv1x1Output3KernelName);
      ocl::Conv3x3Dispatch c6;
      c6.kernel  = k_post;
      c6.input   = &vin;
      c6.output  = &vpost;
      c6.weights = pw.get();
      c6.bias    = pb.get();
      ocl::Conv1x1Dispatch o3;
      o3.kernel     = k_out;
      o3.input      = &vpost;
      o3.output     = &vrgb;
      o3.weights    = ow.get();
      o3.bias       = ob.get();
      o3.apply_relu = 0;
      int step      = 0;
      time(
          "opencl",
          [&](cl_event* e) {
            if ((step++ % 2) == 0) {
              ocl::EnqueueConv3x3Nhwc4(c6, queue, {e});
            } else {
              ocl::EnqueueConv1x1Nhwc4(o3, queue, {e});
            }
          },
          2);
      clReleaseKernel(k_post);
      clReleaseKernel(k_out);
    }
    clReleaseCommandQueue(queue);
  }
#endif

#ifdef ALCEDO_VULKAN_NN_BENCHMARK_CUDA
  struct CudaFloats {
    float*      data  = nullptr;
    std::size_t count = 0;
    CudaFloats()      = default;
    explicit CudaFloats(std::size_t n) : count(n) {
      EXPECT_EQ(cudaMalloc(&data, n * sizeof(float)), cudaSuccess);
      cudaMemset(data, 0, n * sizeof(float));
    }
    explicit CudaFloats(const std::vector<float>& host) : CudaFloats(host.size()) {
      cudaMemcpy(data, host.data(), host.size() * sizeof(float), cudaMemcpyHostToDevice);
    }
    ~CudaFloats() {
      if (data != nullptr) cudaFree(data);
    }
    CudaFloats(const CudaFloats&)                    = delete;
    auto operator=(const CudaFloats&) -> CudaFloats& = delete;
  };

  void TimeCuda(const std::string& network, const Layer& layer,
                const std::function<void()>& launch) {
    cudaEvent_t start = nullptr;
    cudaEvent_t end   = nullptr;
    cudaEventCreate(&start);
    cudaEventCreate(&end);
    std::vector<double> times;
    for (int r = 0; r < kWarmups + kRepetitions; ++r) {
      cudaEventRecord(start, nullptr);
      launch();
      cudaEventRecord(end, nullptr);
      cudaEventSynchronize(end);
      float ms = 0.0F;
      cudaEventElapsedTime(&ms, start, end);
      if (r >= kWarmups) times.push_back(ms);
    }
    EXPECT_EQ(cudaGetLastError(), cudaSuccess) << layer.name;
    cudaEventDestroy(start);
    cudaEventDestroy(end);
    Add(network, layer.name, "cuda", times);
  }

  void RunCuda(const std::string& network, const Layer& layer, bool xtrans) {
    namespace cnn = cuda::nn;
    if (layer.kind == LayerKind::Trunk3x3 && layer.in_c != layer.out_c) {
      // The first trunk layer: NCHW direct conv, then the NCHW to NHWC unpack (product path).
      const int  out = layer.size - 2;
      CudaFloats input(MakeHostNhwc4(1, layer.size, layer.size, layer.in_c,
                                     vulkan::nn::ChannelBlocks(layer.in_c), 1));
      CudaFloats w(MakeHostOihw(layer.out_c, layer.in_c, 3, 3, 2));
      CudaFloats b(MakeHostBias(layer.out_c, 3));
      CudaFloats nchw(std::size_t(layer.out_c) * out * out);
      CudaFloats nhwc(std::size_t(layer.out_c) * out * out);
      auto       in_t =
          cnn::DeviceTensor::Contiguous(input.data, {1, layer.in_c, layer.size, layer.size});
      auto nchw_t = cnn::DeviceTensor::Contiguous(nchw.data, {1, layer.out_c, out, out});
      auto nhwc_t = cnn::DeviceTensor::Contiguous(nhwc.data, {1, out, out, layer.out_c});
      cnn::Conv2dParams p;
      p.in_channels  = layer.in_c;
      p.out_channels = layer.out_c;
      p.kH = p.kW = 3;
      p.weight    = w.data;
      p.bias      = b.data;
      TimeCuda(network, layer, [&] {
        cnn::Conv2dBiasRelu(in_t, nchw_t, p, nullptr, nullptr);
        cnn::UnpackNchwToHwc(nchw_t, nhwc_t, nullptr);
      });
    } else if (layer.kind == LayerKind::Trunk3x3) {
      const int          c    = layer.in_c;
      const int          out  = layer.size - 2;
      const auto         oihw = MakeHostOihw(c, c, 3, 3, 2);
      std::vector<float> packed(std::size_t(c) * 9 * c);
      if (xtrans) {
        cnn::TransformConv2d3x3WeightsCutlassKrsc(oihw.data(), c, packed.data());
      } else {
        cnn::TransformConv2d3x3WeightsNhwc(oihw.data(), c, c, packed.data());
      }
      CudaFloats input(
          MakeHostNhwc4(1, layer.size, layer.size, c, vulkan::nn::ChannelBlocks(c), 1));
      CudaFloats w(packed);
      CudaFloats b(MakeHostBias(c, 3));
      CudaFloats o(std::size_t(out) * out * c);
      TimeCuda(network, layer, [&] {
        if (xtrans) {
          cnn::Conv2d3x3NhwcCutlassBiasRelu(input.data, o.data, w.data, b.data, 1, layer.size,
                                            layer.size, c, nullptr);
        } else {
          cnn::Conv2d3x3NhwcBiasRelu(input.data, o.data, w.data, b.data, 1, layer.size, layer.size,
                                     c, nullptr);
        }
      });
    } else if (layer.kind == LayerKind::Residual1x1) {
      const int          c = layer.in_c;
      std::vector<float> packed(std::size_t(c) * 12);
      cnn::TransformDemosaicNetResidualWeightsNhwc(MakeHostOihw(12, c, 1, 1, 2).data(), c,
                                                   packed.data());
      CudaFloats input(
          MakeHostNhwc4(1, layer.size, layer.size, c, vulkan::nn::ChannelBlocks(c), 1));
      CudaFloats w(packed);
      CudaFloats b(MakeHostBias(12, 3));
      CudaFloats o(std::size_t(layer.size) * layer.size * 12);
      TimeCuda(network, layer, [&] {
        cnn::DemosaicNetResidual1x1Nhwc(input.data, o.data, w.data, b.data, 1, layer.size,
                                        layer.size, c, nullptr);
      });
    } else {
      const int          width = layer.out_c;
      const int          out   = layer.size - 2;
      std::vector<float> cio(std::size_t(width) * 3);
      cnn::PrepackOutputWeightsCio(MakeHostOihw(3, width, 1, 1, 4).data(), width, cio.data());
      CudaFloats cat(MakeHostNhwc4(1, layer.size, layer.size, 6, 2, 1));  // read as NHWC C6
      CudaFloats pw(MakeHostOihw(width, 6, 3, 3, 2));
      CudaFloats pb(MakeHostBias(width, 3));
      CudaFloats ow(cio);
      CudaFloats ob(MakeHostBias(3, 5));
      CudaFloats rgb(std::size_t(out) * out * 3);
      cnn::FusedPostOutputParams fp;
      fp.post_channels     = width;
      fp.post_weight       = pw.data;
      fp.post_bias         = pb.data;
      fp.output_weight_cio = ow.data;
      fp.output_bias       = ob.data;
      TimeCuda(network, layer, [&] {
        cnn::FusedPostOutputNhwcToHwc(cat.data, 1, layer.size, layer.size, rgb.data,
                                      std::size_t(out) * 3 * sizeof(float), out, out, fp, nullptr);
      });
    }
  }
#endif

  auto Up(std::span<const float> host) -> DeviceFloats {
    return Upload(Backend(), Context(), host);
  }

  void Report() {
    std::map<std::string, std::map<std::string, double>> sums;  // network -> backend -> ms
    for (const auto& r : results_) {
      if (r.backend == "vulkan_2layers") continue;
      sums[r.network][r.backend] += r.median_ms;
    }
    for (const auto& [network, backends] : sums) {
      for (const auto& [backend, ms] : backends) {
        std::printf("[bench] %-7s TILE SUM     %-14s %8.3f ms\n", network.c_str(), backend.c_str(),
                    ms);
      }
    }
    const std::string path = EnvValue("ALCEDO_NN_BENCHMARK_JSON");
    if (path.empty()) return;
    std::ostringstream json;
    json << "{\"device\":\"" << vulkan::VulkanContext::Instance().Capabilities().name
         << "\",\"warmups\":" << kWarmups << ",\"repetitions\":" << kRepetitions << ",\"layers\":[";
    for (std::size_t i = 0; i < results_.size(); ++i) {
      const auto& r = results_[i];
      json << (i == 0 ? "" : ",") << "{\"network\":\"" << r.network << "\",\"layer\":\"" << r.layer
           << "\",\"backend\":\"" << r.backend << "\",\"median_ms\":" << r.median_ms
           << ",\"min_ms\":" << r.min_ms << "}";
    }
    json << "]}";
    std::ofstream(path) << json.str();
  }

  std::vector<Result> results_;

 private:
  std::unique_ptr<VulkanBackend>        backend_;
  std::unique_ptr<VulkanCommandContext> command_context_;
};

/// True unless ALCEDO_NN_BENCHMARK_BACKENDS (for example "vulkan,cuda") leaves @p backend out.
auto Wanted(const char* backend) -> bool {
  const std::string list = EnvValue("ALCEDO_NN_BENCHMARK_BACKENDS");
  return list.empty() || list.find(backend) != std::string::npos;
}

TEST_F(VulkanNnBenchmark, LayersOfOneTile) {
#ifdef HAVE_OPENCL
  const auto reason = vulkan_opencl_comparison::PrepareOpenClOnTheVulkanDevice();
  const bool opencl = reason.empty();
  if (opencl) {
    RegisterOpenClBackendPrograms();
  } else {
    std::printf("[bench] no OpenCL: %s\n", reason.c_str());
  }
#endif
#ifdef ALCEDO_VULKAN_NN_BENCHMARK_CUDA
  int        cuda_devices = 0;
  const bool cuda         = cudaGetDeviceCount(&cuda_devices) == cudaSuccess && cuda_devices > 0 &&
                    vulkan::VulkanContext::Instance().Capabilities().vendor_id == 0x10DE;
#endif
  const std::string only       = EnvValue("ALCEDO_NN_BENCHMARK_NETWORK");  // "bayer" or "xtrans"
  const std::string only_layer = EnvValue("ALCEDO_NN_BENCHMARK_LAYER");    // for example "trunk1"
  for (const bool xtrans : {false, true}) {
    const std::string network = xtrans ? "xtrans" : "bayer";
    if (!only.empty() && network != only) continue;
    for (const auto& layer : TileLayers(xtrans)) {
      if (!only_layer.empty() && layer.name != only_layer) continue;
      if (Wanted("vulkan")) RunVulkan(network, layer);
#ifdef HAVE_OPENCL
      if (opencl && Wanted("opencl")) RunOpenCl(network, layer);
#endif
#ifdef ALCEDO_VULKAN_NN_BENCHMARK_CUDA
      if (cuda && Wanted("cuda")) RunCuda(network, layer, xtrans);
#endif
    }
  }
  Report();
}

}  // namespace
}  // namespace alcedo
