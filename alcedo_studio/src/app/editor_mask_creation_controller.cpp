//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/editor_mask_creation_controller.hpp"

#include <cmath>
#include <cstddef>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "app/pipeline_document_history.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/i_node_model.hpp"
#include "edit/mask/mask_list_selection.hpp"
#include "edit/mask/mask_model.hpp"

namespace alcedo {
namespace {

/// Id prefix of AI Segmentation Masks; null-terminated for AllocateMaskId.
constexpr std::string_view kAiMaskIdPrefix = "mask.ai.";

[[nodiscard]] auto FiniteSample(const MaskCreationSample& sample) -> bool {
  return std::isfinite(sample.normalized.x) && std::isfinite(sample.normalized.y) &&
         std::isfinite(sample.reference_pixels.x) && std::isfinite(sample.reference_pixels.y) &&
         std::isfinite(sample.reference_aspect) && sample.reference_aspect > 0.0f;
}

[[nodiscard]] auto HandleMatchesKind(AnalyticMaskHandle handle, MaskSourceKind kind) -> bool {
  switch (handle) {
    case AnalyticMaskHandle::RadialCenter:
    case AnalyticMaskHandle::RadialMajor:
    case AnalyticMaskHandle::RadialMinor:
    case AnalyticMaskHandle::RadialRotate:
    case AnalyticMaskHandle::RadialInnerFeather:
    case AnalyticMaskHandle::RadialOuterFeather:
      return kind == MaskSourceKind::Radial;
    case AnalyticMaskHandle::LinearOrigin:
    case AnalyticMaskHandle::LinearDirection:
    case AnalyticMaskHandle::LinearStartBoundary:
    case AnalyticMaskHandle::LinearEndBoundary:
      return kind == MaskSourceKind::LinearGradient;
    case AnalyticMaskHandle::None:
      return false;
  }
  return false;
}

[[nodiscard]] auto CreationDisplayName(MaskSourceKind kind) -> std::string {
  switch (kind) {
    case MaskSourceKind::Radial:
      return "Radial";
    case MaskSourceKind::LinearGradient:
      return "Linear Gradient";
    case MaskSourceKind::AiSegmentation:
      return "AI Mask";
  }
  return "Mask";
}

[[nodiscard]] auto CreationSourceValid(const MaskSource& source) -> bool {
  if (const auto* radial = std::get_if<RadialMaskSource>(&source)) {
    return RadialCreationIsValid(*radial);
  }
  if (const auto* linear = std::get_if<LinearGradientMaskSource>(&source)) {
    return LinearCreationIsValid(*linear);
  }
  // Drag creation makes only analytic sources; an AI Segmentation Mask comes from its edit
  // session.
  return false;
}

/// Field-edit keys settle through SetMaskField.
[[nodiscard]] auto MaskFieldEditKeyIsValid(std::string_view field_key, MaskSourceKind /*kind*/)
    -> bool {
  return field_key == kMaskFieldEnabled || field_key == kMaskFieldInvert ||
         field_key == kMaskFieldOpacity || field_key == kMaskFieldDisplayName ||
         field_key == kMaskFieldColorRange || field_key == kMaskFieldLuminanceRange;
}

constexpr const char* kRangeEditOpen = "finish or cancel the open Mask range edit first";

[[nodiscard]] auto MaskFieldAffectsPixels(std::string_view field_key) -> bool {
  return field_key != kMaskFieldDisplayName;
}

[[nodiscard]] auto MaskFieldValueIsValid(std::string_view field_key, const nlohmann::json& value)
    -> bool {
  if (field_key == kMaskFieldEnabled || field_key == kMaskFieldInvert) {
    return value.is_boolean();
  }
  if (field_key == kMaskFieldOpacity) {
    return value.is_number() && std::isfinite(value.get<double>()) && value.get<double>() >= 0.0 &&
           value.get<double>() <= 1.0;
  }
  if (field_key == kMaskFieldDisplayName) {
    return value.is_string();
  }
  try {
    if (field_key == kMaskFieldColorRange) {
      (void)ColorRangeFromJson(value);
      return true;
    }
    if (field_key == kMaskFieldLuminanceRange) {
      (void)LuminanceRangeFromJson(value);
      return true;
    }
  } catch (const std::exception&) {
  }
  return false;
}

/**
 * Stored form of a valid @p value: a range is read and written back, so a full range becomes
 * `null` and numbers take the stored float precision. Other keys are returned unchanged.
 */
[[nodiscard]] auto CanonicalMaskFieldValue(std::string_view field_key, nlohmann::json value)
    -> nlohmann::json {
  if (field_key == kMaskFieldColorRange) {
    return ColorRangeToJson(ColorRangeFromJson(value));
  }
  if (field_key == kMaskFieldLuminanceRange) {
    return LuminanceRangeToJson(LuminanceRangeFromJson(value));
  }
  return value;
}

[[nodiscard]] auto MaskFieldValueJson(const MaskModel& mask, std::string_view field_key)
    -> nlohmann::json {
  if (field_key == kMaskFieldEnabled) {
    return mask.enabled;
  }
  if (field_key == kMaskFieldInvert) {
    return mask.invert;
  }
  if (field_key == kMaskFieldOpacity) {
    return mask.opacity;
  }
  if (field_key == kMaskFieldDisplayName) {
    return mask.display_name;
  }
  if (field_key == kMaskFieldColorRange) {
    return ColorRangeToJson(mask.color_range);
  }
  if (field_key == kMaskFieldLuminanceRange) {
    return LuminanceRangeToJson(mask.luminance_range);
  }
  return nullptr;
}

}  // namespace

auto IsMaskRangeFieldKey(std::string_view field_key) -> bool {
  return field_key == kMaskFieldColorRange || field_key == kMaskFieldLuminanceRange;
}

auto IsMaskRangeEditCommand(const EditorMaskCreationCommand& command) -> bool {
  switch (command.kind) {
    case EditorMaskCreationCommandKind::BeginMaskField:
    case EditorMaskCreationCommandKind::SetMaskField:
      return IsMaskRangeFieldKey(command.field_key);
    case EditorMaskCreationCommandKind::Finish:
      return true;
    default:
      return false;
  }
}

void EditorMaskCreationController::Bind(PipelineDocument&      document,
                                        MiniGitWorkingHistory& history) {
  if (document_ == &document && history_ == &history) {
    return;
  }
  if (open_) {
    throw std::runtime_error("cannot rebind the Mask creation controller during an open operation");
  }
  document_ = &document;
  history_  = &history;
}

void EditorMaskCreationController::SetInteractivePreview(std::function<void()> preview) {
  interactive_preview_ = std::move(preview);
}

void EditorMaskCreationController::SetSettlePublisher(
    std::function<bool(const PipelineEditBatch&, std::string*)> publish) {
  settle_publisher_ = std::move(publish);
}

void EditorMaskCreationController::DetachClosedDocument() {
  interactive_preview_ = {};
  settle_publisher_    = {};
  document_            = nullptr;
  history_             = nullptr;
  ResetMode();
}

auto EditorMaskCreationController::Reject(std::string error) const -> EditorMaskCreationResult {
  EditorMaskCreationResult result;
  result.error   = std::move(error);
  result.mask_id = mask_id_;
  return result;
}

auto EditorMaskCreationController::Ok() const -> EditorMaskCreationResult {
  EditorMaskCreationResult result;
  result.accepted = true;
  result.mask_id  = mask_id_;
  return result;
}

auto EditorMaskCreationController::Grade() -> ColorGradeNodeModel* {
  if (document_ == nullptr || node_id_.Empty()) {
    return nullptr;
  }
  return dynamic_cast<ColorGradeNodeModel*>(document_->Graph().FindNode(node_id_));
}

auto EditorMaskCreationController::Grade() const -> const ColorGradeNodeModel* {
  if (document_ == nullptr || node_id_.Empty()) {
    return nullptr;
  }
  return dynamic_cast<const ColorGradeNodeModel*>(document_->Graph().FindNode(node_id_));
}

auto EditorMaskCreationController::IdentityMatches(const MaskPointerIdentity& identity) const
    -> bool {
  return identity.device_id == pointer_.device_id && identity.point_id == pointer_.point_id &&
         identity.sequence_id == pointer_.sequence_id;
}

auto EditorMaskCreationController::AllocateMaskId() const -> MaskId {
  const auto* grade  = Grade();
  const char* prefix = "mask.radial.";
  if (kind_ == MaskSourceKind::LinearGradient) {
    prefix = "mask.linear.";
  } else if (kind_ == MaskSourceKind::AiSegmentation) {
    prefix = kAiMaskIdPrefix.data();
  }
  for (std::uint32_t i = 1; i < 1000000; ++i) {
    MaskId id{std::string{prefix} + std::to_string(i)};
    if (grade != nullptr && grade->FindMask(id) == nullptr) {
      return id;
    }
  }
  return MaskId{};
}

auto EditorMaskCreationController::MakeCreationMask(const MaskSource& source) const -> MaskModel {
  MaskModel mask;
  mask.id           = mask_id_;
  mask.display_name = CreationDisplayName(kind_);
  if (kind_ == MaskSourceKind::AiSegmentation) {
    // "AI Mask N" follows the first free id `mask.ai.N`.
    const auto id_text = std::string{mask_id_.Value()};
    mask.display_name += " " + id_text.substr(kAiMaskIdPrefix.size());
  }
  mask.source       = source;
  return mask;
}

auto EditorMaskCreationController::LiveSourceJson() const -> nlohmann::json {
  const auto* grade = Grade();
  if (grade == nullptr) {
    return nullptr;
  }
  const auto* mask = grade->FindMask(mask_id_);
  if (mask == nullptr) {
    return nullptr;
  }
  return MaskModelToJson(*mask).at("source");
}

auto EditorMaskCreationController::SourcesEqual(const nlohmann::json& a,
                                                const nlohmann::json& b) const -> bool {
  return a == b;
}

auto EditorMaskCreationController::ApplyLiveSource(const MaskSource& source) -> bool {
  auto* grade = Grade();
  if (grade == nullptr) {
    return false;
  }
  try {
    grade->ReplaceMaskSource(mask_id_, source);
    draft_source_ = source;
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

auto EditorMaskCreationController::InsertProvisional(const MaskSource& source) -> bool {
  auto* grade = Grade();
  if (grade == nullptr) {
    return false;
  }
  mask_id_ = AllocateMaskId();
  if (mask_id_.Empty()) {
    return false;
  }
  try {
    auto mask      = MakeCreationMask(source);
    display_index_ = static_cast<std::uint32_t>(grade->MaskCount());
    grade->AddMask(std::move(mask), display_index_);
    inserted_     = true;
    draft_source_ = source;
    return true;
  } catch (const std::exception&) {
    mask_id_ = MaskId{};
    return false;
  }
}

void EditorMaskCreationController::RestoreLive() {
  auto* grade = Grade();
  if (grade == nullptr) {
    return;
  }
  try {
    if (inserted_ && !mask_id_.Empty() && grade->FindMask(mask_id_) != nullptr) {
      grade->RemoveMask(mask_id_);
    } else if (!creating_ && !mask_id_.Empty() && grade->FindMask(mask_id_) != nullptr) {
      if (!before_source_.is_null()) {
        grade->ReplaceMaskSource(mask_id_, MaskSourceFromJson(before_source_));
      }
      if (!field_edit_key_.empty()) {
        (void)ApplyLiveMaskField(field_edit_key_, before_field_value_);
      }
    }
  } catch (const std::exception&) {
  }
}

void EditorMaskCreationController::ClearOpenOperation() {
  open_               = false;
  terminated_         = true;
  handle_             = AnalyticMaskHandle::None;
  pointer_            = {};
  unwrapped_rotation_ = 0.0f;
  field_edit_key_.clear();
  before_field_value_ = nullptr;
  draft_source_.reset();
}

void EditorMaskCreationController::ResetMode() {
  ClearOpenOperation();
  state_              = EditorMaskCreationState::Inactive;
  creating_           = false;
  inserted_           = false;
  mask_id_            = MaskId{};
  node_id_            = NodeId{};
  kind_               = MaskSourceKind::Radial;
  before_source_      = nullptr;
  session_            = {};
  terminated_         = false;
}

void EditorMaskCreationController::RequestInteractive(EditorMaskCreationResult& result) {
  if (interactive_preview_) {
    interactive_preview_();
  }
  result.interactive_preview = true;
}

auto EditorMaskCreationController::OverlayIsCreating() const -> bool {
  return creating_ && open_;
}

auto EditorMaskCreationController::CurrentSource() const -> std::optional<MaskSource> {
  if (draft_source_.has_value()) {
    return draft_source_;
  }
  const auto* grade = Grade();
  if (grade == nullptr || mask_id_.Empty()) {
    return std::nullopt;
  }
  const auto* mask = grade->FindMask(mask_id_);
  if (mask == nullptr) {
    return std::nullopt;
  }
  return mask->source;
}

auto EditorMaskCreationController::BeginCreation(MaskSourceKind kind, const NodeId& grade_id,
                                                 EditorSessionIdentity session)
    -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    return Reject(kRangeEditOpen);
  }
  if (open_) {
    return Reject("finish or cancel the open Mask operation before changing tools");
  }
  if (kind != MaskSourceKind::Radial && kind != MaskSourceKind::LinearGradient) {
    return Reject("creation supports Radial and Linear Gradient");
  }
  if (document_ == nullptr || history_ == nullptr) {
    return Reject("Mask creation controller is not bound to a document");
  }
  node_id_    = grade_id;
  auto* grade = Grade();
  if (grade == nullptr) {
    node_id_ = NodeId{};
    return Reject("creation target is not a Color Grade");
  }
  kind_          = kind;
  session_       = session;
  mask_id_       = MaskId{};
  inserted_      = false;
  creating_      = true;
  handle_        = AnalyticMaskHandle::None;
  before_source_ = nullptr;
  draft_source_.reset();
  terminated_ = false;
  state_      = EditorMaskCreationState::Creating;
  return Ok();
}

auto EditorMaskCreationController::SelectMask(const NodeId& grade_id, const MaskId& mask_id,
                                              EditorSessionIdentity session)
    -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    return Reject(kRangeEditOpen);
  }
  if (open_) {
    return Reject("finish or cancel the open Mask operation before changing selection");
  }
  if (document_ == nullptr || history_ == nullptr) {
    return Reject("Mask creation controller is not bound to a document");
  }
  node_id_    = grade_id;
  auto* grade = Grade();
  if (grade == nullptr) {
    node_id_ = NodeId{};
    return Reject("selection target is not a Color Grade");
  }
  const auto* mask = grade->FindMask(mask_id);
  if (mask == nullptr) {
    return Reject("Mask is missing");
  }
  // An AI Mask is selected for its Mask values and ranges only (#564): its source has no
  // handles here (HandleMatchesKind refuses every move), and only the AI Mask edit changes it.
  const auto kind = GetMaskSourceKind(mask->source);
  if (kind != MaskSourceKind::Radial && kind != MaskSourceKind::LinearGradient &&
      kind != MaskSourceKind::AiSegmentation) {
    return Reject("Mask source kind is not selectable");
  }
  kind_          = kind;
  session_       = session;
  mask_id_       = mask_id;
  creating_      = false;
  inserted_      = false;
  handle_        = AnalyticMaskHandle::None;
  before_source_ = MaskModelToJson(*mask).at("source");
  draft_source_  = mask->source;
  terminated_    = false;
  state_         = EditorMaskCreationState::Selected;
  auto result    = Ok();
  result.mask_id = mask_id_;
  return result;
}

