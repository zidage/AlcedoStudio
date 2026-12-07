//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The GPU time of the DRT dispatch alone on Vulkan for ALDRT, OpenDRT, and ACES 2.0
// (aldrt_display_transform_plan.md, phase AL1, speed target): `t(ALDRT) <= 1.05 t(OpenDRT)` for
// the median of the dispatches, for each image size and encoding.
//
// The scene image is linear AP1 with the wide-gamut sweep of the ALDRT tests: 20 stops of
// exposure along y, the hue circle along x, and in each band of columns a chroma from 0 to beyond
// the AP1 gamut. The DRT pass runs once (it packs the parameter block and records its dispatch);
// then the tool records each timed dispatch of `drt_display_scene_rgba32f` with the parameter
// slot and the images of the pass between two timestamps, in one recording, and reads the
// timestamps after the wait.
//
// Not a ctest test: a measurement tool for the Release build. Arguments:
//   [--repeat <n>] timed dispatches of each row (default 200)
//   [--warmup <n>] untimed dispatches before them (default 20)
//   [--sizes <w>x<h>,...] (default 2560x1707,3840x2560,6000x4000,8256x5504)
//   [--out <csv>]
// It prints one line for each row and method.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "edit/runtime/vulkan/vulkan_parameter_address.hpp"
#include "edit/runtime/vulkan/vulkan_pass_encoder.hpp"
#include "edit/runtime/vulkan/vulkan_drt_params.hpp"
#include "edit/runtime/vulkan/vulkan_scene_view.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_drt_kernels.hpp"

