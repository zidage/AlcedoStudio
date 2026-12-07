//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_film_grain_pass.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>

#include "edit/runtime/film/film_grain_field.h"
#include "edit/runtime/film/film_grain_negative.h"
#include "edit/runtime/film/film_grain_post.h"
#include "edit/runtime/film/film_grain_tile.h"
#include "edit/runtime/vulkan/vulkan_film_grain_layout.h"
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_film_grain_kernels.hpp"

namespace alcedo {
namespace {

namespace kernels = vulkan::film_grain_kernels;

// The kernels read the fixed values by the word positions of vulkan_film_grain_layout.h.
#define ALCEDO_CHECK_FG_WORD(type, member, word) \
  static_assert(offsetof(type, member) == 4 * (word), #type "::" #member)
ALCEDO_CHECK_FG_WORD(FilmGrainFieldParams, noise.render_to_reference,
                     ALCEDO_VK_FG_RENDER_TO_REFERENCE);
ALCEDO_CHECK_FG_WORD(FilmGrainFieldParams, noise.seed, ALCEDO_VK_FG_SEED);
ALCEDO_CHECK_FG_WORD(FilmGrainFieldParams, noise.aggregate, ALCEDO_VK_FG_AGGREGATE);
ALCEDO_CHECK_FG_WORD(FilmGrainFieldParams, noise.inverse_aggregate, ALCEDO_VK_FG_INVERSE_AGGREGATE);
ALCEDO_CHECK_FG_WORD(FilmGrainFieldParams, halo, ALCEDO_VK_FG_HALO);
ALCEDO_CHECK_FG_WORD(FilmGrainFieldParams, radius, ALCEDO_VK_FG_RADIUS);
ALCEDO_CHECK_FG_WORD(FilmGrainFieldParams, weights, ALCEDO_VK_FG_WEIGHTS);
ALCEDO_CHECK_FG_WORD(FilmGrainFieldParams, inverse_weight_square_sum,
                     ALCEDO_VK_FG_INVERSE_WEIGHT_SQUARE);
ALCEDO_CHECK_FG_WORD(FilmGrainFieldParams, mix, ALCEDO_VK_FG_MIX);
ALCEDO_CHECK_FG_WORD(FilmGrainCurve, first_sigma, ALCEDO_VK_FG_CURVE_FIRST_SIGMA);
ALCEDO_CHECK_FG_WORD(FilmGrainCurve, start, ALCEDO_VK_FG_CURVE_START);
ALCEDO_CHECK_FG_WORD(FilmGrainCurve, inverse_width, ALCEDO_VK_FG_CURVE_INVERSE_WIDTH);
ALCEDO_CHECK_FG_WORD(FilmGrainCurve, delta, ALCEDO_VK_FG_CURVE_DELTA);
ALCEDO_CHECK_FG_WORD(FilmGrainPostParams, strength, ALCEDO_VK_FG_POST_STRENGTH);
ALCEDO_CHECK_FG_WORD(FilmGrainPostParams, transfer, ALCEDO_VK_FG_POST_TRANSFER);
ALCEDO_CHECK_FG_WORD(FilmGrainPostParams, decode_scale, ALCEDO_VK_FG_POST_DECODE_SCALE);
ALCEDO_CHECK_FG_WORD(FilmGrainPostParams, pixel_factor, ALCEDO_VK_FG_POST_PIXEL_FACTOR);
ALCEDO_CHECK_FG_WORD(FilmGrainPostParams, tone_scale, ALCEDO_VK_FG_POST_TONE_SCALE);
ALCEDO_CHECK_FG_WORD(FilmGrainPostParams, low, ALCEDO_VK_FG_POST_LOW);
ALCEDO_CHECK_FG_WORD(FilmGrainPostParams, high, ALCEDO_VK_FG_POST_HIGH);
ALCEDO_CHECK_FG_WORD(FilmGrainPostParams, curves, ALCEDO_VK_FG_POST_CURVES);
ALCEDO_CHECK_FG_WORD(FilmGrainNodeCurve, x, ALCEDO_VK_FG_NODE_X);
ALCEDO_CHECK_FG_WORD(FilmGrainNodeCurve, sigma, ALCEDO_VK_FG_NODE_SIGMA);
ALCEDO_CHECK_FG_WORD(FilmGrainNodeCurve, inverse_width, ALCEDO_VK_FG_NODE_INVERSE_WIDTH);
ALCEDO_CHECK_FG_WORD(FilmGrainNodeCurve, last_segment, ALCEDO_VK_FG_NODE_LAST_SEGMENT);
ALCEDO_CHECK_FG_WORD(FilmGrainNegativeParams, scale, ALCEDO_VK_FG_NEGATIVE_SCALE);
ALCEDO_CHECK_FG_WORD(FilmGrainNegativeParams, dye_max, ALCEDO_VK_FG_NEGATIVE_DYE_MAX);
ALCEDO_CHECK_FG_WORD(FilmGrainNegativeParams, record_sign, ALCEDO_VK_FG_NEGATIVE_RECORD_SIGN);
ALCEDO_CHECK_FG_WORD(FilmGrainNegativeParams, curves, ALCEDO_VK_FG_NEGATIVE_CURVES);
#undef ALCEDO_CHECK_FG_WORD
static_assert(sizeof(FilmGrainFieldParams) == 4 * ALCEDO_VK_FG_FIELD_WORDS);
static_assert(sizeof(FilmGrainCurve) == 4 * ALCEDO_VK_FG_CURVE_WORDS);
static_assert(sizeof(FilmGrainPostParams) == 4 * ALCEDO_VK_FG_POST_WORDS);
static_assert(sizeof(FilmGrainNodeCurve) == 4 * ALCEDO_VK_FG_NODE_WORDS);
static_assert(sizeof(FilmGrainNegativeParams) == 4 * ALCEDO_VK_FG_NEGATIVE_WORDS);
static_assert(FILM_GRAIN_CURVE_NODES == ALCEDO_VK_FG_NODES);
static_assert(FILM_GRAIN_CURVE_SEGMENTS == ALCEDO_VK_FG_SEGMENTS);
static_assert(FILM_GRAIN_MAX_BLUR_RADIUS == ALCEDO_VK_FG_MAX_RADIUS);
static_assert(FILM_GRAIN_MAX_BLUR_RADIUS + 1 == ALCEDO_VK_FG_TAPS);
static_assert(FILM_GRAIN_TILE == ALCEDO_VK_FG_TILE);
static_assert(FILM_GRAIN_TILE_THREADS == ALCEDO_VK_FG_TILE_THREADS);
static_assert(FILM_GRAIN_TILE_SHARED_LIMIT == ALCEDO_VK_FG_SHARED_LIMIT);
static_assert(FILM_GRAIN_POST_TILE_ROWS == ALCEDO_VK_FG_POST_TILE_ROWS);
static_assert(FILM_GRAIN_NEGATIVE_TILE_ROWS == ALCEDO_VK_FG_NEGATIVE_TILE_ROWS);
static_assert(kVulkanFilmGrainSharedBytes ==
              4 * (ALCEDO_VK_FG_TILE_FLOATS + ALCEDO_VK_FG_SHARED_WORDS));

/// The fixed values of one render of the post grain, in one value buffer.
struct FilmGrainPostDeviceData {
  FilmGrainFieldParams field;
  FilmGrainPostParams  post;
};
static_assert(offsetof(FilmGrainPostDeviceData, post) == 4 * ALCEDO_VK_FG_FIELD_WORDS);

/// The fixed values of one render of the grain in the negative, in one value buffer.
struct FilmGrainNegativeDeviceData {
  FilmGrainFieldParams    field;
  FilmGrainNegativeParams negative;
};
static_assert(offsetof(FilmGrainNegativeDeviceData, negative) == 4 * ALCEDO_VK_FG_FIELD_WORDS);

/// The owner of the value buffer of the post grain: the workspace has one DRT, and the shared
/// executor does not pass its id to `DispatchFilmGrain`.
const NodeId kPostOwner{"drt"};
/// The owner of the value buffer of @ref RecordVulkanFilmGrainNegative, a test entry.
const NodeId kNegativeOwner{"film_grain.negative"};

/// A device with less shared memory than the tile and the parameter words cannot run the kernels.
void         RequireSharedMemory(const std::string& prefix) {
  const auto limit =
      vulkan::VulkanContext::Instance().Capabilities().limits.maxComputeSharedMemorySize;
  if (limit < kVulkanFilmGrainSharedBytes) {
    throw std::runtime_error(prefix + ": the device has " + std::to_string(limit) +
                                     " bytes of shared memory per workgroup; the film grain needs " +
                                     std::to_string(kVulkanFilmGrainSharedBytes));
  }
}

/// The value buffer @p port of @p owner with the upload of @p bytes, in the open recording.
auto UploadValues(VulkanRenderDevice& device, const NodeId& owner, const char* port,
                  std::span<const std::byte> bytes, const std::string& prefix) -> VkDeviceAddress {
  auto&              workspace = device.Workspace();
  auto&              backend   = workspace.Device();
  const GraphValueId id{owner, PortId{port}};
  auto*              buffer = workspace.Values().Find(id);
  if (buffer == nullptr || buffer->Bytes() < bytes.size()) {
    workspace.Values().Store(id, backend.CreateBuffer(bytes.size()));
    buffer = workspace.Values().Find(id);
    if (buffer == nullptr) {
      throw std::runtime_error(prefix + ": the store of the fixed values failed");
    }
  }
  backend.UploadBufferRange(*buffer, 0, bytes, device.CommandContext());
  return buffer->DeviceAddress();
}

}  // namespace

auto UploadVulkanFilmGrainNegative(VulkanRenderDevice& device, const FilmGrainPlan& plan,
                                   const ResolvedRenderGeometry& geometry,
                                   std::span<const double> reversal_dye_max, const NodeId& owner,
                                   std::uint32_t width, std::uint32_t height, const char* caller)
    -> VulkanFilmGrainNegative {
  const std::string prefix(caller);
  if (!plan.enabled) {
    throw std::invalid_argument(prefix + ": the grain plan is disabled");
  }
  if (width == 0 || height == 0) {
    throw std::invalid_argument(prefix + ": the render is empty");
  }
  FilmGrainNegativeDeviceData data{};
  data.field = MakeFilmGrainFieldParams(plan, geometry);
  if (data.field.halo < 0 || data.field.halo > FILM_GRAIN_MAX_BLUR_RADIUS) {
    throw std::invalid_argument(prefix + ": the blur radius is outside 0 to 24");
  }
  data.negative = MakeFilmGrainNegativeParams(plan, reversal_dye_max);
  RequireSharedMemory(prefix);
  if (!device.Workspace().IsRendering()) {
    throw std::runtime_error(prefix + ": BeginRender has not been called");
  }

  VulkanFilmGrainNegative result;
  result.data = UploadValues(
      device, owner, "runtime.film_grain_negative",
      std::as_bytes(std::span<const FilmGrainNegativeDeviceData, 1>(&data, 1)), prefix);
  result.groups = WorkgroupsCovering(width, height, FILM_GRAIN_TILE, FILM_GRAIN_NEGATIVE_TILE_ROWS);
  return result;
}

void RecordVulkanFilmGrainNegative(VulkanRenderDevice& device, const FilmGrainPlan& plan,
                                   const ResolvedRenderGeometry& geometry,
                                   std::span<const double>       reversal_dye_max,
                                   VkDeviceAddress amounts, std::uint32_t width,
                                   std::uint32_t height) {
  constexpr const char* kCaller = "RecordVulkanFilmGrainNegative";
  if (amounts == 0) {
    throw std::invalid_argument(std::string(kCaller) + ": the amounts are null");
  }
  const auto        grain = UploadVulkanFilmGrainNegative(device, plan, geometry, reversal_dye_max,
                                                          kNegativeOwner, width, height, kCaller);
  static const auto kKernel = kernels::NegativeAmountsDescriptor();
  kernels::NegativeAmountsPushConstants push;
  push.amounts = amounts;
  push.data    = grain.data;
  push.width   = width;
  push.height  = height;
  RecordKernelDispatch(device.Workspace().Device(), device.CommandContext(), kKernel, {},
                       PushConstantBytes(push), grain.groups);
}

void RecordVulkanFilmGrainPost(VulkanRenderDevice& device, const FilmGrainPlan& plan,
                               const ResolvedRenderGeometry& geometry,
                               FilmGrainDisplayEncoding encoding, const VulkanSceneView& src,
                               const VulkanSceneView& dst, std::uint32_t width,
                               std::uint32_t height) {
  const std::string prefix = "RecordVulkanFilmGrainPost";
  if (!plan.enabled) {
    throw std::invalid_argument(prefix + ": the grain plan is disabled");
  }
  if (width == 0 || height == 0 || src.width != width || src.height != height ||
      dst.width != width || dst.height != height) {
    throw std::invalid_argument(prefix + ": the images do not have the render size");
  }
  if ((src.IsBuffer() && src.buffer == dst.buffer) ||
      (!src.IsBuffer() && src.image != nullptr && src.image == dst.image)) {
    throw std::invalid_argument(prefix + ": the source is the destination");
  }
  FilmGrainPostDeviceData data{};
  data.field = MakeFilmGrainFieldParams(plan, geometry);
  data.post  = MakeFilmGrainPostParams(plan, encoding.transfer, encoding.decode_scale);
  if (data.field.halo < 0 || data.field.halo > FILM_GRAIN_MAX_BLUR_RADIUS) {
    throw std::invalid_argument(prefix + ": the blur radius is outside 0 to 24");
  }
  RequireSharedMemory(prefix);
  if (!device.Workspace().IsRendering()) {
    throw std::runtime_error(prefix + ": BeginRender has not been called");
  }

  auto&                      backend = device.Workspace().Device();
  static const auto          kKernel = kernels::PostDescriptor();
  kernels::PostPushConstants push;
  push.source      = src.buffer;
  push.destination = dst.buffer;
  push.data =
      UploadValues(device, kPostOwner, "runtime.film_grain_post",
                   std::as_bytes(std::span<const FilmGrainPostDeviceData, 1>(&data, 1)), prefix);
  push.width                                     = width;
  push.height                                    = height;
  const std::array<VulkanImageBinding, 2> images = {
      VulkanImageBinding{kernels::kSourceBinding, VulkanSceneImageBinding(backend, src)},
      VulkanImageBinding{kernels::kDestinationBinding, VulkanSceneImageBinding(backend, dst)}};
  RecordKernelDispatch(
      backend, device.CommandContext(), kKernel, images, PushConstantBytes(push),
      WorkgroupsCovering(width, height, FILM_GRAIN_TILE, FILM_GRAIN_POST_TILE_ROWS));
}

}  // namespace alcedo

#endif  // HAVE_VULKAN
