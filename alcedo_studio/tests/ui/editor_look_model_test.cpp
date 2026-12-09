//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Phase 6D unit tests for Look typed models: white balance, HSL, and CDL trackball
// (LUT selection is covered by LutLibraryModelTest since LUT library plan L6A).
// Asserts operator-shaped params JSON, interactive + one
// settled commit per completed drag, load-only setters, and the canEdit check.
// No QML / GPU.

#include <gtest/gtest.h>

#include <QColor>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QVariantList>
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "app/editor_panel_projection.hpp"
#include "app/editor_parameter_catalog.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/operators/models/cat02_white_balance_model.hpp"
#include "edit/operators/models/hls_band_display.hpp"
#include "edit/operators/models/hls_model.hpp"
#include "json.hpp"
#include "support/recording_adjustment_submitter.hpp"
#include "ui/alcedo_main/album_backend/editor_adjustment_submitter.hpp"
#include "ui/alcedo_main/album_backend/editor_cdl_trackball_model.hpp"
#include "ui/alcedo_main/album_backend/editor_color_temp_model.hpp"
#include "ui/alcedo_main/album_backend/editor_grade_white_balance_model.hpp"
#include "ui/alcedo_main/album_backend/editor_hls_model.hpp"
#include "ui/alcedo_main/album_backend/editor_panel_presentation.hpp"
#include "ui/alcedo_main/editor_support/modules/color_temp.hpp"
#include "ui/alcedo_main/editor_support/modules/hls.hpp"

