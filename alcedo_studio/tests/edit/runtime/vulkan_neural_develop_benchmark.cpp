//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Benchmark of the neural Develop (#1036, phase VK16): the time of one full-resolution Develop
// with the Neural Engine demosaic of a Bayer RAW and an X-Trans RAW on Vulkan and on the other
// backends of the build on the same GPU (CUDA and OpenCL on Windows, Metal on macOS). Not a ctest
// test: run it by hand on an idle GPU in a Release build (the Debug CUDA kernels have -G).
//
// One repetition is one Develop on a device that lives for the run: BeginRender, the Develop pass
// (CFA upload, linearization, the tiles, the crop into develop.sensor_linear), EndRender, the wait,
// and the release of the neural tile workspace that PlanExecutor does after each Develop. The
// backends take turns in each repetition, so a clock or load change reaches each the same way.
// Times: the median of kRepetitions after kWarmups. Vulkan also prints its GPU time for each tile
// stage from timestamp queries (NnStageProfiler), summed over the tiles of one Develop.
//
// Output: one line per image and backend; with ALCEDO_NEURAL_BENCHMARK_JSON naming a file, the
// same data as JSON.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>  // NOLINT: std::getenv
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/vulkan/vulkan_develop_pass.hpp"
#include "vulkan/nn/vulkan_nn_stage_profiler.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan_reference_backend_support.hpp"
#include "vulkan_workspace_test_support.hpp"

#if defined(ALCEDO_VULKAN_NEURAL_CUDA_REFERENCE)
#include <cuda_runtime_api.h>

#include "edit/runtime/cuda/cuda_develop_pass.hpp"
#include "edit/runtime/cuda/cuda_render_device.hpp"
#endif

namespace alcedo {
namespace {

using namespace vulkan_reference;  // NOLINT(google-build-using-namespace)
namespace fs               = std::filesystem;

constexpr int kWarmups     = 3;
constexpr int kRepetitions = 15;

auto          EnvValue(const char* name) -> std::string {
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

auto LoadEncoded(const fs::path& path) -> std::shared_ptr<const PreparedRawInput> {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return nullptr;
  }
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::byte>  bytes(chars.size());
  std::memcpy(bytes.data(), chars.data(), chars.size());
  return std::make_shared<const PreparedRawInput>(
      RawInputLoader::LoadEncoded(std::span<const std::byte>(bytes), DecodeRes::FULL));
}

auto MakeNeuralDocument() -> PipelineDocument {
  auto document           = CreateDefaultPipelineDocument();
  auto payload            = document.Develop()->Params().Params();
  payload.demosaic_method = "neural_engine";
  document.Develop()->Params().ReplaceParams(std::move(payload));
  return document;
}

auto Median(std::vector<double> values) -> double {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  return values[values.size() / 2];
}

/// One backend of the run: a device that lives for the run and its Develop function.
struct Contender {
  std::string                            name;
  /// One repetition; returns the ms of the Develop call, EndRender, the wait, and the release.
  std::function<std::array<double, 4>()> develop;
  std::vector<double>                    ms;
  std::array<std::vector<double>, 4>     part_ms;
};

template <class Device, class Execute>
auto MakeContender(const char* name, std::shared_ptr<Device> device, const ExecutionPlan& plan,
                   const PreparedRawInput& input, const PipelineDocument& document, Execute execute)
    -> Contender {
  Contender c;
  c.name    = name;
  c.develop = [device, &plan, &input, &document, execute]() {
    using Clock   = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point a, Clock::time_point b) {
      return std::chrono::duration<double, std::milli>(b - a).count();
    };
    device->BeginRender();
    const auto t0 = Clock::now();
    execute(*device, plan, input, document);
    const auto t1 = Clock::now();
    device->EndRender();
    const auto t2 = Clock::now();
    device->WaitIdle();
    const auto t3 = Clock::now();
    device->ReleaseNeuralDemosaicWorkspace();
    const auto t4 = Clock::now();
    return std::array<double, 4>{ms(t0, t1), ms(t1, t2), ms(t2, t3), ms(t3, t4)};
  };
  return c;
}

struct ImageResult {
  std::string                   image;
  std::uint32_t                 width  = 0;
  std::uint32_t                 height = 0;
  std::map<std::string, double> median_ms;
  std::map<std::string, double> vulkan_stage_ms;
};

/// The context of the product: no validation layer, which adds host time to each command.
class VulkanNeuralDevelopBenchmark : public vulkan::test_support::VulkanContextTestBase {
 protected:
  void SetUp() override {
    VulkanContextTestBase::SetUp();
    auto options                    = vulkan::test_support::OptionsOfThisRun();
    options.enable_validation_layer = false;
    vulkan::VulkanContext::Create(options);
  }

  static auto Results() -> std::vector<ImageResult>& {
    static std::vector<ImageResult> results;
    return results;
  }

