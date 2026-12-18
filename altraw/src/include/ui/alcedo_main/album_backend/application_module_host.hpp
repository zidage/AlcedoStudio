//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <QWindow>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>

class QQmlEngine;

#include "app/ai_model_package_service.hpp"
#include "app/ai_provider_profile.hpp"
#include "app/camera_profile_library_service.hpp"
#include "app/download_service.hpp"
#include "app/editor_session_bootstrap.hpp"
#include "app/lut_library_service.hpp"
#include "app/lut_package_service.hpp"
#include "app/model_download_service.hpp"
#include "app/preset_library_service.hpp"
#include "app/project_package_backend.hpp"
#include "app/update_service.hpp"
#include "ui/alcedo_main/album_backend/adjustment_transfer_controller.hpp"
#include "ui/alcedo_main/album_backend/agent_control_owner.hpp"
#include "ui/alcedo_main/album_backend/ai_model_download_task_publisher.hpp"
#include "ui/alcedo_main/album_backend/application_close_coordinator.hpp"
#include "ui/alcedo_main/album_backend/background_task_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_ai_denoise_control.hpp"
#include "ui/alcedo_main/album_backend/editor_ai_mask_tool.hpp"
#include "ui/alcedo_main/album_backend/editor_behavior_preferences.hpp"
#include "ui/alcedo_main/album_backend/editor_comparison_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_session_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_session_render_scheduler_port.hpp"
#include "ui/alcedo_main/album_backend/editor_viewport_placeholder.hpp"
#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "ui/alcedo_main/album_backend/export_ai_denoise_control.hpp"
#include "ui/alcedo_main/album_backend/export_queue.hpp"
#include "ui/alcedo_main/album_backend/export_recipe_builder.hpp"
#include "ui/alcedo_main/album_backend/folder_controller.hpp"
#include "ui/alcedo_main/album_backend/image_controller.hpp"
#include "ui/alcedo_main/album_backend/import_export.hpp"
#include "ui/alcedo_main/album_backend/interaction_policy_controller.hpp"
#include "ui/alcedo_main/album_backend/library_behavior_preferences.hpp"
#include "ui/alcedo_main/album_backend/library_display_model.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/library_mutation_operations.hpp"
#include "ui/alcedo_main/album_backend/library_view_preferences.hpp"
#include "ui/alcedo_main/album_backend/log_folder_controller.hpp"
#include "ui/alcedo_main/album_backend/lut_library_controller.hpp"
#include "ui/alcedo_main/album_backend/lut_library_model.hpp"
#include "ui/alcedo_main/album_backend/lut_preview_controller.hpp"
#include "ui/alcedo_main/album_backend/model_download_controller.hpp"
#include "ui/alcedo_main/album_backend/mount_scan_coordinator.hpp"
#include "ui/alcedo_main/album_backend/nikon_he_recovery_controller.hpp"
#include "ui/alcedo_main/album_backend/photo_stack_controller.hpp"
#include "ui/alcedo_main/album_backend/preset_controller.hpp"
#include "ui/alcedo_main/album_backend/preset_preview_controller.hpp"
#include "ui/alcedo_main/album_backend/project_launch_coordinator.hpp"
#include "ui/alcedo_main/album_backend/project_maintenance_controller.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "ui/alcedo_main/album_backend/raw_import_look_settings_model.hpp"
#include "ui/alcedo_main/album_backend/search_controller.hpp"
#include "ui/alcedo_main/album_backend/semantic_generation_controller.hpp"
#include "ui/alcedo_main/album_backend/stats_engine.hpp"
#include "ui/alcedo_main/album_backend/workspace_router.hpp"

