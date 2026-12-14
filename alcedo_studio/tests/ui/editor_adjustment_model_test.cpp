//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Phase 6A unit tests for the typed adjustment models. Verifies pointer-drag
// behavior (one settled transaction per completed drag), the
// debounced settled commit for keyboard/wheel bursts, clamping, validation,
// enum/toggle commits, canEdit gating, and the load-vs-edit separation. The
// models are exercised directly in C++ with a recording submitter fake; no QML
// or GPU is involved. QSignalSpy drives the debounce timer deterministically
// through the event loop (interval 0 fires on the next loop iteration).

#include <gtest/gtest.h>

#include <QSignalSpy>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <memory>
#include <variant>
#include <vector>

#include "support/recording_adjustment_submitter.hpp"
#include "ui/alcedo_main/album_backend/editor_adjustment_models.hpp"
#include "ui/alcedo_main/album_backend/editor_adjustment_submitter.hpp"

namespace alcedo::ui::test {
namespace {

auto makeValueModel(RecordingSubmitter& sub) -> std::unique_ptr<EditorAdjustmentValueModel> {
  auto m = std::make_unique<EditorAdjustmentValueModel>();
  m->setSubmitter(&sub);
  m->setFieldKey("exposure");
  m->setLabel("Exposure");
  m->setMinimum(-5.0);
  m->setMaximum(5.0);
  m->setDefaultValue(0.0);
  m->setStep(0.1);
  m->setPrecision(2);
  m->setValue(0.0);  // programmatic load: no submit
  sub.calls.clear();
  return m;
}

auto makeEnumModel(RecordingSubmitter& sub) -> std::unique_ptr<EditorAdjustmentEnumModel> {
  auto m = std::make_unique<EditorAdjustmentEnumModel>();
  m->setSubmitter(&sub);
  m->setFieldKey("color_temp_mode");
  m->setLabel("Color Temp Mode");
  QVariantMap e0;
  e0["value"] = QStringLiteral("as_shot");
  e0["label"] = QStringLiteral("As Shot");
  QVariantMap e1;
  e1["value"] = QStringLiteral("custom");
  e1["label"] = QStringLiteral("Custom");
  QVariantList entries;
  entries << e0 << e1;
  m->setEntries(entries);
  m->setDefaultIndex(0);
  m->setCurrentIndex(0);  // programmatic load: no submit
  sub.calls.clear();
  return m;
}

auto makeToggleModel(RecordingSubmitter& sub) -> std::unique_ptr<EditorAdjustmentToggleModel> {
  auto m = std::make_unique<EditorAdjustmentToggleModel>();
  m->setSubmitter(&sub);
  m->setFieldKey("lens_calib_enabled");
  m->setLabel("Lens Calibration");
  m->setDefaultValue(false);
  m->setValue(false);  // programmatic load: no submit
  sub.calls.clear();
  return m;
}

// 1. A pointer drag submits one interactive patch per update and exactly one
// settled patch on release.
TEST(EditorAdjustmentModelTest, PointerDragSubmitsInteractivePerUpdateAndOneSettledOnRelease) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  m->beginDrag();
  m->updateDrag(0.1);
  m->updateDrag(0.2);
  m->updateDrag(0.3);
  m->finishDrag();
  EXPECT_EQ(sub.interactiveCount(), 3);
  EXPECT_EQ(sub.settledCount(), 1);
  EXPECT_FALSE(m->dragActive());
  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  EXPECT_FLOAT_EQ(RecordingSubmitter::scalarValue(*sub.lastSettledWrite()), 0.3f);
  EXPECT_TRUE(std::holds_alternative<alcedo::EditorScalarWrite>(*sub.lastSettledWrite()));
}

// Control value is written and submitPatch is called before updateDrag returns.
// The submitter records the enqueue; live document mutation is a later owner
// consume step and is not part of this model seam.
TEST(EditorAdjustmentModelTest, PointerDragWritesControlValueAndEnqueuesPatchBeforeReturn) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  m->beginDrag();
  m->updateDrag(0.4);
  ASSERT_EQ(sub.calls.size(), 1u);
  EXPECT_FALSE(sub.calls.front().settled);
  EXPECT_DOUBLE_EQ(m->value(), 0.4);
  EXPECT_FLOAT_EQ(RecordingSubmitter::scalarValue(sub.calls.front().write),
                  static_cast<float>(m->value()));
  m->finishDrag();
}

