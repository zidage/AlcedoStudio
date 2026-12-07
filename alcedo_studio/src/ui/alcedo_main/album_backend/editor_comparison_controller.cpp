//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/editor_comparison_controller.hpp"

#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>

#include "app/editor_history_types.hpp"
#include "app/editor_session_service.hpp"
#include "type/hash_type.hpp"

namespace alcedo::ui {
namespace {

constexpr auto kRootValue    = "root";
constexpr auto kCurrentValue = "current";
constexpr auto kVersionValue = "version:";

}  // namespace

EditorComparisonController::EditorComparisonController(EditorSessionController* session,
                                                       QObject*                 parent)
    : QObject(parent), session_(session) {
  if (session_) {
    connect(session_, &EditorSessionController::StateChanged, this,
            &EditorComparisonController::Refresh);
    connect(session_, &EditorSessionController::ActionAvailabilityChanged, this,
            &EditorComparisonController::AvailabilityChanged);
  }
  Refresh();
}

auto EditorComparisonController::Backend() const -> alcedo::IEditorSessionBackend* {
  return session_ ? session_->session_backend() : nullptr;
}

auto EditorComparisonController::status() const -> QString {
  switch (state_.status) {
    case alcedo::EditorComparisonStatus::Inactive:
      return QStringLiteral("idle");
    case alcedo::EditorComparisonStatus::Rendering:
      return QStringLiteral("loading");
    case alcedo::EditorComparisonStatus::Ready:
      return QStringLiteral("ready");
    case alcedo::EditorComparisonStatus::Failed:
      return QStringLiteral("failed");
  }
  return QStringLiteral("idle");
}

auto EditorComparisonController::error_text() const -> QString {
  if (state_.status != alcedo::EditorComparisonStatus::Failed) {
    return {};
  }
  // The title of the record of the failure (#1304); the detail is in the log line of the record
  // that Refresh reports.
  return ErrorRecordVariant(alcedo::ErrorRecordFromMessage(state_.error, alcedo::ErrorScope::Photo))
      .value(QStringLiteral("title"))
      .toString();
}

auto EditorComparisonController::comparison_kind() const -> QString {
  return state_.kind == alcedo::EditorComparisonKind::Versions ? QStringLiteral("versions")
                                                               : QStringLiteral("beforeAfter");
}

auto EditorComparisonController::can_open() const -> bool {
  return session_ && session_->actions()->can_open_comparison();
}

auto EditorComparisonController::open_unavailable_reason() const -> QString {
  return session_ ? session_->actions()->open_comparison_reason() : QString{};
}

auto EditorComparisonController::slot_layout() const -> editor_rhi::ViewportSlotLayout {
  editor_rhi::ViewportSlotLayout layout;
  if (state_.status != alcedo::EditorComparisonStatus::Ready) {
    return layout;
  }
  layout.arrangement      = display_mode_ == QLatin1String("complete")
                                ? editor_rhi::ViewportSlotArrangement::SideBySide
                                : editor_rhi::ViewportSlotArrangement::Divider;
  layout.split            = orientation_ == QLatin1String("vertical")
                                ? editor_rhi::ViewportSlotSplit::TopBottom
                                : editor_rhi::ViewportSlotSplit::LeftRight;
  layout.divider_position = static_cast<float>(divider_position_);
  layout.swap             = swapped_;
  return layout;
}

void EditorComparisonController::openBeforeAfter() { Open(alcedo::EditorComparisonKind::BeforeAfter); }

void EditorComparisonController::openVersions() { Open(alcedo::EditorComparisonKind::Versions); }

void EditorComparisonController::Open(alcedo::EditorComparisonKind kind) {
  if (auto* backend = Backend()) {
    (void)backend->OpenComparison(kind);
  }
}

void EditorComparisonController::selectKind(const QString& kind) {
  if (!state_.active()) {
    return;
  }
  if (kind == QLatin1String("beforeAfter")) {
    SelectSources(alcedo::EditorComparisonKind::BeforeAfter, alcedo::EditorComparisonSource::Root(),
                  alcedo::EditorComparisonSource::Current());
  } else if (kind == QLatin1String("versions")) {
    SelectSources(alcedo::EditorComparisonKind::Versions, state_.a, state_.b);
  }
}

void EditorComparisonController::selectASource(const QString& value) {
  alcedo::EditorComparisonSource source;
  if (!state_.active() || !ParseSourceValue(value, &source)) {
    return;
  }
  SelectSources(alcedo::EditorComparisonKind::Versions, source, state_.b);
}

void EditorComparisonController::selectBSource(const QString& value) {
  alcedo::EditorComparisonSource source;
  if (!state_.active() || !ParseSourceValue(value, &source)) {
    return;
  }
  SelectSources(alcedo::EditorComparisonKind::Versions, state_.a, source);
}

void EditorComparisonController::SelectSources(alcedo::EditorComparisonKind          kind,
                                               const alcedo::EditorComparisonSource& a,
                                               const alcedo::EditorComparisonSource& b) {
  if (auto* backend = Backend()) {
    (void)backend->SelectComparisonSources(kind, a, b);
  }
}

void EditorComparisonController::setDisplayMode(const QString& mode) {
  const QString next =
      mode == QLatin1String("complete") ? QStringLiteral("complete") : QStringLiteral("divider");
  if (next == display_mode_) {
    return;
  }
  display_mode_ = next;
  ApplyPresentation();
  emit ViewChanged();
}

void EditorComparisonController::setOrientation(const QString& orientation) {
  const QString next = orientation == QLatin1String("vertical") ? QStringLiteral("vertical")
                                                                : QStringLiteral("horizontal");
  if (next == orientation_) {
    return;
  }
  orientation_ = next;
  ApplyPresentation();
  emit ViewChanged();
}

void EditorComparisonController::setDividerPosition(double position) {
  if (!std::isfinite(position)) {
    return;
  }
  const double next = std::clamp(position, 0.0, 1.0);
  if (next == divider_position_) {
    return;
  }
  divider_position_ = next;
  ApplyPresentation();
  emit ViewChanged();
}

void EditorComparisonController::swap() {
  swapped_ = !swapped_;
  ApplyPresentation();
  emit ViewChanged();
}

void EditorComparisonController::retry() {
  if (!state_.active()) {
    return;
  }
  if (auto* backend = Backend()) {
    (void)backend->RetryComparison();
  }
}

void EditorComparisonController::close() {
  if (session_) {
    session_->CloseComparison(true);
  }
}

void EditorComparisonController::Refresh() {
  auto* backend = Backend();
  auto  next    = backend ? backend->comparison_state() : alcedo::EditorComparisonState{};
  if (!next.active()) {
    if (state_.active()) {
      state_ = {};
      source_options_.clear();
      ApplyPresentation();
      emit ComparisonChanged();
    }
    return;
  }
  // A pair that fails reports the record of its error (#1299). The view shows the error
  // itself; a backend record also opens the backend error dialog.
  const bool newly_failed =
      next.status == alcedo::EditorComparisonStatus::Failed &&
      (state_.status != alcedo::EditorComparisonStatus::Failed || state_.pair_id != next.pair_id ||
       state_.operation_id != next.operation_id);
  if (newly_failed && session_ != nullptr) {
    if (auto* records = session_->error_records()) {
      records->Report(alcedo::ErrorRecordFromMessage(next.error, alcedo::ErrorScope::Photo),
                      FunctionErrorDisplay::ReportingPath);
    }
  }
  if (next.operation_id != state_.operation_id) {
    // A new comparison: fresh view defaults and the Version list of the image now open.
    ResetViewOptions();
    state_ = next;
    RebuildSourceOptions();
  } else {
    state_ = next;
  }
  ApplyPresentation();
  emit ComparisonChanged();
}

void EditorComparisonController::ApplyPresentation() {
  if (session_) {
    session_->SetComparisonPresentation(state_.active(), slot_layout());
  }
}

void EditorComparisonController::ResetViewOptions() {
  display_mode_     = QStringLiteral("divider");
  orientation_      = QStringLiteral("horizontal");
  divider_position_ = 0.5;
  swapped_          = false;
  emit ViewChanged();
}

void EditorComparisonController::RebuildSourceOptions() {
  source_options_.clear();
  auto add = [this](QString value, QString label) {
    QVariantMap option;
    option.insert(QStringLiteral("value"), std::move(value));
    option.insert(QStringLiteral("label"), std::move(label));
    source_options_.push_back(option);
  };
  add(QString::fromLatin1(kRootValue), tr("Unadjusted"));
  add(QString::fromLatin1(kCurrentValue), tr("Current working state"));
  if (session_ == nullptr) {
    return;
  }
  // Versions come from the history owner's projection; the controller keeps no catalog.
  const auto history = session_->history_snapshot();
  for (const auto& version : history.versions) {
    const auto name  = QString::fromStdString(version.display_name);
    const auto label = version.active ? tr("%1 (working state)").arg(name) : name;
    add(SourceValue(alcedo::EditorComparisonSource::Version(version.version_id)), label);
  }
}

auto EditorComparisonController::SourceLabel(const alcedo::EditorComparisonSource& source) const
    -> QString {
  const auto value = SourceValue(source);
  for (const auto& entry : source_options_) {
    const auto option = entry.toMap();
    if (option.value(QStringLiteral("value")).toString() == value) {
      return option.value(QStringLiteral("label")).toString();
    }
  }
  return {};
}

auto EditorComparisonController::SourceValue(const alcedo::EditorComparisonSource& source)
    -> QString {
  switch (source.kind) {
    case alcedo::EditorComparisonSourceKind::Root:
      return QString::fromLatin1(kRootValue);
    case alcedo::EditorComparisonSourceKind::Current:
      return QString::fromLatin1(kCurrentValue);
    case alcedo::EditorComparisonSourceKind::Version:
      return QString::fromLatin1(kVersionValue) + QString::fromStdString(source.version_id.ToString());
  }
  return {};
}

auto EditorComparisonController::ParseSourceValue(const QString&                  value,
                                                  alcedo::EditorComparisonSource* source) -> bool {
  if (source == nullptr) {
    return false;
  }
  if (value == QLatin1String(kRootValue)) {
    *source = alcedo::EditorComparisonSource::Root();
    return true;
  }
  if (value == QLatin1String(kCurrentValue)) {
    *source = alcedo::EditorComparisonSource::Current();
    return true;
  }
  if (!value.startsWith(QLatin1String(kVersionValue))) {
    return false;
  }
  try {
    *source = alcedo::EditorComparisonSource::Version(alcedo::Hash128::FromString(
        value.mid(static_cast<int>(qstrlen(kVersionValue))).toStdString()));
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

}  // namespace alcedo::ui
