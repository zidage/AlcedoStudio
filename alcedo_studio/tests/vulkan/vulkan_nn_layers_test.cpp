//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The neural network layers of the Vulkan backend (#1036, phase VK15): the checks of the OpenCL
// layer tests (opencl_nn_primitives_test.cpp) against the CPU reference in their tolerance, the
// fused post layer against its two layers, the recording rules, the workspace, the activation
// slots, the stage profiler, and, when the build has OpenCL, the product tile shapes against the
// OpenCL layers on the same GPU (decision B9).

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "vulkan/nn/vulkan_nn_convolution.hpp"
#include "vulkan/nn/vulkan_nn_stage_profiler.hpp"
#include "vulkan/nn/vulkan_nn_workspace.hpp"
#include "vulkan/vulkan_api_counters.hpp"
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

namespace alcedo {
namespace {

using namespace vulkan_nn_test;  // NOLINT(google-build-using-namespace)

class VulkanNnLayersTest : public vulkan::test_support::VulkanContextTestBase {
 protected:
  void SetUp() override {
    VulkanContextTestBase::SetUp();
    vulkan::VulkanContext::Create(vulkan::test_support::OptionsOfThisRun());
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

  auto Up(std::span<const float> host) -> DeviceFloats {
    return Upload(Backend(), Context(), host);
  }
  auto Down(const DeviceFloats& buffer, std::size_t floats) -> std::vector<float> {
    return Download(Backend(), Context(), buffer, floats);
  }

  /// Runs one 3x3 layer on the GPU and returns the output tensor.
  auto RunConv3x3(const std::vector<float>& input, int in_blocks, const std::vector<float>& oihw,
                  const std::vector<float>* bias, int in_h, int in_w, int pad, int in_c, int out_c,
                  bool c6 = false) -> std::vector<float> {
    const int    out_h  = in_h + 2 * pad - 2;
    const int    out_w  = in_w + 2 * pad - 2;
    const auto   packed = nn::PackConv3x3Weights(oihw.data(), out_c, in_c);
    auto         in_buf = Up(input);
    auto         w_buf  = Up(packed);
    DeviceFloats b_buf;
    if (bias != nullptr) b_buf = Up(*bias);
    const std::size_t out_floats =
        static_cast<std::size_t>(out_h) * out_w * nn::ChannelBlocks(out_c) * 4;
    auto                out_buf  = Filled(Backend(), Context(), out_floats, -7.0F);
    auto                in_view  = BlockedView(in_buf, 1, in_h, in_w, in_c, in_blocks);
    auto                out_view = View(out_buf, 1, out_h, out_w, out_c);
    nn::Conv3x3Dispatch d;
    d.input      = &in_view;
    d.output     = &out_view;
    d.weights    = Range(w_buf);
    d.bias       = bias != nullptr ? b_buf.Address() : 0;
    d.bias_bytes = bias != nullptr ? b_buf.Bytes() : 0;
    d.pad_h      = pad;
    d.pad_w      = pad;
    if (c6) {
      nn::RecordConv3x3C6Nhwc4(Backend(), Context(), d);
    } else {
      nn::RecordConv3x3Nhwc4(Backend(), Context(), d);
    }
    return Down(out_buf, out_floats);
  }

  auto RunConv1x1(const std::vector<float>& input, int in_blocks, const std::vector<float>& oihw,
                  const std::vector<float>& bias, int h, int w, int in_c, int out_c, bool relu,
                  bool out3) -> std::vector<float> {
    const auto          packed     = nn::PackConv1x1Weights(oihw.data(), out_c, in_c);
    auto                in_buf     = Up(input);
    auto                w_buf      = Up(packed);
    auto                b_buf      = Up(bias);
    const std::size_t   out_floats = static_cast<std::size_t>(h) * w * nn::ChannelBlocks(out_c) * 4;
    auto                out_buf    = Filled(Backend(), Context(), out_floats, -7.0F);
    auto                in_view    = BlockedView(in_buf, 1, h, w, in_c, in_blocks);
    auto                out_view   = View(out_buf, 1, h, w, out_c);
    nn::Conv1x1Dispatch d;
    d.input      = &in_view;
    d.output     = &out_view;
    d.weights    = Range(w_buf);
    d.bias       = b_buf.Address();
    d.bias_bytes = b_buf.Bytes();
    d.apply_relu = relu;
    if (out3) {
      nn::RecordConv1x1Out3Nhwc4(Backend(), Context(), d);
    } else {
      nn::RecordConv1x1Nhwc4(Backend(), Context(), d);
    }
    return Down(out_buf, out_floats);
  }

  /// The fused post 3x3 and output 1x1 on the GPU.
  auto RunPostOutput(const std::vector<float>& input, const std::vector<float>& post_w,
                     const std::vector<float>& post_b, const std::vector<float>& out_w,
                     const std::vector<float>& out_b, int h, int w, int width, bool relu)
      -> std::vector<float> {
    const int              out_h       = h - 2;
    const int              out_w_size  = w - 2;
    const auto             post_packed = nn::PackConv3x3Weights(post_w.data(), width, 6);
    const auto             out_packed  = nn::PackConv1x1Weights(out_w.data(), 3, width);
    auto                   in_buf      = Up(input);
    auto                   pw          = Up(post_packed);
    auto                   pb          = Up(post_b);
    auto                   ow          = Up(out_packed);
    auto                   ob          = Up(out_b);
    const std::size_t      out_floats  = static_cast<std::size_t>(out_h) * out_w_size * 4;
    auto                   out_buf     = Filled(Backend(), Context(), out_floats, -7.0F);
    auto                   in_view     = BlockedView(in_buf, 1, h, w, 6, 2);
    auto                   out_view    = View(out_buf, 1, out_h, out_w_size, 3);
    nn::PostOutputDispatch d;
    d.input             = &in_view;
    d.output            = &out_view;
    d.post_channels     = width;
    d.post_weights      = Range(pw);
    d.post_bias         = pb.Address();
    d.post_bias_bytes   = pb.Bytes();
    d.output_weights    = Range(ow);
    d.output_bias       = ob.Address();
    d.output_bias_bytes = ob.Bytes();
    d.apply_output_relu = relu;
    nn::RecordPostOutputNhwc4(Backend(), Context(), d);
    return Down(out_buf, out_floats);
  }

 private:
  std::unique_ptr<VulkanBackend>        backend_;
  std::unique_ptr<VulkanCommandContext> command_context_;
};

void ExpectWithinTolerance(const std::vector<float>& expected, const std::vector<float>& actual,
                           const std::string& label) {
  ASSERT_EQ(expected.size(), actual.size()) << label;
  const auto diff = ComputeMaxAbsDiff(expected, actual);
  EXPECT_LE(diff.max_diff, kAbsTolerance)
      << label << " max_abs=" << diff.max_diff << " idx=" << diff.index
      << " expected=" << diff.expected << " actual=" << diff.actual;
}

// ---- Weight packing ----------------------------------------------------------------------------

TEST(VulkanNnWeightPackTest, Conv3x3PackZeroFillsPaddingAndKeepsEachWeight) {
  constexpr int out_c  = 9;  // 3 blocks, kernel blocks 6
  constexpr int in_c   = 6;  // 2 blocks
  const auto    oihw   = MakeHostOihw(out_c, in_c, 3, 3, 7);
  const auto    packed = nn::PackConv3x3Weights(oihw.data(), out_c, in_c);
  ASSERT_EQ(nn::Conv3x3KernelOutBlocks(out_c), 6);
  ASSERT_EQ(packed.size(), nn::Conv3x3WeightFloatCount(out_c, in_c));
  ASSERT_EQ(packed.size(), std::size_t{2} * 9 * 6 * 16);
  std::size_t nonzero = 0;
  for (int ib = 0; ib < 2; ++ib) {
    for (int k = 0; k < 9; ++k) {
      for (int ob = 0; ob < 6; ++ob) {
        for (int il = 0; il < 4; ++il) {
          for (int ol = 0; ol < 4; ++ol) {
            const int   oc  = ob * 4 + ol;
            const int   ic  = ib * 4 + il;
            const float got = packed[((((ib * 9) + k) * 6 + ob) * 4 + il) * 4 + ol];
            if (oc < out_c && ic < in_c) {
              EXPECT_EQ(got, oihw[(static_cast<std::size_t>(oc) * in_c + ic) * 9 + k]);
              ++nonzero;
            } else {
              EXPECT_EQ(got, 0.0F) << "padded weight oc=" << oc << " ic=" << ic;
            }
          }
        }
      }
    }
  }
  EXPECT_EQ(nonzero, static_cast<std::size_t>(out_c) * in_c * 9);
  EXPECT_EQ(nn::Conv3x3KernelOutBlocks(25), 8);
  EXPECT_THROW((void)nn::Conv3x3KernelOutBlocks(33), std::invalid_argument);
}

TEST(VulkanNnWeightPackTest, Conv1x1PackZeroFillsPaddingAndKeepsEachWeight) {
  constexpr int out_c  = 3;
  constexpr int in_c   = 6;
  const auto    oihw   = MakeHostOihw(out_c, in_c, 1, 1, 8);
  const auto    packed = nn::PackConv1x1Weights(oihw.data(), out_c, in_c);
  ASSERT_EQ(packed.size(), std::size_t{2} * 1 * 16);
  for (int ib = 0; ib < 2; ++ib) {
    for (int il = 0; il < 4; ++il) {
      for (int ol = 0; ol < 4; ++ol) {
        const int   ic  = ib * 4 + il;
        const float got = packed[(ib * 4 + il) * 4 + ol];
        if (ol < out_c && ic < in_c) {
          EXPECT_EQ(got, oihw[static_cast<std::size_t>(ol) * in_c + ic]);
        } else {
          EXPECT_EQ(got, 0.0F);
        }
      }
    }
  }
}

// ---- Convolution against the CPU reference -----------------------------------------------------

TEST_F(VulkanNnLayersTest, Conv3x3ProductionShapesMatchCpuReferenceWithin1eMinus4) {
  struct Size {
    int h, w, pad;
  };
  // Small sizes as the OpenCL test, and a size across several 64 x 8 workgroup tiles.
  constexpr Size kSizes[] = {{11, 13, 0}, {7, 9, 1}, {21, 70, 0}};
  for (const auto& shape : kProduct3x3Shapes) {
    for (const auto& size : kSizes) {
      const int  in_b     = nn::ChannelBlocks(shape.in_c);
      const auto input    = MakeHostNhwc4(1, size.h, size.w, shape.in_c, in_b, 100 + shape.in_c);
      const auto w        = MakeHostOihw(shape.out_c, shape.in_c, 3, 3, 200 + shape.out_c);
      const auto b        = MakeHostBias(shape.out_c, 300 + shape.out_c);
      const auto expected = CpuConv3x3Nhwc4(input, w, b.data(), 1, size.h, size.w, size.pad,
                                            shape.in_c, shape.out_c, in_b, true);
      const auto actual =
          RunConv3x3(input, in_b, w, &b, size.h, size.w, size.pad, shape.in_c, shape.out_c);
      ExpectWithinTolerance(expected, actual,
                            std::string(shape.label) + " " + std::to_string(size.h) + "x" +
                                std::to_string(size.w) + " pad " + std::to_string(size.pad));
    }
  }
}

TEST_F(VulkanNnLayersTest, Conv3x3BiasThenReluAndFewOutputChannels) {
  constexpr int in_c  = 4;
  constexpr int out_c = 4;  // one block on the 6-block kernel
  auto          input = MakeHostNhwc4(1, 5, 5, in_c, 1, 42);
  for (float& v : input) {
    v = v > 0.0F ? -v : v;
  }
  const auto               w = MakeHostOihw(out_c, in_c, 3, 3, 43);
  const std::vector<float> b(out_c, 2.0F);
  const auto expected = CpuConv3x3Nhwc4(input, w, b.data(), 1, 5, 5, 0, in_c, out_c, 1, true);
  ExpectWithinTolerance(expected, RunConv3x3(input, 1, w, &b, 5, 5, 0, in_c, out_c), "bias relu");
  // Without a bias buffer.
  const auto no_bias = CpuConv3x3Nhwc4(input, w, nullptr, 1, 5, 5, 0, in_c, out_c, 1, true);
  ExpectWithinTolerance(no_bias, RunConv3x3(input, 1, w, nullptr, 5, 5, 0, in_c, out_c), "no bias");
}

TEST_F(VulkanNnLayersTest, Conv3x3PostC6IgnoresThePaddedInputLanes) {
  for (const int out_c : {24, 32}) {
    constexpr int h     = 19;
    constexpr int w     = 67;
    auto          input = MakeHostNhwc4(1, h, w, 6, 2, 61);
    PoisonPaddedLanes(input, 1, h, w, 6, 2, 999.0F);
    const auto weights = MakeHostOihw(out_c, 6, 3, 3, 62);
    const auto bias    = MakeHostBias(out_c, 63);
    const auto expected =
        CpuConv3x3Nhwc4(input, weights, bias.data(), 1, h, w, 0, 6, out_c, 2, true);
    ExpectWithinTolerance(expected, RunConv3x3(input, 2, weights, &bias, h, w, 0, 6, out_c, true),
                          "post c6 to " + std::to_string(out_c));
  }
}

TEST_F(VulkanNnLayersTest, Conv1x1ProductionShapesMatchCpuReferenceAndIgnorePaddedChannels) {
  for (const auto& shape : kProduct1x1Shapes) {
    for (const bool relu : {true, false}) {
      const int     in_b  = shape.in_c == 6 ? 2 : nn::ChannelBlocks(shape.in_c);
      constexpr int h     = 8;
      constexpr int w     = 21;
      auto          input = MakeHostNhwc4(1, h, w, shape.in_c, in_b, 50 + shape.in_c);
      PoisonPaddedLanes(input, 1, h, w, shape.in_c, in_b, 999.0F);
      const auto weights  = MakeHostOihw(shape.out_c, shape.in_c, 1, 1, 60 + shape.out_c);
      const auto bias     = MakeHostBias(shape.out_c, 70 + shape.out_c);
      const auto expected = CpuConv1x1Nhwc4(input, weights, bias.data(), 1, h, w, shape.in_c,
                                            shape.out_c, in_b, relu);
      ExpectWithinTolerance(
          expected,
          RunConv1x1(input, in_b, weights, bias, h, w, shape.in_c, shape.out_c, relu, false),
          std::string(shape.label) + (relu ? " relu" : " linear"));
    }
  }
}

TEST_F(VulkanNnLayersTest, Conv1x1Out3MatchesCpuReference) {
  for (const int in_c : {24, 32}) {
    for (const bool relu : {true, false}) {
      constexpr int h       = 9;
      constexpr int w       = 17;
      const int     in_b    = nn::ChannelBlocks(in_c);
      const auto    input   = MakeHostNhwc4(1, h, w, in_c, in_b, 80 + in_c);
      const auto    weights = MakeHostOihw(3, in_c, 1, 1, 81);
      const auto    bias    = MakeHostBias(3, 82);
      const auto    expected =
          CpuConv1x1Nhwc4(input, weights, bias.data(), 1, h, w, in_c, 3, in_b, relu);
      ExpectWithinTolerance(expected,
                            RunConv1x1(input, in_b, weights, bias, h, w, in_c, 3, relu, true),
                            "out3 from " + std::to_string(in_c));
    }
  }
}

TEST_F(VulkanNnLayersTest, PostOutputEqualsThePostAndOutputLayers) {
  for (const int width : {24, 32}) {
    for (const bool relu : {false, true}) {
      constexpr int h     = 23;
      constexpr int w     = 131;  // three 64-wide tiles
      const int     out_h = h - 2;
      const int     out_w = w - 2;
      auto          input = MakeHostNhwc4(1, h, w, 6, 2, 90);
      PoisonPaddedLanes(input, 1, h, w, 6, 2, 999.0F);
      const auto post_w = MakeHostOihw(width, 6, 3, 3, 91);
      const auto post_b = MakeHostBias(width, 92);
      const auto out_w8 = MakeHostOihw(3, width, 1, 1, 93);
      const auto out_b  = MakeHostBias(3, 94);
      const auto post =
          CpuConv3x3Nhwc4(input, post_w, post_b.data(), 1, h, w, 0, 6, width, 2, true);
      const auto expected   = CpuConv1x1Nhwc4(post, out_w8, out_b.data(), 1, out_h, out_w, width, 3,
                                              nn::ChannelBlocks(width), relu);

      // The two layers on the GPU.
      const auto gpu_post   = RunConv3x3(input, 2, post_w, &post_b, h, w, 0, 6, width, true);
      const auto two_layers = RunConv1x1(gpu_post, nn::ChannelBlocks(width), out_w8, out_b, out_h,
                                         out_w, width, 3, relu, true);

      const auto fused = RunPostOutput(input, post_w, post_b, out_w8, out_b, h, w, width, relu);

      const std::string label = "post output " + std::to_string(width) + (relu ? " relu" : "");
      ExpectWithinTolerance(expected, fused, label + " against the CPU");
      // The same arithmetic in the same order: the fused result equals the two layers.
      const auto gap = ComputeMaxAbsDiff(two_layers, fused);
      EXPECT_LE(gap.max_diff, 1e-6F) << label << " against the two layers at " << gap.index;
    }
  }
}

TEST_F(VulkanNnLayersTest, BoundaryLanesDoNotWriteOutsideTheTensorView) {
  constexpr int     in_c           = 4;
  constexpr int     out_c          = 4;
  constexpr int     in_h           = 6;
  constexpr int     in_w           = 5;
  const int         out_h          = in_h - 2;
  const int         out_w          = in_w - 2;
  const std::size_t logical_floats = static_cast<std::size_t>(out_h) * out_w * 4;
  const std::size_t capacity       = logical_floats + 64;
  const auto        input          = MakeHostNhwc4(1, in_h, in_w, in_c, 1, 9);
  const auto        weights =
      nn::PackConv3x3Weights(MakeHostOihw(out_c, in_c, 3, 3, 10).data(), out_c, in_c);
  auto                in_buf   = Up(input);
  auto                w_buf    = Up(weights);
  auto                out_buf  = Filled(Backend(), Context(), capacity, 12345.0F);
  auto                in_view  = View(in_buf, 1, in_h, in_w, in_c);
  auto                out_view = View(out_buf, 1, out_h, out_w, out_c);
  nn::Conv3x3Dispatch d;
  d.input   = &in_view;
  d.output  = &out_view;
  d.weights = Range(w_buf);
  nn::RecordConv3x3Nhwc4(Backend(), Context(), d);
  const auto actual = Down(out_buf, capacity);
  for (std::size_t i = logical_floats; i < capacity; ++i) {
    EXPECT_EQ(actual[i], 12345.0F) << "wrote past the tensor view at float " << i;
  }
}

// ---- Recording rules ---------------------------------------------------------------------------

TEST_F(VulkanNnLayersTest, LayerSequenceRecordsWithoutSubmissionAndAStableLayerCreatesNothing) {
  constexpr int c   = 24;
  const auto    w0  = nn::PackConv3x3Weights(MakeHostOihw(c, c, 3, 3, 2).data(), c, c);
  const auto    w1  = nn::PackConv3x3Weights(MakeHostOihw(c, c, 3, 3, 3).data(), c, c);
  auto          a   = Up(MakeHostNhwc4(1, 13, 13, c, 6, 1));
  auto          mid = Filled(Backend(), Context(), std::size_t{11} * 11 * 24, 0.0F);
  auto          out = Filled(Backend(), Context(), std::size_t{9} * 9 * 24, 0.0F);
  auto          wb0 = Up(w0);
  auto          wb1 = Up(w1);
  Backend().Wait(Context());
  auto                v0 = View(a, 1, 13, 13, c);
  auto                v1 = View(mid, 1, 11, 11, c);
  auto                v2 = View(out, 1, 9, 9, c);
  nn::Conv3x3Dispatch d0{&v0, &v1, Range(wb0), 0, 0, 0, 0};
  nn::Conv3x3Dispatch d1{&v1, &v2, Range(wb1), 0, 0, 0, 0};

  // The first run creates the pipeline.
  nn::RecordConv3x3Nhwc4(Backend(), Context(), d0);
  nn::RecordConv3x3Nhwc4(Backend(), Context(), d1);
  Backend().Wait(Context());

  const auto before = vulkan::ReadVulkanApiCounters();
  nn::RecordConv3x3Nhwc4(Backend(), Context(), d0);
  nn::RecordConv3x3Nhwc4(Backend(), Context(), d1);
  const auto recorded = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_EQ(recorded.dispatches, 2U);
  EXPECT_EQ(recorded.submits, 0U) << "a layer must not submit";
  EXPECT_EQ(recorded.waits, 0U) << "a layer must not wait";
  EXPECT_EQ(recorded.pipeline_creations, 0U);
  EXPECT_EQ(recorded.buffer_creations, 0U);
  EXPECT_TRUE(Context().IsRecording());
  Backend().Wait(Context());
  const auto waited = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_EQ(waited.submits, 1U);
}

TEST_F(VulkanNnLayersTest, InvalidLayersFailBeforeAnyCommand) {
  auto in_buf = Filled(Backend(), Context(), std::size_t{9} * 9 * 24, 0.0F);
  auto w_buf  = Filled(Backend(), Context(), nn::Conv3x3WeightFloatCount(24, 24), 0.0F);
  auto o_buf  = Filled(Backend(), Context(), std::size_t{7} * 7 * 24, 0.0F);
  Backend().Wait(Context());
  auto                in_view  = View(in_buf, 1, 9, 9, 24);
  auto                out_view = View(o_buf, 1, 7, 7, 24);
  auto                wrong    = View(o_buf, 1, 6, 7, 24);
  auto                too_big  = View(o_buf, 1, 9, 9, 24);  // the buffer holds 7 x 7
  const auto          before   = vulkan::ReadVulkanApiCounters();

  nn::Conv3x3Dispatch d{&in_view, &out_view, Range(w_buf), 0, 0, 0, 0};
  auto                bad = d;
  bad.output              = &wrong;
  EXPECT_THROW(nn::RecordConv3x3Nhwc4(Backend(), Context(), bad), std::invalid_argument);
  bad        = d;
  bad.output = nullptr;
  EXPECT_THROW(nn::RecordConv3x3Nhwc4(Backend(), Context(), bad), std::invalid_argument);
  bad               = d;
  bad.weights.bytes = d.weights.bytes - 16;
  EXPECT_THROW(nn::RecordConv3x3Nhwc4(Backend(), Context(), bad), std::invalid_argument);
  // A weight offset that is not 16-byte aligned.
  bad                = d;
  bad.weights.offset = 8;
  bad.weights.bytes  = d.weights.bytes - 16;
  EXPECT_THROW(nn::RecordConv3x3Nhwc4(Backend(), Context(), bad), std::invalid_argument);
  bad            = d;
  bad.bias       = w_buf.Address();
  bad.bias_bytes = 4;
  EXPECT_THROW(nn::RecordConv3x3Nhwc4(Backend(), Context(), bad), std::invalid_argument);
  bad        = d;
  bad.input  = &too_big;
  bad.output = &too_big;
  EXPECT_THROW(nn::RecordConv3x3Nhwc4(Backend(), Context(), bad), std::invalid_argument);
  // The C6 kernel needs logical 6 in two blocks.
  EXPECT_THROW(nn::RecordConv3x3C6Nhwc4(Backend(), Context(), d), std::invalid_argument);
  // The output 1x1 needs 24 or 32 channels in and logical 3 out.
  nn::Conv1x1Dispatch one{&in_view, &in_view, Range(w_buf), 0, 0, true};
  EXPECT_THROW(nn::RecordConv1x1Out3Nhwc4(Backend(), Context(), one), std::invalid_argument);

  const auto delta = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_EQ(delta.dispatches, 0U);
  EXPECT_FALSE(Context().IsRecording());
}

// ---- Workspace and activation slots ------------------------------------------------------------

TEST_F(VulkanNnLayersTest, WorkspaceIsGrowOnlyAndSlicesAreAlignedAddresses) {
  nn::WorkspacePool pool(Backend(), 4096);
  EXPECT_EQ(pool.capacity_bytes(), 4096U);
  EXPECT_EQ(pool.allocation_generation(), 1U);
  const auto a = pool.Allocate(100);
  const auto b = pool.Allocate(100);
  EXPECT_EQ(a.address, pool.base().DeviceAddress());
  EXPECT_EQ(b.byte_offset, 256U);
  EXPECT_EQ(b.address, pool.base().DeviceAddress() + 256);
  EXPECT_EQ(pool.used_bytes(), 356U);
  // No growth while slices are live.
  EXPECT_THROW((void)pool.Allocate(8192), std::logic_error);
  EXPECT_THROW(pool.Reserve(8192), std::logic_error);
  {
    nn::WorkspaceScope scope(pool);
    const auto [slice, view] = pool.AllocateNhwc4(1, 4, 4, 6);
    EXPECT_EQ(view.channel_blocks, 2);
    EXPECT_EQ(view.address, slice.address);
    EXPECT_EQ(view.capacity_bytes, std::size_t{4} * 4 * 2 * 16);
    EXPECT_EQ(slice.byte_offset % 256, 0U);
  }
  EXPECT_EQ(pool.used_bytes(), 356U);
  pool.Reset();
  // A smaller reserve keeps the buffer; an empty pool grows.
  pool.Reserve(1024);
  EXPECT_EQ(pool.allocation_generation(), 1U);
  const auto big = pool.Allocate(8192);
  EXPECT_FALSE(big.empty());
  EXPECT_EQ(pool.capacity_bytes(), 8192U);
  EXPECT_EQ(pool.allocation_generation(), 2U);
  EXPECT_THROW((void)pool.Allocate(16, 3), std::invalid_argument);
  EXPECT_TRUE(pool.Allocate(0).empty());
}

TEST_F(VulkanNnLayersTest, ActivationSlotsGrowOnly) {
  nn::ActivationSlots slots;
  EXPECT_TRUE(slots.empty());
  slots.EnsureSlotBytes(Backend(), 1 << 16);
  EXPECT_EQ(slots.allocation_generation(), 1U);
  EXPECT_NE(slots.slot_a().DeviceAddress(), slots.slot_b().DeviceAddress());
  const auto before = vulkan::ReadVulkanApiCounters();
  slots.EnsureSlotBytes(Backend(), 1 << 10);
  slots.EnsureSlotBytes(Backend(), 1 << 16);
  EXPECT_EQ(vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters()).buffer_creations,
            0U);
  EXPECT_EQ(slots.allocation_generation(), 1U);
  slots.EnsureSlotBytes(Backend(), 1 << 17);
  EXPECT_EQ(slots.allocation_generation(), 2U);
  EXPECT_EQ(slots.slot_bytes(), std::size_t{1} << 17);
}

// ---- Stage profiler ----------------------------------------------------------------------------

TEST_F(VulkanNnLayersTest, StageProfilerTimesStagesWithoutASubmission) {
  constexpr int c  = 24;
  const auto    w  = nn::PackConv3x3Weights(MakeHostOihw(c, c, 3, 3, 5).data(), c, c);
  auto          a  = Up(MakeHostNhwc4(1, 130, 130, c, 6, 4));
  auto          o  = Filled(Backend(), Context(), std::size_t{128} * 128 * 24, 0.0F);
  auto          wb = Up(w);
  Backend().Wait(Context());
  auto                vin  = View(a, 1, 130, 130, c);
  auto                vout = View(o, 1, 128, 128, c);
  nn::Conv3x3Dispatch d{&vin, &vout, Range(wb), 0, 0, 0, 0};

  nn::NnStageProfiler profiler(8);
  EXPECT_THROW(profiler.BeginStage("x", Backend(), Context()), std::logic_error);
  const auto before = vulkan::ReadVulkanApiCounters();
  {
    nn::NnStageProfilerScope scope(&profiler);
    profiler.BeginSession(Backend(), Context());
    for (int i = 0; i < 2; ++i) {
      nn::BeginNnStage("trunk_3x3", Backend(), Context());
      nn::RecordConv3x3Nhwc4(Backend(), Context(), d);
      nn::EndNnStage(Backend(), Context());
    }
    nn::BeginNnStage("tail", Backend(), Context());
    nn::RecordConv3x3Nhwc4(Backend(), Context(), d);
    nn::EndNnStage(Backend(), Context());
  }
  const auto recorded = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_EQ(recorded.submits, 0U);
  EXPECT_EQ(recorded.waits, 0U);
  Backend().Wait(Context());
  profiler.Collect();
  ASSERT_EQ(profiler.Timings().size(), 2U);
  EXPECT_EQ(profiler.Timings()[0].name, "trunk_3x3");
  EXPECT_EQ(profiler.Timings()[0].calls, 2U);
  EXPECT_EQ(profiler.Timings()[1].calls, 1U);
  EXPECT_GT(profiler.Timings()[0].device_ms, 0.0);
  EXPECT_GT(profiler.Timings()[1].device_ms, 0.0);
  EXPECT_NEAR(profiler.TotalDeviceMs(),
              profiler.Timings()[0].device_ms + profiler.Timings()[1].device_ms, 1e-9);
  EXPECT_NE(profiler.ToJsonObjectBody().find("\"trunk_3x3\""), std::string::npos);
  // No active profiler: the free functions record nothing.
  EXPECT_NO_THROW(nn::BeginNnStage("none", Backend(), Context()));
  EXPECT_NO_THROW(nn::EndNnStage(Backend(), Context()));
}

// ---- Product tile shapes against OpenCL on the same GPU (B9) ------------------------------------

#ifdef HAVE_OPENCL

namespace ocl = opencl::nn;

class OpenClKernel {
 public:
  OpenClKernel(cl_program program, const char* name) {
    cl_int err = CL_SUCCESS;
    kernel_    = clCreateKernel(program, name, &err);
    ocl::CheckOpenCl(err, "clCreateKernel");
  }
  ~OpenClKernel() {
    if (kernel_ != nullptr) clReleaseKernel(kernel_);
  }
  OpenClKernel(const OpenClKernel&)                                  = delete;
  auto               operator=(const OpenClKernel&) -> OpenClKernel& = delete;
  [[nodiscard]] auto get() const -> cl_kernel { return kernel_; }