// 2. A wheel/keyboard burst submits one interactive patch per value and one
// settled patch after the debounce stabilizes.
TEST(EditorAdjustmentModelTest, WheelBurstSubmitsInteractivePerValueAndOneSettledAfterDebounce) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  m->setDebounceIntervalMs(0);
  m->editValue(0.1);
  m->editValue(0.2);
  m->editValue(0.3);
  EXPECT_TRUE(m->hasPendingSettled());
  EXPECT_EQ(sub.interactiveCount(), 3);
  EXPECT_EQ(sub.settledCount(), 0);
  QSignalSpy spy(m.get(), &EditorAdjustmentValueModel::settledCommitted);
  ASSERT_TRUE(spy.wait(1000));
  EXPECT_EQ(sub.settledCount(), 1);
  EXPECT_FALSE(m->hasPendingSettled());
  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  EXPECT_FLOAT_EQ(RecordingSubmitter::scalarValue(*sub.lastSettledWrite()), 0.3f);
  EXPECT_TRUE(std::holds_alternative<alcedo::EditorScalarWrite>(*sub.lastSettledWrite()));
}

// 3. Keyboard Enter (commitImmediately) forces the debounced settled commit at
// once: one interactive, one settled.
TEST(EditorAdjustmentModelTest, KeyboardEnterCommitImmediatelySubmitsOneSettled) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  m->setDebounceIntervalMs(0);
  m->editValue(0.5);
  EXPECT_EQ(sub.interactiveCount(), 1);
  EXPECT_TRUE(m->hasPendingSettled());
  m->commitImmediately();
  EXPECT_EQ(sub.settledCount(), 1);
  EXPECT_FALSE(m->hasPendingSettled());
  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  EXPECT_FLOAT_EQ(RecordingSubmitter::scalarValue(*sub.lastSettledWrite()), 0.5f);
}

// 4. Reset restores the default and commits exactly one settled transaction.
TEST(EditorAdjustmentModelTest, ResetSubmitsOneSettledWithDefaultValue) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  m->setValue(0.7);  // programmatic load: no submit
  ASSERT_EQ(sub.calls.size(), 0u);
  m->reset();
  EXPECT_EQ(sub.settledCount(), 1);
  EXPECT_EQ(sub.interactiveCount(), 0);
  EXPECT_DOUBLE_EQ(m->value(), 0.0);
  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  EXPECT_FLOAT_EQ(RecordingSubmitter::scalarValue(*sub.lastSettledWrite()), 0.0f);
}

// 5. An out-of-range value is clamped to [minimum, maximum] before any submit.
TEST(EditorAdjustmentModelTest, OutOfRangeValueIsClampedBeforeSubmit) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  m->setDebounceIntervalMs(0);
  m->editValue(100.0);  // above maximum 5.0
  EXPECT_DOUBLE_EQ(m->value(), 5.0);
  EXPECT_EQ(sub.interactiveCount(), 1);
  EXPECT_FLOAT_EQ(RecordingSubmitter::scalarValue(sub.calls.back().write), 5.0f);
  m->commitImmediately();
  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  EXPECT_FLOAT_EQ(RecordingSubmitter::scalarValue(*sub.lastSettledWrite()), 5.0f);
}

// 5b. QML bindings set the bounds in any order. A minimum above the construction maximum waits
// for the maximum; the value is clamped to the complete range.
TEST(EditorAdjustmentModelTest, RangeAboveConstructionMaximumAppliesInEitherOrder) {
  EditorAdjustmentValueModel minimum_first;
  minimum_first.setMinimum(100.0);
  minimum_first.setMaximum(1000.0);
  EXPECT_DOUBLE_EQ(minimum_first.value(), 100.0);

  EditorAdjustmentValueModel maximum_first;
  maximum_first.setMaximum(1000.0);
  maximum_first.setMinimum(100.0);
  EXPECT_DOUBLE_EQ(maximum_first.value(), 100.0);
}