namespace altraw::ui {

/// Process-local UI module composition root. Owns module lifecycle and exposes
/// typed module accessors for QML (`appModules`). Does not forward module
/// actions or mirror module-specific state.
class ApplicationModuleHost final : public QObject {
  Q_OBJECT
  Q_PROPERTY(ProjectModule* project READ project CONSTANT)
  Q_PROPERTY(LibraryModule* library READ library CONSTANT)
  Q_PROPERTY(LibraryDisplayModel* libraryDisplayModel READ library_display CONSTANT)
  Q_PROPERTY(PhotoStackController* photoStacks READ photo_stacks CONSTANT)
  Q_PROPERTY(FolderController* folders READ folders CONSTANT)
  Q_PROPERTY(ImageController* images READ images CONSTANT)
  Q_PROPERTY(StatsEngine* stats READ stats CONSTANT)
  Q_PROPERTY(SearchController* search READ search CONSTANT)
  Q_PROPERTY(ImportExportHandler* importExport READ import_export CONSTANT)
  Q_PROPERTY(NikonHeRecoveryController* nikonHeRecovery READ nikon_he_recovery CONSTANT)
  Q_PROPERTY(BackgroundTaskController* backgroundTasks READ background_tasks CONSTANT)
  Q_PROPERTY(ProjectMaintenanceController* maintenance READ maintenance CONSTANT)
  Q_PROPERTY(InteractionPolicyController* interactionPolicy READ interaction_policy CONSTANT)
  /// The error records of the backend and the backend error dialog (#1299).
  Q_PROPERTY(ErrorRecordService* errorRecords READ error_records CONSTANT)
  /// Turn-taking control between the user and an automation agent in the GUI session.
  Q_PROPERTY(AgentControlOwner* agentControl READ agent_control CONSTANT)
  Q_PROPERTY(ModelDownloadController* modelDownload READ model_download CONSTANT)
  Q_PROPERTY(altraw::UpdateService* updates READ updates CONSTANT)
  Q_PROPERTY(altraw::LutLibraryService* lutLibrary READ lut_library CONSTANT)
  Q_PROPERTY(altraw::LutPackageService* lutPackages READ lut_packages CONSTANT)
  /// DCP library folder and its scans (Settings > LUTs and Color Management).
  Q_PROPERTY(
      altraw::CameraProfileLibraryService* cameraProfiles READ camera_profiles CONSTANT)
  /// Preset folder, its inventory, and its package cache (edit presets plan, PS1).
  Q_PROPERTY(altraw::PresetLibraryService* presetLibrary READ preset_library CONSTANT)
  /// Preset browser rows and commands of the Versions panel (edit presets plan, PS2).
  Q_PROPERTY(PresetController* presets READ presets CONSTANT)
  /// Signed AI model package feed and the AI Mask model set install (AI Models plan, AM1).
  Q_PROPERTY(altraw::AiModelPackageService* aiModelPackages READ ai_model_packages CONSTANT)
  /// LUT browser rows over lutLibrary; one instance shared by every LUT surface (plan 6.4).
  Q_PROPERTY(LutLibraryModel* lutBrowser READ lut_browser CONSTANT)
  /// The Color Grade target of LUT application, read from editorSession.
  Q_PROPERTY(LutLibraryController* lutTarget READ lut_target CONSTANT)
  /// Previews of every LUT on the open photo for the LUT browser tiles (issue #598).
  Q_PROPERTY(LutPreviewController* lutPreview READ lut_preview CONSTANT)
  /// Preset browser previews of the open photo (edit presets plan, PS3).
  Q_PROPERTY(PresetPreviewController* presetPreview READ preset_preview CONSTANT)
  /// Preset previews of the first library photo of the Apply Preset dialog (plan, PS4).
  Q_PROPERTY(PresetPreviewController* presetDialogPreview READ preset_dialog_preview CONSTANT)
  Q_PROPERTY(SemanticGenerationController* semanticGeneration READ semantic_generation CONSTANT)
  Q_PROPERTY(
      altraw::AiProviderProfileController* aiProviderProfiles READ ai_provider_profiles CONSTANT)
  Q_PROPERTY(AdjustmentTransferController* adjustmentTransfer READ adjustment_transfer CONSTANT)
  Q_PROPERTY(EditorSessionController* editorSession READ editor_session CONSTANT)
  /// The editor comparison of the open image (Compare actions, panel, and view).
  Q_PROPERTY(EditorComparisonController* editorComparison READ editor_comparison CONSTANT)
  /// The AI Mask tool of the open image (SM9 MVP).
  Q_PROPERTY(EditorAiMaskTool* aiMaskTool READ ai_mask_tool CONSTANT)
  Q_PROPERTY(EditorAiDenoiseControl* editorAiDenoise READ editor_ai_denoise CONSTANT)
  /// Turn Off AI Denoise of the export queue items (AI Denoise plan, DN8).
  Q_PROPERTY(ExportAiDenoiseControl* exportAiDenoise READ export_ai_denoise CONSTANT)
  /// The image of the editor viewport before the first frame of a photo (AI Denoise plan, DN14).
  Q_PROPERTY(EditorViewportPlaceholder* editorPlaceholder READ editor_placeholder CONSTANT)
  Q_PROPERTY(WorkspaceRouter* workspaceRouter READ workspace_router CONSTANT)
  Q_PROPERTY(EditorBehaviorPreferences* editorBehavior READ editor_behavior CONSTANT)
  /// Library defaults (the default action of Import Folder, #1077).
  Q_PROPERTY(LibraryBehaviorPreferences* libraryBehavior READ library_behavior CONSTANT)
  /// Library view settings (the layout of the ungrouped Library grid).
  Q_PROPERTY(LibraryViewPreferences* libraryView READ library_view CONSTANT)
  /// The RAW Import section of Settings > Default Behavior: the look of new RAW imports (#920).
  Q_PROPERTY(RawImportLookSettingsModel* rawImportLook READ raw_import_look CONSTANT)
  /// The Open Log Folder action of Settings > About.
  Q_PROPERTY(LogFolderController* logFolder READ log_folder CONSTANT)
  /// Project open and create launch state and requests.
  Q_PROPERTY(ProjectLaunchCoordinator* projectLaunch READ project_launch CONSTANT)
  /// Application quit decision and the editor finalize sequence of a window or project close.
  Q_PROPERTY(ApplicationCloseCoordinator* applicationClose READ application_close CONSTANT)
  /// Library delete targets, delete scope, post-delete pruning, and rating rules.
  Q_PROPERTY(LibraryMutationOperations* libraryMutations READ library_mutations CONSTANT)
  /// The export queue of the export panel.
  Q_PROPERTY(ExportQueue* exportQueue READ export_queue CONSTANT)
  /// Export option defaults, limits, and checks, and the export start of the panel.
  Q_PROPERTY(ExportRecipeBuilder* exportRecipe READ export_recipe CONSTANT)

