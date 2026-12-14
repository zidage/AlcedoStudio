//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The stage times of a full-resolution export on Vulkan (#1283): the export render of
// ExportService (Batch role, Export quality, no size limit, the output color of the DRT) through
// PipelineExecutor, and the encode and file write of ImageWriter.
//
// The stage boundaries come from the progress of the render (DN14): the RAW unpack starts, then
// each Develop group starts. A batch render waits for the device at the end of each group
// (ExactRelease), so the time between two group starts is the time of the first group. The
// render runs twice per photo: once with the host download (as the export) and once without, so
// the download time is the difference of the two ends.
//
// Not a ctest test: a measurement tool for the Release build. Arguments:
//   --list <file of "class<TAB>path" lines>   --out <csv>
//   [--encode-dir <folder>]        [--no-encode]   [--no-split-render]   [--repeat <n>]
//   [--editor-photo <RAW>]: an Interactive executor renders the editor's
//   Quality Base frame of that photo first and stays alive, as an editor with the photo open.
//   [--ai-denoise-graph <onnx>]: the documents have AI Denoise on with that graph (Bayer photos);
//   the decode column then includes the model run.
//   [--dehaze <-100..100>]: strength of the exported document.
//   [--dehaze-preview-samples]: time headless Fit and native ROI renders of --editor-photo.
//   [--gpu-debug-log]: the debug lines of alcedo.gpu (a Debug build writes the bands of each
//   export submission above the budget).
//   [--pipeline-cache-folder <folder>]: the Vulkan pipeline cache folder of the application
//   (#1289); the run reads the file of the device at start and writes it at the end.
// The photos render in list order; the first row shows the start cost.

#include <libraw/libraw.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "edit/graph/develop_color_transform.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/input/ai_denoise_model_session.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/drt_display.hpp"
#include "edit/runtime/executor_role.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "edit/runtime/render_progress.hpp"
#include "image/image_buffer.hpp"
#include "image/metadata_extractor.hpp"
#include "io/image/export_recipe.hpp"
#include "io/image/image_writer.hpp"
#include "utils/diagnostics/preview_performance.hpp"
#include "utils/logging/log.hpp"
#ifdef HAVE_VULKAN
#include "edit/runtime/dehaze_analysis_plan.hpp"
#include "edit/runtime/vulkan/vulkan_renderer.hpp"
#include "vulkan/vulkan_context.hpp"
#endif

