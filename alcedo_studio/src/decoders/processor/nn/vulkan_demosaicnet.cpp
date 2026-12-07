//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "decoders/processor/nn/vulkan_demosaicnet.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <opencv2/core.hpp>

#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "vulkan/nn/vulkan_nn_convolution.hpp"
#include "vulkan/nn/vulkan_nn_stage_profiler.hpp"
#include "vulkan/nn/vulkan_nn_tensor.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_demosaicnet_kernels.hpp"
#include "vulkan/vulkan_nn_conv_kernels.hpp"

namespace alcedo {
namespace {

namespace fs      = std::filesystem;
namespace kernels = vulkan::demosaicnet_kernels;
using vulkan::nn::ActivationSlots;
using vulkan::nn::ChannelBlocks;
using vulkan::nn::Nhwc4TensorView;
using vulkan::nn::NnBufferRange;

/// Each weight and bias range of the weight buffer starts at a multiple of this.
constexpr std::size_t kWeightAlignment = 256;

[[nodiscard]] auto    AlignUp(std::size_t value, std::size_t alignment) -> std::size_t {
  return (value + alignment - 1) / alignment * alignment;
}

/// The topology of one variant (the constants of DemosaicNetBayerSpec / DemosaicNetXTransSpec).
struct Topology {
  const char* module        = "";
  const char* architecture  = "";
  const char* variant       = "";
  const char* cfa_period    = "";
  const char* tile_input    = "";
  const char* tile_border   = "";
  const char* tile_pad      = "";
  const char* tile_step     = "";
  const char* checkpoint    = "";
  int         depth         = 0;
  int         width         = 0;
  int         pack_out_ch   = 0;
  int         residual_ch   = 0;
  int         pack_factor   = 0;
  int         tile_border_v = 0;
  int         tile_output   = 0;
  int         natural_loss  = 0;
};

template <class Spec>
constexpr auto TopologyOfSpec() -> Topology {
  Topology t;
  t.depth         = Spec::kDepth;
  t.width         = Spec::kWidth;
  t.pack_out_ch   = Spec::kPackOutCh;
  t.residual_ch   = Spec::kResidualCh;
  t.pack_factor   = Spec::kPackFactor;
  t.tile_border_v = Spec::kTileBorder;
  t.tile_output   = Spec::kTileOutput;
  t.natural_loss  = Spec::kNaturalSpatialLoss;
  t.architecture  = Spec::kArchitecture;
  return t;
}

auto TopologyOf(VulkanDemosaicNetVariant variant) -> Topology {
  if (variant == VulkanDemosaicNetVariant::Bayer) {
    auto t        = TopologyOfSpec<DemosaicNetBayerSpec>();
    t.module      = "VulkanBayerDemosaicNet";
    t.variant     = "bayer";
    t.cfa_period  = "2";
    t.tile_input  = "1086";
    t.tile_border = "31";
    t.tile_pad    = "32";
    t.tile_step   = "1024";
    t.checkpoint  = "f00fb0e4f4a49e32344ffb0add583bee98c7d5dbfda6c593b5b066d08f9de69f";
    return t;
  }
  auto t        = TopologyOfSpec<DemosaicNetXTransSpec>();
  t.module      = "VulkanXTransDemosaicNet";
  t.variant     = "xtrans";
  t.cfa_period  = "6";
  t.tile_input  = "1048";
  t.tile_border = "12";
  t.tile_pad    = "12";
  t.tile_step   = "1020";
  t.checkpoint  = "f985ba64404a4ef9e4662d4f556d184de1e47127ab046f7140fa4b614f4c7546";
  return t;
}

void RequireMetadata(const nn::SafetensorsTensorMap& tensors, std::string_view key,
                     std::string_view expected, const char* module) {
  const auto actual = tensors.metadata(key);
  if (actual != expected) {
    throw std::runtime_error(std::string(module) + ": metadata '" + std::string(key) +
                             "' expected '" + std::string(expected) + "', got '" +
                             std::string(actual) + "'");
  }
}

void RequireExactWeight(const nn::SafetensorsTensor& host, const std::vector<float>& expected,
                        std::string_view key, const char* module) {
  if (host.data.size() != expected.size()) {
    throw std::runtime_error(std::string(module) + ": fixed weight size mismatch for " +
                             std::string(key));
  }
  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (host.data[i] != expected[i]) {
      throw std::runtime_error(std::string(module) + ": fixed one-hot mismatch for " +
                               std::string(key) + " at index " + std::to_string(i));
    }
  }
}

/// The one-hot pack weights of the OpenCL modules: Bayer collapses the colors of each 2 x 2
/// position, X-Trans keeps color c at channels c * 4 + position.
auto ExpectedPackWeight(bool bayer) -> std::vector<float> {
  const int          out_ch = bayer ? 4 : 12;
  std::vector<float> w(static_cast<std::size_t>(out_ch) * 3 * 2 * 2, 0.0F);
  for (int c = 0; c < 3; ++c) {
    for (int py = 0; py < 2; ++py) {
      for (int px = 0; px < 2; ++px) {
        const int out_i = bayer ? py * 2 + px : c * 4 + py * 2 + px;
        w[static_cast<std::size_t>(((out_i * 3 + c) * 2 + py) * 2 + px)] = 1.0F;
      }
    }
  }
  return w;
}

auto ExpectedUnpackWeight() -> std::vector<float> {
  std::vector<float> w(12 * 2 * 2, 0.0F);
  for (int g = 0; g < 3; ++g) {
    for (int py = 0; py < 2; ++py) {
      for (int px = 0; px < 2; ++px) {
        const int in_i                                        = g * 4 + py * 2 + px;
        w[static_cast<std::size_t>((in_i * 2 + py) * 2 + px)] = 1.0F;
      }
    }
  }
  return w;
}

/// The host image of the weight buffer while it is built.
class WeightImage {
 public:
  auto Add(std::span<const float> values) -> std::pair<std::size_t, std::size_t> {
    const std::size_t offset = AlignUp(bytes_.size(), kWeightAlignment);
    const std::size_t size   = values.size_bytes();
    bytes_.resize(offset + size);
    std::memcpy(bytes_.data() + offset, values.data(), size);
    return {offset, size};
  }
  [[nodiscard]] auto Bytes() const -> std::span<const std::byte> { return bytes_; }