namespace alcedo::ui::test {
namespace {

auto ParseObject(const QString& params) -> QJsonObject {
  return QJsonDocument::fromJson(params.toUtf8()).object();
}

}  // namespace

// ── Color temperature ───────────────────────────────────────────────────────

TEST(EditorLookModelTest, ColorTempDefaultParamsMatchOperatorShape) {
  RecordingSubmitter   sub;
  EditorColorTempModel model;
  model.setSubmitter(&sub);

  const auto root = ParseObject(model.paramsJson());
  ASSERT_TRUE(root.contains(QStringLiteral("color_temp")));
  const auto ct = root.value(QStringLiteral("color_temp")).toObject();
  EXPECT_EQ(ct.value(QStringLiteral("mode")).toString(), QStringLiteral("as_shot"));
  EXPECT_TRUE(ct.contains(QStringLiteral("custom_cct")));
  EXPECT_TRUE(ct.contains(QStringLiteral("custom_tint")));
  EXPECT_TRUE(ct.contains(QStringLiteral("as_shot_cct")));
  EXPECT_TRUE(ct.contains(QStringLiteral("as_shot_tint")));
  EXPECT_TRUE(sub.calls.empty());
}

TEST(EditorLookModelTest, ColorTempCctDragPromotesToCustomAndSettlesOnce) {
  RecordingSubmitter   sub;
  EditorColorTempModel model;
  model.setSubmitter(&sub);
  model.setAsShotCct(5600.0);
  model.setAsShotTint(5.0);
  model.loadFromParams(QStringLiteral("as_shot"), 5600.0, 5.0, true);

  model.beginCctDrag();
  model.updateCctDrag(6200.0);
  model.updateCctDrag(6400.0);
  model.finishCctDrag();

  EXPECT_EQ(model.modeIndex(), 1);
  EXPECT_EQ(model.modeValue(), QStringLiteral("custom"));
  EXPECT_NEAR(model.cct(), 6400.0, 1e-3);
  EXPECT_GE(sub.interactiveCount(), 1);
  EXPECT_EQ(sub.settledCount(), 1);

  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  const auto* update =
      std::get_if<alcedo::DevelopColorTemperatureUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  ASSERT_TRUE(update->wb_mode.has_value());
  EXPECT_EQ(*update->wb_mode, "custom");
  ASSERT_TRUE(update->custom_cct.has_value());
  EXPECT_NEAR(*update->custom_cct, 6400.0, 1e-3);
  ASSERT_TRUE(update->as_shot_cct.has_value());
  EXPECT_NEAR(*update->as_shot_cct, 5600.0, 1e-3);
}

TEST(EditorLookModelTest, ColorTempLoadFromOperatorParamsUsesGetParamsKeys) {
  RecordingSubmitter   sub;
  EditorColorTempModel model;
  model.setSubmitter(&sub);

  QVariantMap inner;
  inner.insert(QStringLiteral("mode"), QStringLiteral("as_shot"));
  inner.insert(QStringLiteral("custom_cct"), 4500.0);
  inner.insert(QStringLiteral("custom_tint"), 20.0);
  inner.insert(QStringLiteral("as_shot_cct"), 5200.0);
  inner.insert(QStringLiteral("as_shot_tint"), -8.0);
  QVariantMap root;
  root.insert(QStringLiteral("color_temp"), inner);

  model.loadFromOperatorParams(root);
  EXPECT_TRUE(sub.calls.empty());
  EXPECT_EQ(model.modeIndex(), 0);
  EXPECT_NEAR(model.cct(), 5200.0, 1e-3);
  EXPECT_NEAR(model.tint(), -8.0, 1e-3);
  EXPECT_NEAR(model.asShotCct(), 5200.0, 1e-3);
  EXPECT_NEAR(model.asShotTint(), -8.0, 1e-3);

  // Custom mode must show custom_* while keeping as-shot baseline.
  inner.insert(QStringLiteral("mode"), QStringLiteral("custom"));
  root.insert(QStringLiteral("color_temp"), inner);
  model.loadFromOperatorParams(root);
  EXPECT_EQ(model.modeIndex(), 1);
  EXPECT_NEAR(model.cct(), 4500.0, 1e-3);
  EXPECT_NEAR(model.tint(), 20.0, 1e-3);
  EXPECT_NEAR(model.asShotCct(), 5200.0, 1e-3);
  EXPECT_NEAR(model.asShotTint(), -8.0, 1e-3);

  // Switching back to as_shot without moving sliders must re-display as-shot.
  model.selectMode(0);
  EXPECT_NEAR(model.cct(), 5200.0, 1e-3);
  EXPECT_NEAR(model.tint(), -8.0, 1e-3);
}

TEST(EditorLookModelTest, ColorTempResetRestoresAsShotAndCommits) {
  RecordingSubmitter   sub;
  EditorColorTempModel model;
  model.setSubmitter(&sub);
  model.setAsShotCct(5000.0);
  model.setAsShotTint(-10.0);
  model.selectMode(1);
  model.editCct(7000.0);
  sub.calls.clear();

  model.reset();
  EXPECT_EQ(model.modeIndex(), 0);
  EXPECT_NEAR(model.cct(), 5000.0, 1e-3);
  EXPECT_NEAR(model.tint(), -10.0, 1e-3);
  EXPECT_EQ(sub.settledCount(), 1);
}

TEST(EditorLookModelTest, ApplyTemperatureAndTintSwitchesToCustomAndSettlesOnce) {
  RecordingSubmitter   sub;
  EditorColorTempModel model;
  model.setSubmitter(&sub);
  model.setAsShotCct(5600.0);
  model.setAsShotTint(5.0);
  model.loadFromParams(QStringLiteral("as_shot"), 5600.0, 5.0, true);

  // The eyedropper result (#1458): both values in one write sequence, one settled write.
  model.applyTemperatureAndTint(3200.0, -24.0);
  EXPECT_EQ(model.modeIndex(), 1);
  EXPECT_NEAR(model.cct(), 3200.0, 1e-3);
  EXPECT_NEAR(model.tint(), -24.0, 1e-3);
  EXPECT_EQ(sub.interactiveCount(), 1);
  EXPECT_EQ(sub.settledCount(), 1);
  const auto* update = std::get_if<alcedo::DevelopColorTemperatureUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  EXPECT_EQ(update->wb_mode, std::optional<std::string>("custom"));
  EXPECT_EQ(update->custom_cct, std::optional<float>(3200.0F));
  EXPECT_EQ(update->custom_tint, std::optional<float>(-24.0F));
  EXPECT_EQ(update->as_shot_cct, std::optional<float>(5600.0F)) << "the as-shot values stay";
  EXPECT_EQ(update->as_shot_tint, std::optional<float>(5.0F));

  // A result outside the ranges is limited by the write (2000 to 15000 K, Tint -150 to 150).
  sub.calls.clear();
  model.applyTemperatureAndTint(40000.0, -400.0);
  update = std::get_if<alcedo::DevelopColorTemperatureUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  EXPECT_EQ(update->custom_cct, std::optional<float>(15000.0F));
  EXPECT_EQ(update->custom_tint, std::optional<float>(-150.0F));
  EXPECT_EQ(sub.settledCount(), 1);

  // An open slider drag keeps its sequence; the result is ignored.
  sub.calls.clear();
  model.beginTintDrag();
  model.applyTemperatureAndTint(3000.0, 0.0);
  EXPECT_TRUE(sub.calls.empty());
  model.finishTintDrag();
}

TEST(EditorLookModelTest, ColorTempLoadOnlyDoesNotSubmit) {
  RecordingSubmitter   sub;
  EditorColorTempModel model;
  model.setSubmitter(&sub);
  model.loadFromParams(QStringLiteral("custom"), 4500.0, 12.0, true);
  EXPECT_TRUE(sub.calls.empty());
  EXPECT_EQ(model.modeIndex(), 1);
  EXPECT_NEAR(model.cct(), 4500.0, 1e-3);
}

TEST(EditorLookModelTest, ColorTempCanEditFalseDropsSubmits) {
  RecordingSubmitter sub;
  sub.canEditState = false;
  EditorColorTempModel model;
  model.setSubmitter(&sub);
  model.beginCctDrag();
  model.updateCctDrag(6000.0);
  model.finishCctDrag();
  EXPECT_TRUE(sub.calls.empty());
}

// ── Grade white balance (CAT02) ─────────────────────────────────────────────

TEST(EditorLookModelTest, GradeWhiteBalanceDefaultsToAp1WhiteWithoutSubmitting) {
  RecordingSubmitter           sub;
  EditorGradeWhiteBalanceModel model;
  model.setSubmitter(&sub);
  EXPECT_EQ(model.fieldKey(), QStringLiteral("grade_white_balance"));
  EXPECT_NEAR(model.temperature(), alcedo::kCat02DefaultTemperature, 1e-3);
  EXPECT_NEAR(model.tint(), alcedo::kCat02DefaultTint, 1e-3);
  EXPECT_EQ(model.temperatureSliderPos(), color_temp::kSliderUiMid);
  EXPECT_TRUE(sub.calls.empty());
}

TEST(EditorLookModelTest, GradeWhiteBalanceTemperatureDragSubmitsCat02UpdateAndSettlesOnce) {
  RecordingSubmitter           sub;
  EditorGradeWhiteBalanceModel model;
  model.setSubmitter(&sub);

  model.beginTemperatureDrag();
  model.updateTemperatureSliderDrag(color_temp::CctToSliderPos(5000.0f));
  model.updateTemperatureSliderDrag(color_temp::CctToSliderPos(4500.0f));
  model.finishTemperatureDrag();

  EXPECT_GE(sub.interactiveCount(), 1);
  EXPECT_EQ(sub.settledCount(), 1);
  ASSERT_NE(sub.lastSettled(), nullptr);
  EXPECT_EQ(sub.lastSettled()->fieldKey, QStringLiteral("grade_white_balance"));
  const auto* update = std::get_if<alcedo::Cat02WhiteBalanceUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  ASSERT_TRUE(update->temperature.has_value());
  EXPECT_NEAR(*update->temperature, model.temperature(), 1e-3);
  EXPECT_NEAR(*update->temperature, 4500.0, 25.0);
  ASSERT_TRUE(update->tint.has_value());
  EXPECT_NEAR(*update->tint, alcedo::kCat02DefaultTint, 1e-3);
  EXPECT_FALSE(update->enabled.has_value());
}

TEST(EditorLookModelTest, GradeWhiteBalanceEmptyClickDoesNotSettle) {
  RecordingSubmitter           sub;
  EditorGradeWhiteBalanceModel model;
  model.setSubmitter(&sub);
  model.beginTintDrag();
  model.finishTintDrag();
  EXPECT_TRUE(sub.calls.empty());
}

TEST(EditorLookModelTest, GradeWhiteBalanceResetRestoresAp1WhitePerSlider) {
  RecordingSubmitter           sub;
  EditorGradeWhiteBalanceModel model;
  model.setSubmitter(&sub);
  model.setTemperature(3500.0);
  model.setTint(40.0);

  model.resetTemperature();
  EXPECT_NEAR(model.temperature(), alcedo::kCat02DefaultTemperature, 1e-3);
  EXPECT_NEAR(model.tint(), 40.0, 1e-3);
  EXPECT_EQ(sub.settledCount(), 1);

  model.resetTint();
  EXPECT_NEAR(model.tint(), alcedo::kCat02DefaultTint, 1e-3);
  EXPECT_EQ(sub.settledCount(), 2);

  // Already at default: no extra history commit.
  model.resetTint();
  EXPECT_EQ(sub.settledCount(), 2);
}

TEST(EditorLookModelTest, GradeWhiteBalanceLoadsProjectionWithoutSubmitting) {
  RecordingSubmitter           sub;
  EditorGradeWhiteBalanceModel model;
  model.setSubmitter(&sub);
  QVariantMap inner;
  inner.insert(QStringLiteral("temperature"), 5200.0);
  inner.insert(QStringLiteral("tint"), -6.0);
  QVariantMap snapshot;
  snapshot.insert(QStringLiteral("grade_white_balance"), inner);

  model.loadFromSnapshot(snapshot);
  EXPECT_NEAR(model.temperature(), 5200.0, 1e-3);
  EXPECT_NEAR(model.tint(), -6.0, 1e-3);
  EXPECT_TRUE(sub.calls.empty());
}

TEST(EditorLookModelTest, GradeWhiteBalanceLoadsStoredValuesFromPanelSnapshotOnSourceSwitch) {
  auto  document = alcedo::CreateDefaultPipelineDocument();
  auto* cat02    = dynamic_cast<alcedo::Cat02WhiteBalanceModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(alcedo::type_ids::Cat02WhiteBalance()));
  ASSERT_NE(cat02, nullptr);
  cat02->ApplyUpdate(alcedo::Cat02WhiteBalanceUpdate{std::nullopt, 4100.0f, -22.0f});