namespace alcedo {
namespace {

using Clock = std::chrono::steady_clock;

auto Ms(Clock::time_point from, Clock::time_point to) -> double {
  return std::chrono::duration<double, std::milli>(to - from).count();
}

auto ReadBytes(const std::filesystem::path& path) -> std::vector<std::uint8_t> {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

/// The document of the export: the camera profile of the file and the edits of VulkanExportTest
/// (Exposure, Contrast, Shadows, Highlights, Saturation).
/// The installed model version of AI Denoise for the documents; empty: AI Denoise off.
std::string g_ai_denoise_version;

auto        MakeDocument(const std::vector<std::uint8_t>& bytes, const std::filesystem::path& path)
    -> std::shared_ptr<PipelineDocument> {
  auto raw = std::make_unique<LibRaw>();
  if (raw->open_buffer(bytes.data(), bytes.size()) != LIBRAW_SUCCESS) {
    throw std::runtime_error("LibRaw cannot open " + path.string());
  }
  RawRuntimeColorContext imported;
  MetadataExtractor::PopulateRuntimeContextFromOpenLibRaw(*raw, imported);
  auto document = std::make_shared<PipelineDocument>(CreateDefaultPipelineDocument());
  BindImportedCameraProfile(*document, imported);
  auto* grade = document->PrimaryGrade();
  if (grade == nullptr) {
    throw std::runtime_error("the Default document has no Color Grade");
  }
  const auto set = [&](const OperatorTypeId& type, const char* key, double value) {
    auto* adjustment = grade->FindAdjustmentByType(type);
    if (adjustment == nullptr) {
      throw std::runtime_error(std::string("no adjustment ") + key);
    }
    adjustment->LoadJson({{key, value}});
  };
  set(type_ids::Exposure(), "exposure_ev", 0.4);
  set(type_ids::Contrast(), "contrast", 20.0);
  set(type_ids::Shadows(), "shadows", 40.0);
  set(type_ids::Highlights(), "highlights", -30.0);
  set(type_ids::Saturation(), "saturation", 15.0);
  if (!g_ai_denoise_version.empty()) {
    document->Develop()->Params().ApplyAiDenoiseUpdate(DevelopAiDenoise{g_ai_denoise_version});
  }
  return document;
}

/// The host times of one render: its start, the progress events, and its end.
struct RenderTimes {
  Clock::time_point                start;
  std::optional<Clock::time_point> read_raw;
  std::optional<Clock::time_point> sensor;
  std::optional<Clock::time_point> lens;
  std::optional<Clock::time_point> color;
  std::optional<Clock::time_point> first_grade;
  std::optional<Clock::time_point> display;
  Clock::time_point                end;
  int                              width           = 0;
  int                              height          = 0;
  std::size_t                      submissions     = 0;
  double                           submission_ms   = 0.0;
  double                           largest_ms      = 0.0;
  /// Vulkan: the heap usage of the process, its budget, and the kept export memory, in MiB.
  double                           heap_used_mib   = 0.0;
  double                           heap_budget_mib = 0.0;
  double                           kept_mib        = 0.0;
  std::uint64_t                    dehaze_builds   = 0;
};

auto MakeRequest(const PipelineDocument& document, bool host_output, RenderTimes& times)
    -> PipelineApplyRequest {
  PipelineApplyRequest request;
  request.role                         = ExecutorRole::Batch;
  request.decode_res                   = DecodeRes::FULL;
  request.geometry.resolution.max_edge = 0;
  request.geometry.resolution.quality  = RenderQuality::Export;
  request.require_host_output          = host_output;
  if (const auto* drt = document.Drt()) {
    request.output_color = ExportColorProfileFromDrt(drt->Params().Params());
  }
  request.progress = [&times](const RenderProgress& progress) {
    const auto now = Clock::now();
    switch (progress.step) {
      case RenderStep::ReadRaw:
        times.read_raw = now;
        break;
      case RenderStep::AiDenoise:
        break;
      case RenderStep::Develop:
        switch (progress.group) {
          case DevelopGroup::Sensor:
            times.sensor = now;
            break;
          case DevelopGroup::LensAndGeometry:
            times.lens = now;
            break;
          case DevelopGroup::Color:
            times.color = now;
            break;
          case DevelopGroup::ColorGrade:
            if (!times.first_grade) {
              times.first_grade = now;
            }
            break;
          case DevelopGroup::Display:
            times.display = now;
            break;
        }
        break;
    }
  };
  return request;
}

void ReadSplit(PipelineExecutor& executor, RenderTimes& times) {
#ifdef HAVE_VULKAN
  if (auto* renderer = executor.DebugVulkanBatchRenderer(); renderer != nullptr) {
    times.dehaze_builds    = renderer->Device().PassStats().dehaze_analysis_build;
    const auto submissions = renderer->Device().CommandContext().SplitSubmissionMilliseconds();
    times.submissions      = submissions.size();
    times.submission_ms    = std::accumulate(submissions.begin(), submissions.end(), 0.0);
    times.largest_ms =
        submissions.empty() ? 0.0 : *std::max_element(submissions.begin(), submissions.end());
    auto&            backend = renderer->Device().Workspace().Device();
    const auto       memory  = backend.QueryDeviceMemory();
    constexpr double kMiB    = 1024.0 * 1024.0;
    times.heap_budget_mib    = static_cast<double>(memory.total_bytes) / kMiB;
    times.heap_used_mib      = static_cast<double>(memory.total_bytes - memory.free_bytes) / kMiB;
    times.kept_mib           = static_cast<double>(backend.KeptMemoryBytes()) / kMiB;
  }
#else
  (void)executor;
  (void)times;
#endif
}

auto RenderOnce(PipelineExecutor& executor, const PipelineGraphSnapshot& snapshot,
                const std::shared_ptr<ImageBuffer>& encoded, const PipelineDocument& document,
                bool host_output, RenderTimes& times) -> std::shared_ptr<ImageBuffer> {
  auto             request = MakeRequest(document, host_output, times);
  std::unique_lock lock(executor.GetRenderLock());
#ifdef HAVE_VULKAN
  if (auto* renderer = executor.DebugVulkanBatchRenderer()) {
    renderer->Device().ResetPassStats();
  }
#endif
  times.start = Clock::now();
  std::shared_ptr<ImageBuffer> pixels;
  if (host_output) {
    auto result = executor.ApplyImage(snapshot, encoded, request);
    pixels      = std::move(result.pixels);
  } else {
    pixels = executor.Apply(snapshot, encoded, request);
  }
  times.end = Clock::now();
  ReadSplit(executor, times);
  if (host_output) {
    if (!pixels || !pixels->cpu_data_valid_) {
      throw std::runtime_error("the export render has no host pixels");
    }
    times.width  = pixels->GetCPUData().cols;
    times.height = pixels->GetCPUData().rows;
  }
  return pixels;
}

auto Between(const std::optional<Clock::time_point>& from,
             const std::optional<Clock::time_point>& to) -> double {
  return from && to ? Ms(*from, *to) : -1.0;
}

auto Encode(const std::filesystem::path& source, const std::shared_ptr<ImageBuffer>& pixels,
            const ExportColorProfileConfig& color, const std::filesystem::path& output,
            ImageFormatType format) -> double {
  ExportFormatOptions options;
  options.format_        = format;
  options.quality_       = 95;
  options.bit_depth_     = ExportFormatOptions::BIT_DEPTH::BIT_16;
  options.tiff_compress_ = ExportFormatOptions::TIFF_COMPRESS::NONE;
  options.export_path_   = output;
  auto recipe            = ExportRecipe::FromLegacyOptions(options);
  recipe.output_color_   = color;
  const auto start       = Clock::now();
  ImageWriter::WriteImageToPath(source, pixels, recipe, recipe.output_color_);
  const double    ms = Ms(start, Clock::now());
  std::error_code error;
  std::filesystem::remove(output, error);
  return ms;
}

/// The backend name of the csv rows.
constexpr const char* kBackend = "vulkan";

struct Options {
  std::filesystem::path list;
  std::filesystem::path out;
  std::filesystem::path encode_dir;
  bool                  encode       = true;
  bool                  split_render = true;
  int                   repeat       = 1;
  std::filesystem::path editor_photo;
  std::filesystem::path ai_denoise_graph;
  bool                  gpu_debug_log = false;
  std::filesystem::path pipeline_cache_folder;
  float                 dehaze                 = 0.0f;
  bool                  dehaze_preview_samples = false;
};

auto ParseOptions(int argc, char** argv) -> Options {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string word = argv[i];
    const auto        next = [&]() -> std::string {
      if (i + 1 >= argc) {
        throw std::invalid_argument(word + " needs a value");
      }
      return argv[++i];
    };
    if (word == "--list") {
      options.list = next();
    } else if (word == "--out") {
      options.out = next();
    } else if (word == "--encode-dir") {
      options.encode_dir = next();
    } else if (word == "--no-encode") {
      options.encode = false;
    } else if (word == "--no-split-render") {
      options.split_render = false;
    } else if (word == "--repeat") {
      options.repeat = std::stoi(next());
    } else if (word == "--editor-photo") {
      options.editor_photo = next();
    } else if (word == "--ai-denoise-graph") {
      options.ai_denoise_graph = next();
    } else if (word == "--dehaze") {
      const auto  text     = next();
      std::size_t parsed   = 0;
      const auto  strength = std::stod(text, &parsed);
      if (parsed != text.size() || !DrtParamsModel::IsValidDehazeStrength(strength)) {
        throw std::invalid_argument("--dehaze must be in [-100, 100]");
      }
      options.dehaze = static_cast<float>(strength);
    } else if (word == "--dehaze-preview-samples") {
      options.dehaze_preview_samples = true;
    } else if (word == "--gpu-debug-log") {
      options.gpu_debug_log = true;
    } else if (word == "--pipeline-cache-folder") {
      options.pipeline_cache_folder = next();
    } else {
      throw std::invalid_argument("unknown argument " + word);
    }
  }
  if (options.list.empty() || options.out.empty()) {
    throw std::invalid_argument("--list and --out are required");
  }
  if (options.dehaze_preview_samples && options.editor_photo.empty()) {
    throw std::invalid_argument("--dehaze-preview-samples needs --editor-photo");
  }
  if (options.encode && options.encode_dir.empty()) {
    options.encode_dir = std::filesystem::temp_directory_path() / "alcedo_export_stage_benchmark";
  }
  return options;
}

struct Photo {
  std::string           input_class;
  std::filesystem::path path;
};

auto ReadList(const std::filesystem::path& list) -> std::vector<Photo> {
  std::ifstream      stream(list);
  std::vector<Photo> photos;
  std::string        line;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line.front() == '#') continue;
    const auto tab = line.find('\t');
    if (tab == std::string::npos) {
      throw std::runtime_error("list line without a tab: " + line);
    }
    photos.push_back({line.substr(0, tab), std::filesystem::u8path(line.substr(tab + 1))});
  }
  return photos;
}

