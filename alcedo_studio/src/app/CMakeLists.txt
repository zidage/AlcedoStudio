# Application-service target ownership.
# The source and binary roots are defined by the source build root and are
# intentionally reused here so moving this manifest does not move generated
# protobuf or sidecar build artifacts.

set(ALCEDO_APP_ROOT "${ALCEDO_SRC_ROOT}/app")

# The updater uses a small, static Ed25519 verifier. Prefer a package supplied
# by the active toolchain. The pinned fallback keeps macOS builds independent
# of vcpkg and prevents an unreviewed upstream revision from entering a build.
find_package(unofficial-ed25519 CONFIG QUIET)
if(NOT TARGET unofficial::ed25519::ed25519)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    include(FetchContent)
    FetchContent_Declare(alcedo_ed25519_source
        URL
            "https://github.com/orlp/ed25519/archive/b1f19fab4aebe607805620d25a5e42566ce46a0e.tar.gz"
        URL_HASH
            "SHA512=fcbeba58591543304dd93ae7c1b62a720d89c80c4c07c323eabb6e1f41b93562660181973bda345976e5361e925f243ba9abaec19fc8a05235011957367c6e7e"
    )
    FetchContent_GetProperties(alcedo_ed25519_source)
    if(NOT alcedo_ed25519_source_POPULATED)
        FetchContent_Populate(alcedo_ed25519_source)
    endif()
    add_library(alcedo_ed25519 STATIC
        "${alcedo_ed25519_source_SOURCE_DIR}/src/add_scalar.c"
        "${alcedo_ed25519_source_SOURCE_DIR}/src/fe.c"
        "${alcedo_ed25519_source_SOURCE_DIR}/src/ge.c"
        "${alcedo_ed25519_source_SOURCE_DIR}/src/key_exchange.c"
        "${alcedo_ed25519_source_SOURCE_DIR}/src/keypair.c"
        "${alcedo_ed25519_source_SOURCE_DIR}/src/sc.c"
        "${alcedo_ed25519_source_SOURCE_DIR}/src/seed.c"
        "${alcedo_ed25519_source_SOURCE_DIR}/src/sha512.c"
        "${alcedo_ed25519_source_SOURCE_DIR}/src/sign.c"
        "${alcedo_ed25519_source_SOURCE_DIR}/src/verify.c"
    )
    target_include_directories(alcedo_ed25519 PUBLIC
        "${alcedo_ed25519_source_SOURCE_DIR}/src")
    set_target_properties(alcedo_ed25519 PROPERTIES AUTOMOC OFF)
    add_library(unofficial::ed25519::ed25519 ALIAS alcedo_ed25519)
endif()

def_library(DownloadService
    SOURCES
        "${ALCEDO_APP_ROOT}/download_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/download_service.hpp"
    PUBLIC_DEPS Qt6::Core Qt6::Network
)

# Package archive transfer over the shared DownloadService admission (LUT and AI model packages).
def_library(PackageArchiveDownload
    SOURCES
        "${ALCEDO_APP_ROOT}/package_archive_download.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/package_archive_download.hpp"
    PUBLIC_DEPS DownloadService Qt6::Core
)

# Signed small-file fetch (manifest + detached signature) shared by the update, LUT, and AI
# model feeds.
def_library(SignedFeedFetch
    SOURCES
        "${ALCEDO_APP_ROOT}/signed_feed_fetch.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/signed_feed_fetch.hpp"
    PUBLIC_DEPS Qt6::Core Qt6::Network
)

# Package archive verification and safe 7z extraction shared by LUT and AI model install.
def_library(PackageArchive
    SOURCES
        "${ALCEDO_APP_ROOT}/package_archive.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/package_archive.hpp"
    PUBLIC_DEPS Qt6::Core
    PRIVATE_DEPS LibArchive::LibArchive
)

if(WIN32)
    def_library(UpdateInstallerWindows
        SOURCES
            "${ALCEDO_APP_ROOT}/update_installer_windows.cpp"
            "${ALCEDO_INCLUDE_ROOT}/app/update_installer_windows.hpp"
        PUBLIC_DEPS Qt6::Core
    )
endif()

# Exact-byte Ed25519 check shared by the software-update and LUT package feeds.
def_library(DetachedSignature
    SOURCES
        "${ALCEDO_APP_ROOT}/detached_signature.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/detached_signature.hpp"
    PUBLIC_DEPS Qt6::Core
    PRIVATE_DEPS unofficial::ed25519::ed25519
)

def_library(UpdateService
    SOURCES
        "${ALCEDO_APP_ROOT}/update_manifest.cpp"
        "${ALCEDO_APP_ROOT}/update_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/update_manifest.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/update_service.hpp"
    PUBLIC_DEPS DownloadService SignedFeedFetch Qt6::Core Qt6::Network
    PRIVATE_DEPS DetachedSignature Qt6::Gui
)
if(ALCEDO_UPDATE_ALLOW_INSTALL)
    set(_alcedo_update_allow_install 1)