  alcedo::EditorPanelProjection projection;
  std::string                   error;
  ASSERT_TRUE(alcedo::ProjectCurrentPanelFields(document, 1, &projection, &error)) << error;
  const auto snapshot = PanelProjectionToVariantMap(projection);

  RecordingSubmitter           sub;
  EditorGradeWhiteBalanceModel model;
  model.setSubmitter(&sub);
  model.setTemperature(7300.0);
  model.setTint(35.0);

  // The editor passes the whole adjustment snapshot when the image, layer, or mask changes.
  model.loadFromSnapshot(snapshot);
  EXPECT_NEAR(model.temperature(), 4100.0, 1e-3);
  EXPECT_NEAR(model.tint(), -22.0, 1e-3);
  EXPECT_TRUE(sub.calls.empty());
}

// ── HSL ─────────────────────────────────────────────────────────────────────

TEST(EditorLookModelTest, HlsDefaultParamsMatchOperatorShape) {
  RecordingSubmitter sub;
  EditorHlsModel     model;
  model.setSubmitter(&sub);

  const auto root = ParseObject(model.paramsJson());
  ASSERT_TRUE(root.contains(QStringLiteral("HLS")));
  const auto hls = root.value(QStringLiteral("HLS")).toObject();
  EXPECT_EQ(hls.value(QStringLiteral("hue_bins")).toArray().size(), hls::kBandCount);
  EXPECT_EQ(hls.value(QStringLiteral("hls_adj_table")).toArray().size(), hls::kBandCount);
  EXPECT_TRUE(hls.contains(QStringLiteral("target_hls")));
  EXPECT_TRUE(hls.contains(QStringLiteral("hls_adj")));
  EXPECT_TRUE(hls.contains(QStringLiteral("h_range")));
}