namespace alcedo {
namespace {

struct Options {
  int                                                repeat = 200;
  int                                                warmup = 20;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> sizes = {
      {2560, 1707}, {3840, 2560}, {6000, 4000}, {8256, 5504}};
  std::string out;
};

struct Encoding {
  const char*   name;
  DrtColorSpace space;
  DrtEotf       eotf;
  float         peak;
};

constexpr std::array<Encoding, 2> kEncodings = {{
    {"Rec.709 sRGB", DrtColorSpace::Rec709, DrtEotf::SrgbPiecewise, 100.0f},
    {"Rec.2020 ST 2084 1000", DrtColorSpace::Rec2020, DrtEotf::St2084, 1000.0f},
}};

struct Method {
  const char* name;
  DrtMethod   method;
};

constexpr std::array<Method, 3> kMethods = {{
    {"ALDRT", DrtMethod::Aldrt},
    {"OpenDRT", DrtMethod::OpenDrt},
    {"ACES 2.0", DrtMethod::Aces20},
}};

auto ParseOptions(int argc, char** argv) -> Options {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg   = argv[i];
    const auto        value = [&]() -> std::string {
      if (i + 1 >= argc) {
        throw std::invalid_argument(arg + " needs a value");
      }
      return argv[++i];
    };
    if (arg == "--repeat") {
      options.repeat = std::stoi(value());
    } else if (arg == "--warmup") {
      options.warmup = std::stoi(value());
    } else if (arg == "--out") {
      options.out = value();
    } else if (arg == "--sizes") {
      options.sizes.clear();
      std::string list = value();
      std::size_t start = 0;
      while (start < list.size()) {
        const auto end  = std::min(list.find(',', start), list.size());
        const auto item = list.substr(start, end - start);
        const auto x    = item.find('x');
        if (x == std::string::npos) {
          throw std::invalid_argument("--sizes needs <w>x<h>: " + item);
        }
        options.sizes.emplace_back(static_cast<std::uint32_t>(std::stoul(item.substr(0, x))),
                                   static_cast<std::uint32_t>(std::stoul(item.substr(x + 1))));
        start = end + 1;
      }
    } else {
      throw std::invalid_argument("unknown argument " + arg);
    }
  }
  if (options.repeat < 1 || options.warmup < 0) {
    throw std::invalid_argument("--repeat must be at least 1 and --warmup at least 0");
  }
  return options;
}

/// Linear AP1: 20 stops along y, the hue circle along x (36 hues), and 8 chromas from 0 to 2.5 in
/// bands of 8 columns, so that a warp of the GPU sees each kind of pixel.
auto MakeScenePlane(std::uint32_t width, std::uint32_t height) -> HostImagePlane {
  HostImagePlane plane;
  plane.extent       = {width, height};
  plane.stride_bytes = width * 16U;
  plane.format       = HostPixelFormat::F32Rgba;
  auto  storage      = std::shared_ptr<std::byte>(new std::byte[plane.ByteCount()],
                                                  [](std::byte* pointer) { delete[] pointer; });
  auto* pixels       = reinterpret_cast<float*>(storage.get());
  constexpr std::array<float, 8> kChromas = {0.0f, 0.1f, 0.25f, 0.5f, 0.9f, 1.2f, 1.6f, 2.5f};
  constexpr float                kThird   = 2.0943951f;
  for (std::uint32_t y = 0; y < height; ++y) {
    const float stop  = -12.0f + 20.0f * static_cast<float>(y) / static_cast<float>(height - 1);
    const float level = 0.18f * std::exp2(stop);
    for (std::uint32_t x = 0; x < width; ++x) {
      const float hue    = 6.2831853f * static_cast<float>(x % 288U) / 288.0f;
      const float chroma = kChromas[(x / 8U) % kChromas.size()];
      const auto  index  = (static_cast<std::size_t>(y) * width + x) * 4;
      pixels[index + 0]  = level * (1.0f + chroma * std::cos(hue));
      pixels[index + 1]  = level * (1.0f + chroma * std::cos(hue - kThird));
      pixels[index + 2]  = level * (1.0f + chroma * std::cos(hue + kThird));
      pixels[index + 3]  = 1.0f;
    }
  }
  plane.bytes = std::const_pointer_cast<const std::byte>(storage);
  return plane;
}

struct Timing {
  double median_ms = 0.0;
  double p10_ms    = 0.0;
  double p90_ms    = 0.0;
};

/// The DRT dispatch times of @p document on @p device for the scene @p plane.
auto MeasureRow(VulkanRenderDevice& device, const PipelineDocument& document,
                const PreparedRawInput& input, const HostImagePlane& plane, const Options& options)
    -> Timing {
  namespace kernels = vulkan::drt_kernels;
  const auto  plan     = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  const auto& extent   = plan.geometry.render_extent;
  if (extent.width != plane.extent.width || extent.height != plane.extent.height) {
    throw std::runtime_error("the render extent differs from the scene image");
  }
  const GraphValueId linear_id{NodeId{"benchmark.linear"}, PortId{"image"}};
  auto&              context   = vulkan::VulkanContext::Instance();
  const auto&        functions = context.PipelineDeviceFunctions();
  const VkDevice     handle    = context.PipelineQueue().device;
  const auto         count     = static_cast<std::uint32_t>(2 * (options.repeat + options.warmup));
  VkQueryPoolCreateInfo info{};
  info.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
  info.queryType  = VK_QUERY_TYPE_TIMESTAMP;
  info.queryCount = count;
  VkQueryPool pool = VK_NULL_HANDLE;
  if (functions.vkCreateQueryPool(handle, &info, nullptr, &pool) != VK_SUCCESS) {
    throw std::runtime_error("vkCreateQueryPool failed");
  }
  std::vector<std::uint64_t> ticks(count);
  device.BeginRender();
  try {
    auto& workspace = device.Workspace();
    auto& backend   = workspace.Device();
    workspace.PrepareResultValidity(plan, document, input);
    workspace.EnsureSceneWorkImages({extent.width, extent.height});
    auto& lease = workspace.AcquireImageForWrite(
        linear_id, {extent.width, extent.height, TextureFormat::Rgba32f});
    backend.UploadTexture2D(lease.Texture(), std::span(plane.bytes.get(), plane.ByteCount()),
                            device.CommandContext());
    const auto scene = FrameSceneBinding::CachedImage(linear_id);
    // The DRT pass: it packs the parameter block, acquires the display output, and dispatches.
    PassEncoder<VulkanBackend, GpuPassKind::Drt>::Encode(device, plan, input, document, scene);

    const auto source      = VulkanBindScene(device, scene);
    const auto destination = VulkanBindScene(device, FrameSceneBinding::DisplayImage(plan.display_output));
    kernels::DisplayPushConstants push;
    push.source      = source.buffer;
    push.destination = destination.buffer;
    push.parameters  = ParameterSlotAddress(
        workspace.Parameters(), ParameterSlotKey{document.Drt()->Id(), AdjustmentInstanceId{"drt.output"}},
        sizeof(VulkanDrtParamBlock), "DrtDisplayBenchmark");
    push.width  = extent.width;
    push.height = extent.height;
    const std::array<VulkanImageBinding, 2> images = {
        VulkanImageBinding{kernels::kSourceBinding, VulkanSceneImageBinding(backend, source)},
        VulkanImageBinding{kernels::kDestinationBinding,
                           VulkanSceneImageBinding(backend, destination)}};
    static const auto kKernel = kernels::DisplaySceneDescriptor();
    const auto        groups =
        WorkgroupsCovering(extent.width, extent.height, kernels::kGroupSize, kernels::kGroupSize);
    auto& command_context = device.CommandContext();
    functions.vkCmdResetQueryPool(backend.BeginCommand(command_context), pool, 0, count);
    for (std::uint32_t i = 0; i < count / 2; ++i) {
      functions.vkCmdWriteTimestamp2(backend.BeginCommand(command_context),
                                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, pool, 2 * i);
      RecordKernelDispatch(backend, command_context, kKernel, images, PushConstantBytes(push),
                           groups);
      functions.vkCmdWriteTimestamp2(backend.BeginCommand(command_context),
                                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, pool, 2 * i + 1);
    }
    device.EndRender();
    device.WaitIdle();
    device.PublishResults();
  } catch (...) {
    device.CancelRender();
    functions.vkDestroyQueryPool(handle, pool, nullptr);
    throw;
  }
  const VkResult read =
      functions.vkGetQueryPoolResults(handle, pool, 0, count, ticks.size() * sizeof(ticks[0]),
                                      ticks.data(), sizeof(ticks[0]),
                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
  functions.vkDestroyQueryPool(handle, pool, nullptr);
  if (read != VK_SUCCESS) {
    throw std::runtime_error("vkGetQueryPoolResults failed");
  }
  const double        period = context.Capabilities().limits.timestampPeriod;
  std::vector<double> ms;
  for (int i = options.warmup; i < options.warmup + options.repeat; ++i) {
    const auto index = static_cast<std::size_t>(i);
    ms.push_back(static_cast<double>(ticks[2 * index + 1] - ticks[2 * index]) * period * 1e-6);
  }
  std::sort(ms.begin(), ms.end());
  const auto at = [&ms](double q) { return ms[static_cast<std::size_t>(q * (ms.size() - 1))]; };
  return {ms.size() % 2 == 1 ? ms[ms.size() / 2]
                             : 0.5 * (ms[ms.size() / 2 - 1] + ms[ms.size() / 2]),
          at(0.1), at(0.9)};
}

auto Run(const Options& options) -> int {
  vulkan::VulkanInitializationOptions init;
  init.device_name_filter = vulkan::VulkanInitializationOptions::FromEnvironment().device_name_filter;
  vulkan::VulkanContext::Create(init);
  const auto& properties = vulkan::VulkanContext::Instance().Capabilities();
  std::printf("device: %s, driver %u, timestamp period %.3f ns\n", properties.name.c_str(),
              properties.driver_version, static_cast<double>(properties.limits.timestampPeriod));
  std::ofstream csv;
  if (!options.out.empty()) {
    csv.open(options.out);
    csv << "width,height,encoding,method,median_ms,p10_ms,p90_ms,ratio_to_opendrt\n";
  }
  bool all_pass = true;
  for (const auto& [width, height] : options.sizes) {
    const auto plane = MakeScenePlane(width, height);
    const auto input = RawInputLoader::FromDirectRgb(plane, gpu_dag_test::FullSensor(width, height));
    VulkanRenderDevice device;
    const auto         make_document = [](DrtMethod method, const Encoding& encoding) {
      auto document = CreateDefaultPipelineDocument();
      gpu_dag_test::EnsureTestCameraProfile(document);
      auto payload           = document.Drt()->Params().Params();
      payload.method         = method;
      payload.encoding_space = encoding.space;
      payload.limiting_space = encoding.space;
      payload.encoding_eotf  = encoding.eotf;
      payload.peak_luminance = encoding.peak;
      document.Drt()->Params().ReplaceParams(payload);
      return document;
    };
    // A discarded row first: the GPU clocks rise from idle during the first dispatches.
    (void)MeasureRow(device, make_document(DrtMethod::Aces20, kEncodings[0]), input, plane,
                     options);
    for (const auto& encoding : kEncodings) {
      std::array<Timing, kMethods.size()> timings{};
      for (std::size_t m = 0; m < kMethods.size(); ++m) {
        timings[m] = MeasureRow(device, make_document(kMethods[m].method, encoding), input, plane,
                                options);
      }
      const double opendrt = timings[1].median_ms;
      for (std::size_t m = 0; m < kMethods.size(); ++m) {
        const double ratio = timings[m].median_ms / opendrt;
        std::printf("%5ux%-5u %-22s %-9s median %8.3f ms  p10 %8.3f  p90 %8.3f  %.3f x OpenDRT\n",
                    width, height, encoding.name, kMethods[m].name, timings[m].median_ms,
                    timings[m].p10_ms, timings[m].p90_ms, ratio);
        if (csv.is_open()) {
          csv << width << ',' << height << ',' << encoding.name << ',' << kMethods[m].name << ','
              << timings[m].median_ms << ',' << timings[m].p10_ms << ',' << timings[m].p90_ms
              << ',' << ratio << '\n';
        }
      }
      const bool pass = timings[0].median_ms <= 1.05 * opendrt;
      all_pass        = all_pass && pass;
      std::printf("%5ux%-5u %-22s ALDRT target <= 1.05 x OpenDRT: %s\n", width, height,
                  encoding.name, pass ? "met" : "NOT MET");
      std::fflush(stdout);
    }
  }
  return all_pass ? 0 : 2;
}

}  // namespace
}  // namespace alcedo

auto main(int argc, char** argv) -> int {
  try {
    return alcedo::Run(alcedo::ParseOptions(argc, argv));
  } catch (const std::exception& error) {
    std::fprintf(stderr, "DrtDisplayBenchmark: %s\n", error.what());
    return 1;
  }
}