else()
    set(_alcedo_update_allow_install 0)
endif()
target_compile_definitions(UpdateService PRIVATE
    ALCEDO_APP_VERSION="${PROJECT_VERSION}"
    ALCEDO_BUILD_NUMBER=${ALCEDO_BUILD_NUMBER}
    ALCEDO_UPDATE_CHANNEL="${ALCEDO_UPDATE_CHANNEL}"
    ALCEDO_UPDATE_MANIFEST_URL="${ALCEDO_UPDATE_MANIFEST_URL}"
    ALCEDO_UPDATE_PUBLIC_KEY_BASE64="${ALCEDO_UPDATE_PUBLIC_KEY_BASE64}"
    ALCEDO_UPDATE_ALLOW_INSTALL=${_alcedo_update_allow_install}
)
unset(_alcedo_update_allow_install)

# Signed LUT package feed (no expiry; see docs/lut-package-system.md).
def_library(LutPackageManifest
    SOURCES
        "${ALCEDO_APP_ROOT}/lut_package_manifest.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/lut_package_manifest.hpp"
    PUBLIC_DEPS Qt6::Core
    PRIVATE_DEPS DetachedSignature
)

# DCP library folder setting and scans (dcp_camera_profile_plan.md, C2). The index and the loaded
# profiles live in DcpProfileLibrary (Image); this service owns only the QSettings folder path.
def_library(CameraProfileLibraryService
    SOURCES
        "${ALCEDO_APP_ROOT}/camera_profile_library_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/camera_profile_library_service.hpp"
    PUBLIC_DEPS Image Qt6::Core ThreadPool
)

# RAW import look in the application QSettings (#918). Import reads it through
# RawImportLookSource; the default document factory sees only the RawImportLook value.
def_library(RawImportLookSettings
    SOURCES
        "${ALCEDO_APP_ROOT}/raw_import_look_settings.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/raw_import_look_settings.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/raw_import_look_source.hpp"
    PUBLIC_DEPS EditGraph Qt6::Core
)

# Owner of the local LUT library: root choice, inventory, favorites, import,
# and root migration (lut_library_and_package_management_plan.md, L2).
# Package extraction and activation (L3) run as a library operation. The published state is
# the render-side LUT resolver (L4).
def_library(LutLibraryService
    SOURCES
        "${ALCEDO_APP_ROOT}/lut_library_inventory.cpp"
        "${ALCEDO_APP_ROOT}/lut_library_migration.cpp"
        "${ALCEDO_APP_ROOT}/lut_library_publication.cpp"
        "${ALCEDO_APP_ROOT}/lut_library_service.cpp"
        "${ALCEDO_APP_ROOT}/lut_package_install.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/lut_library_inventory.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/lut_library_migration.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/lut_library_publication.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/lut_library_service.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/lut_package_install.hpp"
    PUBLIC_DEPS LutMetadata EditLutResources Qt6::Core ThreadPool
    PRIVATE_DEPS ColorEncodingCatalog JSON Qt6::Gui PackageArchive AppDiagnostics
)

# Signed LUT package feed check, per-package status, and download (L3).
def_library(LutPackageService
    SOURCES
        "${ALCEDO_APP_ROOT}/lut_package_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/lut_package_service.hpp"
    PUBLIC_DEPS LutLibraryService LutPackageManifest PackageArchiveDownload SignedFeedFetch
        DownloadService ErrorRecord Qt6::Core Qt6::Network
)
target_compile_definitions(LutPackageService PRIVATE
    ALCEDO_LUT_PACKAGE_FEED_URL="${ALCEDO_LUT_PACKAGE_FEED_URL}"
    ALCEDO_UPDATE_PUBLIC_KEY_BASE64="${ALCEDO_UPDATE_PUBLIC_KEY_BASE64}"
)

# Signed AI model package feed (docs/roadmap/alcedo_studio/ai/external_ai_model_download_plan.md,
# AM1). No expiry, like the LUT feed.
def_library(AiModelPackageManifest
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_model_package_manifest.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_model_package_manifest.hpp"
    PUBLIC_DEPS Qt6::Core
    PRIVATE_DEPS DetachedSignature PackageArchive
)

# AI model package install, removal, recovery, and the installed model set query (the AI Mask
# tool reads it in AM5).
def_library(AiModelPackageInstall
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_model_package_install.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_model_package_install.hpp"
    PUBLIC_DEPS Qt6::Core
    PRIVATE_DEPS PackageArchive
)

# AI model package feed check, per-package status, download, install, and removal (AM1).
def_library(AiModelPackageService
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_model_package_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_model_package_service.hpp"
    PUBLIC_DEPS AiModelPackageInstall AiModelPackageManifest PackageArchiveDownload
        SignedFeedFetch ErrorRecord Qt6::Core Qt6::Network
    PRIVATE_DEPS PackageArchive
)
target_compile_definitions(AiModelPackageService PRIVATE
    ALCEDO_AI_MODEL_FEED_URL="${ALCEDO_AI_MODEL_FEED_URL}"
    ALCEDO_UPDATE_PUBLIC_KEY_BASE64="${ALCEDO_UPDATE_PUBLIC_KEY_BASE64}"
)