auto EditorMaskCreationController::RemoveMask(const NodeId& grade_id, const MaskId& mask_id)
    -> EditorMaskCreationResult {
  if (document_ == nullptr || history_ == nullptr) {
    return Reject("Mask creation controller is not bound to a document");
  }
  if (grade_id.Empty() || mask_id.Empty()) {
    return Reject("RemoveMask requires a Color Grade and Mask identity");
  }
  if (range_edit_.has_value()) {
    return Reject(kRangeEditOpen);
  }
  // Cancelling an uncommitted creation is rollback, not a user deletion.
  if (open_ && node_id_ == grade_id && mask_id_ == mask_id && inserted_ && creating_) {
    return CancelMaskInput();
  }
  const auto errors = document_->ValidateUserDeletion(grade_id, mask_id);
  if (!errors.empty()) {
    return Reject(errors.front().message);
  }
  if (open_ && node_id_ == grade_id && mask_id_ == mask_id) {
    const auto cancelled = CancelMaskInput();
    if (!cancelled.accepted) {
      return cancelled;
    }
  }
  node_id_    = grade_id;
  auto* grade = Grade();
  if (grade == nullptr) {
    node_id_ = NodeId{};
    return Reject("removal target is not a Color Grade");
  }
  std::vector<MaskId> ordered;
  ordered.reserve(grade->MaskCount());
  std::optional<std::uint32_t> index;
  for (std::size_t i = 0; i < grade->MaskCount(); ++i) {
    const auto& mask = grade->MaskAt(i);
    ordered.push_back(mask.id);
    if (mask.id == mask_id) {
      index = static_cast<std::uint32_t>(i);
    }
  }
  if (!index.has_value()) {
    return Reject("Mask is missing");
  }
  const auto next_selection = MaskIdAfterDeletion(ordered, mask_id, mask_id_);
  const auto stored         = MaskModelToJson(grade->MaskAt(*index));
  const auto batch          = MakeRemoveMaskBatch(grade_id, mask_id, stored, *index);
  try {
    grade->RemoveMask(mask_id);
  } catch (const std::exception& ex) {
    return Reject(ex.what());
  }
  std::string settle_error;
  if (!PublishSettledBatch(batch, &settle_error)) {
    try {
      grade->AddMask(MaskModelFromJson(stored), *index);
    } catch (const std::exception&) {
    }
    return Reject(settle_error.empty() ? std::string{"RemoveMask history publish failed"}
                                       : settle_error);
  }
  last_removed_mask_id_ = mask_id;
  if (next_selection.Empty()) {
    mask_id_ = MaskId{};
    draft_source_.reset();
    before_source_ = nullptr;
    creating_      = false;
    handle_        = AnalyticMaskHandle::None;
    state_         = EditorMaskCreationState::Inactive;
  } else if (next_selection != mask_id_) {
    const auto loaded = SelectMask(grade_id, next_selection, session_);
    if (!loaded.accepted) {
      mask_id_ = MaskId{};
      draft_source_.reset();
      before_source_ = nullptr;
      state_         = EditorMaskCreationState::Inactive;
    }
  }
  auto result              = Ok();
  result.mask_id           = mask_id_;
  result.committed         = true;
  result.quality_requested = true;
  RequestInteractive(result);
  return result;
}