#ifdef HAVE_VULKAN
/// Measure the editor renderer from owner update to completed host pixels on a decoded photo.
/// The benchmark has no window, compositor, or queued input.
void MeasureDehazePreview(PipelineExecutor& editor, PipelineDocument& document,
                          const std::shared_ptr<ImageBuffer>& encoded, PipelineLineageId lineage,
                          Extent2D edit_extent) {
  auto&         device = editor.DebugVulkanRenderer()->Device();
  auto&         params = document.Drt()->Params();
  std::uint64_t id     = 0;
  for (const bool detail : {false, true}) {
    for (const std::string_view group : {"cold", "warm", "settled"}) {
      struct GpuTimes {
        std::vector<double> analysis;
        std::vector<double> apply;
      };
      const auto gpu = std::make_shared<GpuTimes>();
      diag::PreviewPerformance::InstallRecordSink([gpu](const diag::PreviewRequestRecord& record) {
        for (const auto& pass : record.passes) {
          if (pass.gpu_status != diag::PreviewGpuTimeStatus::Available) {
            continue;
          }
          const auto ms = static_cast<double>(pass.gpu_ns) * 1e-6;
          if (pass.kind == diag::PreviewPassKind::DehazeAnalysis) {
            gpu->analysis.push_back(ms);
          } else if (pass.kind == diag::PreviewPassKind::DehazeApply) {
            gpu->apply.push_back(ms);
          }
        }
      });
      std::vector<double> times;
      std::uint64_t       builds  = 0;
      const int           samples = group == "cold" ? 10 : 30;
      for (int i = 0; i < samples; ++i) {
        std::unique_lock lock(editor.GetRenderLock());
        if (group == "cold") {
          auto& images = device.Workspace().Images();
          images.DropPublished(DehazeTransmissionId(document.Drt()->Id()));
          images.DropPublished(DehazeAtmosphereId(document.Drt()->Id()));
        }
        const auto start      = Clock::now();
        const auto input_time = diag::PreviewPerformance::NowNs();
        params.ApplyDehazeStrength(++id % 2 == 0 ? 50.0f : -50.0f);
        auto request = MakeQualityBaseApplyRequest({}, DocumentGeometryUse::ApplyCropAndRotation);
        request.require_host_output                         = true;
        request.submission.metadata.presentation_request_id = id;
        request.geometry.resolution.max_edge = group == "settled" && !detail ? 4096 : 1600;
        if (group != "settled") {
          request.submission.metadata.frame_role = FrameRole::InteractivePrimary;
        }
        if (detail) {
          const auto width  = std::min(1.0f, 1280.0f / edit_extent.width);
          const auto height = std::min(1.0f, 720.0f / edit_extent.height);
          request.geometry.view.visible_rect_in_edit_space = {
              (1.0f - width) * 0.5f, (1.0f - height) * 0.5f, width, height};
          request.submission.mode = FramePresentationMode::RoiFrame;
          if (group == "settled") {
            request.submission.metadata.frame_role = FrameRole::DetailPatch;
          }
        }

        const auto role    = group != "settled" ? diag::PreviewFrameRole::InteractivePrimary
                             : detail           ? diag::PreviewFrameRole::DetailPatch
                                                : diag::PreviewFrameRole::QualityBase;
        const auto quality = group != "settled" ? diag::PreviewQuality::Interactive
                             : detail           ? diag::PreviewQuality::Detail
                                                : diag::PreviewQuality::Quality;
        diag::PreviewPerformance::NoteSubmit(id, role, quality, group, true);
        diag::PreviewPerformance::NoteInputTimes(id, id, input_time, input_time);
        diag::PreviewPerformance::NoteWorkerStart(id);
        device.ResetPassStats();
        const auto snapshot = PipelineGraphSnapshot::Preview(document.Freeze(), 1, lineage,
                                                             transaction_chain_hash_t{});
        const auto result   = editor.ApplyImage(*snapshot, encoded, request);
        if (!result.pixels || !result.pixels->cpu_data_valid_) {
          throw std::runtime_error("headless preview did not complete with pixels");
        }
        times.push_back(Ms(start, Clock::now()));
        builds += device.PassStats().dehaze_analysis_build;
        diag::PreviewPerformance::NoteDisplayed(id);
      }
      if (builds != (group == "cold" ? static_cast<std::uint64_t>(samples) : 0u)) {
        throw std::runtime_error("unexpected Dehaze analysis build count in preview samples");
      }
      diag::PreviewPerformance::FlushWriter();
      diag::PreviewPerformance::InstallRecordSink({});
      const auto summarize = [](std::vector<double>& values) -> std::array<double, 2> {
        if (values.empty()) {
          return {-1.0, -1.0};
        }
        std::sort(values.begin(), values.end());
        const auto count = values.size();
        return {(values[(count - 1) / 2] + values[count / 2]) * 0.5,
                values[(count * 95 + 99) / 100 - 1]};
      };
      const auto [median, p95]                   = summarize(times);
      const auto [analysis_median, analysis_p95] = summarize(gpu->analysis);
      const auto [apply_median, apply_p95]       = summarize(gpu->apply);
      std::printf(
          "[preview] %s %.*s n=%d median=%.2f ms p95=%.2f ms builds=%llu "
          "gpu analysis n=%zu median=%.2f p95=%.2f apply n=%zu median=%.2f p95=%.2f ms\n",
          detail ? "detail" : "fit", static_cast<int>(group.size()), group.data(), samples, median,
          p95, static_cast<unsigned long long>(builds), gpu->analysis.size(), analysis_median,
          analysis_p95, gpu->apply.size(), apply_median, apply_p95);
    }
  }
}
#endif