def_library(FSService
    SOURCES
        "${ALCEDO_APP_ROOT}/sleeve_service.cpp"
        "${ALCEDO_APP_ROOT}/mount_tree.cpp"
    PUBLIC_DEPS SleeveFS PipelineHistory
)

# Mounted folder scan change list (mounted_folder_plan.md, MF3): compares the records of one
# mount with a directory listing. No storage, sleeve service, or Qt dependency.
def_library(MountScanChangeList
    SOURCES
        "${ALCEDO_APP_ROOT}/mount_scan_change_list.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/mount_scan_change_list.hpp"
    PUBLIC_DEPS SourceFileUtils
)

# Mounted folder service (mounted_folder_plan.md, MF4): create, scan, and remove mounts. New files
# are imported through the MountFileImporter port (ImportServiceImpl), so this library does not
# depend on ImportService, which depends on ProjectService through PipelineMgmtService.
def_library(MountService
    SOURCES
        "${ALCEDO_APP_ROOT}/mount_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/mount_file_importer.hpp"
    PUBLIC_DEPS FSService Storage ImagePoolService MountScanChangeList SourceFileUtils StrConv
)

def_library(SleeveFilterService
    SOURCES
        "${ALCEDO_APP_ROOT}/sleeve_filter_service.cpp"
        "${ALCEDO_APP_ROOT}/search_query_classifier.cpp"
        "${ALCEDO_APP_ROOT}/search_query_parser.cpp"
    PUBLIC_DEPS SleeveElement Storage SleeveFilter StrConv
)

# LRU cache of natural-language query embeddings (global search GS1).
def_library(SemanticQueryEmbeddingCache
    SOURCES
        "${ALCEDO_APP_ROOT}/semantic_query_embedding_cache.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/semantic_query_embedding_cache.hpp"
)

def_library(AlbumBrowseService
    SOURCES
        "${ALCEDO_APP_ROOT}/album_browse_service.cpp"
    PUBLIC_DEPS FSService SleeveElement SleeveFilterService
)

def_library(ImagePoolService
    SOURCES
        "${ALCEDO_APP_ROOT}/image_pool_service.cpp"
    PUBLIC_DEPS ImagePool Image Storage
)

set(ALCEDO_SEMANTIC_PROTO_DIR "${CMAKE_SOURCE_DIR}/rust/puerh_mind/proto")
set(ALCEDO_SEMANTIC_PROTO "${ALCEDO_SEMANTIC_PROTO_DIR}/semantic.proto")
set(ALCEDO_SEMANTIC_PROTO_GEN_DIR "${ALCEDO_BINARY_ROOT}/generated/semantic")
set(ALCEDO_SEMANTIC_PROTO_SRCS
    "${ALCEDO_SEMANTIC_PROTO_GEN_DIR}/semantic.pb.cc"
    "${ALCEDO_SEMANTIC_PROTO_GEN_DIR}/semantic.grpc.pb.cc"
)
set(ALCEDO_SEMANTIC_PROTO_HDRS
    "${ALCEDO_SEMANTIC_PROTO_GEN_DIR}/semantic.pb.h"
    "${ALCEDO_SEMANTIC_PROTO_GEN_DIR}/semantic.grpc.pb.h"
)

# semantic.proto imports ai_common.proto, so keep the AI paths available for
# both generated command dependencies and the semantic target.
set(ALCEDO_AI_PROTO_DIR "${ALCEDO_SEMANTIC_PROTO_DIR}")
set(ALCEDO_AI_COMMON_PROTO "${ALCEDO_AI_PROTO_DIR}/ai_common.proto")
set(ALCEDO_AI_SEGMENTATION_PROTO "${ALCEDO_AI_PROTO_DIR}/segmentation.proto")
set(ALCEDO_AI_PROTO_GEN_DIR "${ALCEDO_BINARY_ROOT}/generated/ai")

add_custom_command(
    OUTPUT ${ALCEDO_SEMANTIC_PROTO_SRCS} ${ALCEDO_SEMANTIC_PROTO_HDRS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ALCEDO_SEMANTIC_PROTO_GEN_DIR}"
    COMMAND ${PUERHLAB_PROTOC_EXECUTABLE}
        --proto_path=${ALCEDO_SEMANTIC_PROTO_DIR}
        --cpp_out=${ALCEDO_SEMANTIC_PROTO_GEN_DIR}
        --grpc_out=${ALCEDO_SEMANTIC_PROTO_GEN_DIR}
        --plugin=protoc-gen-grpc=${PUERHLAB_GRPC_CPP_PLUGIN_EXECUTABLE}
        "${ALCEDO_SEMANTIC_PROTO}"
    DEPENDS
        "${ALCEDO_SEMANTIC_PROTO}"
        "${ALCEDO_AI_COMMON_PROTO}"
    VERBATIM
)