TEST(EditorLookModelTest, HlsHueSwatchSwitchDoesNotSubmit) {
  RecordingSubmitter sub;
  EditorHlsModel     model;
  model.setSubmitter(&sub);
  model.beginHueShiftDrag();
  model.updateHueShiftDrag(10.0);
  model.finishHueShiftDrag();
  sub.calls.clear();

  model.selectHueIndex(2);
  EXPECT_EQ(model.activeHueIndex(), 2);
  EXPECT_NEAR(model.hueShift(), 0.0, 1e-6);
  EXPECT_TRUE(sub.calls.empty());
}

TEST(EditorLookModelTest, HlsProfilePersistsAcrossHueSwitch) {
  RecordingSubmitter sub;
  EditorHlsModel     model;
  model.setSubmitter(&sub);

  model.beginChromaDrag();
  model.updateChromaDrag(40.0);
  model.finishChromaDrag();
  model.selectHueIndex(3);
  model.selectHueIndex(0);
  EXPECT_NEAR(model.chroma(), 40.0, 1e-6);
}

TEST(EditorLookModelTest, HlsDragSubmitsInteractiveThenOneSettled) {
  RecordingSubmitter sub;
  EditorHlsModel     model;
  model.setSubmitter(&sub);

  model.beginLightnessDrag();
  model.updateLightnessDrag(20.0);
  model.updateLightnessDrag(30.0);
  model.finishLightnessDrag();

  EXPECT_GE(sub.interactiveCount(), 1);
  EXPECT_EQ(sub.settledCount(), 1);
  EXPECT_EQ(sub.calls.back().fieldKey, QStringLiteral("hls"));

  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  const auto* update = std::get_if<alcedo::HlsUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  ASSERT_TRUE(update->hls_adj.has_value());
  EXPECT_NEAR(update->hls_adj->l, 30.0f / hls::kAdjUiToParamScale, 1e-6);
}

// ── CDL trackball ───────────────────────────────────────────────────────────

TEST(EditorLookModelTest, CdlDefaultParamsMatchOperatorShape) {
  RecordingSubmitter      sub;
  EditorCdlTrackballModel model;
  model.setSubmitter(&sub);

  const auto root = ParseObject(model.paramsJson());
  ASSERT_TRUE(root.contains(QStringLiteral("color_wheel")));
  const auto cw = root.value(QStringLiteral("color_wheel")).toObject();
  EXPECT_EQ(cw.value(QStringLiteral("version")).toInt(), 2);
  for (const char* key : {"lift", "gamma", "gain", "offset"}) {
    ASSERT_TRUE(cw.contains(QString::fromUtf8(key))) << key;
    const auto wheel = cw.value(QString::fromUtf8(key)).toObject();
    EXPECT_TRUE(wheel.contains(QStringLiteral("disc")));
    EXPECT_TRUE(wheel.contains(QStringLiteral("color_offset")));
    EXPECT_TRUE(wheel.contains(QStringLiteral("luminance_offset")));
    EXPECT_TRUE(wheel.contains(QStringLiteral("strength")));
  }
}

TEST(EditorLookModelTest, CdlDiscDragInteractiveThenOneSettled) {
  RecordingSubmitter      sub;
  EditorCdlTrackballModel model;
  model.setSubmitter(&sub);

  model.beginDiscDrag(QStringLiteral("lift"));
  model.updateDiscDrag(QStringLiteral("lift"), 0.2, 0.1);
  model.updateDiscDrag(QStringLiteral("lift"), 0.4, 0.2);
  model.finishDiscDrag();

  EXPECT_GE(sub.interactiveCount(), 1);
  EXPECT_EQ(sub.settledCount(), 1);
  EXPECT_NEAR(model.liftX(), 0.4, 1e-3);
  EXPECT_NEAR(model.liftY(), 0.2, 1e-3);

  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  const auto* update = std::get_if<alcedo::ColorWheelUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  ASSERT_TRUE(update->lift.has_value());
  ASSERT_TRUE(update->lift->disc.has_value());
  EXPECT_NEAR(update->lift->disc->x, 0.4, 1e-3);
  // A drag writes only its own wheel.
  EXPECT_FALSE(update->gamma.has_value());
  EXPECT_FALSE(update->gain.has_value());
  EXPECT_FALSE(update->offset.has_value());
}