 public:
  struct LifecycleEvent {
    enum class Kind { Constructed, Destroyed };
    Kind        kind;
    std::string type_name;
    const void* object = nullptr;
  };
  using LifecycleObserver = std::function<void(const LifecycleEvent&)>;

  /// Construction options of the package services: the two LUT services and the AI model
  /// package service. An empty factory selects the production options: the home library root
  /// and the build-configured signed feeds. When the LUT package options have no downloader,
  /// the host supplies the shared DownloadService admission; the AI model package options get
  /// the shared admission and the AI model directory when they have none. Tests use these
  /// factories to point the services at a temporary root and a local feed.
  struct PackageServiceFactories {
    std::function<altraw::LutLibraryServiceOptions()>     library_options;
    std::function<altraw::LutPackageServiceOptions()>     package_options;
    std::function<altraw::AiModelPackageServiceOptions()> ai_model_package_options;
    /// Preset library options; the host sets the LUT reference lookup when it has none.
    std::function<altraw::PresetLibraryServiceOptions()>  preset_library_options;
  };

  /// @param mount_watcher The mode of the mount directory watcher (MountWatcherMode). Only the
  ///        headless host passes kOff (`--mount-watcher off`).
  explicit ApplicationModuleHost(QObject* parent = nullptr, LifecycleObserver observer = {},
                                 PackageServiceFactories package_services = {},
                                 MountWatcherMode        mount_watcher    = MountWatcherMode::kOn);
  ~ApplicationModuleHost() override;