auto EditorMaskCreationController::CommitAiMaskSource(
    const NodeId& grade_id, const std::optional<MaskId>& mask_id,
    const AiSegmentationMaskSource&           source,
    const std::optional<LuminanceRangeModel>& luminance_range,
    const std::optional<ColorRangeModel>&     color_range) -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    return Reject(kRangeEditOpen);
  }
  if (open_) {
    return Reject("finish or cancel the open Mask operation before committing an AI Mask");
  }
  if (document_ == nullptr || history_ == nullptr) {
    return Reject("Mask creation controller is not bound to a document");
  }
  if (mask_id.has_value() && (luminance_range.has_value() || color_range.has_value())) {
    return Reject("a stored AI Mask keeps its own ranges");
  }
  ResetMode();
  node_id_ = grade_id;
  kind_    = MaskSourceKind::AiSegmentation;
  if (Grade() == nullptr) {
    ResetMode();
    return Reject("AI Mask target is not a Color Grade");
  }
  EditorMaskCreationResult result;
  if (!mask_id.has_value()) {
    creating_ = true;
    if (!InsertProvisional(source)) {
      ResetMode();
      return Reject("the AI Mask could not be added to the Color Grade");
    }
    try {
      // The ranges of the candidate are part of the new Mask, so AddMask writes them (#604).
      Grade()->SetMaskLuminanceRange(mask_id_, luminance_range);
      Grade()->SetMaskColorRange(mask_id_, color_range);
    } catch (const std::exception& error) {
      RestoreLive();
      ResetMode();
      return Reject(std::string{"the AI Mask ranges are invalid: "} + error.what());
    }
    result = PublishAddMask();
  } else {
    const auto* mask = Grade()->FindMask(*mask_id);
    if (mask == nullptr) {
      ResetMode();
      return Reject("Mask is missing");
    }
    if (GetMaskSourceKind(mask->source) != MaskSourceKind::AiSegmentation) {
      ResetMode();
      return Reject("Mask is not an AI Mask");
    }
    mask_id_       = *mask_id;
    before_source_ = MaskModelToJson(*mask).at("source");
    if (!ApplyLiveSource(source)) {
      ResetMode();
      return Reject("the AI Mask source could not be applied to the Color Grade");
    }
    result = PublishReplaceSource();
  }
  ResetMode();
  return result;
}