TEST(EditorLookModelTest, CdlMasterDragStoresStopsWithoutSignChange) {
  RecordingSubmitter      sub;
  EditorCdlTrackballModel model;
  model.setSubmitter(&sub);

  model.beginMasterDrag(QStringLiteral("gamma"));
  model.updateMasterDrag(QStringLiteral("gamma"), 0.5);
  model.finishMasterDrag();

  EXPECT_DOUBLE_EQ(model.gammaMaster(), 0.5);
  EXPECT_EQ(sub.settledCount(), 1);
  const auto* update = std::get_if<alcedo::ColorWheelUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  ASSERT_TRUE(update->gamma.has_value());
  ASSERT_TRUE(update->gamma->luminance_offset.has_value());
  EXPECT_FLOAT_EQ(*update->gamma->luminance_offset, 0.5f);
}

TEST(EditorLookModelTest, CdlMasterDragClampsToTheMasterRange) {
  RecordingSubmitter      sub;
  EditorCdlTrackballModel model;
  model.setSubmitter(&sub);

  model.beginMasterDrag(QStringLiteral("offset"));
  model.updateMasterDrag(QStringLiteral("offset"), -5.0);
  model.finishMasterDrag();

  EXPECT_DOUBLE_EQ(model.offsetMaster(), -2.0);
}

TEST(EditorLookModelTest, CdlResetWheelSettlesOnce) {
  RecordingSubmitter      sub;
  EditorCdlTrackballModel model;
  model.setSubmitter(&sub);
  model.beginDiscDrag(QStringLiteral("gain"));
  model.updateDiscDrag(QStringLiteral("gain"), 0.5, -0.2);
  model.finishDiscDrag();
  sub.calls.clear();

  model.resetWheel(QStringLiteral("gain"));
  EXPECT_NEAR(model.gainX(), 0.0, 1e-6);
  EXPECT_NEAR(model.gainY(), 0.0, 1e-6);
  EXPECT_EQ(sub.settledCount(), 1);
}

TEST(EditorLookModelTest, CdlLoadOnlyDoesNotSubmit) {
  RecordingSubmitter      sub;
  EditorCdlTrackballModel model;
  model.setSubmitter(&sub);
  model.setWheelDisc(QStringLiteral("lift"), 0.1, 0.2);
  model.setWheelMaster(QStringLiteral("lift"), 0.05);
  EXPECT_TRUE(sub.calls.empty());
  EXPECT_NEAR(model.liftX(), 0.1, 1e-6);
}

TEST(EditorLookModelTest, HlsModelLoadFromTablesRestoresUiValues) {
  // Simulate user editing: select hue swatch 2, set lightness to 45 via drag,
  // then recreate the model from the submitted params (as happens on reopen).

  RecordingSubmitter sub;
  EditorHlsModel     model;
  model.setSubmitter(&sub);

  // Select band 2 (Yellow, 61 degrees)
  model.selectHueIndex(2);
  EXPECT_EQ(model.activeHueIndex(), 2);

  // Set lightness to 45 via drag
  model.beginLightnessDrag();
  model.updateLightnessDrag(45.0);
  model.finishLightnessDrag();
  EXPECT_NEAR(model.lightness(), 45.0, 1e-6);

  // Get the submitted params as the panel reload reads them.
  ASSERT_FALSE(sub.calls.empty());
  const auto settled = model.paramsJson();
  ASSERT_FALSE(settled.isEmpty());

  const auto json = nlohmann::json::parse(settled.toStdString());
  ASSERT_TRUE(json.contains("HLS"));

  // Build UI tables from the submitted params (as QML loadHlsFromSnapshot does)
  const auto& rt_hls = json["HLS"];
  ASSERT_TRUE(rt_hls.contains("hls_adj_table"));
  ASSERT_TRUE(rt_hls.contains("h_range_table"));

  QVariantList ui_table;
  for (const auto& row : rt_hls["hls_adj_table"]) {
    QVariantList r;
    r.append(QVariant(row[0].get<double>()));
    // Params store L/S at 1/kAdjUiToParamScale; multiply back for UI
    r.append(QVariant(row[1].get<double>() * hls::kAdjUiToParamScale));
    r.append(QVariant(row[2].get<double>() * hls::kAdjUiToParamScale));
    ui_table.append(QVariant::fromValue(r));
  }

  QVariantList range_table;
  for (const auto& v : rt_hls["h_range_table"]) {
    range_table.append(QVariant(v.get<double>()));
  }
  QVariantList band_centers;
  for (const auto& v : rt_hls["hue_bins"]) {
    band_centers.append(QVariant(v.get<double>()));
  }

  double target_hue = 0.0;
  if (rt_hls.contains("target_hls") && rt_hls["target_hls"].is_array() &&
      rt_hls["target_hls"].size() > 0) {
    target_hue = rt_hls["target_hls"][0].get<double>();
  }

  // Create a fresh model and load from tables (simulates panel reload)
  EditorHlsModel     loaded;
  RecordingSubmitter dummy_sub;
  loaded.setSubmitter(&dummy_sub);
  loaded.loadFromTables(band_centers, ui_table, range_table, target_hue,
                        rt_hls.value("band_formula", 1));

  // The values must be preserved
  EXPECT_NEAR(loaded.lightness(), 45.0, 1.0);
  EXPECT_EQ(loaded.activeHueIndex(), 2) << "Active hue swatch should be restored from target_hls";
}

