//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <OpenImageIO/imageio.h>
#include <gtest/gtest.h>

#if defined(ALCEDO_HAS_ULTRAHDR)
#include <ultrahdr_api.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "app/export_service.hpp"
#include "app/import_service.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_service.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/image_geometry_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "image/image_buffer.hpp"
#include "io/image/export_icc_profile_resolver.hpp"
#include "support/default_document_render_backend.hpp"
#include "support/test_temp_directory.hpp"
#include "utils/clock/time_provider.hpp"
#include "vulkan/vulkan_test_fault.hpp"

namespace alcedo {
namespace {

using namespace std::chrono_literals;

constexpr int                      kWidth  = 256;
constexpr int                      kHeight = 128;
constexpr ExportColorProfileConfig kSdr{ColorUtils::ColorSpace::REC709, ColorUtils::EOTF::GAMMA_2_2,
                                        100.0f};
constexpr ExportColorProfileConfig kPq{ColorUtils::ColorSpace::REC2020, ColorUtils::EOTF::ST2084,
                                       600.0f};

auto Bytes(const std::filesystem::path& path) -> std::vector<std::uint8_t> {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

/// Deterministic neutral texture with a bright haze region at the far side.
auto HazyRaster() -> cv::Mat {
  cv::Mat pixels(kHeight, kWidth, CV_16UC3);
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const auto value = static_cast<std::uint16_t>(
          x >= kWidth * 3 / 4 ? 54000 : 21500 + ((x / 4 + y / 4) % 2) * 2500);
      pixels.at<cv::Vec<std::uint16_t, 3>>(y, x) = {value, value, value};
    }
  }
  return pixels;
}

/// The stored raster import and the committed-state owner used by production export.
class DehazeExportServiceTest : public testing::Test {
 protected:
  void SetUp() override {
    TimeProvider::Refresh();
    project_   = std::make_unique<ProjectService>(temp_ / "project.db", temp_ / "project.json");
    pipelines_ = std::make_shared<PipelineMgmtService>(project_->GetStorage(),
                                                       test::kDefaultDocumentRenderBackend);
    source_    = temp_ / "hazy.tif";
    ASSERT_TRUE(cv::imwrite(source_.string(), HazyRaster()));
    std::promise<ImportResult> completed;
    auto                       future = completed.get_future();
    ImportServiceImpl importer(project_->GetSleeveService(), project_->GetImagePoolService(),
                               pipelines_);
    auto              job = std::make_shared<ImportJob>();
    job->on_finished_ = [&completed](const ImportResult& result) { completed.set_value(result); };
    job               = importer.ImportToFolder({source_}, L"", {}, job);
    ASSERT_NE(job, nullptr);
    ASSERT_EQ(future.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(future.get().imported_, 1u);
    const auto imported = job->import_log_->Snapshot();
    importer.SyncImports(imported, L"");
    ASSERT_EQ(imported.created_.size(), 1u);
    element_   = imported.created_.front().element_id_;
    image_     = imported.created_.front().image_id_;
    auto lease = pipelines_->AcquireEditorLease(element_);
    document_  = std::move(lease.document_);
    ASSERT_NE(document_, nullptr);
    document_->Geometry().SetCropRect({0.14f, 0.16f, 0.69f, 0.64f});
    document_->Geometry().SetRotationDegrees(9.0f);
  }

  void TearDown() override {
    vulkan::ClearVulkanTestFault();
    if (document_) {
      pipelines_->ReleaseEditorLease(element_);
    }
  }

  /// Publish the state that the export button captures.
  auto Publish(float strength, DrtMethod method = DrtMethod::Aldrt)
      -> std::shared_ptr<const PipelineGraphSnapshot> {
    auto&              params = document_->Drt()->Params();
    DrtParameterUpdate update;
    update.method = method;
    params.ApplyUpdate(update);
    params.ApplyDehazeStrength(strength);
    const auto snapshot = PipelineGraphSnapshot::Committed(document_->Freeze(), element_,
                                                           PipelineLineageId::Next(), {}, {});
    pipelines_->PublishCommitted(snapshot);
    return snapshot;
  }

  /// Read the matching output transform from an independent editor renderer.
  auto Preview(const PipelineGraphSnapshot& snapshot, ExportColorProfileConfig color) -> cv::Mat {
    auto editor  = test::MakeDefaultDocumentRenderExecutor(ExecutorRole::Interactive);
    auto source  = std::make_shared<ImageBuffer>(Bytes(source_));
    auto request = MakeQualityBaseApplyRequest({}, DocumentGeometryUse::ApplyCropAndRotation);
    request.geometry.resolution.quality = RenderQuality::Export;
    request.require_host_output         = true;
    request.output_color                = color;
    const auto lock                     = std::unique_lock(editor->GetRenderLock());
    const auto result                   = editor->ApplyImage(snapshot, source, request);
    if (!result.pixels || !result.pixels->cpu_data_valid_) {
      throw std::runtime_error("Dehaze preview has no pixels");
    }
    return result.pixels->GetCPUData();
  }

  /// Exercise the asynchronous export worker, including temporary-file publication.
  auto Export(const std::filesystem::path& path, ExportColorProfileConfig color, int edge,
              ImageFormatType format = ImageFormatType::TIFF) -> ExportResult {
    ExportTask task;
    task.sleeve_id_       = element_;
    task.image_id_        = image_;
    task.options_.format_ = format;
    if (format == ImageFormatType::TIFF) {
      task.options_.bit_depth_ = ExportFormatOptions::BIT_DEPTH::BIT_16;
    } else {
      task.options_.hdr_export_mode_          = ExportFormatOptions::HDR_EXPORT_MODE::ULTRA_HDR;
      task.options_.ultra_hdr_dither_enabled_ = false;
    }
    task.options_.export_path_    = path;
    task.recipe_                  = ExportRecipe::FromLegacyOptions(task.options_);
    task.recipe_->output_color_   = color;
    task.recipe_->alpha_          = ExportAlphaPolicy::DISCARD;
    task.recipe_->metadata_.mode_ = ExportMetadataMode::NONE;
    task.recipe_->collision_      = ExportCollisionPolicy::REPLACE;
    if (edge > 0) {
      task.recipe_->resize_.mode_             = ExportResizeMode::LONG_EDGE_PIXELS;
      task.recipe_->resize_.long_edge_pixels_ = edge;
    }
    std::promise<std::shared_ptr<std::vector<ExportResult>>> completed;
    auto                                                     future = completed.get_future();
    ExportService service(project_->GetSleeveService(), project_->GetImagePoolService(),
                          pipelines_);
    service.EnqueueExportTask(task);
    service.ExportAll([&completed](auto results) { completed.set_value(std::move(results)); });
    if (future.wait_for(180s) != std::future_status::ready) {
      throw std::runtime_error("export worker did not complete");
    }
    const auto results = future.get();
    if (!results || results->size() != 1) {
      throw std::runtime_error("expected one export result");
    }
    return results->front();
  }

  test::TestTempDirectory temp_;

 private:
  std::unique_ptr<ProjectService>      project_;
  std::shared_ptr<PipelineMgmtService> pipelines_;
  std::shared_ptr<PipelineDocument>    document_;
  std::filesystem::path                source_;
  sl_element_id_t                      element_{};
  image_id_t                           image_{};
};

TEST_F(DehazeExportServiceTest, PublishedTiffsMatchPreviewWithinOneQuantizationStep) {
  const auto neutral = Publish(0.0f);
  struct RenderCase {
    const char*              path;
    ExportColorProfileConfig color;
    int                      edge;
    DrtMethod                method;
  };
  const std::array cases{
      RenderCase{"native.tif", kSdr, 0, DrtMethod::Aldrt},
      RenderCase{"reduced.tif", kSdr, 96, DrtMethod::Aldrt},
#ifdef ALCEDO_TEST_FILM_PRINT
      RenderCase{"film.tif", kSdr, 0, DrtMethod::FilmPrint},
      RenderCase{"film-reduced.tif", kSdr, 96, DrtMethod::FilmPrint},
#endif
  };
  for (const auto& item : cases) {
    SCOPED_TRACE(item.path);
    const auto committed = Publish(-50.0f, item.method);
    const auto actual    = Preview(*committed, item.color);
    ASSERT_EQ(actual.type(), CV_32FC4);
    if (item.method == DrtMethod::Aldrt) {
      EXPECT_GT(cv::norm(actual, Preview(*neutral, item.color), cv::NORM_INF), 0.01);
    }
    const auto path   = temp_ / item.path;
    const auto result = Export(path, item.color, item.edge);
    ASSERT_TRUE(result.success_) << result.failed_stage_ << ' ' << result.message_;
    EXPECT_EQ(result.output_path_, path);
    EXPECT_GT(std::filesystem::file_size(path), 0u);

    const auto decoded = cv::imread(path.string(), cv::IMREAD_UNCHANGED);
    ASSERT_EQ(decoded.type(), CV_16UC3);
    if (item.edge > 0) {
      EXPECT_EQ(std::max(decoded.cols, decoded.rows), item.edge);
    } else {
      EXPECT_EQ(decoded.size(), actual.size());
    }
    cv::Mat scaled;
    cv::resize(actual, scaled, decoded.size(), 0, 0, cv::INTER_AREA);
    cv::Mat bgr;
    cv::cvtColor(scaled, bgr, cv::COLOR_RGBA2BGR);
    cv::Mat expected;
    bgr.convertTo(expected, CV_16UC3, 65535.0);
    const double difference = cv::norm(decoded, expected, cv::NORM_INF);
    EXPECT_LE(difference, 1.0);
    RecordProperty(std::filesystem::path(item.path).stem().string() + "_max_u16",
                   std::to_string(difference));

    auto file = OIIO::ImageInput::open(path.string());
    ASSERT_TRUE(file);
    EXPECT_EQ(file->spec().format, OIIO::TypeDesc::UINT16);
    const auto* icc = file->spec().find_attribute("ICCProfile");
    ASSERT_NE(icc, nullptr);
    const auto* data = static_cast<const std::uint8_t*>(icc->data());
    EXPECT_EQ((std::vector<std::uint8_t>{data, data + icc->datasize()}),
              ExportIccProfileResolver::ResolveIccProfileBytes(item.color));
  }
}

TEST_F(DehazeExportServiceTest, UltraHdrJpegDecodesWithTheCommittedDehazeEdit) {
#if defined(ALCEDO_HAS_ULTRAHDR)
  std::array<cv::Mat, 2> decoded;
  for (std::size_t i = 0; i < decoded.size(); ++i) {
    const auto committed = Publish(i == 0 ? 0.0f : -50.0f);
    const auto preview   = Preview(*committed, kPq);
    const auto path      = temp_ / (i == 0 ? "hdr-zero.jpg" : "hdr-dehaze.jpg");
    const auto result    = Export(path, kPq, 0, ImageFormatType::JPEG);
    ASSERT_TRUE(result.success_) << result.failed_stage_ << ' ' << result.message_;
    EXPECT_EQ(result.output_path_, path);
    auto bytes = Bytes(path);
    ASSERT_FALSE(bytes.empty());
    ASSERT_EQ(is_uhdr_image(bytes.data(), static_cast<int>(bytes.size())), 1);

    const std::unique_ptr<uhdr_codec_private_t, decltype(&uhdr_release_decoder)> decoder(
        uhdr_create_decoder(), &uhdr_release_decoder);
    ASSERT_NE(decoder, nullptr);
    uhdr_compressed_image_t image{};
    image.data    = bytes.data();
    image.data_sz = image.capacity = bytes.size();
    image.cg                       = UHDR_CG_UNSPECIFIED;
    image.ct                       = UHDR_CT_UNSPECIFIED;
    image.range                    = UHDR_CR_UNSPECIFIED;
    ASSERT_EQ(uhdr_dec_set_image(decoder.get(), &image).error_code, UHDR_CODEC_OK);
    ASSERT_EQ(
        uhdr_dec_set_out_img_format(decoder.get(), UHDR_IMG_FMT_64bppRGBAHalfFloat).error_code,
        UHDR_CODEC_OK);
    ASSERT_EQ(uhdr_dec_set_out_color_transfer(decoder.get(), UHDR_CT_LINEAR).error_code,
              UHDR_CODEC_OK);
    ASSERT_EQ(uhdr_decode(decoder.get()).error_code, UHDR_CODEC_OK);
    const auto* raw = uhdr_get_decoded_image(decoder.get());
    ASSERT_NE(raw, nullptr);
    ASSERT_EQ(raw->w, static_cast<unsigned>(preview.cols));
    ASSERT_EQ(raw->h, static_cast<unsigned>(preview.rows));
    ASSERT_NE(raw->planes[0], nullptr);
    const cv::Mat half(static_cast<int>(raw->h), static_cast<int>(raw->w), CV_16FC4, raw->planes[0],
                       raw->stride[0] * 4 * sizeof(cv::float16_t));
    half.convertTo(decoded[i], CV_32FC4);
    EXPECT_TRUE(cv::checkRange(decoded[i]));
  }
  const double effect = cv::norm(decoded[0], decoded[1], cv::NORM_INF);
  EXPECT_GT(effect, 0.01);
  RecordProperty("decoded_hdr_effect_max", std::to_string(effect));
#else
  GTEST_SKIP() << "Ultra HDR support is not enabled";
#endif
}

TEST_F(DehazeExportServiceTest, VulkanRenderFailureLeavesTheExistingDestinationByteIdentical) {
  Publish(50.0f);
  const auto path = temp_ / "existing.tif";
  {
    std::ofstream existing(path, std::ios::binary);
    existing << "previous export bytes";
  }
  const auto before = Bytes(path);
  ASSERT_FALSE(before.empty());

  vulkan::SetVulkanTestFault(ErrorCategory::OutOfDeviceMemory);
  const auto failed = Export(path, kSdr, 0);
  vulkan::ClearVulkanTestFault();
  EXPECT_FALSE(failed.success_);
  EXPECT_EQ(failed.failed_stage_, "render");
  EXPECT_EQ(
      ExportErrorRecord(failed.source_missing_, failed.failed_stage_, failed.message_).category,
      ErrorCategory::OutOfDeviceMemory);
  EXPECT_EQ(Bytes(path), before);
  for (const auto& file : std::filesystem::directory_iterator(temp_.Path())) {
    EXPECT_EQ(file.path().filename().string().find(".alcedo-export-"), std::string::npos);
  }
  const auto recovered = Export(path, kSdr, 0);
  EXPECT_TRUE(recovered.success_) << recovered.message_;
  EXPECT_NE(Bytes(path), before);
}

}  // namespace
}  // namespace alcedo