  // Typed accessors (C++ / tests).
  [[nodiscard]] auto project() -> ProjectModule* { return project_.get(); }
  [[nodiscard]] auto project() const -> const ProjectModule* { return project_.get(); }
  /// C++ command owner; QML stack controls remain unavailable until all layouts are complete.
  [[nodiscard]] auto photo_stacks() -> PhotoStackController* { return photo_stacks_.get(); }
  [[nodiscard]] auto library() -> LibraryModule* { return library_.get(); }
  [[nodiscard]] auto library() const -> const LibraryModule* { return library_.get(); }
  /// The library-owned display model, registered once for all layouts.
  [[nodiscard]] auto library_display() -> LibraryDisplayModel* { return library_->display_model(); }
  [[nodiscard]] auto folders() -> FolderController* { return folders_.get(); }
  [[nodiscard]] auto images() -> ImageController* { return images_.get(); }
  [[nodiscard]] auto stats() -> StatsEngine* { return stats_.get(); }
  [[nodiscard]] auto search() -> SearchController* { return search_.get(); }
  [[nodiscard]] auto import_export() -> ImportExportHandler* { return import_export_.get(); }
  [[nodiscard]] auto nikon_he_recovery() -> NikonHeRecoveryController* {
    return nikon_he_recovery_.get();
  }
  [[nodiscard]] auto error_records() -> ErrorRecordService* { return error_records_.get(); }
  [[nodiscard]] auto background_tasks() -> BackgroundTaskController* {
    return background_tasks_.get();
  }
  [[nodiscard]] auto maintenance() -> ProjectMaintenanceController* { return maintenance_.get(); }
  [[nodiscard]] auto interaction_policy() -> InteractionPolicyController* {
    return interaction_policy_.get();
  }
  [[nodiscard]] auto agent_control() -> AgentControlOwner* { return agent_control_.get(); }
  [[nodiscard]] auto mount_scans() -> MountScanCoordinator* { return mount_scans_.get(); }
  [[nodiscard]] auto model_download() -> ModelDownloadController* { return model_download_.get(); }
  [[nodiscard]] auto updates() -> altraw::UpdateService* { return updates_.get(); }
  [[nodiscard]] auto lut_library() -> altraw::LutLibraryService* { return lut_library_.get(); }
  [[nodiscard]] auto lut_packages() -> altraw::LutPackageService* { return lut_packages_.get(); }
  [[nodiscard]] auto camera_profiles() -> altraw::CameraProfileLibraryService* {
    return camera_profiles_.get();
  }
  [[nodiscard]] auto preset_library() -> altraw::PresetLibraryService* {
    return preset_library_.get();
  }
  [[nodiscard]] auto ai_model_packages() -> altraw::AiModelPackageService* {
    return ai_model_packages_.get();
  }
  [[nodiscard]] auto semantic_generation() -> SemanticGenerationController* {
    return semantic_generation_.get();
  }
  [[nodiscard]] auto ai_provider_profiles() -> altraw::AiProviderProfileController* {
    return ai_provider_profiles_.get();
  }
  [[nodiscard]] auto adjustment_transfer() -> AdjustmentTransferController* {
    return adjustment_transfer_.get();
  }
  [[nodiscard]] auto presets() -> PresetController* { return presets_.get(); }