// ── HLS snapshot rebuild integration ───────────────────────────────────────

TEST(EditorLookModelTest, HlsSnapshotRebuildPreservesUiValues) {
  // Simulate what happens when the backend rebuilds the committed snapshot
  // from pipeline state and publishes it to QML. The snapshot patches contain
  // the operator param JSON; BuildSnapshotMap converts to QVariantMap; QML
  // loadFromSnapshot parses it into model tables.

  // Step 1: Build the HLS field JSON that the panel snapshot map carries.
  // HLS operator returns {"HLS": {hls_adj_table: [[h, L/1000, C/1000], ...]}}
  const std::string hls_patch_json = R"({
    "HLS": {
      "hue_bins": [0, 45, 90, 135, 180, 225, 270, 315],
      "hls_adj_table": [
        [0, 0, 0], [0, 0, 0], [0, 0.045, 0], [0, 0, 0],
        [5, 0, 0], [0, 0, 0], [0, 0, 0], [0, 0, 0]
      ],
      "h_range_table": [30, 30, 30, 30, 30, 30, 30, 30],
      "target_hls": [90, 0.5, 1.0],
      "hls_adj": [0, 0.045, 0],
      "h_range": 30,
      "l_range": 0.1,
      "s_range": 0.1
    }
  })";

  // BuildSnapshotMap logic: patch.params_json -> QJsonObject -> QVariantMap
  QJsonParseError   error;
  const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(hls_patch_json), &error);
  ASSERT_EQ(error.error, QJsonParseError::NoError);
  ASSERT_TRUE(doc.isObject());
  const auto obj      = doc.object();

  auto       snapshot = QVariantMap{};
  snapshot.insert(QStringLiteral("hls"), obj.toVariantMap());

  // Step 2: QML loadFromSnapshot -> loadHlsFromSnapshot
  const auto   entry     = snapshot.value(QStringLiteral("hls")).toMap();
  const auto   hls       = entry.value(QStringLiteral("HLS")).toMap();

  // Extract tables (matching loadHlsFromSnapshot logic)
  const auto   raw_table = hls.value(QStringLiteral("hls_adj_table")).toList();
  const auto   ranges    = hls.value(QStringLiteral("h_range_table")).toList();
  const auto   centers   = hls.value(QStringLiteral("hue_bins")).toList();

  // Multiply L/S by 1000 (kAdjUiToParamScale) as QML does
  QVariantList ui_table;
  for (const auto& row_var : raw_table) {
    const auto row = row_var.toList();
    if (row.size() >= 3) {
      QVariantList ui_row;
      ui_row.append(row[0].toDouble());
      ui_row.append(row[1].toDouble() * hls::kAdjUiToParamScale);
      ui_row.append(row[2].toDouble() * hls::kAdjUiToParamScale);
      ui_table.append(QVariant::fromValue(ui_row));
    }
  }

  double     target_hue = 0.0;
  const auto target     = hls.value(QStringLiteral("target_hls")).toList();
  if (target.size() > 0) {
    target_hue = target[0].toDouble();
  }

  // Step 3: Load into a fresh HLS model
  RecordingSubmitter dummy;
  EditorHlsModel     loaded;
  loaded.setSubmitter(&dummy);
  // The snapshot of an older HLS has no band_formula: the weighted mean.
  loaded.loadFromTables(centers, ui_table, ranges, target_hue,
                        static_cast<int>(alcedo::HlsBandFormula::WeightedMean));

  // The stored centers of the older layout stay; swatch index 2 has hue_bin=90 -> target_hls[0]
  // should find it
  EXPECT_FALSE(loaded.namedLayout());
  EXPECT_DOUBLE_EQ(loaded.targetHue(), 90.0);
  EXPECT_EQ(loaded.activeHueIndex(), 2);
  // That swatch had lightness=0.045 * 1000 = 45
  EXPECT_NEAR(loaded.lightness(), 45.0, 1.0);
  // Swatch 4 had hue_shift=5
  loaded.selectHueIndex(4);
  EXPECT_NEAR(loaded.hueShift(), 5.0, 1.0);
  // Swatch 2 again to confirm table persistence
  loaded.selectHueIndex(2);
  EXPECT_NEAR(loaded.lightness(), 45.0, 1.0);
  EXPECT_NEAR(loaded.chroma(), 0.0, 1.0);
}