// 6. A reported invalid field entry sets valid=false and does not submit; a
// subsequent valid edit clears the invalid state and submits.
TEST(EditorAdjustmentModelTest, InvalidValueSetsValidFalseAndDoesNotSubmit) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  ASSERT_TRUE(m->valid());
  m->setInvalid(QStringLiteral("not a number"));
  EXPECT_FALSE(m->valid());
  EXPECT_EQ(m->errorMessage().toStdString(), "not a number");
  EXPECT_EQ(sub.calls.size(), 0u);
  m->editValue(0.25);
  EXPECT_TRUE(m->valid());
  EXPECT_EQ(sub.interactiveCount(), 1);
  m->commitImmediately();  // drain the debounce so no timer outlives the test
}

// 7. An enum selection commits exactly one settled transaction with the chosen
// index and value.
TEST(EditorAdjustmentModelTest, EnumChangeSubmitsExactlyOneSettledTransaction) {
  RecordingSubmitter sub;
  auto               m = makeEnumModel(sub);
  m->selectIndex(1);
  EXPECT_EQ(sub.settledCount(), 1);
  EXPECT_EQ(sub.interactiveCount(), 0);
  EXPECT_EQ(m->currentIndex(), 1);
  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  EXPECT_TRUE(std::holds_alternative<alcedo::EditorEnumWrite>(*sub.lastSettledWrite()));
  EXPECT_EQ(RecordingSubmitter::enumValue(*sub.lastSettledWrite()).toStdString(), "custom");
}

// 8. A toggle change commits exactly one settled transaction with the new bool.
TEST(EditorAdjustmentModelTest, ToggleChangeSubmitsExactlyOneSettledTransaction) {
  RecordingSubmitter sub;
  auto               m = makeToggleModel(sub);
  m->commitValue(true);
  EXPECT_EQ(sub.settledCount(), 1);
  EXPECT_EQ(sub.interactiveCount(), 0);
  EXPECT_TRUE(m->value());
  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  EXPECT_TRUE(std::holds_alternative<alcedo::EditorToggleWrite>(*sub.lastSettledWrite()));
  EXPECT_TRUE(RecordingSubmitter::toggleValue(*sub.lastSettledWrite()));
}

// 9. When the submitter reports canEdit() false (no image / not Interactive),
// no patch is submitted, but the local value still updates for UI feedback.
TEST(EditorAdjustmentModelTest, NoSubmitWhenSubmitterCanEditFalse) {
  RecordingSubmitter sub;
  sub.canEditState = false;
  auto m           = makeValueModel(sub);
  m->beginDrag();
  m->updateDrag(0.5);
  m->finishDrag();
  EXPECT_EQ(sub.calls.size(), 0u);
  EXPECT_DOUBLE_EQ(m->value(), 0.5);
  EXPECT_FALSE(m->dragActive());
}

// 10. The settled commit carries the latest value when multiple edits land
// before the debounce fires.
TEST(EditorAdjustmentModelTest, LatestValueWinsWhenMultipleUpdatesBeforeSettled) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  m->setDebounceIntervalMs(0);
  m->editValue(0.4);
  m->editValue(0.8);
  QSignalSpy spy(m.get(), &EditorAdjustmentValueModel::settledCommitted);
  ASSERT_TRUE(spy.wait(1000));
  EXPECT_EQ(sub.settledCount(), 1);
  ASSERT_NE(sub.lastSettledWrite(), nullptr);
  EXPECT_FLOAT_EQ(RecordingSubmitter::scalarValue(*sub.lastSettledWrite()), 0.8f);
  EXPECT_DOUBLE_EQ(m->value(), 0.8);
}

// 11. If the session becomes non-editable during a drag, the settled commit on
// release is dropped silently (documented limitation); the drag still ends.
TEST(EditorAdjustmentModelTest, FinishDragAfterSessionLostDropsSettledSilently) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  m->beginDrag();
  m->updateDrag(0.5);
  EXPECT_EQ(sub.interactiveCount(), 1);
  sub.canEditState = false;  // session lost during the drag
  m->finishDrag();
  EXPECT_EQ(sub.settledCount(), 0);
  EXPECT_FALSE(m->dragActive());
}

// 12. hasPendingSettled tracks the debounce timer: false at rest, true after an
// editValue, false again after the settled commit lands.
TEST(EditorAdjustmentModelTest, HasPendingSettledTrueAfterValueFalseAfterCommit) {
  RecordingSubmitter sub;
  auto               m = makeValueModel(sub);
  m->setDebounceIntervalMs(0);
  EXPECT_FALSE(m->hasPendingSettled());
  m->editValue(0.3);
  EXPECT_TRUE(m->hasPendingSettled());
  m->commitImmediately();
  EXPECT_FALSE(m->hasPendingSettled());
}