auto EditorMaskCreationController::BeginMaskFieldEdit(std::string field_key)
    -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    return Reject(kRangeEditOpen);
  }
  if (open_) {
    return Reject("finish or cancel the open Mask operation before editing Mask values");
  }
  if (state_ == EditorMaskCreationState::Settling) {
    return Reject("Mask tool is unavailable until settle is acknowledged");
  }
  if (state_ != EditorMaskCreationState::Selected || mask_id_.Empty()) {
    return Reject("Mask value edits require a selected existing Mask");
  }
  if (!MaskFieldEditKeyIsValid(field_key, kind_)) {
    return Reject("Mask value key is not editable: " + field_key);
  }
  auto* grade = Grade();
  if (grade == nullptr) {
    return Reject("selection target is not a Color Grade");
  }
  const auto* mask = grade->FindMask(mask_id_);
  if (mask == nullptr) {
    return Reject("Mask is missing");
  }
  field_edit_key_     = std::move(field_key);
  before_field_value_ = MaskFieldValueJson(*mask, field_edit_key_);
  handle_        = AnalyticMaskHandle::None;
  open_          = true;
  terminated_    = false;
  state_         = EditorMaskCreationState::Editing;
  auto result    = Ok();
  result.mask_id = mask_id_;
  return result;
}

auto EditorMaskCreationController::ApplyLiveMaskField(const std::string&    field_key,
                                                      const nlohmann::json& value) -> bool {
  return ApplyLiveMaskField(Grade(), mask_id_, field_key, value);
}