// ── Named HSL bands (EY4, #1460) ──────────────────────────────────────────

/// Loads the stored HLS Model JSON @p model_json into @p model as the Look panel does: the catalog
/// UI value (loadHlsFromSnapshot), then loadFromTables.
void LoadThroughCatalog(EditorHlsModel& model, const nlohmann::json& model_json) {
  std::string error;
  const auto  ui = alcedo::EditorParameterCatalog::ToUiValue("hls", model_json, &error);
  ASSERT_TRUE(ui.has_value()) << error;
  QVariantList centers;
  QVariantList table;
  QVariantList widths;
  for (int i = 0; i < hls::kBandCount; ++i) {
    centers.append(ui->at("bands").at(i).get<double>());
    table.append(QVariant::fromValue(QVariantList{ui->at("hue_shift").at(i).get<double>(),
                                                  ui->at("lightness").at(i).get<double>(),
                                                  ui->at("chroma").at(i).get<double>()}));
    widths.append(ui->at("hue_smoothness").at(i).get<double>());
  }
  model.loadFromTables(centers, table, widths, ui->at("hue").get<double>(),
                       ui->at("band_formula").get<int>());
}

auto ColorDistance(const QColor& a, const QColor& b) -> double {
  return std::max({std::abs(a.redF() - b.redF()), std::abs(a.greenF() - b.greenF()),
                   std::abs(a.blueF() - b.blueF())});
}

auto StoredUniformHlsJson() -> nlohmann::json {
  alcedo::HlsModel  stored;
  alcedo::HlsUpdate update;
  update.hue_bins      = alcedo::kHlsUniformBandHues;
  update.h_range_table = alcedo::kHlsUniformBandWidths;
  update.target_hls    = alcedo::HlsVec3{0.0f, 0.5f, 0.5f};
  update.h_range       = 45.0f;
  stored.ApplyUpdate(update);
  // The JSON of the versions before #1465 has no band_formula.
  auto json = stored.ToJson();
  json.erase("band_formula");
  return json;
}

TEST(EditorLookModelTest, FirstEditOfUnchangedUniformHlsWritesNamedLayout) {
  RecordingSubmitter sub;
  EditorHlsModel     model;
  model.setSubmitter(&sub);
  LoadThroughCatalog(model, StoredUniformHlsJson());
  EXPECT_TRUE(model.namedLayout());
  EXPECT_EQ(sub.calls.size(), 0u);

  model.selectHueIndex(1);
  model.editChroma(-30.0);
  const auto* update = std::get_if<alcedo::HlsUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  ASSERT_TRUE(update->hue_bins.has_value());
  EXPECT_EQ(*update->hue_bins, alcedo::kHlsNamedBandHues);
  ASSERT_TRUE(update->h_range_table.has_value());
  EXPECT_EQ(*update->h_range_table, alcedo::kHlsNamedBandWidths);
  ASSERT_TRUE(update->target_hls.has_value());
  EXPECT_FLOAT_EQ(update->target_hls->h, alcedo::kHlsNamedBandHues[1]);
  // The first write also stores the formula of #1465.
  EXPECT_EQ(update->band_formula, alcedo::HlsBandFormula::Reach);
}

TEST(EditorLookModelTest, EditOfAdjustedUniformHlsKeepsUniformCenters) {
  auto json                = StoredUniformHlsJson();
  json["hls_adj_table"][1] = {6.0, 0.0, -0.025};
  json["target_hls"][0]    = 45.0;
  RecordingSubmitter sub;
  EditorHlsModel     model;
  model.setSubmitter(&sub);
  LoadThroughCatalog(model, json);
  EXPECT_FALSE(model.namedLayout());
  EXPECT_EQ(model.activeHueIndex(), 1);
  EXPECT_NEAR(model.chroma(), -25.0, 1e-4);

  model.editLightness(15.0);
  const auto* update = std::get_if<alcedo::HlsUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  ASSERT_TRUE(update->hue_bins.has_value());
  EXPECT_EQ(*update->hue_bins, alcedo::kHlsUniformBandHues);
  EXPECT_EQ(*update->h_range_table, alcedo::kHlsUniformBandWidths);
  EXPECT_FLOAT_EQ(update->target_hls->h, 45.0f);
  // The stored formula stays, so the other bands keep their pixels.
  EXPECT_EQ(update->band_formula, alcedo::HlsBandFormula::WeightedMean);
  // Hue Smoothness resets to the width of the older layout.
  EXPECT_DOUBLE_EQ(model.defaultHueSmoothness(), 45.0);
}