 private:
  cl_kernel kernel_ = nullptr;
};

class VulkanNnOpenClComparisonTest : public VulkanNnLayersTest {
 protected:
  void SetUp() override {
    VulkanNnLayersTest::SetUp();
    const auto reason = vulkan_opencl_comparison::PrepareOpenClOnTheVulkanDevice();
    if (!reason.empty()) {
      GTEST_SKIP() << reason;
    }
    RegisterOpenClBackendPrograms();
  }

  static auto Program(int out_blocks) -> cl_program {
    return OpenClProgramLibrary::Instance().GetProgram(
        out_blocks > 6 ? OpenCL::DemosaicNet::kConvXTransProgramName
                       : OpenCL::DemosaicNet::kConvBayerProgramName);
  }

  /// One OpenCL 3x3 layer (generic or C6 kernel) of the OpenCL product code.
  static auto OpenClConv3x3(const std::vector<float>& input, int in_blocks,
                            const std::vector<float>& oihw, const std::vector<float>& bias,
                            int in_h, int in_w, int in_c, int out_c, bool c6)
      -> std::vector<float> {
    const int         out_blocks = nn::ChannelBlocks(out_c);
    const int         out_h      = in_h - 2;
    const int         out_w      = in_w - 2;
    OpenClKernel      kernel(Program(out_blocks), c6 ? OpenCL::DemosaicNet::kConv3x3C6KernelName
                                                     : OpenCL::DemosaicNet::kConv3x3KernelName);
    const auto        packed     = ocl::PackOhwi4o4iFromOihw(oihw.data(), out_c, in_c, 3, 3);
    auto              in_buf     = ocl::DeviceBuffer::Floats(input.size());
    auto              w_buf      = ocl::DeviceBuffer::Floats(packed.size());
    auto              b_buf      = ocl::DeviceBuffer::Floats(bias.size());
    const std::size_t out_floats = static_cast<std::size_t>(out_h) * out_w * out_blocks * 4;
    auto              out_buf    = ocl::DeviceBuffer::Floats(out_floats);
    in_buf.UploadFloats(input);
    w_buf.UploadFloats(packed);
    b_buf.UploadFloats(bias);
    auto in_view =
        ocl::Nhwc4TensorView::ContiguousBlocked(in_buf.get(), 1, in_h, in_w, in_c, in_blocks);
    auto out_view = ocl::Nhwc4TensorView::Contiguous(out_buf.get(), 1, out_h, out_w, out_c);
    ocl::Conv3x3Dispatch d;
    d.kernel  = kernel.get();
    d.input   = &in_view;
    d.output  = &out_view;
    d.weights = w_buf.get();
    d.bias    = b_buf.get();
    auto& ctx = OpenClContext::Instance();
    ocl::EnqueueConv3x3Nhwc4(d, ctx.Queue());
    ocl::WaitQueue(ctx.Queue());
    return out_buf.DownloadFloats(out_floats);
  }