auto EditorMaskCreationController::ApplyLiveMaskField(ColorGradeNodeModel*  grade,
                                                      const MaskId&         mask_id,
                                                      const std::string&    field_key,
                                                      const nlohmann::json& value) -> bool {
  if (grade == nullptr) {
    return false;
  }
  if (grade->FindMask(mask_id) == nullptr) {
    return false;
  }
  try {
    if (field_key == kMaskFieldEnabled) {
      grade->SetMaskEnabled(mask_id, value.get<bool>());
    } else if (field_key == kMaskFieldInvert) {
      grade->SetMaskInvert(mask_id, value.get<bool>());
    } else if (field_key == kMaskFieldOpacity) {
      grade->SetMaskOpacity(mask_id, value.get<float>());
    } else if (field_key == kMaskFieldDisplayName) {
      grade->SetMaskDisplayName(mask_id, value.get<std::string>());
    } else if (field_key == kMaskFieldColorRange) {
      grade->SetMaskColorRange(mask_id, ColorRangeFromJson(value));
    } else if (field_key == kMaskFieldLuminanceRange) {
      grade->SetMaskLuminanceRange(mask_id, LuminanceRangeFromJson(value));
    } else {
      return false;
    }
  } catch (const std::exception&) {
    return false;
  }
  return true;
}

auto EditorMaskCreationController::ApplyMaskFieldValue(std::string    field_key,
                                                       nlohmann::json after_value)
    -> EditorMaskCreationResult {
  return ApplyMaskFieldValue(node_id_, mask_id_, std::move(field_key), std::move(after_value));
}

auto EditorMaskCreationController::ApplyMaskFieldValue(const NodeId&  grade_id,
                                                       const MaskId&  mask_id,
                                                       std::string    field_key,
                                                       nlohmann::json after_value)
    -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    if (range_edit_->field_key != field_key || range_edit_->grade_id != grade_id ||
        range_edit_->mask_id != mask_id) {
      return Reject("Mask value does not match the open Mask range edit");
    }
    if (!MaskFieldValueIsValid(field_key, after_value)) {
      return Reject("Mask value is invalid for '" + field_key + "'");
    }
    if (!ApplyLiveMaskField(RangeEditGrade(), mask_id, field_key, after_value)) {
      return Reject("Mask value apply was rejected");
    }
    auto result    = Ok();
    result.mask_id = mask_id_;
    RequestInteractive(result);
    return result;
  }
  if (open_) {
    if (field_edit_key_.empty() || field_edit_key_ != field_key || grade_id != node_id_ ||
        mask_id != mask_id_) {
      return Reject("Mask value does not match the open Mask edit");
    }
    if (!MaskFieldValueIsValid(field_key, after_value)) {
      return Reject("Mask value is invalid for '" + field_key + "'");
    }
    if (!ApplyLiveMaskField(field_key, after_value)) {
      return Reject("Mask value apply was rejected");
    }
    auto result    = Ok();
    result.mask_id = mask_id_;
    if (MaskFieldAffectsPixels(field_key)) {
      RequestInteractive(result);
    }
    return result;
  }
  if (state_ == EditorMaskCreationState::Settling) {
    return Reject("Mask tool is unavailable until settle is acknowledged");
  }
  if (grade_id.Empty() || mask_id.Empty()) {
    return Reject("Mask value edits require a Mask identity");
  }
  if (state_ != EditorMaskCreationState::Selected &&
      state_ != EditorMaskCreationState::Inactive) {
    return Reject("Mask value edits require a settled Mask tool state");
  }
  if (!MaskFieldEditKeyIsValid(field_key, kind_)) {
    return Reject("Mask value key is not editable: " + field_key);
  }
  if (!MaskFieldValueIsValid(field_key, after_value)) {
    return Reject("Mask value is invalid for '" + field_key + "'");
  }
  after_value = CanonicalMaskFieldValue(field_key, std::move(after_value));
  if (document_ == nullptr) {
    return Reject("Mask creation controller is not bound to a document");
  }
  auto* grade = dynamic_cast<ColorGradeNodeModel*>(document_->Graph().FindNode(grade_id));
  if (grade == nullptr) {
    return Reject("Mask value target is not a Color Grade");
  }
  const auto* mask = grade->FindMask(mask_id);
  if (mask == nullptr) {
    return Reject("Mask is missing");
  }
  const auto before = MaskFieldValueJson(*mask, field_key);
  if (before == after_value) {
    auto result    = Ok();
    result.mask_id = mask_id;
    return result;
  }
  if (!ApplyLiveMaskField(grade, mask_id, field_key, after_value)) {
    return Reject("Mask value apply was rejected");
  }
  const auto  batch = MakeSetMaskFieldBatch(grade_id, mask_id, field_key, before, after_value);
  std::string settle_error;
  if (!PublishSettledBatch(batch, &settle_error)) {
    (void)ApplyLiveMaskField(grade, mask_id, field_key, before);
    state_ = EditorMaskCreationState::Failed;
    return Reject(settle_error.empty() ? std::string{"Mask value history publish failed"}
                                       : settle_error);
  }
  if (grade_id == node_id_ && mask_id == mask_id_) {
    if (const auto* updated = grade->FindMask(mask_id_)) {
      before_source_ = MaskModelToJson(*updated).at("source");
      draft_source_  = updated->source;
    }
  }
  auto result              = Ok();
  result.mask_id           = mask_id;
  result.committed         = true;
  result.quality_requested = MaskFieldAffectsPixels(field_key);
  return result;
}