  void Run(const char* label, const char* relative) {
    const auto input = LoadEncoded(fs::path(TEST_IMG_PATH) / relative);
    ASSERT_NE(input, nullptr) << relative;
    const auto document = MakeNeuralDocument();
    const auto plan     = GraphCompiler::Compile(document, input->CompileSource(), RenderRequest{});

    std::vector<Contender> contenders;
    contenders.push_back(MakeContender("Vulkan", std::make_shared<VulkanRenderDevice>(), plan,
                                       *input, document, ExecuteVulkanDevelop));
#if defined(ALCEDO_VULKAN_NEURAL_CUDA_REFERENCE)
    int cuda_devices = 0;
    if (::cudaGetDeviceCount(&cuda_devices) == cudaSuccess && cuda_devices > 0 &&
        vulkan::VulkanContext::Instance().Capabilities().vendor_id == 0x10DE) {
      contenders.push_back(MakeContender("CUDA", std::make_shared<CudaRenderDevice>(), plan, *input,
                                         document, ExecuteCudaDevelop));
    }
#endif
    if (PrepareReferenceBackend().empty()) {
      contenders.push_back(MakeContender(kReferenceBackend,
                                         std::make_shared<ReferenceRenderDevice>(), plan, *input,
                                         document, ExecuteReferenceDevelop));
    }

    for (int i = 0; i < kWarmups + kRepetitions; ++i) {
      for (auto& c : contenders) {
        const auto start = std::chrono::steady_clock::now();
        const auto parts = c.develop();
        const auto end   = std::chrono::steady_clock::now();
        if (i >= kWarmups) {
          c.ms.push_back(std::chrono::duration<double, std::milli>(end - start).count());
          for (std::size_t k = 0; k < parts.size(); ++k) c.part_ms[k].push_back(parts[k]);
        }
      }
    }

    ImageResult result;
    result.image  = label;
    result.width  = plan.source.develop_output_extent.width;
    result.height = plan.source.develop_output_extent.height;
    for (const auto& c : contenders) {
      result.median_ms[c.name] = Median(c.ms);
      std::printf(
          "bench %-8s %-7s %ux%u: median %.2f ms (min %.2f, max %.2f); Develop call %.2f, "
          "EndRender %.2f, wait %.2f, release %.2f ms\n",
          label, c.name.c_str(), result.width, result.height, Median(c.ms),
          *std::min_element(c.ms.begin(), c.ms.end()), *std::max_element(c.ms.begin(), c.ms.end()),
          Median(c.part_ms[0]), Median(c.part_ms[1]), Median(c.part_ms[2]), Median(c.part_ms[3]));
    }

    // The GPU time of the Vulkan tile stages of one Develop.
    VulkanRenderDevice          device;
    vulkan::nn::NnStageProfiler profiler;
    device.BeginRender();
    {
      vulkan::nn::NnStageProfilerScope scope(&profiler);
      profiler.BeginSession(device.Workspace().Device(), device.CommandContext());
      ExecuteVulkanDevelop(device, plan, *input, document);
    }
    device.EndRender();
    device.WaitIdle();
    profiler.Collect();
    for (const auto& timing : profiler.Timings()) {
      result.vulkan_stage_ms[timing.name] += timing.device_ms;
    }
    // The GPU time of the whole Develop: an outer stage of a profiler that is not the active one,
    // so the tile stages record nothing. Median of kRepetitions after kWarmups.
    {
      VulkanRenderDevice  whole_device;
      std::vector<double> whole_ms;
      for (int i = 0; i < kWarmups + kRepetitions; ++i) {
        vulkan::nn::NnStageProfiler whole;
        whole_device.BeginRender();
        auto& backend = whole_device.Workspace().Device();
        whole.BeginSession(backend, whole_device.CommandContext());
        whole.BeginStage("develop", backend, whole_device.CommandContext());
        ExecuteVulkanDevelop(whole_device, plan, *input, document);
        whole.EndStage(backend, whole_device.CommandContext());
        whole_device.EndRender();
        whole_device.WaitIdle();
        whole_device.ReleaseNeuralDemosaicWorkspace();
        whole.Collect();
        if (i >= kWarmups) whole_ms.push_back(whole.TotalDeviceMs());
      }
      result.vulkan_stage_ms["whole_develop_gpu"] = Median(whole_ms);
    }
    for (const auto& [stage, ms] : result.vulkan_stage_ms) {
      std::printf("bench %-8s Vulkan stage %-16s %.2f ms\n", label, stage.c_str(), ms);
    }
    Results().push_back(result);
  }

  static void TearDownTestSuite() {
    const auto path = EnvValue("ALCEDO_NEURAL_BENCHMARK_JSON");
    if (path.empty()) return;
    std::ostringstream json;
    json << "{\"device\":\"" << vulkan::VulkanContext::Instance().Capabilities().name
         << "\",\"warmups\":" << kWarmups << ",\"repetitions\":" << kRepetitions << ",\"images\":[";
    bool first = true;
    for (const auto& r : Results()) {
      json << (first ? "" : ",") << "{\"image\":\"" << r.image << "\",\"width\":" << r.width
           << ",\"height\":" << r.height << ",\"median_ms\":{";
      bool f2 = true;
      for (const auto& [name, ms] : r.median_ms) {
        json << (f2 ? "" : ",") << "\"" << name << "\":" << ms;
        f2 = false;
      }
      json << "},\"vulkan_stage_ms\":{";
      f2 = true;
      for (const auto& [name, ms] : r.vulkan_stage_ms) {
        json << (f2 ? "" : ",") << "\"" << name << "\":" << ms;
        f2 = false;
      }
      json << "}}";
      first = false;
    }
    json << "]}\n";
    std::ofstream(path) << json.str();
  }
};

TEST_F(VulkanNeuralDevelopBenchmark, BayerNef) { Run("Bayer", "raw/street/_DSC0155.NEF"); }

TEST_F(VulkanNeuralDevelopBenchmark, XTransRaf) { Run("X-Trans", "raw/xtrans_edge/DSCF0019.RAF"); }

}  // namespace
}  // namespace alcedo