add_custom_command(
    OUTPUT
        "${ALCEDO_AI_PROTO_GEN_DIR}/ai_common.pb.cc"
        "${ALCEDO_AI_PROTO_GEN_DIR}/ai_common.pb.h"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ALCEDO_AI_PROTO_GEN_DIR}"
    COMMAND ${PUERHLAB_PROTOC_EXECUTABLE}
        --proto_path=${ALCEDO_AI_PROTO_DIR}
        --cpp_out=${ALCEDO_AI_PROTO_GEN_DIR}
        "${ALCEDO_AI_COMMON_PROTO}"
    DEPENDS
        "${ALCEDO_AI_COMMON_PROTO}"
    VERBATIM
)

add_custom_command(
    OUTPUT
        "${ALCEDO_AI_PROTO_GEN_DIR}/segmentation.pb.cc"
        "${ALCEDO_AI_PROTO_GEN_DIR}/segmentation.pb.h"
        "${ALCEDO_AI_PROTO_GEN_DIR}/segmentation.grpc.pb.h"
        "${ALCEDO_AI_PROTO_GEN_DIR}/segmentation.grpc.pb.cc"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ALCEDO_AI_PROTO_GEN_DIR}"
    COMMAND ${PUERHLAB_PROTOC_EXECUTABLE}
        --proto_path=${ALCEDO_AI_PROTO_DIR}
        --cpp_out=${ALCEDO_AI_PROTO_GEN_DIR}
        --grpc_out=${ALCEDO_AI_PROTO_GEN_DIR}
        --plugin=protoc-gen-grpc=${PUERHLAB_GRPC_CPP_PLUGIN_EXECUTABLE}
        "${ALCEDO_AI_SEGMENTATION_PROTO}"
    DEPENDS
        "${ALCEDO_AI_SEGMENTATION_PROTO}"
        "${ALCEDO_AI_COMMON_PROTO}"
    VERBATIM
)

set(ALCEDO_AI_PROTO_SRCS
    "${ALCEDO_AI_PROTO_GEN_DIR}/ai_common.pb.cc"
    "${ALCEDO_AI_PROTO_GEN_DIR}/segmentation.pb.cc"
    "${ALCEDO_AI_PROTO_GEN_DIR}/segmentation.grpc.pb.cc"
)
set(ALCEDO_AI_PROTO_HDRS
    "${ALCEDO_AI_PROTO_GEN_DIR}/ai_common.pb.h"
    "${ALCEDO_AI_PROTO_GEN_DIR}/segmentation.pb.h"
    "${ALCEDO_AI_PROTO_GEN_DIR}/segmentation.grpc.pb.h"
)

add_library(AiProto ${ALCEDO_AI_PROTO_SRCS} ${ALCEDO_AI_PROTO_HDRS})
target_include_directories(AiProto PUBLIC "${ALCEDO_AI_PROTO_GEN_DIR}")
target_link_libraries(AiProto PUBLIC puerhlab::grpc++ puerhlab::protobuf)

add_library(SemanticProto ${ALCEDO_SEMANTIC_PROTO_SRCS} ${ALCEDO_SEMANTIC_PROTO_HDRS})
target_include_directories(SemanticProto PUBLIC
    "${ALCEDO_SEMANTIC_PROTO_GEN_DIR}"
    "${ALCEDO_AI_PROTO_GEN_DIR}"
)
target_link_libraries(SemanticProto PUBLIC puerhlab::grpc++ puerhlab::protobuf AiProto)

def_library(AiSidecarRuntimeService
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_sidecar_runtime_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_sidecar_runtime_service.hpp"
    PUBLIC_DEPS Qt6::Core Qt6::Network SidecarClient
    PRIVATE_DEPS AppDiagnostics
)

# AI Mask segmentation (SM3.A): one tool activation over the sidecar segmentation service.
def_library(AiMaskSegmentationService
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_mask_segmentation_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_mask_segmentation_service.hpp"
    PUBLIC_DEPS SidecarClient
)

# AI Mask edit session (SM5.2): the session step history, the model outputs of its steps, the
# host composition of the coverage, and the commit payload.
def_library(AiMaskEditSession
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_mask_edit_session.cpp"
        "${ALCEDO_APP_ROOT}/ai_mask_model_output_store.cpp"
        "${ALCEDO_APP_ROOT}/ai_mask_coverage_composition.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_mask_edit_session.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_mask_model_output_store.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_mask_coverage_composition.hpp"
    PUBLIC_DEPS AiMaskSegmentationService EditMaskCore
    PRIVATE_DEPS opencv_core opencv_imgproc
)

def_library(AiCredentialStore
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_credential_store.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_credential_store.hpp"
)
if(WIN32)
    target_link_libraries(AiCredentialStore PRIVATE Advapi32 Crypt32)
elseif(APPLE)
    target_link_libraries(AiCredentialStore PRIVATE "-framework Security" "-framework CoreFoundation")
endif()

def_library(AiProviderProfile
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_provider_profile.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_provider_profile.hpp"
    PUBLIC_DEPS AiCredentialStore Qt6::Core
)

