//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "decoders/processor/neural_tile_jobs.hpp"
#include "decoders/processor/nn/demosaicnet_specs.hpp"
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "nn/safetensors.hpp"
#include "vulkan/nn/vulkan_nn_workspace.hpp"
#include "vulkan/vulkan_raw_pack_kernels.hpp"

namespace alcedo {

// The DemosaicNet modules of the Vulkan backend (plan #1036, phase VK16): the Vulkan form of
// OpenClBayerDemosaicNet, OpenClXTransDemosaicNet, OpenClDemosaicNetTiledExecutor, and
// OpenClDemosaicNetModelCache, on the layers of phase VK15 (target VulkanNn).
//
// Product path only: each tile packs its input from the mono CFA of the Develop pass (reflect-101
// in the aligned lattice), runs the fixed network, and writes its owned region into the aligned
// RGBA canvas. The OpenCL NCHW and dense-HWC3 entries have no product caller and are not ported.
//
// Tile geometry: the network input of a tile is the owned output plus the natural loss of the
// valid convolutions, not the training tile of the shared planner (1086 / 1048). A valid
// convolution value depends only on its receptive field, and the CFA pack and the colors use
// lattice coordinates, so a tile input that starts an even number of samples later gives the same
// owned values with 5 % (Bayer) and 1 % (X-Trans) fewer pixels in each layer.

enum class VulkanDemosaicNetVariant {
  Bayer,
  XTrans,
};

/// The network geometry of one product tile of @ref VulkanDemosaicNet.
struct VulkanDemosaicNetTileGeometry {
  int trim         = 0;  ///< samples from the planner input origin to the network input origin
  int input        = 0;  ///< network input edge
  int packed       = 0;  ///< input / pack factor
  int trunk_output = 0;  ///< packed - 2 * depth
  int unpacked     = 0;  ///< trunk_output * pack factor
  int post_output  = 0;  ///< unpacked - 2
  int crop         = 0;  ///< the owned tile starts at (crop, crop) of the post output
  int owned        = 0;  ///< the owned tile edge (the planner output tile)
};

/// The aligned mono CFA of one neural Develop and its destination: the aligned RGBA canvas (the
/// input of the highlight reconstruction), or the Develop output with the crop, the orientation,
/// and the inverse white balance of @ref output_params.
struct VulkanDemosaicNetFrame {
  VkDeviceAddress                 mono       = 0;  ///< src_width x src_height floats, row-major
  std::size_t                     mono_bytes = 0;
  int                             src_width  = 0;
  int                             src_height = 0;
  int                             crop_x = 0;  ///< the aligned lattice starts at (crop_x, crop_y)
  int                             crop_y = 0;
  int                             aligned_width  = 0;
  int                             aligned_height = 0;
  VkDeviceAddress                 canvas = 0;  ///< aligned_width x aligned_height RGBA32F, or 0
  std::size_t                     canvas_bytes = 0;
  /// The Develop output when there is no canvas (`vulkan::raw::MakeCropInverseOrientParams`).
  const VulkanBackend::Texture2D* output       = nullptr;
  vulkan::raw_pack_kernels::PackOrientParams output_params{};
  /// The training-origin color (0, 1, 2) of each entry (y * period + x) of the period table.
  std::array<int, 36>                        colors{};
  int                                        period = 0;
};

/**
 * @brief A loaded Bayer (`bayer_s24_d8`) or X-Trans (`xtrans_p2_s32_d4`) student DemosaicNet: the
 * packed weights of every layer in one buffer of the backend.
 */
class VulkanDemosaicNet {
 public:
  /**
   * @brief Checks the metadata, the shapes, and the fixed pack and unpack weights of @p tensors
   * (the checks of the OpenCL modules), packs the weights, and records their upload.
   * @throws std::runtime_error Naming the module for a wrong file; nothing is recorded then.
   */
  static auto Load(VulkanBackend& backend, VulkanCommandContext& command_context,
                   VulkanDemosaicNetVariant variant, const nn::SafetensorsTensorMap& tensors)
      -> VulkanDemosaicNet;

  VulkanDemosaicNet(VulkanDemosaicNet&&) noexcept                                         = default;
  auto                      operator=(VulkanDemosaicNet&&) noexcept -> VulkanDemosaicNet& = default;

  [[nodiscard]] auto        Variant() const -> VulkanDemosaicNetVariant { return variant_; }
  [[nodiscard]] auto        Weights() const -> const VulkanBackend::Buffer& { return weights_; }
  [[nodiscard]] auto        ResidentWeightBytes() const -> std::size_t { return weights_.Bytes(); }

  [[nodiscard]] static auto TileGeometry(VulkanDemosaicNetVariant variant)
      -> VulkanDemosaicNetTileGeometry;
  /// Bytes of each of the two activation slots of one tile.
  [[nodiscard]] static auto ActivationSlotBytes(VulkanDemosaicNetVariant variant) -> std::size_t;

  /**
   * @brief Records the forward of the tile whose network input starts at lattice position
   * (@p origin_x, @p origin_y) into @p slots: on return the post output (logical 3 in 1 block,
   * `post_output` squared) is in `slots.slot_b()` (both depths are even). Records into the open
   * recording; no submission, no wait. @pre The slots hold @ref ActivationSlotBytes.
   */
  void RecordTile(VulkanBackend& backend, VulkanCommandContext& command_context,
                  const VulkanDemosaicNetFrame& frame, int origin_x, int origin_y,
                  const vulkan::nn::ActivationSlots& slots) const;