TEST(EditorAdjustmentModelTest, LookPercentSlidersSubmitModelUnits) {
  struct Case {
    const char* field;
    double      ui_value;
    float       model_value;
  };
  const Case cases[] = {{"saturation", 40.0, 1.4f},
                        {"saturation", -100.0, 0.0f},
                        {"film_grain", 35.0, 0.35f},
                        {"halation", 80.0, 0.8f}};

  for (const auto& test_case : cases) {
    RecordingSubmitter         sub;
    EditorAdjustmentValueModel model;
    model.setSubmitter(&sub);
    model.setFieldKey(QString::fromLatin1(test_case.field));
    model.setMinimum(test_case.ui_value < 0.0 ? -100.0 : 0.0);
    model.setMaximum(100.0);
    model.editValue(test_case.ui_value);
    ASSERT_EQ(sub.interactiveCount(), 1) << test_case.field;
    EXPECT_FLOAT_EQ(RecordingSubmitter::scalarValue(sub.calls.back().write), test_case.model_value)
        << test_case.field;
    model.commitImmediately();
  }
}

// A Clarity or Sharpen slider submits the scalar of its own value; the owner write sets that value
// of the Model and keeps the others. The catalog gives the range of the field.
TEST(EditorAdjustmentModelTest, DetailSlidersSubmitTheScalarOfTheirValue) {
  struct Case {
    const char* field;
    double      ui_value;
    double      minimum;
  };
  const Case cases[] = {{"sharpen", 65.0, 0.0},
                        {"grade_sharpen", -40.0, -100.0},
                        {"grade_sharpen_radius", 1.5, 0.1},
                        {"clarity_scale", 32.0, 0.0}};
  for (const auto& test_case : cases) {
    RecordingSubmitter         sub;
    EditorAdjustmentValueModel model;
    model.setSubmitter(&sub);
    model.setFieldKey(QString::fromLatin1(test_case.field));
    EXPECT_DOUBLE_EQ(model.minimum(), test_case.minimum) << test_case.field;
    model.editValue(test_case.ui_value);

    ASSERT_EQ(sub.interactiveCount(), 1) << test_case.field;
    const auto* write = std::get_if<alcedo::EditorScalarWrite>(&sub.calls.back().write);
    ASSERT_NE(write, nullptr) << test_case.field;
    EXPECT_FLOAT_EQ(write->value, static_cast<float>(test_case.ui_value)) << test_case.field;
    model.commitImmediately();
  }
}

TEST(EditorAdjustmentModelTest, CatalogFieldKeyAppliesCatalogRange) {
  EditorAdjustmentValueModel exposure;
  exposure.setFieldKey(QStringLiteral("exposure"));
  EXPECT_DOUBLE_EQ(exposure.minimum(), -10.0);
  EXPECT_DOUBLE_EQ(exposure.maximum(), 10.0);
  EXPECT_DOUBLE_EQ(exposure.defaultValue(), 0.0);
  EXPECT_DOUBLE_EQ(exposure.step(), 0.01);
  EXPECT_EQ(exposure.precision(), 2);

  EditorAdjustmentValueModel film_grain;
  film_grain.setFieldKey(QStringLiteral("film_grain"));
  EXPECT_DOUBLE_EQ(film_grain.minimum(), 0.0);
  EXPECT_DOUBLE_EQ(film_grain.maximum(), 200.0);
  EXPECT_DOUBLE_EQ(film_grain.step(), 1.0);
  EXPECT_EQ(film_grain.precision(), 0);

  // A field that is not a catalog scalar keeps the values that its panel sets.
  EditorAdjustmentValueModel export_quality;
  export_quality.setFieldKey(QStringLiteral("export_sdr_quality"));
  EXPECT_DOUBLE_EQ(export_quality.minimum(), 0.0);
  EXPECT_DOUBLE_EQ(export_quality.maximum(), 1.0);
}