auto Run(const Options& options) -> int {
  constexpr auto preference = AcceleratorBackendPreference::Vulkan;
  if (options.gpu_debug_log) {
    log::SetEnabled(log::Category::Gpu, log::Level::Debug, true);
  }
  if (!options.ai_denoise_graph.empty()) {
    const auto& session = PipelineExecutor::ProcessAiDenoiseSession();
    session->SetGraphLocator(
        [graph = options.ai_denoise_graph] { return AiDenoiseGraphLookup{graph, {}}; });
    g_ai_denoise_version = session->InstalledModelVersion();
  }
#ifdef HAVE_VULKAN
  vulkan::VulkanInitializationOptions::SetProcessPipelineCacheFolder(options.pipeline_cache_folder);
#endif
  const auto photos = ReadList(options.list);
  const bool trace_preview =
      options.dehaze_preview_samples || std::getenv("ALCEDO_PREVIEW_PERF_LOG") != nullptr;
  if (trace_preview) {
    diag::PreviewPerformance::Initialize();
  }
  if (options.encode) {
    std::filesystem::create_directories(options.encode_dir);
  }
  std::ofstream csv(options.out);
  csv << "backend,index,class,file,width,height,read_ms,decode_ms,sensor_ms,lens_ms,color_ms,"
         "grade_ms,display_download_ms,display_ms,download_ms,render_ms,render_nodl_ms,"
         "submissions,submission_gpu_ms,largest_submission_ms,jpeg_ms,tiff16_ms,"
         "dehaze_strength,dehaze_analysis_builds,heap_used_mib,kept_mib\n";

  // The editor with a photo open: its executor keeps the Develop result and the frame.
  std::optional<PipelineExecutor> editor;
  if (!options.editor_photo.empty()) {
    editor.emplace(ExecutorRole::Interactive);
    editor->SetAcceleratorBackendPreference(preference);
    auto       bytes    = ReadBytes(options.editor_photo);
    const auto document = MakeDocument(bytes, options.editor_photo);
    const auto encoded  = std::make_shared<ImageBuffer>(std::move(bytes));
    const auto lineage  = PipelineLineageId::Next();
    const auto snapshot =
        PipelineGraphSnapshot::Preview(document->Freeze(), 1, lineage, transaction_chain_hash_t{});
    auto request = MakeQualityBaseApplyRequest({}, DocumentGeometryUse::ApplyCropAndRotation);
    request.require_host_output = true;
    std::unique_lock lock(editor->GetRenderLock());
    const auto       start = Clock::now();
    const auto       result = editor->ApplyImage(*snapshot, encoded, request);
    lock.unlock();
    std::printf("[bench] editor photo %s rendered in %.1f ms\n",
                options.editor_photo.filename().string().c_str(), Ms(start, Clock::now()));
#ifdef HAVE_VULKAN
    if (options.dehaze_preview_samples) {
      MeasureDehazePreview(*editor, *document, encoded, lineage, result.geometry.edit_extent);
    }
#endif
  }

  const auto       executor_start = Clock::now();
  PipelineExecutor executor(ExecutorRole::Batch);
  executor.SetAcceleratorBackendPreference(preference);
  std::printf("[bench] backend %s, executor %.1f ms, %zu photos x %d\n", kBackend,
              Ms(executor_start, Clock::now()), photos.size(), options.repeat);

  int index = 0;
  for (int pass = 0; pass < options.repeat; ++pass) {
    for (const auto& photo : photos) {
      const auto   read_start = Clock::now();
      auto         bytes      = ReadBytes(photo.path);
      const double read_ms    = Ms(read_start, Clock::now());
      const auto   document   = MakeDocument(bytes, photo.path);
      document->Drt()->Params().ApplyDehazeStrength(options.dehaze);
      const auto   encoded    = std::make_shared<ImageBuffer>(std::move(bytes));
      const auto   snapshot   = PipelineGraphSnapshot::Preview(
          document->Freeze(), 1, PipelineLineageId::Next(), transaction_chain_hash_t{});

      RenderTimes export_times;
      auto        pixels = RenderOnce(executor, *snapshot, encoded, *document, true, export_times);
      RenderTimes no_download;
      if (options.split_render) {
        (void)RenderOnce(executor, *snapshot, encoded, *document, false, no_download);
      }

      double jpeg_ms = -1.0;
      double tiff_ms = -1.0;
      if (options.encode) {
        const auto color = ExportColorProfileFromDrt(document->Drt()->Params().Params());
        jpeg_ms          = Encode(photo.path, pixels, color, options.encode_dir / "bench.jpg",
                                  ImageFormatType::JPEG);
        tiff_ms          = Encode(photo.path, pixels, color, options.encode_dir / "bench.tif",
                                  ImageFormatType::TIFF);
      }
      pixels.reset();

      const double display_download = Between(export_times.display, export_times.end);
      const double display_only =
          options.split_render ? Between(no_download.display, no_download.end) : -1.0;
      const double download = options.split_render ? display_download - display_only : -1.0;
      csv << kBackend << ',' << index << ',' << photo.input_class << ','
          << photo.path.filename().string() << ',' << export_times.width << ','
          << export_times.height << ',' << read_ms << ','
          << Between(export_times.read_raw, export_times.sensor) << ','
          << Between(export_times.sensor, export_times.lens) << ','
          << Between(export_times.lens, export_times.color) << ','
          << Between(export_times.color, export_times.first_grade) << ','
          << Between(export_times.first_grade, export_times.display) << ',' << display_download
          << ',' << display_only << ',' << download << ','
          << Ms(export_times.start, export_times.end) << ','
          << (options.split_render ? Ms(no_download.start, no_download.end) : -1.0) << ','
          << export_times.submissions << ',' << export_times.submission_ms << ','
          << export_times.largest_ms << ',' << jpeg_ms << ',' << tiff_ms << ',' << options.dehaze
          << ',' << export_times.dehaze_builds << ',' << export_times.heap_used_mib << ','
          << export_times.kept_mib << '\n';
      csv.flush();
      std::printf(
          "[bench] %3d %-6s %-28s render %8.1f ms (decode %7.1f, sensor %7.1f, "
          "display+dl %7.1f, dl %7.1f) jpeg %7.1f tiff %7.1f largest %5.2f heap %.0f/%.0f kept "
          "%.0f MiB\n",
          index, photo.input_class.c_str(), photo.path.filename().string().c_str(),
          Ms(export_times.start, export_times.end),
          Between(export_times.read_raw, export_times.sensor),
          Between(export_times.sensor, export_times.lens), display_download, download, jpeg_ms,
          tiff_ms, export_times.largest_ms, export_times.heap_used_mib,
          export_times.heap_budget_mib, export_times.kept_mib);
      std::fflush(stdout);
      ++index;
    }
  }
#ifdef HAVE_VULKAN
  if (vulkan::VulkanContext::IsCreated()) {
    vulkan::VulkanContext::Instance().StorePipelineCache();
  }
#endif
  if (trace_preview) {
    diag::PreviewPerformance::Shutdown();
  }
  return 0;
}

}  // namespace
}  // namespace alcedo

auto main(int argc, char** argv) -> int {
  try {
    return alcedo::Run(alcedo::ParseOptions(argc, argv));
  } catch (const std::exception& error) {
    std::fprintf(stderr, "[bench] error: %s\n", error.what());
    return 1;
  }
}
