//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <string_view>

namespace alcedo {

/**
 * @brief Published format identities for pipeline-document history.
 *
 * Loaders accept the ranges specified below for each serialized artifact.
 *
 * Project metadata 0.10.0 stores no DNG color profile tables: the Image metadata
 * and the Develop JSON keep only a profile fingerprint, and the pipeline service
 * binds the tables from the source file at load. Root ids and checkpoints of 0.9.0
 * projects hashed the complete tables, so 0.9.0 projects are rejected without
 * conversion. The format identities below are unchanged from 0.9.0.
 *
 * Project metadata 0.11.0 adds the library mark columns `Image.color_labels` and
 * `Image.delete_mark` (#768). A 0.10.0 project opens: Database adds the two columns with their
 * defaults, and the next save writes 0.11.0. Builds that accept only 0.10.0 reject a 0.11.0
 * project, so they never write Image rows without the marks. The other identities are unchanged.
 *
 * Project metadata 0.12.0 adds the mounted folder records: the column `Element.mount_id` and the
 * tables `MountRoot` and `SourceFile` (Mounted Folder Plan, MF1). A 0.10.0 or 0.11.0 project
 * opens: Database adds the column with NULL for each element (an ordinary element) and the two
 * empty tables, and the next save writes 0.12.0. Builds that accept only 0.11.0 reject a 0.12.0
 * project, so they never write Element rows without the mount id. The root id of an image does
 * not read the Element row, so it is unchanged. The other identities are unchanged.
 *
 * Project metadata 0.15.0 makes a file name a label (Sleeve Node Cache Plan, SN4): two files of
 * one folder, the library root included, can have the same name. The tables do not change. A
 * 0.10.0 to 0.12.0 project opens with no data change, and the next save writes 0.15.0. A build
 * that accepts only 0.12.0 loads the root with one name entry for each file and throws on the
 * second equal name, so it must reject a 0.15.0 project. The versions 0.13.0 and 0.14.0 are not
 * used. The other identities are unchanged.
 *
 * Project metadata 0.16.0 and document revision 8 add whole-image orientation.
 * Project metadata 0.17.0 and document revision 9 store the effective fixed crop ratio.
 * Project metadata 0.18.0 and document revision 10 add the Original crop preset.
 * Project metadata 0.19.0 and document revision 11 add manual transforms and the crop constraint.
 * Prior document revisions retain their original serialized bytes.
 *
 * | Identity | Constant | Value |
 * | --- | --- | --- |
 * | Project metadata | @ref kProjectFileVersion | 0.19.0 |
 * | Packed project header | @ref kPackedProjectFormatVersion | 7 |
 * | Pipeline document JSON | @ref kPipelineDocumentFormatVersion | 11 |
 * | Image edit schema | @ref kImageEditSchemaVersion | 5 |
 * | Commit hash input | @ref kCommitFormatVersion | 5 |
 * | Chain-fold hash input | @ref kChainFormatVersion | 5 |
 * | Typed batch payload | @ref kPipelineEditBatchFormatVersion | 4 |
 * | Immutable root serialized pipeline state | @ref kRootStateFormatVersion | 5 |
 * | Checkpoint serialized pipeline state | @ref kCheckpointStateFormatVersion | 5 |
 * | Mini-Git WAL record | @ref kMiniGitJournalRecordFormatVersion | 6 |
 * | Transfer package schema | @ref kAdjustmentTransferSchema | alcedo.adjustment_transfer.v7 |
 */

/// Project metadata version written by SaveProject and required on open.
inline constexpr std::string_view kProjectFileVersion = "0.19.0";
/// Inclusive lower bound of accepted project metadata: 0.10.0 opens and gains the mark columns
/// and the mounted folder records.
inline constexpr std::string_view kMinSupportedProjectFileVersion = "0.10.0";
/// Inclusive upper bound of accepted project metadata. Equals @ref kProjectFileVersion.
inline constexpr std::string_view kMaxSupportedProjectFileVersion = kProjectFileVersion;
/// Packed `.alcd` header version. Independent of the metadata string.
inline constexpr std::uint32_t kPackedProjectFormatVersion = 7;

/// Document revision with the crop rectangle, straightening angle, and aspect preference.
inline constexpr std::uint32_t    kCropRotateDocumentFormatVersion = 7;

/// Document revision that stores the exact displayed orientation.
inline constexpr std::uint32_t    kOrientationDocumentFormatVersion = 8;

/// Document revision that stores the effective ratio for a fixed crop preset.
inline constexpr std::uint32_t    kEffectiveCropAspectDocumentFormatVersion = 9;

/// Document revision that stores the source-dependent Original crop preset.
inline constexpr std::uint32_t    kOriginalCropDocumentFormatVersion        = 10;

/// `PipelineDocument` JSON `format_version` for newly created documents.
inline constexpr std::uint32_t kManualTransformDocumentFormatVersion = 11;
inline constexpr std::uint32_t kPipelineDocumentFormatVersion = kManualTransformDocumentFormatVersion;

/// True if the document reader supports the stored revision. Compare before narrowing from JSON.
[[nodiscard]] constexpr auto      IsSupportedPipelineDocumentFormatVersion(std::uint64_t version)
    -> bool {
  return version == kCropRotateDocumentFormatVersion ||
         version == kOrientationDocumentFormatVersion ||
         version == kEffectiveCropAspectDocumentFormatVersion ||
         version == kOriginalCropDocumentFormatVersion ||
         version == kManualTransformDocumentFormatVersion;
}

/// Per-image history schema stored on `ImageEditState.project_schema_version`.
inline constexpr std::uint32_t kImageEditSchemaVersion = 5;

/// Commit object hash-input layout. Typed `PipelineEditBatch` payloads use this value.
inline constexpr std::uint32_t kCommitFormatVersion = 5;

/// First-parent chain-fold hash-input layout.
inline constexpr std::uint32_t kChainFormatVersion = 5;

/// Typed batch payload schema stored inside a commit. Independent of @ref kCommitFormatVersion.
inline constexpr std::uint32_t kPipelineEditBatchFormatVersion = 4;

/// Immutable root serialized pipeline state stored in `PipelineRoot.serialized_pipeline_state`.
inline constexpr std::uint32_t kRootStateFormatVersion = 5;

/// Checkpoint serialized pipeline state stored in `ImageEditState.serialized_pipeline_state`.
inline constexpr std::uint32_t kCheckpointStateFormatVersion = 5;

/// Mini-Git WAL record JSON `format_version`. Version 7 adds the optional `attribution` object.
inline constexpr std::uint32_t    kMiniGitJournalRecordFormatVersion    = 7;

/// Oldest Mini-Git WAL record `format_version` that the reader accepts. Its records have no
/// attribution: their commits belong to the user.
inline constexpr std::uint32_t    kMiniGitJournalRecordMinFormatVersion = 6;

/// Adjustment Transfer package `schema` string. v5 packages are rejected without
/// conversion.
inline constexpr std::string_view kAdjustmentTransferSchema = "alcedo.adjustment_transfer.v7";

}  // namespace alcedo