  [[nodiscard]] auto editor_session() -> EditorSessionController* { return editor_session_.get(); }
  [[nodiscard]] auto editor_comparison() -> EditorComparisonController* {
    return editor_comparison_.get();
  }
  [[nodiscard]] auto ai_mask_tool() -> EditorAiMaskTool* { return ai_mask_tool_.get(); }
  [[nodiscard]] auto editor_ai_denoise() -> EditorAiDenoiseControl* { return ai_denoise_.get(); }
  [[nodiscard]] auto export_ai_denoise() -> ExportAiDenoiseControl* {
    return export_ai_denoise_.get();
  }
  [[nodiscard]] auto editor_placeholder() -> EditorViewportPlaceholder* {
    return editor_placeholder_.get();
  }
  [[nodiscard]] auto lut_browser() -> LutLibraryModel* { return lut_browser_.get(); }
  [[nodiscard]] auto lut_target() -> LutLibraryController* { return lut_target_.get(); }
  [[nodiscard]] auto lut_preview() -> LutPreviewController* { return lut_preview_.get(); }
  [[nodiscard]] auto preset_preview() -> PresetPreviewController* { return preset_preview_.get(); }
  [[nodiscard]] auto preset_dialog_preview() -> PresetPreviewController* {
    return preset_dialog_preview_.get();
  }
  [[nodiscard]] auto workspace_router() -> WorkspaceRouter* { return workspace_router_.get(); }
  [[nodiscard]] auto editor_behavior() -> EditorBehaviorPreferences* {
    return editor_behavior_.get();
  }
  [[nodiscard]] auto library_behavior() -> LibraryBehaviorPreferences* {
    return library_behavior_.get();
  }
  [[nodiscard]] auto library_view() -> LibraryViewPreferences* { return library_view_.get(); }
  [[nodiscard]] auto raw_import_look() -> RawImportLookSettingsModel* {
    return raw_import_look_.get();
  }
  [[nodiscard]] auto log_folder() -> LogFolderController* { return log_folder_.get(); }
  [[nodiscard]] auto project_launch() -> ProjectLaunchCoordinator* { return project_launch_.get(); }
  [[nodiscard]] auto application_close() -> ApplicationCloseCoordinator* {
    return application_close_.get();
  }
  [[nodiscard]] auto library_mutations() -> LibraryMutationOperations* {
    return library_mutations_.get();
  }
  [[nodiscard]] auto export_queue() -> ExportQueue* { return export_queue_.get(); }
  [[nodiscard]] auto export_recipe() -> ExportRecipeBuilder* { return export_recipe_.get(); }
  /// Phase 5A application-layer editor session (owned by the host, not QML).
  [[nodiscard]] auto editor_session_service() -> altraw::EditorSessionService* {
    return editor_session_runtime_ ? editor_session_runtime_->service.get() : nullptr;
  }
  [[nodiscard]] auto editor_render_coordinator() -> altraw::EditorRenderCoordinator* {
    return editor_session_runtime_ ? editor_session_runtime_->coordinator.get() : nullptr;
  }
  /// First-frame scheduler (null when runtime uses bootstrap only).
  [[nodiscard]] auto editor_session_scheduler() -> EditorSessionRenderSchedulerPort* {
    return editor_session_scheduler_.get();
  }

  /// True when no background task runs, no import runs, and no export is in flight. The agent
  /// control task marks control, not work, so it does not count.
  [[nodiscard]] auto IsIdle() const -> bool;

  // Explicitly idempotent so the application can shut down modules before the
  // QML engine is torn down. The destructor calls the same path.
  void Shutdown();

  /// Register the album thumbnail `image://alcedo-thumb/` provider on @p engine.
  /// Safe to call once per engine; the engine takes ownership of the provider.
  void AttachQmlEngine(QQmlEngine* engine);

  /// The LUT previews (Windows display ICC plan, W5) and the thumbnails of the grid, the
  /// filmstrip, and the search results (W6) convert to the display destination of
  /// @p window, the main window. Call once after the QML root loads.
  void               AttachDisplayWindow(QWindow* window);

 private:
  void RecordConstruction(const char* type_name, const void* object);
  void RecordDestruction(const char* type_name, const void* object);
  void ShutdownModules();
  /// Removes the runtime workspace that ShutdownModules recorded in
  /// pending_workspace_removal_. Called by the destructor after ProjectModule (the last owner
  /// of the project services and their DuckDB file) is destroyed, because Windows cannot
  /// delete an open file. A failure is written with qCWarning(projectLog) (path and OS error),
  /// followed by one qCWarning(projectLog) per file that still cannot be removed (on Windows with
  /// the processes that hold it). It is not retried. Clears pending_workspace_removal_.
  void RemovePendingWorkspace();
  /// Start the mount scans of an entered project that is not loading, and stop them otherwise.
  void SyncMountScans();

