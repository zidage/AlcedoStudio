//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/application_module_qml_types.hpp"

#include <qqml.h>

#include "app/ai_provider_profile.hpp"
#include "ui/alcedo_main/album_backend/agent_control_owner.hpp"
#include "ui/alcedo_main/album_backend/application_module_host.hpp"
#include "ui/alcedo_main/album_backend/editor_ai_mask_tool.hpp"
#include "ui/alcedo_main/album_backend/editor_color_probe_model.hpp"
#include "ui/alcedo_main/album_backend/editor_detail_inspector.hpp"
#include "ui/alcedo_main/album_backend/editor_eyedropper_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_inspect_cards_model.hpp"
#include "ui/alcedo_main/album_backend/editor_mask_creation_adapter.hpp"
#include "ui/alcedo_main/album_backend/library_display_model.hpp"
#include "ui/alcedo_main/album_backend/photo_stack_controller.hpp"
#include "ui/alcedo_main/album_backend/project_maintenance_controller.hpp"
#include "ui/alcedo_main/album_backend/project_maintenance_model.hpp"
#include "ui/alcedo_main/shortcut_registry.hpp"

namespace alcedo::ui {

void RegisterApplicationModuleTypes() {
  RegisterShortcutRegistryQmlType();
  qmlRegisterUncreatableType<ProjectMaintenanceController>(
      "Alcedo.Main", 1, 0, "ProjectMaintenanceController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<ProjectMaintenanceModel>(
      "Alcedo.Main", 1, 0, "ProjectMaintenanceModel", "Owned by ProjectMaintenanceController");
  qmlRegisterUncreatableType<ProjectModule>("Alcedo.Main", 1, 0, "ProjectModule",
                                            "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<LibraryModule>("Alcedo.Main", 1, 0, "LibraryModule",
                                            "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<FolderController>("Alcedo.Main", 1, 0, "FolderController",
                                               "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<ImageController>("Alcedo.Main", 1, 0, "ImageController",
                                              "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<StatsEngine>("Alcedo.Main", 1, 0, "StatsEngine",
                                          "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<LibraryDisplayModel>("Alcedo.Main", 1, 0, "LibraryDisplayModel",
                                                  "Owned by LibraryModule");
  qmlRegisterUncreatableType<PhotoStackController>("Alcedo.Main", 1, 0, "PhotoStackController",
                                                   "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<SearchController>("Alcedo.Main", 1, 0, "SearchController",
                                               "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<ImportExportHandler>("Alcedo.Main", 1, 0, "ImportExportHandler",
                                                  "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<NikonHeRecoveryController>(
      "Alcedo.Main", 1, 0, "NikonHeRecoveryController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<BackgroundTaskController>(
      "Alcedo.Main", 1, 0, "BackgroundTaskController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<InteractionPolicyController>(
      "Alcedo.Main", 1, 0, "InteractionPolicyController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<AgentControlOwner>("Alcedo.Main", 1, 0, "AgentControlOwner",
                                                "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<ModelDownloadController>(
      "Alcedo.Main", 1, 0, "ModelDownloadController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<alcedo::UpdateService>(
      "Alcedo.Main", 1, 0, "UpdateService", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<SemanticGenerationController>(
      "Alcedo.Main", 1, 0, "SemanticGenerationController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<alcedo::AiProviderProfileController>(
      "Alcedo.Main", 1, 0, "AiProviderProfileController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<AdjustmentTransferController>(
      "Alcedo.Main", 1, 0, "AdjustmentTransferController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<AdjustmentTransferDialogModel>(
      "Alcedo.Main", 1, 0, "AdjustmentTransferDialogModel",
      "Owned by AdjustmentTransferController");
  qmlRegisterUncreatableType<PresetController>("Alcedo.Main", 1, 0, "PresetController",
                                               "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<PresetListModel>("Alcedo.Main", 1, 0, "PresetListModel",
                                              "Owned by PresetController");
  qmlRegisterUncreatableType<PresetPreviewController>(
      "Alcedo.Main", 1, 0, "PresetPreviewController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<EditorSessionController>(
      "Alcedo.Main", 1, 0, "EditorSessionController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<EditorComparisonController>(
      "Alcedo.Main", 1, 0, "EditorComparisonController", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<EditorAiMaskTool>("Alcedo.Main", 1, 0, "EditorAiMaskTool",
                                               "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<EditorMaskCreationAdapter>(
      "Alcedo.Main", 1, 0, "EditorMaskCreationAdapter", "Owned by EditorSessionController");
  qmlRegisterUncreatableType<EditorScopeController>("Alcedo.Main", 1, 0, "EditorScopeController",
                                                    "Owned by EditorSessionController");
  qmlRegisterUncreatableType<EditorInspectCardsModel>(
      "Alcedo.Main", 1, 0, "EditorInspectCardsModel", "Owned by EditorSessionController");
  qmlRegisterUncreatableType<EditorColorProbeModel>("Alcedo.Main", 1, 0, "EditorColorProbeModel",
                                                    "Owned by EditorSessionController");
  qmlRegisterUncreatableType<EditorDetailInspector>("Alcedo.Main", 1, 0, "EditorDetailInspector",
                                                    "Owned by EditorSessionController");
  qmlRegisterUncreatableType<EditorCurveHistogramController>(
      "Alcedo.Main", 1, 0, "EditorCurveHistogramController", "Owned by EditorSessionController");
  qmlRegisterUncreatableType<EditorEyedropperController>(
      "Alcedo.Main", 1, 0, "EditorEyedropperController", "Owned by EditorSessionController");
  qmlRegisterUncreatableType<WorkspaceRouter>("Alcedo.Main", 1, 0, "WorkspaceRouter",
                                              "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<EditorBehaviorPreferences>(
      "Alcedo.Main", 1, 0, "EditorBehaviorPreferences", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<LibraryBehaviorPreferences>(
      "Alcedo.Main", 1, 0, "LibraryBehaviorPreferences", "Owned by ApplicationModuleHost");
  qmlRegisterUncreatableType<LibraryViewPreferences>(
      "Alcedo.Main", 1, 0, "LibraryViewPreferences", "Owned by ApplicationModuleHost");
}

}  // namespace alcedo::ui