 private:
  std::vector<std::byte> bytes_;
};

auto Nhwc4Bytes(int height, int width, int blocks) -> std::size_t {
  return static_cast<std::size_t>(height) * width * blocks * 4 * sizeof(float);
}

auto ColorWords(const VulkanDemosaicNetFrame& frame) -> std::array<std::uint32_t, 3> {
  std::array<std::uint32_t, 3> words{};
  const int                    count = frame.period * frame.period;
  for (int i = 0; i < count; ++i) {
    words[static_cast<std::size_t>(i / 16)] |=
        (static_cast<std::uint32_t>(frame.colors[static_cast<std::size_t>(i)]) & 3U)
        << ((i % 16) * 2);
  }
  return words;
}

auto TilePush(const VulkanDemosaicNetFrame& frame, const VulkanDemosaicNetTileGeometry& g,
              int origin_x, int origin_y) -> kernels::TilePushConstants {
  const auto                 words = ColorWords(frame);
  kernels::TilePushConstants push;
  push.mono      = frame.mono;
  push.src_w     = frame.src_width;
  push.src_h     = frame.src_height;
  push.crop_x    = frame.crop_x;
  push.crop_y    = frame.crop_y;
  push.aligned_w = frame.aligned_width;
  push.aligned_h = frame.aligned_height;
  push.origin_x  = origin_x;
  push.origin_y  = origin_y;
  push.tile_w    = g.input;
  push.tile_h    = g.input;
  push.period    = frame.period;
  push.colors0   = words[0];
  push.colors1   = words[1];
  push.colors2   = words[2];
  return push;
}

[[nodiscard]] auto GetExecutableDir() -> fs::path {
#if defined(_WIN32)
  std::wstring buffer(MAX_PATH, L'\0');
  while (true) {
    const DWORD copied =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (copied == 0) {
      return {};
    }
    if (copied < buffer.size()) {
      buffer.resize(copied);
      return fs::path(buffer).parent_path();
    }
    buffer.resize(buffer.size() * 2);
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  if (size == 0) {
    return {};
  }
  std::string buffer(size, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
    return {};
  }
  return fs::path(buffer.c_str()).parent_path();
#else
  return {};
#endif
}

[[nodiscard]] auto DirHasModels(const fs::path& dir) -> bool {
  std::error_code ec;
  return fs::is_regular_file(dir / "bayer.safetensors", ec) ||
         fs::is_regular_file(dir / "xtrans.safetensors", ec);
}

[[nodiscard]] auto EnvValue(const char* name) -> std::string {
#if defined(_MSC_VER)
  char*       value  = nullptr;
  std::size_t length = 0;
  std::string result;
  if (_dupenv_s(&value, &length, name) == 0 && value != nullptr) {
    result = value;
  }
  std::free(value);
  return result;
#else
  const char* value = std::getenv(name);
  return value != nullptr ? std::string(value) : std::string();
#endif
}

auto FileNameOf(VulkanDemosaicNetVariant variant) -> const char* {
  return variant == VulkanDemosaicNetVariant::Bayer ? "bayer.safetensors" : "xtrans.safetensors";
}

auto IndexOf(VulkanDemosaicNetVariant variant) -> std::size_t {
  return variant == VulkanDemosaicNetVariant::Bayer ? 0 : 1;
}

void RequireFrame(const VulkanDemosaicNetFrame& frame, VulkanDemosaicNetVariant variant) {
  constexpr const char* kWhat  = "RecordVulkanDemosaicNetTiles: ";
  const int             period = variant == VulkanDemosaicNetVariant::Bayer ? 2 : 6;
  if (frame.mono == 0) {
    throw std::invalid_argument(std::string(kWhat) + "the mono CFA has no address");
  }
  if ((frame.canvas == 0) == (frame.output == nullptr)) {
    throw std::invalid_argument(std::string(kWhat) +
                                "the frame needs exactly one of the canvas and the output");
  }
  if (frame.output != nullptr) {
    const auto& p = frame.output_params;
    if (frame.output->Empty() || frame.output->Format() != TextureFormat::Rgba32f ||
        frame.output->Width() != p.dst_width || frame.output->Height() != p.dst_height ||
        p.src_width == 0 || p.src_height == 0 ||
        static_cast<std::int64_t>(p.src_x) + p.src_width >
            static_cast<std::int64_t>(frame.aligned_width) ||
        static_cast<std::int64_t>(p.src_y) + p.src_height >
            static_cast<std::int64_t>(frame.aligned_height)) {
      throw std::invalid_argument(std::string(kWhat) +
                                  "the output does not match its crop of the aligned lattice");
    }
  }
  if (frame.period != period) {
    throw std::invalid_argument(std::string(kWhat) + "the color table period is not " +
                                std::to_string(period));
  }
  for (int i = 0; i < period * period; ++i) {
    const int color = frame.colors[static_cast<std::size_t>(i)];
    if (color < 0 || color > 2) {
      throw std::invalid_argument(std::string(kWhat) + "a color table entry is not 0, 1, or 2");
    }
  }
  if (frame.src_width <= 0 || frame.src_height <= 0 || frame.aligned_width <= 0 ||
      frame.aligned_height <= 0 || frame.crop_x < 0 || frame.crop_y < 0 ||
      frame.crop_x + frame.aligned_width > frame.src_width ||
      frame.crop_y + frame.aligned_height > frame.src_height) {
    throw std::invalid_argument(std::string(kWhat) + "the aligned lattice is outside the CFA");
  }
  if (frame.aligned_width % period != 0 || frame.aligned_height % period != 0) {
    throw std::invalid_argument(std::string(kWhat) +
                                "the aligned size is not a multiple of the CFA period");
  }
  const auto mono_bytes = static_cast<std::size_t>(frame.src_width) * frame.src_height * 4;
  const auto canvas_bytes =
      static_cast<std::size_t>(frame.aligned_width) * frame.aligned_height * 4 * sizeof(float);
  if (frame.mono_bytes < mono_bytes || (frame.canvas != 0 && frame.canvas_bytes < canvas_bytes)) {
    throw std::invalid_argument(std::string(kWhat) + "the mono CFA or the canvas is too small");
  }
  if (canvas_bytes / 16 > std::numeric_limits<std::uint32_t>::max()) {
    throw std::invalid_argument(std::string(kWhat) +
                                "the canvas has more texels than a 32-bit index covers");
  }
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// VulkanDemosaicNet
// ---------------------------------------------------------------------------------------------

auto VulkanDemosaicNet::TileGeometry(VulkanDemosaicNetVariant variant)
    -> VulkanDemosaicNetTileGeometry {
  const auto                    t    = TopologyOf(variant);
  const int                     half = t.natural_loss / 2;
  // The largest even shift that keeps the receptive field of the owned tile inside the network
  // input: an even shift keeps the 2 x 2 pack cells of the lattice.
  const int                     trim = (t.tile_border_v - half) / 2 * 2;
  VulkanDemosaicNetTileGeometry g;
  g.trim         = trim;
  g.owned        = t.tile_output;
  g.input        = t.tile_output + 2 * t.tile_border_v - 2 * trim;
  // The input keeps whole pack cells and at least the receptive field of the owned tile.
  g.input        = std::max(g.input, t.tile_output + t.natural_loss);
  g.packed       = g.input / t.pack_factor;
  g.trunk_output = g.packed - 2 * t.depth;
  g.unpacked     = g.trunk_output * t.pack_factor;
  g.post_output  = g.unpacked - 2;
  g.crop         = t.tile_border_v - trim - half;
  // Bayer: 1058 -> 529 -> 513 -> 1026 -> 1024, crop 0. X-Trans: 1044 -> 522 -> 514 -> 1028 ->
  // 1026, crop 1.
  return g;
}

auto VulkanDemosaicNet::ActivationSlotBytes(VulkanDemosaicNetVariant variant) -> std::size_t {
  const auto  t     = TopologyOf(variant);
  const auto  g     = TileGeometry(variant);
  std::size_t bytes = Nhwc4Bytes(g.packed, g.packed, ChannelBlocks(t.pack_out_ch));
  bytes = std::max(bytes, Nhwc4Bytes(g.packed - 2, g.packed - 2, ChannelBlocks(t.width)));
  bytes = std::max(bytes, Nhwc4Bytes(g.trunk_output, g.trunk_output, ChannelBlocks(t.residual_ch)));
  bytes = std::max(bytes, Nhwc4Bytes(g.unpacked, g.unpacked, 2));
  bytes = std::max(bytes, Nhwc4Bytes(g.post_output, g.post_output, 1));
  return AlignUp(bytes, 256);
}

auto VulkanDemosaicNet::Load(VulkanBackend& backend, VulkanCommandContext& command_context,
                             VulkanDemosaicNetVariant        variant,
                             const nn::SafetensorsTensorMap& tensors) -> VulkanDemosaicNet {
  const auto  t      = TopologyOf(variant);
  const char* module = t.module;
  RequireMetadata(tensors, "format", "demosaicnet-pytorch-state_dict", module);
  RequireMetadata(tensors, "architecture", t.architecture, module);
  RequireMetadata(tensors, "architecture_version", "1", module);
  RequireMetadata(tensors, "variant", t.variant, module);
  RequireMetadata(tensors, "cfa_period", t.cfa_period, module);
  RequireMetadata(tensors, "pack_factor", "2", module);
  RequireMetadata(tensors, "tile_input", t.tile_input, module);
  RequireMetadata(tensors, "tile_output", "1024", module);
  RequireMetadata(tensors, "tile_border", t.tile_border, module);
  RequireMetadata(tensors, "tile_pad", t.tile_pad, module);
  RequireMetadata(tensors, "tile_step", t.tile_step, module);
  RequireMetadata(tensors, "checkpoint_sha256", t.checkpoint, module);

  const bool bayer = variant == VulkanDemosaicNetVariant::Bayer;
  RequireExactWeight(nn::RequireF32Tensor(tensors, "pack.weight", {t.pack_out_ch, 3, 2, 2}),
                     ExpectedPackWeight(bayer), "pack.weight", module);
  RequireExactWeight(nn::RequireF32Tensor(tensors, "unpack.weight", {t.residual_ch, 1, 2, 2}),
                     ExpectedUnpackWeight(), "unpack.weight", module);

  VulkanDemosaicNet net;
  net.variant_     = variant;
  net.depth_       = t.depth;
  net.width_       = t.width;
  net.pack_out_ch_ = t.pack_out_ch;
  WeightImage image;
  const auto  add_layer = [&](Layer& layer, const std::vector<float>& weights,
                             const nn::SafetensorsTensor& bias) {
    std::tie(layer.weight_offset, layer.weight_bytes) = image.Add(weights);
    std::tie(layer.bias_offset, layer.bias_bytes)     = image.Add(bias.data);
  };
  for (int i = 0; i < t.depth; ++i) {
    const int   in_c   = i == 0 ? t.pack_out_ch : t.width;
    const auto  prefix = "trunk." + std::to_string(i);
    const auto& weight = nn::RequireF32Tensor(tensors, prefix + ".weight", {t.width, in_c, 3, 3});
    const auto& bias   = nn::RequireF32Tensor(tensors, prefix + ".bias", {t.width});
    add_layer(net.trunk_[static_cast<std::size_t>(i)],
              vulkan::nn::PackConv3x3Weights(weight.data.data(), t.width, in_c), bias);
  }
  {
    const auto& weight =
        nn::RequireF32Tensor(tensors, "residual.weight", {t.residual_ch, t.width, 1, 1});
    const auto& bias = nn::RequireF32Tensor(tensors, "residual.bias", {t.residual_ch});
    add_layer(net.residual_,
              vulkan::nn::PackConv1x1Weights(weight.data.data(), t.residual_ch, t.width), bias);
  }
  {
    const auto& weight = nn::RequireF32Tensor(tensors, "post_conv.weight", {t.width, 6, 3, 3});
    const auto& bias   = nn::RequireF32Tensor(tensors, "post_conv.bias", {t.width});
    add_layer(net.post_, vulkan::nn::PackConv3x3Weights(weight.data.data(), t.width, 6), bias);
  }
  {
    const auto& weight = nn::RequireF32Tensor(tensors, "output.weight", {3, t.width, 1, 1});
    const auto& bias   = nn::RequireF32Tensor(tensors, "output.bias", {3});
    add_layer(net.output_, vulkan::nn::PackConv1x1Weights(weight.data.data(), 3, t.width), bias);
  }

  const auto bytes = image.Bytes();
  net.weights_     = backend.CreateBuffer(bytes.size());
  backend.UploadBufferRange(net.weights_, 0, bytes, command_context);
  return net;
}

void VulkanDemosaicNet::RecordTile(VulkanBackend& backend, VulkanCommandContext& command_context,
                                   const VulkanDemosaicNetFrame& frame, int origin_x, int origin_y,
                                   const ActivationSlots& slots) const {
  const auto        g        = TileGeometry(variant_);
  const std::size_t capacity = slots.slot_bytes();
  if (slots.empty() || capacity < ActivationSlotBytes(variant_)) {
    throw std::invalid_argument(
        "VulkanDemosaicNet::RecordTile: the activation slots are too small");
  }
  const VkDeviceAddress a     = slots.slot_a().DeviceAddress();
  const VkDeviceAddress b     = slots.slot_b().DeviceAddress();
  const auto            range = [&](std::size_t offset, std::size_t bytes) {
    return NnBufferRange{&weights_, offset, bytes};
  };
  const VkDeviceAddress base  = weights_.DeviceAddress();
  const bool            bayer = variant_ == VulkanDemosaicNetVariant::Bayer;

  // Pack: the mono CFA of the tile, signed gamma encoded, into slot A.
  vulkan::nn::BeginNnStage("pack", backend, command_context);
  {
    auto push   = TilePush(frame, g, origin_x, origin_y);
    push.output = a;
    RecordKernelDispatch(
        backend, command_context,
        kernels::Descriptor(bayer ? kernels::kPackBayer : kernels::kPackXTrans, sizeof(push)), {},
        PushConstantBytes(push),
        WorkgroupsCovering(static_cast<std::uint32_t>(g.packed),
                           static_cast<std::uint32_t>(g.packed), kernels::kGroupWidth,
                           kernels::kGroupHeight));
  }
  vulkan::nn::EndNnStage(backend, command_context);

  // Trunk: depth 3x3 + bias + ReLU layers, ping-pong A -> B -> A ...
  VkDeviceAddress cur      = a;
  VkDeviceAddress next     = b;
  int             size     = g.packed;
  int             channels = pack_out_ch_;
  vulkan::nn::BeginNnStage("trunk", backend, command_context);
  for (int i = 0; i < depth_; ++i) {
    const auto& layer = trunk_[static_cast<std::size_t>(i)];
    const auto  in    = Nhwc4TensorView::Contiguous(cur, capacity, 1, size, size, channels);
    const auto  out   = Nhwc4TensorView::Contiguous(next, capacity, 1, size - 2, size - 2, width_);
    vulkan::nn::Conv3x3Dispatch d;
    d.input      = &in;
    d.output     = &out;
    d.weights    = range(layer.weight_offset, layer.weight_bytes);
    d.bias       = base + layer.bias_offset;
    d.bias_bytes = layer.bias_bytes;
    vulkan::nn::RecordConv3x3Nhwc4(backend, command_context, d);
    std::swap(cur, next);
    size -= 2;
    channels = width_;
  }
  vulkan::nn::EndNnStage(backend, command_context);

  // Residual 1x1 (no ReLU) into the other slot, then the unpack with the mosaic concat into the
  // slot of the last trunk output.
  vulkan::nn::BeginNnStage("residual_unpack", backend, command_context);
  {
    const auto in  = Nhwc4TensorView::Contiguous(cur, capacity, 1, size, size, width_);
    const auto out = Nhwc4TensorView::Contiguous(next, capacity, 1, size, size, 12);
    vulkan::nn::Conv1x1Dispatch d;
    d.input      = &in;
    d.output     = &out;
    d.weights    = range(residual_.weight_offset, residual_.weight_bytes);
    d.bias       = base + residual_.bias_offset;
    d.bias_bytes = residual_.bias_bytes;
    d.apply_relu = false;
    vulkan::nn::RecordConv1x1Nhwc4(backend, command_context, d);
  }
  {
    auto push            = TilePush(frame, g, origin_x, origin_y);
    push.output          = cur;
    push.residual        = next;
    push.residual_w      = size;
    push.residual_h      = size;
    push.residual_blocks = 3;
    RecordKernelDispatch(backend, command_context,
                         kernels::Descriptor(kernels::kUnpackConcat, sizeof(push)), {},
                         PushConstantBytes(push),
                         WorkgroupsCovering(static_cast<std::uint32_t>(g.unpacked),
                                            static_cast<std::uint32_t>(g.unpacked),
                                            kernels::kGroupWidth, kernels::kGroupHeight));
  }
  vulkan::nn::EndNnStage(backend, command_context);

  // The post 3x3 + ReLU and the output 1x1 in one kernel (the CUDA product form), into slot B.
  vulkan::nn::BeginNnStage("post_output", backend, command_context);
  {
    const auto in =
        Nhwc4TensorView::ContiguousBlocked(cur, capacity, 1, g.unpacked, g.unpacked, 6, 2);
    const auto out =
        Nhwc4TensorView::Contiguous(next, capacity, 1, g.post_output, g.post_output, 3);
    vulkan::nn::PostOutputDispatch d;
    d.input             = &in;
    d.output            = &out;
    d.post_channels     = width_;
    d.post_weights      = range(post_.weight_offset, post_.weight_bytes);
    d.post_bias         = base + post_.bias_offset;
    d.post_bias_bytes   = post_.bias_bytes;
    d.output_weights    = range(output_.weight_offset, output_.weight_bytes);
    d.output_bias       = base + output_.bias_offset;
    d.output_bias_bytes = output_.bias_bytes;
    vulkan::nn::RecordPostOutputNhwc4(backend, command_context, d);
  }
  vulkan::nn::EndNnStage(backend, command_context);
}

// ---------------------------------------------------------------------------------------------
// Models and workspace
// ---------------------------------------------------------------------------------------------

auto VulkanDemosaicNetModels::Of(VulkanBackend& backend) -> VulkanDemosaicNetModels& {
  using Slot = VulkanBackend::AttachmentSlot;
  if (auto* existing = backend.GetAttachment(Slot::NeuralDemosaicModels)) {
    return static_cast<VulkanDemosaicNetModels&>(*existing);
  }
  auto  created = std::make_unique<VulkanDemosaicNetModels>();
  auto& models  = *created;
  backend.SetAttachment(Slot::NeuralDemosaicModels, std::move(created));
  return models;
}

auto VulkanDemosaicNetModels::ResolveModelDir(const VulkanDemosaicNetLoadOptions& options)
    -> fs::path {
  if (!options.model_dir.empty()) {
    return options.model_dir;
  }
  if (const auto env = EnvValue("ALCEDO_DEMOASICNET_MODEL_DIR"); !env.empty()) {
    return fs::path(env);
  }
  // A packaged folder next to the executable is authoritative, so missing packaged weights fail
  // with the packaged path (the OpenCL rule).
  if (const auto exe_dir = GetExecutableDir(); !exe_dir.empty()) {
    for (const auto& candidate : {exe_dir / "config" / "models", exe_dir / "models"}) {
      std::error_code ec;
      if (fs::is_directory(candidate, ec) && !ec) {
        return candidate;
      }
    }
  }
#ifdef ALCEDO_DEMOASICNET_MODEL_DIR
  if (const fs::path compile_time{ALCEDO_DEMOASICNET_MODEL_DIR}; DirHasModels(compile_time)) {
    return compile_time;
  }
#endif
  return {};
}

auto VulkanDemosaicNetModels::IsLoaded(VulkanDemosaicNetVariant variant) const -> bool {
  return modules_[IndexOf(variant)] != nullptr;
}

auto VulkanDemosaicNetModels::Acquire(VulkanBackend& backend, VulkanCommandContext& command_context,
                                      VulkanDemosaicNetVariant            variant,
                                      const VulkanDemosaicNetLoadOptions& options)
    -> const VulkanDemosaicNet& {
  const auto index = IndexOf(variant);
  const auto dir   = ResolveModelDir(options);
  const auto path  = dir.empty() ? fs::path{} : dir / FileNameOf(variant);
  const auto key   = path.string();
  if (modules_[index] != nullptr && paths_[index] == key) {
    return *modules_[index];
  }
  const auto fail = [](const std::string& message) {
    return std::runtime_error("Neural Engine unavailable: " + message);
  };
  if (dir.empty()) {
    throw fail(
        "DemosaicNet model directory not found (set ALCEDO_DEMOASICNET_MODEL_DIR or install "
        "config/models)");
  }
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) {
    throw fail("missing model file " + path.string());
  }
  std::unique_ptr<VulkanDemosaicNet> module;
  try {
    const auto tensors = nn::LoadSafetensors(path);
    module             = std::make_unique<VulkanDemosaicNet>(
        VulkanDemosaicNet::Load(backend, command_context, variant, tensors));
  } catch (const std::exception& error) {
    throw fail(path.string() + ": " + error.what());
  }
  modules_[index] = std::move(module);
  paths_[index]   = key;
  ++load_count_;
  return *modules_[index];
}

auto VulkanDemosaicNetWorkspace::Of(VulkanBackend& backend) -> VulkanDemosaicNetWorkspace& {
  using Slot = VulkanBackend::AttachmentSlot;
  if (auto* existing = backend.GetAttachment(Slot::NeuralDemosaicWorkspace)) {
    return static_cast<VulkanDemosaicNetWorkspace&>(*existing);
  }
  auto  created   = std::make_unique<VulkanDemosaicNetWorkspace>();
  auto& workspace = *created;
  backend.SetAttachment(Slot::NeuralDemosaicWorkspace, std::move(created));
  return workspace;
}

// ---------------------------------------------------------------------------------------------
// Tile loop
// ---------------------------------------------------------------------------------------------

auto VulkanDemosaicNetTileJobs(VulkanDemosaicNetVariant variant, int aligned_width,
                               int aligned_height) -> std::vector<detail::NeuralTileJob> {
  if (aligned_width <= 0 || aligned_height <= 0) {
    throw std::runtime_error("BuildTileJobs: active_rect is empty");
  }
  const auto policy = variant == VulkanDemosaicNetVariant::Bayer
                          ? detail::MakeBayerStudentTilePolicy()
                          : detail::MakeXTransStudentTilePolicy();
  const auto x_spans =
      detail::PlanStudentAxisSpans(aligned_width, policy.output_tile.width, policy.step.width,
                                   policy.virtual_pad.x, policy.output_border.x);
  const auto y_spans =
      detail::PlanStudentAxisSpans(aligned_height, policy.output_tile.height, policy.step.height,
                                   policy.virtual_pad.y, policy.output_border.y);
  const auto require_cover = [](const std::vector<detail::StudentAxisSpan>& spans, int cover) {
    int next = 0;
    for (const auto& span : spans) {
      if (span.dest0 != next || span.dest1 <= span.dest0) {
        throw std::runtime_error(span.dest0 < next ? "BuildTileJobs: overlapping destination ROIs"
                                                   : "BuildTileJobs: uncovered destination pixels");
      }
      if (span.roi0 < 0 || span.roi0 + (span.dest1 - span.dest0) > span.owned) {
        throw std::runtime_error("BuildTileJobs: model ROI exceeds per-job owned size");
      }
      next = span.dest1;
    }
    if (next != cover) {
      throw std::runtime_error("BuildTileJobs: uncovered destination pixels");
    }
  };
  require_cover(x_spans, aligned_width);
  require_cover(y_spans, aligned_height);

  std::vector<detail::NeuralTileJob> jobs;
  jobs.reserve(x_spans.size() * y_spans.size());
  for (const auto& ys : y_spans) {
    for (const auto& xs : x_spans) {
      detail::NeuralTileJob job;
      job.input_origin =
          cv::Point(xs.model_out - policy.output_border.x, ys.model_out - policy.output_border.y);
      if ((job.input_origin.x % policy.cfa_period) != 0 ||
          (job.input_origin.y % policy.cfa_period) != 0) {
        throw std::runtime_error(
            "BuildTileJobs: tile input origin is not period-aligned (CFA phase unsafe)");
      }
      const int dest_w    = xs.dest1 - xs.dest0;
      const int dest_h    = ys.dest1 - ys.dest0;
      job.destination_roi = cv::Rect(xs.dest0, ys.dest0, dest_w, dest_h);
      job.output_rect     = job.destination_roi;
      detail::FillStudentJobGeometry(job, policy, xs.owned, ys.owned, xs.roi0, ys.roi0, dest_w,
                                     dest_h);
      jobs.push_back(job);
    }
  }
  return jobs;
}

auto RecordVulkanDemosaicNetTiles(VulkanBackend& backend, VulkanCommandContext& command_context,
                                  const VulkanDemosaicNet& module, VulkanDemosaicNetWorkspace& work,
                                  const VulkanDemosaicNetFrame& frame)
    -> VulkanDemosaicNetTiledResult {
  const auto variant = module.Variant();
  RequireFrame(frame, variant);
  const auto blocks = static_cast<std::uint32_t>(
      ChannelBlocks(variant == VulkanDemosaicNetVariant::Bayer ? DemosaicNetBayerSpec::kWidth
                                                               : DemosaicNetXTransSpec::kWidth));
  const auto kernel_blocks = blocks <= 6 ? 6U : 8U;
  const auto needed        = vulkan::nn_conv_kernels::Conv3x3SharedBytes(kernel_blocks);
  const auto limit =
      vulkan::VulkanContext::Instance().Capabilities().limits.maxComputeSharedMemorySize;
  if (limit < needed) {
    throw std::runtime_error(
        "RecordVulkanDemosaicNetTiles: the device has " + std::to_string(limit) +
        " bytes of shared memory per workgroup; the 3x3 layers need " + std::to_string(needed));
  }

  const auto policy = variant == VulkanDemosaicNetVariant::Bayer
                          ? detail::MakeBayerStudentTilePolicy()
                          : detail::MakeXTransStudentTilePolicy();
  const auto jobs   = VulkanDemosaicNetTileJobs(variant, frame.aligned_width, frame.aligned_height);
  const auto g      = VulkanDemosaicNet::TileGeometry(variant);
  for (const auto& job : jobs) {
    if (job.owned_w != g.owned || job.owned_h != g.owned ||
        job.input_w != g.owned + 2 * policy.output_border.x ||
        job.input_h != g.owned + 2 * policy.output_border.y ||
        (job.input_origin.x % policy.cfa_period) != 0 ||
        (job.input_origin.y % policy.cfa_period) != 0) {
      throw std::runtime_error("RecordVulkanDemosaicNetTiles: invalid shared tile job geometry");
    }
  }

  work.slots.EnsureSlotBytes(backend, VulkanDemosaicNet::ActivationSlotBytes(variant));
  std::size_t tiles = 0;
  for (const auto& job : jobs) {
    if (frame.output != nullptr) {
      const auto&    p = frame.output_params;
      const cv::Rect crop(static_cast<int>(p.src_x), static_cast<int>(p.src_y),
                          static_cast<int>(p.src_width), static_cast<int>(p.src_height));
      if ((job.destination_roi & crop).empty()) {
        continue;
      }
    }
    module.RecordTile(backend, command_context, frame, job.input_origin.x + g.trim,
                      job.input_origin.y + g.trim, work.slots);
    ++tiles;

    vulkan::nn::BeginNnStage("assemble", backend, command_context);
    if (frame.output != nullptr) {
      kernels::AssembleOrientedPushConstants push;
      push.input                        = work.slots.slot_b().DeviceAddress();
      push.in_w                         = g.post_output;
      push.in_h                         = g.post_output;
      push.crop_left                    = g.crop;
      push.crop_top                     = g.crop;
      push.tile_out                     = g.owned;
      push.dst_x                        = job.destination_roi.x;
      push.dst_y                        = job.destination_roi.y;
      push.owned_w                      = job.destination_roi.width;
      push.owned_h                      = job.destination_roi.height;
      push.src_x0                       = job.model_output_roi.x;
      push.src_y0                       = job.model_output_roi.y;
      push.params                       = frame.output_params;
      const VulkanImageBinding images[] = {{kernels::kOutputBinding, frame.output}};
      RecordKernelDispatch(backend, command_context, kernels::AssembleOrientedDescriptor(), images,
                           PushConstantBytes(push),
                           WorkgroupsCovering(static_cast<std::uint32_t>(push.owned_w),
                                              static_cast<std::uint32_t>(push.owned_h),
                                              kernels::kGroupWidth, kernels::kGroupHeight));
      vulkan::nn::EndNnStage(backend, command_context);
      continue;
    }
    kernels::AssemblePushConstants push;
    push.input     = work.slots.slot_b().DeviceAddress();
    push.canvas    = frame.canvas;
    push.in_w      = g.post_output;
    push.in_h      = g.post_output;
    push.crop_left = g.crop;
    push.crop_top  = g.crop;
    push.tile_out  = g.owned;
    push.canvas_w  = frame.aligned_width;
    push.canvas_h  = frame.aligned_height;
    push.dst_x     = job.destination_roi.x;
    push.dst_y     = job.destination_roi.y;
    push.owned_w   = job.destination_roi.width;
    push.owned_h   = job.destination_roi.height;
    push.src_x0    = job.model_output_roi.x;
    push.src_y0    = job.model_output_roi.y;
    RecordKernelDispatch(backend, command_context,
                         kernels::Descriptor(kernels::kAssembleRgba, sizeof(push)), {},
                         PushConstantBytes(push),
                         WorkgroupsCovering(static_cast<std::uint32_t>(push.owned_w),
                                            static_cast<std::uint32_t>(push.owned_h),
                                            kernels::kGroupWidth, kernels::kGroupHeight));
    vulkan::nn::EndNnStage(backend, command_context);
  }
  return {.tile_count = tiles};
}

}  // namespace alcedo

#endif  // HAVE_VULKAN