auto EditorMaskCreationController::ToggleMaskInvert(const NodeId& grade_id, const MaskId& mask_id)
    -> EditorMaskCreationResult {
  if (document_ == nullptr) {
    return Reject("Mask creation controller is not bound to a document");
  }
  const auto* grade =
      dynamic_cast<const ColorGradeNodeModel*>(document_->Graph().FindNode(grade_id));
  const auto* mask = grade == nullptr ? nullptr : grade->FindMask(mask_id);
  if (mask == nullptr) {
    return Reject("Mask is missing");
  }
  return ApplyMaskFieldValue(grade_id, mask_id, std::string{kMaskFieldInvert}, !mask->invert);
}

auto EditorMaskCreationController::BeginMaskRangeEdit(const NodeId& grade_id, const MaskId& mask_id,
                                                      std::string field_key)
    -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    return Reject(kRangeEditOpen);
  }
  if (open_) {
    return Reject("finish or cancel the open Mask operation before editing Mask ranges");
  }
  if (state_ == EditorMaskCreationState::Settling) {
    return Reject("Mask tool is unavailable until settle is acknowledged");
  }
  if (!IsMaskRangeFieldKey(field_key)) {
    return Reject("Mask range key is not a range: " + field_key);
  }
  if (document_ == nullptr || history_ == nullptr) {
    return Reject("Mask creation controller is not bound to a document");
  }
  if (grade_id.Empty() || mask_id.Empty()) {
    return Reject("Mask range edits require a Mask identity");
  }
  const auto* grade =
      dynamic_cast<const ColorGradeNodeModel*>(document_->Graph().FindNode(grade_id));
  if (grade == nullptr) {
    return Reject("Mask range target is not a Color Grade");
  }
  const auto* mask = grade->FindMask(mask_id);
  if (mask == nullptr) {
    return Reject("Mask is missing");
  }
  auto before    = MaskFieldValueJson(*mask, field_key);
  range_edit_    = OpenRangeEdit{grade_id, mask_id, std::move(field_key), std::move(before)};
  auto result    = Ok();
  result.mask_id = mask_id_;
  return result;
}

auto EditorMaskCreationController::RangeEditGrade() -> ColorGradeNodeModel* {
  if (document_ == nullptr || !range_edit_.has_value()) {
    return nullptr;
  }
  return dynamic_cast<ColorGradeNodeModel*>(document_->Graph().FindNode(range_edit_->grade_id));
}

auto EditorMaskCreationController::PublishMaskRangeEdit() -> EditorMaskCreationResult {
  auto* grade = RangeEditGrade();
  auto  edit  = std::move(*range_edit_);
  range_edit_.reset();
  const auto* mask = grade == nullptr ? nullptr : grade->FindMask(edit.mask_id);
  if (mask == nullptr) {
    return Reject("Mask is missing at range settle");
  }
  const auto after  = MaskFieldValueJson(*mask, edit.field_key);
  // The selection does not change, so the result names the selected Mask (empty without one).
  auto       result = Ok();
  result.mask_id    = mask_id_;
  if (after == edit.before_value) {
    return result;
  }
  const auto batch =
      MakeSetMaskFieldBatch(edit.grade_id, edit.mask_id, edit.field_key, edit.before_value, after);
  std::string settle_error;
  if (!PublishSettledBatch(batch, &settle_error)) {
    (void)ApplyLiveMaskField(grade, edit.mask_id, edit.field_key, edit.before_value);
    auto rejected = Reject(settle_error.empty() ? std::string{"Mask range history publish failed"}
                                                : settle_error);
    // The restored live value must be rendered again.
    rejected.quality_requested = true;
    return rejected;
  }
  result.committed         = true;
  result.quality_requested = true;
  return result;
}

auto EditorMaskCreationController::CancelMaskRangeEdit() -> EditorMaskCreationResult {
  auto* grade = RangeEditGrade();
  auto  edit  = std::move(*range_edit_);
  range_edit_.reset();
  (void)ApplyLiveMaskField(grade, edit.mask_id, edit.field_key, edit.before_value);
  auto result              = Ok();
  result.mask_id           = mask_id_;
  // The presented frame can show a live range value; the restored value is rendered again.
  result.quality_requested = true;
  return result;
}

auto EditorMaskCreationController::PublishMaskFieldEdit() -> EditorMaskCreationResult {
  const auto field_key = field_edit_key_;
  auto*      grade     = Grade();
  if (grade == nullptr) {
    state_ = EditorMaskCreationState::Failed;
    return Reject("Mask value settle is missing the Grade");
  }
  const auto* mask = grade->FindMask(mask_id_);
  if (mask == nullptr) {
    RestoreLive();
    state_ = EditorMaskCreationState::Failed;
    return Reject("Mask is missing at value settle");
  }
  const auto after = MaskFieldValueJson(*mask, field_key);
  if (after == before_field_value_) {
    ClearOpenOperation();
    state_ = EditorMaskCreationState::Selected;
    return Ok();
  }
  const auto  batch =
      MakeSetMaskFieldBatch(node_id_, mask_id_, field_key, before_field_value_, after);
  std::string settle_error;
  if (!PublishSettledBatch(batch, &settle_error)) {
    RestoreLive();
    state_ = EditorMaskCreationState::Failed;
    return Reject(settle_error.empty() ? std::string{"Mask value history publish failed"}
                                       : settle_error);
  }
  ClearOpenOperation();
  if (const auto* updated = grade->FindMask(mask_id_)) {
    before_source_ = MaskModelToJson(*updated).at("source");
    draft_source_  = updated->source;
  }
  state_                   = EditorMaskCreationState::Settling;
  auto result              = Ok();
  result.mask_id           = mask_id_;
  result.committed         = true;
  result.quality_requested = MaskFieldAffectsPixels(field_key);
  return result;
}