  // Owned in construction dependency order. Destroyed in reverse.
  std::unique_ptr<BackgroundTaskController>            background_tasks_;
  std::unique_ptr<InteractionPolicyController>         interaction_policy_;
  std::unique_ptr<AgentControlOwner>                   agent_control_;
  std::unique_ptr<altraw::DownloadService>             download_service_;
  std::unique_ptr<altraw::ModelDownloadService>        model_download_service_;
  std::unique_ptr<altraw::UpdateService>               updates_;
  std::unique_ptr<altraw::LutLibraryService>           lut_library_;
  std::unique_ptr<altraw::LutPackageService>           lut_packages_;
  /// Saves read LUT references from lut_library_, so it is destroyed before lut_library_.
  std::unique_ptr<altraw::PresetLibraryService>        preset_library_;
  std::unique_ptr<altraw::CameraProfileLibraryService> camera_profiles_;
  std::unique_ptr<ProjectModule>                       project_;
  std::unique_ptr<ErrorRecordService>                  error_records_;
  std::unique_ptr<LibraryModule>                       library_;
  std::unique_ptr<PhotoStackController>                photo_stacks_;
  std::unique_ptr<FolderController>                    folders_;
  std::unique_ptr<ImageController>                     images_;
  std::unique_ptr<StatsEngine>                         stats_;
  std::unique_ptr<SearchController>                    search_;
  std::unique_ptr<ModelDownloadController>             model_download_;
  std::unique_ptr<altraw::AiModelPackageService>       ai_model_packages_;
  std::unique_ptr<AiModelDownloadTaskPublisher>        ai_model_download_tasks_;
  std::unique_ptr<altraw::AiProviderProfileController> ai_provider_profiles_;
  std::unique_ptr<SemanticGenerationController>        semantic_generation_;
  std::unique_ptr<ImportExportHandler>                 import_export_;
  std::unique_ptr<ExportQueue>                         export_queue_;
  std::unique_ptr<ExportRecipeBuilder>                 export_recipe_;
  std::unique_ptr<NikonHeRecoveryController>           nikon_he_recovery_;
  std::unique_ptr<AdjustmentTransferController>        adjustment_transfer_;
  /// Reads the Copy dialog model of adjustment_transfer_, so it is destroyed before it.
  std::unique_ptr<PresetController>                    presets_;
  std::unique_ptr<altraw::EditorSessionRuntime>        editor_session_runtime_;
  std::shared_ptr<EditorSessionRenderSchedulerPort>    editor_session_scheduler_;
  std::unique_ptr<EditorSessionController>             editor_session_;
  std::unique_ptr<EditorComparisonController>          editor_comparison_;
  std::unique_ptr<EditorAiMaskTool>                    ai_mask_tool_;
  std::unique_ptr<EditorAiDenoiseControl>              ai_denoise_;
  std::unique_ptr<ExportAiDenoiseControl>              export_ai_denoise_;
  /// Shared with the image provider of the QML engine, which can outlive the host.
  std::shared_ptr<EditorPlaceholderImage>              editor_placeholder_image_;
  std::unique_ptr<EditorViewportPlaceholder>           editor_placeholder_;
  std::unique_ptr<LutLibraryModel>                     lut_browser_;
  std::unique_ptr<LutLibraryController>                lut_target_;
  std::unique_ptr<LutPreviewController>                lut_preview_;
  std::unique_ptr<PresetPreviewController>             preset_preview_;
  std::unique_ptr<PresetPreviewController>             preset_dialog_preview_;
  std::unique_ptr<WorkspaceRouter>                     workspace_router_;
  std::unique_ptr<EditorBehaviorPreferences>           editor_behavior_;
  std::unique_ptr<LibraryBehaviorPreferences>          library_behavior_;
  std::unique_ptr<LibraryViewPreferences>              library_view_;
  std::unique_ptr<RawImportLookSettingsModel>          raw_import_look_;
  std::unique_ptr<LogFolderController>                 log_folder_;
  std::unique_ptr<ProjectLaunchCoordinator>            project_launch_;
  std::unique_ptr<ApplicationCloseCoordinator>         application_close_;
  std::unique_ptr<ProjectMaintenanceService>           maintenance_service_;
  std::unique_ptr<ProjectMaintenanceController>        maintenance_;
  std::unique_ptr<LibraryMutationOperations>           library_mutations_;
  // Holds the mount service and the import service of the project while a scan runs, so it
  // stops before the project closes and is destroyed before the modules above.
  std::unique_ptr<MountScanCoordinator>                mount_scans_;

  LifecycleObserver                                    lifecycle_observer_{};
  bool                                                 shutting_down_ = false;
  // Runtime workspace of the loaded project at shutdown; the destructor removes it.
  std::filesystem::path                                pending_workspace_removal_{};
  project_pack::ProjectWorkspaceLock                   pending_workspace_owner_{};
  // Loads the Lensfun database off the UI thread at startup (#960); the destructor joins it.
  std::thread                                          lensfun_preload_{};
};

}  // namespace altraw::ui
