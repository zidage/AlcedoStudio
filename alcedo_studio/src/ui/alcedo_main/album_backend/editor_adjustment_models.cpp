//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_adjustment_models.hpp"

#include <QtQml/qqml.h>

#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <exception>
#include <json.hpp>

#include "app/editor_parameter_catalog.hpp"
#include "app/editor_parameter_write.hpp"
#include "ui/alcedo_main/album_backend/editor_camera_profile_list_model.hpp"
#include "ui/alcedo_main/album_backend/editor_cdl_trackball_item.hpp"
#include "ui/alcedo_main/album_backend/editor_cdl_trackball_model.hpp"
#include "ui/alcedo_main/album_backend/editor_color_temp_model.hpp"
#include "ui/alcedo_main/album_backend/editor_geometry_math.hpp"
#include "ui/alcedo_main/album_backend/editor_grade_white_balance_model.hpp"
#include "ui/alcedo_main/album_backend/editor_hls_model.hpp"
#include "ui/alcedo_main/album_backend/editor_lens_catalog_model.hpp"
#include "ui/alcedo_main/album_backend/editor_lut_adjustment_model.hpp"
#include "ui/alcedo_main/album_backend/editor_lut_encoding_model.hpp"
#include "ui/alcedo_main/album_backend/editor_navigator_item.hpp"
#include "ui/alcedo_main/album_backend/editor_parameter_catalog_adapter.hpp"
#include "ui/alcedo_main/album_backend/editor_scope_item.hpp"
#include "ui/alcedo_main/album_backend/editor_tone_curve_model.hpp"
#include "ui/alcedo_main/album_backend/lut_library_controller.hpp"
#include "ui/alcedo_main/album_backend/lut_library_model.hpp"
#include "ui/alcedo_main/album_backend/lut_preview_controller.hpp"
#include "ui/alcedo_main/plot_pane/plot_pane.hpp"