def_library(ModelDownloadService
    SOURCES
        "${ALCEDO_APP_ROOT}/model_download_service.cpp"
        "${ALCEDO_APP_ROOT}/model_asset_catalog.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/model_download_service.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/model_asset_catalog.hpp"
    PUBLIC_DEPS DownloadService Qt6::Core Qt6::Network
)

def_library(ProjectService
    SOURCES
        "${ALCEDO_APP_ROOT}/project_service.cpp"
        "${ALCEDO_APP_ROOT}/project_package_backend.cpp"
        "${ALCEDO_APP_ROOT}/project_package_service.cpp"
        "${ALCEDO_SRC_ROOT}/ui/alcedo_main/album_backend/path_utils.cpp"
    PUBLIC_DEPS FSService Storage ImagePoolService AlbumBrowseService SleeveFilterService MountService
                AiSidecarRuntimeService ModelDownloadService SemanticQueryEmbeddingCache
                StrConv JSON xxHash stduuid EditMaskCore
    PRIVATE_DEPS
        AppDiagnostics
        Qt6::Core
        Qt6::Gui
        opencv_core
)
if(WIN32)
    # Restart Manager names the processes that hold a runtime workspace file open
    # (CleanupWorkspaceDirectory in path_utils.cpp).
    target_link_libraries(ProjectService PRIVATE Rstrtmgr)
endif()

def_library(PipelineMgmtService
    SOURCES "${ALCEDO_APP_ROOT}/pipeline_service.cpp"
            "${ALCEDO_APP_ROOT}/pipeline_root_state.cpp"
            "${ALCEDO_APP_ROOT}/committed_snapshot_cache.cpp"
            "${ALCEDO_APP_ROOT}/source_dng_profile_binding.cpp"
            "${ALCEDO_APP_ROOT}/project_mask_asset_reader.cpp"
    PUBLIC_DEPS ProjectService EditPipeline EditGraph EditLutResources EditMaskRaster
)

def_library(AdjustmentTransferService
    SOURCES
        "${ALCEDO_APP_ROOT}/adjustment_transfer_package_builder.cpp"
        "${ALCEDO_APP_ROOT}/adjustment_transfer_service.cpp"
        "${ALCEDO_APP_ROOT}/document_transfer.cpp"
        "${ALCEDO_APP_ROOT}/document_transfer_planner.cpp"
    PUBLIC_DEPS PipelineMgmtService EditPipeline EditGraph EditMaskCore PipelineHistory
                PipelineHistoryApplier
    PRIVATE_DEPS EditorAdjustmentPipeline EditorPipelineCommandService
)

# Preset files (edit_presets_plan.md, PS1A): the only reader of a preset file, with the safety
# rules of plan section 3, and the writer.
def_library(PresetFile
    SOURCES
        "${ALCEDO_APP_ROOT}/preset_file.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/preset_file.hpp"
    PUBLIC_DEPS AdjustmentTransferService Qt6::Core
)

# The preset folder (edit_presets_plan.md, PS1B): the folder scan and the library service with
# its package cache.
def_library(PresetLibraryService
    SOURCES
        "${ALCEDO_APP_ROOT}/preset_library_scan.cpp"
        "${ALCEDO_APP_ROOT}/preset_library_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/preset_library_scan.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/preset_library_service.hpp"
    PUBLIC_DEPS PresetFile ThreadPool Qt6::Core
)

# The AI Denoise switch written into the stored history of an image that the editor does not hold
# (AI Denoise integration plan, DN8): Turn Off AI Denoise of an export queue item.
def_library(AiDenoiseHistoryWrite
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_denoise_history_write.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_denoise_history_write.hpp"
    PUBLIC_DEPS PipelineMgmtService EditGraph PipelineHistory
    PRIVATE_DEPS PipelineHistoryApplier EditorPipelineCommandService EditorParameterWrite
)

# Read-only Version catalog for the Adjustment Transfer source column. Replays
# one selected Version from the immutable root into an independent document and
# builds stable node/item descriptors. Qt-free application layer.
def_library(AdjustmentTransferCatalog
    SOURCES
        "${ALCEDO_APP_ROOT}/adjustment_transfer_catalog.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/adjustment_transfer_catalog.hpp"
    PUBLIC_DEPS PipelineHistoryApplier EditGraph PipelineHistory
)

# Read-only inputs of the editor comparison. Replays a selected state from the held history and
# gives it the current sensor settings; never writes history or the working document.
def_library(EditorComparisonInputs
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_comparison_inputs.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_comparison_inputs.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_comparison_types.hpp"
    PUBLIC_DEPS PipelineMgmtService EditGraph PipelineHistory
)

# The analysis image of the AI Mask tool: the import root look with the current Develop settings,
# rendered without crop and rotation, its image key, and its RGB8 conversion (AI Mask SM4).
def_library(AiMaskAnalysisImage
    SOURCES
        "${ALCEDO_APP_ROOT}/ai_mask_analysis_image.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/ai_mask_analysis_image.hpp"
    PUBLIC_DEPS PipelineMgmtService EditGraph PipelineHistory xxHash ${ALCEDO_OPENCV_CORE_DEPS}
)