auto EditorMaskCreationController::BeginMaskInput(MaskCreationSample  sample,
                                                  MaskPointerIdentity identity,
                                                  MaskSourceKind      expected_source)
    -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    return Reject(kRangeEditOpen);
  }
  if (state_ == EditorMaskCreationState::Settling) {
    return Reject("Mask tool is unavailable until settle is acknowledged");
  }
  if (expected_source != kind_) {
    return Reject("stale Mask tool dispatch does not match the armed source kind");
  }
  if (state_ != EditorMaskCreationState::Creating || open_) {
    return Reject("BeginMaskInput requires an armed creation tool");
  }
  if (!FiniteSample(sample) || !sample.inside_photograph) {
    return Reject("Mask press must lie inside the photograph");
  }
  pointer_            = identity;
  press_normalized_   = sample.normalized;
  handle_             = AnalyticMaskHandle::None;
  inserted_           = false;
  mask_id_            = MaskId{};
  before_source_      = nullptr;
  unwrapped_rotation_ = 0.0f;
  draft_source_       = kind_ == MaskSourceKind::Radial
                            ? MaskSource{RadialFromCenterOut(sample.normalized, sample.normalized)}
                            : MaskSource{LinearFromEndpoints(sample.normalized, sample.normalized,
                                                             sample.reference_aspect)};
  open_               = true;
  terminated_         = false;
  state_              = EditorMaskCreationState::Editing;
  return Ok();
}

auto EditorMaskCreationController::BeginMaskMove(AnalyticMaskHandle  handle,
                                                 MaskCreationSample  sample,
                                                 MaskPointerIdentity identity,
                                                 MaskSourceKind      expected_source)
    -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    return Reject(kRangeEditOpen);
  }
  if (state_ == EditorMaskCreationState::Settling) {
    return Reject("Mask tool is unavailable until settle is acknowledged");
  }
  if (expected_source != kind_) {
    return Reject("stale Mask tool dispatch does not match the selected source kind");
  }
  if (state_ != EditorMaskCreationState::Selected || open_) {
    return Reject("BeginMaskMove requires a selected existing Mask");
  }
  if (!HandleMatchesKind(handle, kind_)) {
    return Reject("handle does not match the selected Mask kind");
  }
  // Existing handles may lie outside the photograph; only creation presses
  // require inside_photograph.
  if (!FiniteSample(sample)) {
    return Reject("Mask press sample is not finite");
  }
  auto* grade = Grade();
  if (grade == nullptr) {
    return Reject("selection target is not a Color Grade");
  }
  const auto* mask = grade->FindMask(mask_id_);
  if (mask == nullptr) {
    return Reject("Mask is missing");
  }
  pointer_          = identity;
  press_normalized_ = sample.normalized;
  handle_           = handle;
  creating_         = false;
  inserted_         = false;
  before_source_    = MaskModelToJson(*mask).at("source");
  draft_source_     = mask->source;
  if (const auto* radial = std::get_if<RadialMaskSource>(&mask->source)) {
    unwrapped_rotation_ = radial->rotation;
  } else {
    unwrapped_rotation_ = 0.0f;
  }
  open_          = true;
  terminated_    = false;
  state_         = EditorMaskCreationState::Editing;
  auto result    = Ok();
  result.mask_id = mask_id_;
  return result;
}

auto EditorMaskCreationController::UpdateCreation(const MaskCreationSample& sample)
    -> EditorMaskCreationResult {
  MaskSource next;
  switch (kind_) {
    case MaskSourceKind::Radial:
      next = RadialFromCenterOut(press_normalized_, sample.normalized);
      break;
    case MaskSourceKind::LinearGradient:
      next = LinearFromEndpoints(press_normalized_, sample.normalized, sample.reference_aspect);
      break;
    default:
      return Reject("creation source kind is not drawable");
  }
  draft_source_ = next;
  if (!CreationSourceValid(next)) {
    return Ok();
  }
  if (!inserted_) {
    if (!InsertProvisional(next)) {
      return Reject("provisional Mask insertion failed");
    }
  } else if (!ApplyLiveSource(next)) {
    return Reject("provisional Mask source was rejected");
  }
  auto result    = Ok();
  result.mask_id = mask_id_;
  RequestInteractive(result);
  return result;
}

auto EditorMaskCreationController::UpdateExisting(const MaskCreationSample& sample)
    -> EditorMaskCreationResult {
  auto* grade = Grade();
  if (grade == nullptr) {
    return Reject("selection target is not a Color Grade");
  }
  const auto* mask = grade->FindMask(mask_id_);
  if (mask == nullptr) {
    return Reject("Mask is missing");
  }
  auto next = ApplyAnalyticMaskHandle(handle_, mask->source, sample.normalized,
                                      sample.reference_aspect, unwrapped_rotation_);
  if (!next) {
    return Reject("analytic handle update is not valid");
  }
  if (*next == mask->source) {
    auto result    = Ok();
    result.mask_id = mask_id_;
    return result;
  }
  if (!ApplyLiveSource(*next)) {
    return Reject("analytic source update was rejected");
  }
  auto result    = Ok();
  result.mask_id = mask_id_;
  RequestInteractive(result);
  return result;
}

auto EditorMaskCreationController::AppendMaskInput(MaskCreationSample  sample,
                                                   MaskPointerIdentity identity)
    -> EditorMaskCreationResult {
  if (!open_ || terminated_) {
    return Reject("no open Mask input sequence");
  }
  if (!IdentityMatches(identity)) {
    return Reject("pointer identity does not match the captured sequence");
  }
  if (!FiniteSample(sample)) {
    return Reject("Mask sample is not finite");
  }
  if (creating_) {
    return UpdateCreation(sample);
  }
  return UpdateExisting(sample);
}