namespace alcedo::ui {

namespace {

/// nlohmann JSON form of a QML value: numbers, booleans, strings, objects, and arrays.
auto ToNlohmannJson(const QJsonValue& value) -> nlohmann::json {
  if (value.isBool()) {
    return value.toBool();
  }
  if (value.isDouble()) {
    return value.toDouble();
  }
  if (value.isString()) {
    return value.toString().toStdString();
  }
  if (value.isObject()) {
    nlohmann::json object = nlohmann::json::object();
    const QJsonObject source = value.toObject();
    for (auto it = source.begin(); it != source.end(); ++it) {
      object[it.key().toStdString()] = ToNlohmannJson(it.value());
    }
    return object;
  }
  if (value.isArray()) {
    nlohmann::json array = nlohmann::json::array();
    for (const QJsonValue& item : value.toArray()) {
      array.push_back(ToNlohmannJson(item));
    }
    return array;
  }
  return nullptr;
}

auto CatalogScalarEntry(const QString& field_key) -> const alcedo::EditorParameterCatalogEntry* {
  const auto* entry = alcedo::EditorParameterCatalog::Find(field_key.toStdString());
  if (entry == nullptr || entry->kind != alcedo::EditorParameterValueKind::Scalar) {
    return nullptr;
  }
  return entry;
}

}  // namespace

// ── EditorAdjustmentModelBase ───────────────────────────────────────────────

EditorAdjustmentModelBase::EditorAdjustmentModelBase(QObject* parent) : QObject(parent) {}

EditorAdjustmentModelBase::~EditorAdjustmentModelBase() = default;

void EditorAdjustmentModelBase::setFieldKey(const QString& key) {
  if (fieldKey_ == key) {
    return;
  }
  fieldKey_ = key;
  emit fieldKeyChanged();
}

void EditorAdjustmentModelBase::setLabel(const QString& label) {
  if (label_ == label) {
    return;
  }
  label_ = label;
  emit labelChanged();
}

void EditorAdjustmentModelBase::setEnabled(bool enabled) {
  if (enabled_ == enabled) {
    return;
  }
  enabled_ = enabled;
  emit enabledChanged();
}

void EditorAdjustmentModelBase::setSubmitter(QObject* submitter) {
  submitterObject_ = submitter;
  submitter_ =
      submitter != nullptr ? dynamic_cast<IEditorAdjustmentSubmitter*>(submitter) : nullptr;
  emit submitterChanged();
}

void EditorAdjustmentModelBase::setParamsBuilder(const QJSValue& builder) {
  paramsBuilder_ = builder;
  emit paramsBuilderChanged();
}

auto EditorAdjustmentModelBase::numericParamsJson(double value) -> QString {
  QJsonObject obj;
  obj["value"] = value;
  return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

auto EditorAdjustmentModelBase::enumParamsJson(int index, const QString& value) -> QString {
  QJsonObject obj;
  obj["index"] = index;
  obj["value"] = value;
  return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

auto EditorAdjustmentModelBase::toggleParamsJson(bool value) -> QString {
  QJsonObject obj;
  obj["value"] = value;
  return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

auto EditorAdjustmentModelBase::resolveParams(const QJSValue& arg, const QString& defaultJson) const
    -> QString {
  if (paramsBuilder_.isCallable()) {
    const QJSValue result = paramsBuilder_.call(QJSValueList{arg});
    if (result.isString()) {
      return result.toString();
    }
  }
  return defaultJson;
}

auto EditorAdjustmentModelBase::submitNow(alcedo::EditorParameterWrite write, bool settled)
    -> bool {
  if (submitter_ == nullptr || !submitter_->canEdit()) {
    return false;
  }
  if (!submitter_->submitWrite(fieldKey_, std::move(write), settled)) return false;
  if (settled) {
    onSettledWriteAccepted();
    emit settledWriteAccepted();
  }
  return true;
}

auto EditorAdjustmentModelBase::submitJsonBoundary(const QString& paramsJson, bool settled)
    -> bool {
  nlohmann::json parsed;
  try {
    parsed = paramsJson.isEmpty() ? nlohmann::json::object()
                                  : nlohmann::json::parse(paramsJson.toStdString());
  } catch (const std::exception&) {
    return false;
  }
  std::string error;
  auto        write = alcedo::ParseEditorParameterWrite(fieldKey_.toStdString(), parsed, &error);
  if (!write.has_value()) {
    return false;
  }
  return submitNow(std::move(*write), settled);
}

// ── EditorAdjustmentValueModel ───────────────────────────────────────────────

EditorAdjustmentValueModel::EditorAdjustmentValueModel(QObject* parent)
    : EditorAdjustmentModelBase(parent) {
  debounceTimer_ = new QTimer(this);
  debounceTimer_->setSingleShot(true);
  debounceTimer_->setInterval(debounceIntervalMs_);
  connect(debounceTimer_, &QTimer::timeout, this, &EditorAdjustmentValueModel::onDebounceTimeout);
  connect(this, &EditorAdjustmentModelBase::fieldKeyChanged, this,
          &EditorAdjustmentValueModel::applyCatalogEntry);
}

void EditorAdjustmentValueModel::setValue(double v) { applyValue(v); }

void EditorAdjustmentValueModel::restoreValue(double value) {
  if (std::isfinite(value)) {
    storeValue(value);
  }
}

void EditorAdjustmentValueModel::setDefaultValue(double v) {
  if (defaultValue_ == v) {
    return;
  }
  defaultValue_ = v;
  emit defaultValueChanged();
}

void EditorAdjustmentValueModel::setMinimum(double v) {
  if (minimum_ == v) {
    return;
  }
  minimum_ = v;
  emit minimumChanged();
  emit railRangeChanged();
  applyCompleteRange();
}

void EditorAdjustmentValueModel::setMaximum(double v) {
  if (maximum_ == v) {
    return;
  }
  maximum_ = v;
  emit maximumChanged();
  emit railRangeChanged();
  applyCompleteRange();
}

double EditorAdjustmentValueModel::railMinimum() const {
  return std::clamp(railMinimum_.value_or(minimum_), minimum_, std::max(minimum_, maximum_));
}

void EditorAdjustmentValueModel::setRailMinimum(double v) {
  if (railMinimum_ == v) {
    return;
  }
  railMinimum_ = v;
  emit railRangeChanged();
}

double EditorAdjustmentValueModel::railMaximum() const {
  return std::clamp(railMaximum_.value_or(maximum_), minimum_, std::max(minimum_, maximum_));
}

void EditorAdjustmentValueModel::setRailMaximum(double v) {
  if (railMaximum_ == v) {
    return;
  }
  railMaximum_ = v;
  emit railRangeChanged();
}

void EditorAdjustmentValueModel::setStep(double v) {
  if (step_ == v) {
    return;
  }
  step_ = v;
  emit stepChanged();
}

void EditorAdjustmentValueModel::setPrecision(int p) {
  if (precision_ == p) {
    return;
  }
  precision_ = p;
  emit precisionChanged();
}

void EditorAdjustmentValueModel::setSuffix(const QString& s) {
  if (suffix_ == s) {
    return;
  }
  suffix_ = s;
  emit suffixChanged();
}

void EditorAdjustmentValueModel::beginDrag() {
  if (dragActive_) {
    return;
  }
  // A drag supersedes any pending keyboard/wheel settled commit.
  const bool had_pending = hasPendingSettled();
  debounceTimer_->stop();
  dragActive_ = true;
  dragMoved_  = false;
  emit dragActiveChanged();
  if (had_pending) {
    emit pendingSettledChanged();
  }
}

void EditorAdjustmentValueModel::updateDrag(double v) {
  if (!dragActive_) {
    return;
  }
  if (!applyValue(v)) {
    return;
  }
  dragMoved_ = true;
  submitInteractive(value_);
}

void EditorAdjustmentValueModel::finishDrag() {
  if (!dragActive_) {
    return;
  }
  dragActive_ = false;
  emit dragActiveChanged();
  // Click without movement: no settled commit (double-click reset uses reset()).
  if (!dragMoved_) {
    return;
  }
  dragMoved_ = false;
  submitSettled(value_);
  emit settledCommitted();
}

void EditorAdjustmentValueModel::editValue(double v) {
  if (!applyValue(v)) {
    return;
  }
  submitInteractive(value_);
  const bool had_pending = hasPendingSettled();
  debounceTimer_->start();
  if (!had_pending) {
    emit pendingSettledChanged();
  }
}

void EditorAdjustmentValueModel::commitImmediately() {
  if (!debounceTimer_->isActive()) {
    return;
  }
  debounceTimer_->stop();
  submitSettled(value_);
  emit settledCommitted();
  emit pendingSettledChanged();
}

void EditorAdjustmentValueModel::reset() {
  const bool had_pending = hasPendingSettled();
  debounceTimer_->stop();
  if (dragActive_) {
    dragActive_ = false;
    dragMoved_  = false;
    emit dragActiveChanged();
  }
  const bool changed = applyValue(defaultValue_);
  if (changed) {
    submitSettled(value_);
    emit settledCommitted();
  }
  if (had_pending) {
    emit pendingSettledChanged();
  }
}

void EditorAdjustmentValueModel::setInvalid(const QString& message) {
  if (!valid_ && errorMessage_ == message) {
    return;
  }
  valid_        = false;
  errorMessage_ = message;
  emit validChanged();
}

auto EditorAdjustmentValueModel::hasPendingSettled() const -> bool {
  return debounceTimer_->isActive();
}

void EditorAdjustmentValueModel::setDebounceIntervalMs(int ms) {
  debounceIntervalMs_ = ms;
  debounceTimer_->setInterval(ms);
}

void EditorAdjustmentValueModel::loadFromSnapshot(const QVariantMap& snapshot) {
  if (dragActive_) {
    return;
  }
  const auto* entry = CatalogScalarEntry(fieldKey());
  const auto  found = snapshot.constFind(fieldKey());
  if (entry == nullptr || found == snapshot.constEnd()) {
    return;
  }
  const auto ui_value = alcedo::EditorParameterCatalog::ToUiValue(
      entry->field, ToNlohmannJson(QJsonValue::fromVariant(found.value())), nullptr);
  if (!ui_value.has_value()) {
    return;
  }
  const double value = ui_value->get<double>();
  if (std::abs(value_ - value) > step_ * 0.1) {
    setValue(value);
  }
}

void EditorAdjustmentValueModel::applyCatalogEntry() {
  const auto* entry = CatalogScalarEntry(fieldKey());
  if (entry == nullptr) {
    return;
  }
  // Keep minimum <= maximum at each step: applyValue clamps between them.
  if (entry->range.minimum > maximum_) {
    setMaximum(entry->range.maximum);
    setMinimum(entry->range.minimum);
  } else {
    setMinimum(entry->range.minimum);
    setMaximum(entry->range.maximum);
  }
  setRailMinimum(entry->range.rail_minimum);
  setRailMaximum(entry->range.rail_maximum);
  setDefaultValue(entry->range.default_value);
  setStep(entry->range.step);
  setPrecision(entry->range.decimals);
}

auto EditorAdjustmentValueModel::clamp(double v) const -> double {
  if (!std::isfinite(v)) {
    return value_;
  }
  return std::clamp(v, minimum_, maximum_);
}

void EditorAdjustmentValueModel::applyCompleteRange() {
  // QML bindings set the bounds in any order: [100, 1000] can arrive as minimum 100 while the
  // maximum is still the construction value 1. The value is clamped when the range is complete.
  if (minimum_ <= maximum_) {
    applyValue(value_);
  }
}

auto EditorAdjustmentValueModel::applyValue(double v) -> bool {
  return storeValue(clamp(v));
}

auto EditorAdjustmentValueModel::storeValue(double v) -> bool {
  if (v == value_ && valid_) {
    return false;
  }
  const bool wasValid = valid_;
  value_              = v;
  valid_              = true;
  errorMessage_.clear();
  emit valueChanged();
  if (!wasValid) {
    emit validChanged();
  }
  return true;
}

auto EditorAdjustmentValueModel::valueWrite(double v) const -> alcedo::EditorParameterWrite {
  const auto*  entry = CatalogScalarEntry(fieldKey());
  const double model = entry != nullptr ? alcedo::EditorParameterCatalog::ScalarUiToModel(*entry, v)
                                        : v;
  if (fieldKey() == QLatin1String("sharpen")) {
    return alcedo::SharpenUpdate{static_cast<float>(model), std::nullopt, std::nullopt};
  }
  return alcedo::EditorScalarWrite{static_cast<float>(model)};
}

void EditorAdjustmentValueModel::submitInteractive(double v) {
  if (paramsBuilder().isCallable()) {
    submitJsonBoundary(resolveParams(QJSValue(v), numericParamsJson(v)), false);
    return;
  }
  submitNow(valueWrite(v), false);
}

void EditorAdjustmentValueModel::submitSettled(double v) {
  if (paramsBuilder().isCallable()) {
    submitJsonBoundary(resolveParams(QJSValue(v), numericParamsJson(v)), true);
    return;
  }
  submitNow(valueWrite(v), true);
}

void EditorAdjustmentValueModel::onDebounceTimeout() {
  submitSettled(value_);
  emit settledCommitted();
  emit pendingSettledChanged();
}

// ── EditorAdjustmentEnumModel ───────────────────────────────────────────────

EditorAdjustmentEnumModel::EditorAdjustmentEnumModel(QObject* parent)
    : EditorAdjustmentModelBase(parent) {}

void EditorAdjustmentEnumModel::setEntries(const QVariantList& entries) {
  if (entries_ == entries) {
    return;
  }
  entries_ = entries;
  emit entriesChanged();
  // Re-clamp the current index against the new entry set.
  if (entries_.isEmpty()) {
    if (currentIndex_ != 0) {
      currentIndex_ = 0;
      emit currentIndexChanged();
    }
  } else if (currentIndex_ < 0 || currentIndex_ >= entries_.size()) {
    currentIndex_ = 0;
    emit currentIndexChanged();
  }
}

void EditorAdjustmentEnumModel::setCurrentIndex(int i) {
  if (entries_.isEmpty() || i < 0 || i >= entries_.size() || currentIndex_ == i) {
    return;
  }
  currentIndex_ = i;
  emit currentIndexChanged();
}

auto EditorAdjustmentEnumModel::currentValue() const -> QString {
  if (entries_.isEmpty() || currentIndex_ < 0 || currentIndex_ >= entries_.size()) {
    return {};
  }
  return entries_[currentIndex_].toMap().value("value").toString();
}

void EditorAdjustmentEnumModel::setDefaultIndex(int i) {
  if (defaultIndex_ == i) {
    return;
  }
  defaultIndex_ = i;
  emit defaultIndexChanged();
}

void EditorAdjustmentEnumModel::selectIndex(int i) {
  if (entries_.isEmpty() || i < 0 || i >= entries_.size() || currentIndex_ == i) {
    return;
  }
  currentIndex_ = i;
  emit currentIndexChanged();
  submitSelection();
}

auto EditorAdjustmentEnumModel::submitSelection() -> bool {
  if (paramsBuilder().isCallable()) {
    return submitJsonBoundary(
        resolveParams(QJSValue(currentValue()), enumParamsJson(currentIndex_, currentValue())),
        true);
  }
  return submitNow(selectionWrite(currentValue()), true);
}

auto EditorAdjustmentEnumModel::selectionWrite(const QString& value) const
    -> alcedo::EditorParameterWrite {
  return alcedo::EditorEnumWrite{value.toStdString()};
}

void EditorAdjustmentEnumModel::reset() {
  if (defaultIndex_ == currentIndex_ || defaultIndex_ < 0 ||
      (!entries_.isEmpty() && defaultIndex_ >= entries_.size())) {
    return;
  }
  currentIndex_ = defaultIndex_;
  emit currentIndexChanged();
  submitSelection();
}

// ── EditorAdjustmentToggleModel ──────────────────────────────────────────────

EditorAdjustmentToggleModel::EditorAdjustmentToggleModel(QObject* parent)
    : EditorAdjustmentModelBase(parent) {}

void EditorAdjustmentToggleModel::setValue(bool v) {
  if (value_ == v) {
    return;
  }
  value_ = v;
  emit valueChanged();
}

void EditorAdjustmentToggleModel::setDefaultValue(bool v) {
  if (defaultValue_ == v) {
    return;
  }
  defaultValue_ = v;
  emit defaultValueChanged();
}

void EditorAdjustmentToggleModel::commitValue(bool v) {
  if (value_ == v) {
    return;
  }
  value_ = v;
  emit valueChanged();
  if (paramsBuilder().isCallable()) {
    submitJsonBoundary(resolveParams(QJSValue(v), toggleParamsJson(v)), true);
    return;
  }
  submitNow(alcedo::EditorToggleWrite{v}, true);
}

void EditorAdjustmentToggleModel::toggle() { commitValue(!value_); }

void EditorAdjustmentToggleModel::reset() { commitValue(defaultValue_); }

// ── QML registration ─────────────────────────────────────────────────────────

void RegisterEditorAdjustmentQmlTypes() {
  qmlRegisterType<EditorAdjustmentValueModel>("Alcedo.Main", 1, 0, "EditorAdjustmentValueModel");
  qmlRegisterType<EditorAdjustmentEnumModel>("Alcedo.Main", 1, 0, "EditorAdjustmentEnumModel");
  qmlRegisterType<EditorAdjustmentToggleModel>("Alcedo.Main", 1, 0, "EditorAdjustmentToggleModel");
  qmlRegisterType<EditorToneCurveModel>("Alcedo.Main", 1, 0, "EditorToneCurveModel");
  qmlRegisterType<EditorColorTempModel>("Alcedo.Main", 1, 0, "EditorColorTempModel");
  qmlRegisterType<EditorGradeWhiteBalanceModel>("Alcedo.Main", 1, 0,
                                                "EditorGradeWhiteBalanceModel");
  qmlRegisterType<EditorHlsModel>("Alcedo.Main", 1, 0, "EditorHlsModel");
  qmlRegisterType<EditorCdlTrackballModel>("Alcedo.Main", 1, 0, "EditorCdlTrackballModel");
  qmlRegisterType<EditorCdlTrackballItem>("Alcedo.Main", 1, 0, "EditorCdlTrackballItem");
  qmlRegisterType<EditorLutAdjustmentModel>("Alcedo.Main", 1, 0, "EditorLutAdjustmentModel");
  qmlRegisterType<EditorLutEncodingModel>("Alcedo.Main", 1, 0, "EditorLutEncodingModel");
  qmlRegisterType<LutLibraryModel>("Alcedo.Main", 1, 0, "LutLibraryModel");
  qmlRegisterType<LutLibraryController>("Alcedo.Main", 1, 0, "LutLibraryController");
  qmlRegisterType<LutPreviewController>("Alcedo.Main", 1, 0, "LutPreviewController");
  qmlRegisterType<EditorGeometryMath>("Alcedo.Main", 1, 0, "EditorGeometryMath");
  qmlRegisterType<EditorParameterCatalogAdapter>("Alcedo.Main", 1, 0, "EditorParameterCatalog");
  qmlRegisterType<EditorLensCatalogModel>("Alcedo.Main", 1, 0, "EditorLensCatalogModel");
  qmlRegisterType<EditorCameraProfileListModel>("Alcedo.Main", 1, 0,
                                                "EditorCameraProfileListModel");
  EditorScopeItem::RegisterQmlType();
  EditorNavigatorItem::RegisterQmlType();
  PlotPane::RegisterQmlTypes();
}

}  // namespace alcedo::ui