# The browser tile previews, rendered at a long edge of 256: the LUT preview (the import root with
# the LUT on its primary Color Grade, issue #598) and the preset preview (the import root with the
# preset applied by the Paste planner, edit presets plan PS3).
def_library(BrowserPreviewImage
    SOURCES
        "${ALCEDO_APP_ROOT}/browser_preview_render.cpp"
        "${ALCEDO_APP_ROOT}/lut_preview_image.cpp"
        "${ALCEDO_APP_ROOT}/preset_preview_image.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/browser_preview_render.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/lut_preview_image.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/preset_preview_image.hpp"
    PUBLIC_DEPS PipelineMgmtService EditGraph PipelineHistory EditorParameterWrite
                AdjustmentTransferService ${ALCEDO_OPENCV_CORE_DEPS}
    PRIVATE_DEPS PipelineHistoryApplier xxHash JSON
)

# The open editor comparison: captured working values, selected sources, and the image job of the
# selected pair. A collaborator of the session facade; reads history and renders only through ports.
def_library(EditorComparisonService
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_comparison_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_comparison_service.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_image_render_port.hpp"
    PUBLIC_DEPS EditGraph ${ALCEDO_OPENCV_CORE_DEPS}
)

def_library(EditorSaveCheckpointCoordinator
    SOURCES "${ALCEDO_APP_ROOT}/editor_save_checkpoint_coordinator.cpp"
)

def_library(EditorSessionCommandQueue
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_session_command_queue.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_command_queue.hpp"
    PUBLIC_DEPS xxHash JSON ${ALCEDO_OPENCV_CORE_DEPS}
)

def_library(EditorSaveCheckpointService
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_save_checkpoint_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_save_checkpoint_service.hpp"
    PUBLIC_DEPS EditorSaveCheckpointCoordinator EditorSessionCommandQueue xxHash
)

def_library(EditorActionPolicy
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_action_policy.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_action_policy.hpp"
    PUBLIC_DEPS EditorSessionCommandQueue
)

def_library(EditorSessionLifecycle
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_session_lifecycle.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_lifecycle.hpp"
    PUBLIC_DEPS xxHash JSON ${ALCEDO_OPENCV_CORE_DEPS}
)

def_library(EditorSessionNavigationController
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_session_navigation_controller.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_navigation_controller.hpp"
    PUBLIC_DEPS PipelineHistory xxHash
    PRIVATE_DEPS EditorSessionLifecycle EditorSaveCheckpointService
                 EditorSessionRenderController EditorSessionEditController
                 EditorMiniGitMaterializer
)

def_library(EditorSessionRenderController
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_session_render_controller.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_render_controller.hpp"
    PUBLIC_DEPS xxHash JSON ${ALCEDO_OPENCV_CORE_DEPS} ErrorRecord
)

# Session headers pull image_buffer.hpp -> metal_image.hpp under HAVE_METAL.
# Provide metal-cpp include/link deps the same way ThreadPool does.
if(ALCEDO_METAL_ENABLED)
    target_link_libraries(EditorComparisonService PUBLIC alcedo::metal_cpp)
    target_link_libraries(EditorSessionCommandQueue PUBLIC alcedo::metal_cpp)
    target_link_libraries(EditorSessionLifecycle PUBLIC alcedo::metal_cpp)
    target_link_libraries(EditorSessionRenderController PUBLIC alcedo::metal_cpp)
endif()

def_library(EditorSessionEditController
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_session_edit_controller.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_edit_controller.hpp"
    PUBLIC_DEPS xxHash JSON ${ALCEDO_OPENCV_CORE_DEPS} EditorPendingInput
    PRIVATE_DEPS PipelineHistory EditorAdjustmentPipeline
)

def_library(EditorMiniGitJournalFold
    SOURCES "${ALCEDO_APP_ROOT}/editor_mini_git_journal_fold.cpp"
    PUBLIC_DEPS PipelineHistory
)

def_library(EditorMiniGitCommitWriter
    SOURCES "${ALCEDO_APP_ROOT}/editor_mini_git_commit_writer.cpp"
    PUBLIC_DEPS ProjectService PipelineHistory Storage
)

def_library(EditorMiniGitJournalRecovery
    SOURCES "${ALCEDO_APP_ROOT}/editor_mini_git_journal_recovery.cpp"
    PUBLIC_DEPS PipelineHistory Storage
)

def_library(EditorMiniGitMaterializer
    SOURCES "${ALCEDO_APP_ROOT}/editor_mini_git_materializer.cpp"
    PUBLIC_DEPS ProjectService PipelineHistory Storage
    PRIVATE_DEPS EditorSaveCheckpointCoordinator
                 EditorMiniGitCommitWriter EditorMiniGitJournalRecovery
)