 private:
  struct Layer {
    std::size_t weight_offset = 0;
    std::size_t weight_bytes  = 0;
    std::size_t bias_offset   = 0;
    std::size_t bias_bytes    = 0;
  };
  VulkanDemosaicNet()               = default;

  VulkanDemosaicNetVariant variant_ = VulkanDemosaicNetVariant::Bayer;
  VulkanBackend::Buffer    weights_;
  std::array<Layer, 8>     trunk_{};
  Layer                    residual_{};
  Layer                    post_{};
  Layer                    output_{};
  int                      depth_       = 0;
  int                      width_       = 0;
  int                      pack_out_ch_ = 0;
};

struct VulkanDemosaicNetLoadOptions {
  /// Folder of bayer.safetensors and xtrans.safetensors. Empty: ALCEDO_DEMOASICNET_MODEL_DIR, then
  /// the packaged folder next to the executable, then the source folder (the OpenCL order).
  std::filesystem::path model_dir;
};

/**
 * @brief The loaded modules of one `VulkanBackend` (its attachment `NeuralDemosaicModels`): the
 * Vulkan form of `OpenClDemosaicNetModelCache`. The weights are buffers of that backend, so each
 * backend loads its own copy (about 150 KB for each variant); the second call for the same
 * variant and folder records nothing.
 */
class VulkanDemosaicNetModels final : public VulkanBackend::Attachment {
 public:
  /// The models of @p backend, created on first use.
  [[nodiscard]] static auto Of(VulkanBackend& backend) -> VulkanDemosaicNetModels&;

  /**
   * @brief The module of @p variant, loaded from the folder of @p options on first use.
   * @throws std::runtime_error "Neural Engine unavailable: ..." when the folder or the file is
   *         missing or the file is wrong; nothing is recorded then.
   */
  [[nodiscard]] auto        Acquire(VulkanBackend& backend, VulkanCommandContext& command_context,
                                    VulkanDemosaicNetVariant            variant,
                                    const VulkanDemosaicNetLoadOptions& options = {})
      -> const VulkanDemosaicNet&;

  [[nodiscard]] auto        IsLoaded(VulkanDemosaicNetVariant variant) const -> bool;
  [[nodiscard]] auto        LoadCount() const -> std::uint64_t { return load_count_; }

  [[nodiscard]] static auto ResolveModelDir(const VulkanDemosaicNetLoadOptions& options)
      -> std::filesystem::path;

 private:
  std::array<std::unique_ptr<VulkanDemosaicNet>, 2> modules_;
  std::array<std::string, 2>                        paths_;
  std::uint64_t                                     load_count_ = 0;
};

/// The activation slots of the tile loop (the attachment `NeuralDemosaicWorkspace`): released
/// after each Develop, as `OpenClNeuralSessionWorkspace`.
class VulkanDemosaicNetWorkspace final : public VulkanBackend::Attachment {
 public:
  [[nodiscard]] static auto   Of(VulkanBackend& backend) -> VulkanDemosaicNetWorkspace&;
  vulkan::nn::ActivationSlots slots;
};

/**
 * @brief The tile jobs of the student planner for an aligned lattice of @p aligned_width x
 * @p aligned_height: the jobs of `detail::BuildTileJobs` with the student policy of @p variant, in
 * the same order, built from the same axis spans (`detail::PlanStudentAxisSpans`).
 *
 * `BuildTileJobs` proves the exact cover with a dense grid of one byte for each texel (about 30 ms
 * of host time for 24 megapixels on the RTX 3080 laptop computer, phase VK16 record). Here the
 * proof is the same for each axis: the destination intervals of the spans start at 0, follow each
 * other without a gap or an overlap, and end at the axis size, so their products cover the lattice
 * exactly once.
 * @throws std::runtime_error With the `BuildTileJobs` message for an invalid geometry.
 */
[[nodiscard]] auto VulkanDemosaicNetTileJobs(VulkanDemosaicNetVariant variant, int aligned_width,
                                             int aligned_height)
    -> std::vector<detail::NeuralTileJob>;

struct VulkanDemosaicNetTiledResult {
  std::size_t tile_count = 0;
};

/**
 * @brief Records every tile of @p frame: the jobs of the shared student planner (the tile list of
 * CUDA, OpenCL, and Metal), the forward of each tile, and its owned region into the canvas or the
 * Develop output. With an output, a tile whose region is outside the crop of `output_params` is
 * not run. Every check comes before the first command: a frame with no address or with both
 * destinations, too small buffers, an aligned size that is not a multiple of the period, or a
 * device with too little shared memory throws std::invalid_argument or std::runtime_error, and
 * nothing is recorded.
 * Records into the open recording; no submission, no wait.
 */
auto RecordVulkanDemosaicNetTiles(VulkanBackend& backend, VulkanCommandContext& command_context,
                                  const VulkanDemosaicNet& module, VulkanDemosaicNetWorkspace& work,
                                  const VulkanDemosaicNetFrame& frame)
    -> VulkanDemosaicNetTiledResult;

}  // namespace alcedo

#endif  // HAVE_VULKAN