// #922: the catalog sets the rail of the slider; a value beyond the rail stays a valid value.
TEST(EditorAdjustmentModelTest, CatalogFieldKeyAppliesTheRailRangeInsideTheFullRange) {
  RecordingSubmitter         submitter;
  EditorAdjustmentValueModel exposure;
  exposure.setFieldKey(QStringLiteral("exposure"));
  exposure.setSubmitter(&submitter);
  EXPECT_DOUBLE_EQ(exposure.railMinimum(), -5.0);
  EXPECT_DOUBLE_EQ(exposure.railMaximum(), 5.0);
  exposure.editValue(8.0);
  exposure.commitImmediately();
  EXPECT_DOUBLE_EQ(exposure.value(), 8.0);
  EXPECT_EQ(submitter.settledCount(), 1);

  EditorAdjustmentValueModel shadows;
  shadows.setFieldKey(QStringLiteral("shadows"));
  EXPECT_DOUBLE_EQ(shadows.minimum(), -100.0);
  EXPECT_DOUBLE_EQ(shadows.maximum(), 150.0);
  EXPECT_DOUBLE_EQ(shadows.railMinimum(), -100.0);
  EXPECT_DOUBLE_EQ(shadows.railMaximum(), 100.0);

  EditorAdjustmentValueModel highlights;
  highlights.setFieldKey(QStringLiteral("highlights"));
  EXPECT_DOUBLE_EQ(highlights.minimum(), -150.0);
  EXPECT_DOUBLE_EQ(highlights.maximum(), 100.0);
  EXPECT_DOUBLE_EQ(highlights.railMinimum(), -100.0);
  EXPECT_DOUBLE_EQ(highlights.railMaximum(), 100.0);

  EditorAdjustmentValueModel contrast;
  contrast.setFieldKey(QStringLiteral("contrast"));
  EXPECT_DOUBLE_EQ(contrast.railMinimum(), -100.0);
  EXPECT_DOUBLE_EQ(contrast.railMaximum(), 100.0);

  // A field outside the catalog keeps its rail on the range that its panel sets.
  EditorAdjustmentValueModel quality;
  quality.setMinimum(1.0);
  quality.setMaximum(100.0);
  EXPECT_DOUBLE_EQ(quality.railMinimum(), 1.0);
  EXPECT_DOUBLE_EQ(quality.railMaximum(), 100.0);
}

TEST(EditorAdjustmentModelTest, LoadFromSnapshotConvertsModelUnitsWithoutSubmit) {
  struct Case {
    const char* field;
    QVariant    entry;
    double      ui_value;
  };
  const Case cases[] = {
      {"saturation", QVariantMap{{QStringLiteral("saturation"), 1.4}}, 40.0},
      {"exposure", QVariantMap{{QStringLiteral("exposure"), 1.5}}, 1.5},
      {"film_grain",
       QVariantMap{{QStringLiteral("film_grain"), QVariantMap{{QStringLiteral("strength"), 0.35}}}},
       35.0},
      {"sharpen", QVariantMap{{QStringLiteral("amount"), 65.0}}, 65.0},
      {"grade_sharpen_radius", QVariantMap{{QStringLiteral("radius"), 1.5}}, 1.5},
      {"grade_clarity", QVariantMap{{QStringLiteral("clarity"), -30.0}}, -30.0},
  };
  for (const auto& test_case : cases) {
    RecordingSubmitter         sub;
    EditorAdjustmentValueModel model;
    model.setSubmitter(&sub);
    model.setFieldKey(QString::fromLatin1(test_case.field));
    QVariantMap snapshot;
    snapshot.insert(QString::fromLatin1(test_case.field), test_case.entry);
    model.loadFromSnapshot(snapshot);
    EXPECT_NEAR(model.value(), test_case.ui_value, 1e-4) << test_case.field;
    EXPECT_TRUE(sub.calls.empty()) << test_case.field;
  }
}

TEST(EditorAdjustmentModelTest, LoadFromSnapshotDoesNotReplaceValueDuringDrag) {
  RecordingSubmitter         sub;
  EditorAdjustmentValueModel model;
  model.setSubmitter(&sub);
  model.setFieldKey(QStringLiteral("saturation"));
  model.beginDrag();
  model.updateDrag(20.0);
  QVariantMap snapshot;
  snapshot.insert(QStringLiteral("saturation"), QVariantMap{{QStringLiteral("saturation"), 1.5}});
  model.loadFromSnapshot(snapshot);
  EXPECT_DOUBLE_EQ(model.value(), 20.0);
  model.finishDrag();
  model.loadFromSnapshot(snapshot);
  EXPECT_NEAR(model.value(), 50.0, 1e-4);
}

}  // namespace
}  // namespace alcedo::ui::test