  static auto OpenClConv1x1(const std::vector<float>& input, int in_blocks,
                            const std::vector<float>& oihw, const std::vector<float>& bias, int h,
                            int w, int in_c, int out_c, bool out3) -> std::vector<float> {
    const int         out_blocks = nn::ChannelBlocks(out_c);
    OpenClKernel      kernel(Program(out3 ? in_blocks : std::max(in_blocks, out_blocks)),
                        out3 ? OpenCL::DemosaicNet::kConv1x1Output3KernelName
                                  : OpenCL::DemosaicNet::kConv1x1KernelName);
    const auto        packed     = ocl::PackOhwi4o4iFromOihw(oihw.data(), out_c, in_c, 1, 1);
    auto              in_buf     = ocl::DeviceBuffer::Floats(input.size());
    auto              w_buf      = ocl::DeviceBuffer::Floats(packed.size());
    auto              b_buf      = ocl::DeviceBuffer::Floats(bias.size());
    const std::size_t out_floats = static_cast<std::size_t>(h) * w * out_blocks * 4;
    auto              out_buf    = ocl::DeviceBuffer::Floats(out_floats);
    in_buf.UploadFloats(input);
    w_buf.UploadFloats(packed);
    b_buf.UploadFloats(bias);
    auto in_view  = ocl::Nhwc4TensorView::ContiguousBlocked(in_buf.get(), 1, h, w, in_c, in_blocks);
    auto out_view = ocl::Nhwc4TensorView::Contiguous(out_buf.get(), 1, h, w, out_c);
    ocl::Conv1x1Dispatch d;
    d.kernel     = kernel.get();
    d.input      = &in_view;
    d.output     = &out_view;
    d.weights    = w_buf.get();
    d.bias       = b_buf.get();
    d.apply_relu = out3 ? 0 : 1;
    auto& ctx    = OpenClContext::Instance();
    ocl::EnqueueConv1x1Nhwc4(d, ctx.Queue());
    ocl::WaitQueue(ctx.Queue());
    return out_buf.DownloadFloats(out_floats);
  }
};

void ExpectEqualToOpenCl(const std::string& label, const std::vector<float>& opencl,
                         const std::vector<float>& vulkan) {
  vulkan_opencl_comparison::ExpectEqualWithinTolerance(
      label, opencl, vulkan, kAbsTolerance, vulkan_opencl_comparison::DifferenceRule::Absolute);
}

// The layers of one DemosaicNet tile in their product sizes: Bayer packs the 1086 tile to 543,
// X-Trans packs the 1048 tile to 524; the post layer runs at the unpacked size.
TEST_F(VulkanNnOpenClComparisonTest, ProductTileLayersEqualOpenCl) {
  struct Layer {
    const char* label;
    int         size;  // input height and width
    int         in_c;
    int         out_c;
  };
  constexpr Layer k3x3[] = {
      {"bayer trunk 0", 543, 4, 24},
      {"bayer trunk", 541, 24, 24},
      {"xtrans trunk 0", 524, 12, 32},
      {"xtrans trunk", 522, 32, 32},
  };
  for (const auto& layer : k3x3) {
    const int  in_b  = nn::ChannelBlocks(layer.in_c);
    const auto input = MakeHostNhwc4(1, layer.size, layer.size, layer.in_c, in_b, 400);
    const auto w     = MakeHostOihw(layer.out_c, layer.in_c, 3, 3, 401);
    const auto b     = MakeHostBias(layer.out_c, 402);
    ExpectEqualToOpenCl(
        layer.label,
        OpenClConv3x3(input, in_b, w, b, layer.size, layer.size, layer.in_c, layer.out_c, false),
        RunConv3x3(input, in_b, w, &b, layer.size, layer.size, 0, layer.in_c, layer.out_c));
  }

  // Residual 1x1 at the end of the trunk.
  for (const int width : {24, 32}) {
    const int  size  = width == 24 ? 527 : 514;
    const int  in_b  = nn::ChannelBlocks(width);
    const auto input = MakeHostNhwc4(1, size, size, width, in_b, 403);
    const auto w     = MakeHostOihw(12, width, 1, 1, 404);
    const auto b     = MakeHostBias(12, 405);
    ExpectEqualToOpenCl("residual 1x1 " + std::to_string(width),
                        OpenClConv1x1(input, in_b, w, b, size, size, width, 12, false),
                        RunConv1x1(input, in_b, w, b, size, size, width, 12, true, false));
  }

  // Post 3x3 (C6 kernel) and output 1x1 at the unpacked size, and the fused layer.
  for (const int width : {24, 32}) {
    const int size  = width == 24 ? 1054 : 1028;
    auto      input = MakeHostNhwc4(1, size, size, 6, 2, 406);
    PoisonPaddedLanes(input, 1, size, size, 6, 2, 999.0F);
    const auto pw          = MakeHostOihw(width, 6, 3, 3, 407);
    const auto pb          = MakeHostBias(width, 408);
    const auto ow          = MakeHostOihw(3, width, 1, 1, 409);
    const auto ob          = MakeHostBias(3, 410);
    const int  out         = size - 2;
    const auto opencl_post = OpenClConv3x3(input, 2, pw, pb, size, size, 6, width, true);
    const auto vulkan_post = RunConv3x3(input, 2, pw, &pb, size, size, 0, 6, width, true);
    ExpectEqualToOpenCl("post 3x3 " + std::to_string(width), opencl_post, vulkan_post);
    const auto opencl_rgb =
        OpenClConv1x1(opencl_post, nn::ChannelBlocks(width), ow, ob, out, out, width, 3, true);
    const auto vulkan_rgb =
        RunConv1x1(vulkan_post, nn::ChannelBlocks(width), ow, ob, out, out, width, 3, false, true);
    ExpectEqualToOpenCl("output 1x1 " + std::to_string(width), opencl_rgb, vulkan_rgb);
    ExpectEqualToOpenCl("post output " + std::to_string(width), opencl_rgb,
                        RunPostOutput(input, pw, pb, ow, ob, size, size, width, false));
  }
}

#endif  // HAVE_OPENCL

}  // namespace
}  // namespace alcedo