auto EditorMaskCreationController::PublishSettledBatch(const PipelineEditBatch& batch,
                                                       std::string*             error) -> bool {
  if (settle_publisher_) {
    return settle_publisher_(batch, error);
  }
  if (history_ == nullptr) {
    if (error != nullptr) {
      *error = "Mask creation controller is not bound to history";
    }
    return false;
  }
  const auto append = history_->AppendEdit(batch);
  if (append.committed) {
    return true;
  }
  if (error != nullptr) {
    *error = append.error;
  }
  return false;
}

auto EditorMaskCreationController::PublishAddMask() -> EditorMaskCreationResult {
  auto* grade = Grade();
  if (grade == nullptr || history_ == nullptr) {
    RestoreLive();
    state_ = EditorMaskCreationState::Failed;
    return Reject("AddMask settle is missing the Grade or history");
  }
  const auto* mask = grade->FindMask(mask_id_);
  if (mask == nullptr) {
    RestoreLive();
    state_ = EditorMaskCreationState::Failed;
    return Reject("provisional Mask is missing at settle");
  }
  const auto  batch = MakeAddMaskBatch(node_id_, mask_id_, MaskModelToJson(*mask), display_index_);
  std::string settle_error;
  if (!PublishSettledBatch(batch, &settle_error)) {
    RestoreLive();
    inserted_ = false;
    state_    = EditorMaskCreationState::Failed;
    return Reject(settle_error.empty() ? std::string{"AddMask history publish failed"}
                                       : settle_error);
  }
  ClearOpenOperation();
  creating_ = false;
  inserted_ = false;
  // Look the Mask up again: a Mask write during publish would replace the value read above.
  if (const auto* settled = grade->FindMask(mask_id_)) {
    before_source_ = MaskModelToJson(*settled).at("source");
    draft_source_  = settled->source;
  }
  state_                   = EditorMaskCreationState::Settling;
  auto result              = Ok();
  result.mask_id           = mask_id_;
  result.committed         = true;
  result.quality_requested = true;
  return result;
}

auto EditorMaskCreationController::PublishReplaceSource() -> EditorMaskCreationResult {
  const auto after = LiveSourceJson();
  if (after.is_null()) {
    state_ = EditorMaskCreationState::Failed;
    return Reject("Mask source is missing at settle");
  }
  if (SourcesEqual(before_source_, after)) {
    ClearOpenOperation();
    state_ = EditorMaskCreationState::Selected;
    return Ok();
  }
  if (history_ == nullptr) {
    RestoreLive();
    state_ = EditorMaskCreationState::Failed;
    return Reject("ReplaceMaskSource settle is missing history");
  }
  const auto  batch = MakeReplaceMaskSourceBatch(node_id_, mask_id_, before_source_, after);
  std::string settle_error;
  if (!PublishSettledBatch(batch, &settle_error)) {
    RestoreLive();
    state_ = EditorMaskCreationState::Failed;
    return Reject(settle_error.empty() ? std::string{"ReplaceMaskSource history publish failed"}
                                       : settle_error);
  }
  ClearOpenOperation();
  before_source_ = after;
  if (Grade() != nullptr) {
    if (const auto* mask = Grade()->FindMask(mask_id_)) {
      draft_source_ = mask->source;
    }
  }
  state_                   = EditorMaskCreationState::Settling;
  auto result              = Ok();
  result.mask_id           = mask_id_;
  result.committed         = true;
  result.quality_requested = true;
  return result;
}

auto EditorMaskCreationController::FinishMaskInput() -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    return PublishMaskRangeEdit();
  }
  if (!open_) {
    auto result    = Ok();
    result.mask_id = mask_id_;
    return result;
  }
  if (!field_edit_key_.empty()) {
    return PublishMaskFieldEdit();
  }
  if (creating_ && !inserted_) {
    ClearOpenOperation();
    draft_source_.reset();
    state_ = EditorMaskCreationState::Creating;
    return Ok();
  }
  if (creating_ && inserted_) {
    return PublishAddMask();
  }
  return PublishReplaceSource();
}

auto EditorMaskCreationController::CancelMaskInput() -> EditorMaskCreationResult {
  if (range_edit_.has_value()) {
    return CancelMaskRangeEdit();
  }
  // An inserted provisional Mask, a moved source, or a live field value is in the presented
  // frame; the restored document must be rendered again or that frame keeps showing it.
  const bool restores_live = open_ && (inserted_ || !creating_);
  if (open_) {
    RestoreLive();
  }
  const auto id = mask_id_;
  ClearOpenOperation();
  if (creating_) {
    inserted_ = false;
    mask_id_  = MaskId{};
    draft_source_.reset();
    before_source_ = nullptr;
    state_         = EditorMaskCreationState::Inactive;
  } else {
    state_ = EditorMaskCreationState::Selected;
    if (Grade() != nullptr && Grade()->FindMask(id) != nullptr) {
      mask_id_       = id;
      before_source_ = MaskModelToJson(*Grade()->FindMask(id)).at("source");
      draft_source_  = Grade()->FindMask(id)->source;
    }
  }
  auto result              = Ok();
  result.mask_id           = mask_id_;
  result.quality_requested = restores_live;
  return result;
}

auto EditorMaskCreationController::FinishCreationMode() -> EditorMaskCreationResult {
  auto result = HasOpenOperation() ? FinishMaskInput() : Ok();
  if (!result.accepted && HasOpenOperation()) {
    return result;
  }
  const bool committed         = result.committed;
  const bool quality_requested = result.quality_requested;
  const auto mask_id           = result.mask_id;
  ResetMode();
  result                   = Ok();
  result.committed         = committed;
  result.quality_requested = quality_requested;
  result.mask_id           = mask_id;
  return result;
}

auto EditorMaskCreationController::CancelCreationMode() -> EditorMaskCreationResult {
  auto result = CancelMaskInput();
  ResetMode();
  result.mask_id = MaskId{};
  return result;
}

}  // namespace alcedo