TEST(EditorLookModelTest, ResetAllWritesNamedLayout) {
  auto json                = StoredUniformHlsJson();
  json["hls_adj_table"][3] = {0.0, 0.03, 0.0};
  RecordingSubmitter sub;
  EditorHlsModel     model;
  model.setSubmitter(&sub);
  LoadThroughCatalog(model, json);
  ASSERT_FALSE(model.namedLayout());

  model.resetAllProfiles();
  EXPECT_TRUE(model.namedLayout());
  const auto* update = std::get_if<alcedo::HlsUpdate>(sub.lastSettledWrite());
  ASSERT_NE(update, nullptr);
  EXPECT_EQ(*update->hue_bins, alcedo::kHlsNamedBandHues);
  EXPECT_EQ(*update->h_range_table, alcedo::kHlsNamedBandWidths);
  EXPECT_EQ(update->band_formula, alcedo::HlsBandFormula::Reach);
  for (const auto& row : *update->hls_adj_table) {
    EXPECT_EQ(row, alcedo::HlsVec3{});
  }
}

TEST(EditorLookModelTest, ResetOfHueSmoothnessGivesTheNamedWidthOfTheBand) {
  RecordingSubmitter sub;
  EditorHlsModel     model;
  model.setSubmitter(&sub);
  model.selectHueIndex(4);
  model.editHueSmoothness(50.0);
  model.resetActiveField(QStringLiteral("hueSmoothness"));
  EXPECT_DOUBLE_EQ(model.hueSmoothness(), alcedo::kHlsNamedBandWidths[4]);
}

TEST(EditorLookModelTest, HueMapPositionSelectsTheDominantBandAndSetsTheWidth) {
  EditorHlsModel model;
  // Display hue 30 (orange) is in the Orange band; display hue 240 (blue) in the Blue band.
  EXPECT_EQ(model.bandIndexAtMapPosition(hls::HueMapPosition(30.0f)), 1);
  EXPECT_EQ(model.bandIndexAtMapPosition(hls::HueMapPosition(240.0f)), 5);
  // The width that puts the edge of the active band (Red, kernel hue 10) at a map position is the
  // kernel hue distance of that position.
  const float display = alcedo::HlsDisplayHueOfKernelHue(10.0f + 25.0f);
  EXPECT_NEAR(model.hueSmoothnessAtMapPosition(hls::HueMapPosition(display)), 25.0, 1.0);
}

TEST(EditorLookModelTest, HueMapShowsTheFullShareOfTheActiveBandAtItsCenter) {
  // #1465: with the Reach formula the share of a band is 1 at its center, and the width marks of
  // the default Orange band are at the centers of Red and Yellow.
  EditorHlsModel model;
  model.selectHueIndex(1);
  const auto map    = model.hueMap();
  const auto shares = map.value(QStringLiteral("shares")).toList();
  ASSERT_EQ(shares.size(), hls::kBandCount);
  double peak = 0.0;
  for (const auto& share : shares[1].toList()) {
    peak = std::max(peak, share.toDouble());
  }
  EXPECT_GT(peak, 0.99);
  const auto edges = map.value(QStringLiteral("activeEdges")).toList();
  ASSERT_EQ(edges.size(), 2);
  EXPECT_NEAR(edges[0].toDouble(),
              hls::HueMapPosition(alcedo::HlsDisplayHueOfKernelHue(alcedo::kHlsNamedBandHues[0])),
              1.0e-3);
  EXPECT_NEAR(edges[1].toDouble(),
              hls::HueMapPosition(alcedo::HlsDisplayHueOfKernelHue(alcedo::kHlsNamedBandHues[2])),
              1.0e-3);

  // A stored HLS of the weighted mean shows its own shares: a band peaks near one half.
  auto json                = StoredUniformHlsJson();
  json["hls_adj_table"][1] = {0.0, 0.0, -0.05};
  EditorHlsModel stored;
  LoadThroughCatalog(stored, json);
  double stored_peak = 0.0;
  for (const auto& share :
       stored.hueMap().value(QStringLiteral("shares")).toList()[1].toList()) {
    stored_peak = std::max(stored_peak, share.toDouble());
  }
  EXPECT_LT(stored_peak, 0.6);
}

TEST(EditorLookModelTest, SwatchOutputColorFollowsTheAdjustmentOfItsBand) {
  EditorHlsModel model;
  auto           swatches = model.hueSwatches();
  ASSERT_EQ(swatches.size(), hls::kBandCount);
  const auto orange_before =
      swatches[1].toMap().value(QStringLiteral("outputColor")).value<QColor>();
  EXPECT_LT(ColorDistance(orange_before,
                          swatches[1].toMap().value(QStringLiteral("color")).value<QColor>()),
            2.0e-3);

  model.selectHueIndex(1);
  model.setChroma(-100.0);
  swatches = model.hueSwatches();
  const auto orange_after =
      swatches[1].toMap().value(QStringLiteral("outputColor")).value<QColor>();
  EXPECT_LT(orange_after.hslSaturationF(), orange_before.hslSaturationF());
  // The Blue band is far from Orange: its output color stays.
  EXPECT_LT(ColorDistance(swatches[5].toMap().value(QStringLiteral("outputColor")).value<QColor>(),
                          swatches[5].toMap().value(QStringLiteral("color")).value<QColor>()),
            2.0e-3);
}

}  // namespace alcedo::ui::test
