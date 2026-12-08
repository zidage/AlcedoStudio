//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Benchmark of the neural network layers (#1036, phase VK15): the GPU time of each convolution
// layer of one DemosaicNet tile in its product size on Vulkan. Not a ctest test: run it by hand on
// an idle GPU in a Release build.
//
// Times are the medians of kRepetitions dispatches after kWarmups dispatches, from Vulkan
// timestamp queries (NnStageProfiler). The values of the tensors are random: the benchmark
// measures time; VulkanNnLayersTest checks the values.
//
// Output: one line per layer and form ("vulkan" for the product dispatch, "vulkan_2layers" for
// the post layer as two dispatches), the tile sums, and, when ALCEDO_NN_BENCHMARK_JSON names a
// file, the same data as JSON.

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

  /// Times @p record kWarmups + kRepetitions times: one submission and one wait for each, so the
  /// time of each repetition is the time of one dispatch.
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
      // The post layer as two dispatches: the 3x3 C6 layer, then the 1x1 output layer.
      vulkan::nn::Conv3x3Dispatch c6{&vin, &vpost, Range(pw), pb.Address(), pb.Bytes(), 0, 0};
      vulkan::nn::Conv1x1Dispatch out3{&vpost, &vrgb, Range(ow), ob.Address(), ob.Bytes(), false};
      TimeVulkan(network, layer.name, "vulkan_2layers", [&] {
        vulkan::nn::RecordConv3x3C6Nhwc4(Backend(), Context(), c6);
        vulkan::nn::RecordConv1x1Out3Nhwc4(Backend(), Context(), out3);
      });
    }
  }

  auto Up(std::span<const float> host) -> DeviceFloats {
    return Upload(Backend(), Context(), host);
  }

  void Report() {
    std::map<std::string, std::map<std::string, double>> sums;  // network -> form -> ms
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

TEST_F(VulkanNnBenchmark, LayersOfOneTile) {
  const std::string only       = EnvValue("ALCEDO_NN_BENCHMARK_NETWORK");  // "bayer" or "xtrans"
  const std::string only_layer = EnvValue("ALCEDO_NN_BENCHMARK_LAYER");    // for example "trunk1"
  for (const bool xtrans : {false, true}) {
    const std::string network = xtrans ? "xtrans" : "bayer";
    if (!only.empty() && network != only) continue;
    for (const auto& layer : TileLayers(xtrans)) {
      if (!only_layer.empty() && layer.name != only_layer) continue;
      RunVulkan(network, layer);
    }
  }
  Report();
}

}  // namespace
}  // namespace alcedo