def_library(EditorAdjustmentPipeline
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_adjustment_pipeline.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_adjustment_pipeline.hpp"
    PUBLIC_DEPS EditPipeline PipelineHistory JSON EditorPipelineCommandService
)

# Qt-free crop, color temperature, and HLS equations of the editor panels.
def_library(EditorSupportModules
    SOURCES
        "${ALCEDO_SRC_ROOT}/ui/alcedo_main/editor_support/modules/geometry.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/editor_support/modules/geometry.hpp"
        "${ALCEDO_SRC_ROOT}/ui/alcedo_main/editor_support/modules/color_temp.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/editor_support/modules/color_temp.hpp"
        "${ALCEDO_SRC_ROOT}/ui/alcedo_main/editor_support/modules/hls_math.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/editor_support/modules/hls_math.hpp"
)

# UI ranges, defaults, and UI-to-Model conversions of the editor fields. Qt-free; the QML value
# models and the automation editor commands read the same table.
def_library(EditorParameterCatalog
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_parameter_catalog.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_parameter_catalog.hpp"
    PUBLIC_DEPS EditorAdjustmentPipeline EditorPanelProjection EditorSupportModules EditGeometry
                EditGraph JSON
)

# Version name rules of the Versions panel and the automation Version commands. Qt-free.
def_library(VersionNameRules
    SOURCES
        "${ALCEDO_APP_ROOT}/version_name_rules.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/version_name_rules.hpp"
)

# Resolution of the Develop camera_profile_file reference through the DCP library
# (dcp_camera_profile_plan.md, C4): the selection write, history replay, and document binding.
def_library(DcpCameraProfileBinding
    SOURCES
        "${ALCEDO_APP_ROOT}/dcp_camera_profile_binding.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/dcp_camera_profile_binding.hpp"
    PUBLIC_DEPS EditGraph Image
)

def_library(EditorParameterWrite
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_parameter_write.cpp"
        "${ALCEDO_APP_ROOT}/editor_parameter_write_parse.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_parameter_write.hpp"
    PUBLIC_DEPS EditGraph JSON
    PRIVATE_DEPS DcpCameraProfileBinding
)

def_library(EditorPipelineCommandService
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_pipeline_command_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_pipeline_command_service.hpp"
    PUBLIC_DEPS EditGraph JSON EditorParameterWrite
    PRIVATE_DEPS DcpCameraProfileBinding ProfileToneCurve
)

def_library(EditorPanelProjection
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_panel_projection.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_panel_projection.hpp"
        "${ALCEDO_APP_ROOT}/editor_adjustment_context.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_adjustment_context.hpp"
    PUBLIC_DEPS EditorPipelineCommandService EditGraph Image
)

def_library(EditorNodeGraphProjection
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_node_graph_projection.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_node_graph_projection.hpp"
    PUBLIC_DEPS EditGraph
)

def_library(EditorNodeGraphDraft
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_node_graph_draft.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_node_graph_draft.hpp"
    PUBLIC_DEPS EditorNodeGraphProjection PipelineHistory EditGraph
)

def_library(PipelineHistoryApplier
    SOURCES
        "${ALCEDO_APP_ROOT}/pipeline_history_applier.cpp"
        "${ALCEDO_APP_ROOT}/pipeline_document_history.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/pipeline_history_applier.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/pipeline_document_history.hpp"
    PUBLIC_DEPS EditorPipelineCommandService EditorAdjustmentPipeline PipelineHistory EditGraph
                EditMaskCore
)

target_link_libraries(PipelineMgmtService PRIVATE PipelineHistoryApplier EditorAdjustmentPipeline
    DcpCameraProfileBinding)

def_library(EditorMaskCreationController
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_mask_creation_controller.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_mask_creation_controller.hpp"
    PUBLIC_DEPS EditGraph PipelineHistoryApplier
)

def_library(EditorPendingInput
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_pending_input.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_pending_input.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_adjustment_types.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_parameter_write.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_types.hpp"
    PUBLIC_DEPS EditGraph JSON
)

def_library(EditorSerialFrameAdmission
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_serial_frame_admission.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_serial_frame_admission.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_interactive_pacing.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_monotonic_clock.hpp"
)

# Working document of the image open in the editor and the preview snapshots published from it.
# The editor history writes it; the session and the render port read its previews.
def_library(EditorWorkingDocument
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_working_document.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_working_document.hpp"
    PUBLIC_DEPS EditGraph
)

# Coverage preview of the editor (SM8.7): the candidate or committed AI Mask selection and its
# presentation requests on the editor executor.
def_library(EditorMaskCoveragePreview
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_mask_coverage_preview.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_mask_coverage_preview.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_mask_coverage_port.hpp"
        "${ALCEDO_INCLUDE_ROOT}/edit/runtime/mask_coverage_selection.hpp"
    PUBLIC_DEPS EditMaskCore
)

def_library(EditorSessionService
    SOURCES
        "${ALCEDO_APP_ROOT}/editor_session_service.cpp"
        "${ALCEDO_APP_ROOT}/editor_render_coordinator.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_types.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_adjustment_types.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_pending_input.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_render_intent.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_ports.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_service.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_render_coordinator.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/editor_session_bootstrap.hpp"
        "${ALCEDO_INCLUDE_ROOT}/edit/frame_presentation_types.hpp"
    # The session facade is application-only; no Widgets dependency belongs
    # on this target or on its public link interface.
    PRIVATE_DEPS EditorPendingInput xxHash JSON ${ALCEDO_OPENCV_CORE_DEPS} AppDiagnostics
                 PipelineHistory EditorMiniGitMaterializer EditorSaveCheckpointService EditorSessionLifecycle
                 EditorSessionNavigationController EditorSessionRenderController
                 EditorSessionEditController EditorSessionCommandQueue EditorActionPolicy
                 EditorSerialFrameAdmission EditorMaskCreationController EditorComparisonService
                 AiMaskAnalysisImage BrowserPreviewImage
)
# The session header holds the coverage preview by value.
target_link_libraries(EditorSessionService PUBLIC EditorMaskCoveragePreview)

# Facade consumers (tests/UI) include session headers that pull metal_image.hpp
# under HAVE_METAL. Private session-controller deps do not propagate metal-cpp
# include dirs, so expose them on the facade itself.
if(ALCEDO_METAL_ENABLED)
    target_link_libraries(EditorSessionService PUBLIC alcedo::metal_cpp)
endif()
# The pipeline port publishes previews of the editor's working document.
target_link_libraries(EditorSessionService PUBLIC EditorWorkingDocument)

def_library(ImportService
    SOURCES "${ALCEDO_APP_ROOT}/import_service.cpp"
            "${ALCEDO_APP_ROOT}/ordinary_import_sources.cpp"
            "${ALCEDO_INCLUDE_ROOT}/app/raw_import_look_source.hpp"
    # Import creates each image's history root through InitializeImageRoot on the
    # PipelineMgmtService injected at construction; it constructs no executor.
    PUBLIC_DEPS SleeveManager ImageWriter ImagePoolService FSService PipelineMgmtService
                ErrorRecord
    PRIVATE_DEPS AlcedoLog Qt6::Core SourceFileUtils
)

def_library(ProjectMaintenanceService
    SOURCES "${ALCEDO_APP_ROOT}/project_maintenance_service.cpp"
            "${ALCEDO_APP_ROOT}/project_maintenance_package.cpp"
    PUBLIC_DEPS ProjectService Storage SourceFileUtils
)

def_library(ThumbnailService
    SOURCES "${ALCEDO_APP_ROOT}/thumbnail_service.cpp"
    # Thumbnails decode RAW sources (EditInput, ImageLoader) on their own CPU workers.
    PUBLIC_DEPS EditPipeline EditInput ImageLoader ThreadPool StrConv ImagePoolService
                PipelineMgmtService ThumbnailDiskCacheService Storage
)

def_library(MaskThumbnailService
    SOURCES
        "${ALCEDO_APP_ROOT}/mask_thumbnail_spec.cpp"
        "${ALCEDO_APP_ROOT}/mask_thumbnail_evaluate.cpp"
        "${ALCEDO_APP_ROOT}/mask_thumbnail_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/mask_thumbnail_spec.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/mask_thumbnail_evaluate.hpp"
        "${ALCEDO_INCLUDE_ROOT}/app/mask_thumbnail_service.hpp"
    PUBLIC_DEPS Qt6::Core Qt6::Gui EditGeometry EditMaskCore
)

# Model input images of semantic generation: camera previews of unedited RAW files and renders
# of the committed state on its own CPU workers and batch executor.
def_library(SemanticInputImageService
    SOURCES
        "${ALCEDO_APP_ROOT}/semantic_input_image_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/semantic_input_image_service.hpp"
    PUBLIC_DEPS EditPipeline EditInput ImageLoader ThreadPool ImagePoolService PipelineMgmtService
    PRIVATE_DEPS EmbeddedPreviewReader opencv_core opencv_imgproc
)

def_library(SemanticGenerationService
    SOURCES
        "${ALCEDO_APP_ROOT}/semantic_generation_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/app/semantic_generation_service.hpp"
        "${ALCEDO_INCLUDE_ROOT}/storage/store/semantic/semantic_label_config.hpp"
    PUBLIC_DEPS AiSidecarRuntimeService SemanticInputImageService Storage
    PRIVATE_DEPS AppDiagnostics
)

def_library(ThumbnailDiskCacheService
    SOURCES "${ALCEDO_APP_ROOT}/thumbnail_disk_cache_service.cpp"
    PUBLIC_DEPS ImageBuffer JSON xxHash opencv_imgcodecs OpenImageIO::OpenImageIO
)

def_library(ExportService
    SOURCES "${ALCEDO_APP_ROOT}/export_service.cpp"
    PUBLIC_DEPS ExportRecipe ImageWriter ImageLoader ImagePoolService PipelineMgmtService PipelineScheduler ThreadPool ErrorRecord
)
