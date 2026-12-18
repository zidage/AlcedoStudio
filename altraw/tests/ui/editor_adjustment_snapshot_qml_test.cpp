//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file editor_adjustment_snapshot_qml_test.cpp
/// @brief Verifies that an already-restored editor snapshot populates Tone controls on first bind.

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFont>
#include <QFontMetricsF>
#include <QHoverEvent>
#include <QList>
#include <QPointF>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlError>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRectF>
#include <QSettings>
#include <QSizeF>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "app/editor_panel_projection.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/tone_curve_presets.hpp"
#include "ui/alcedo_main/album_backend/editor_adjustment_models.hpp"
#include "ui/alcedo_main/album_backend/editor_adjustment_submitter.hpp"
#include "ui/alcedo_main/album_backend/editor_inspect_cards_model.hpp"
#include "ui/alcedo_main/album_backend/editor_panel_presentation.hpp"
#include "ui/alcedo_main/app_theme.hpp"
#include "ui/alcedo_main/plot_pane/plot_pane.hpp"

namespace altraw::ui::test {
namespace {

class SnapshotSession final : public QObject, public IEditorAdjustmentSubmitter {
  Q_OBJECT
  Q_PROPERTY(
      QVariantMap adjustmentSnapshot READ adjustmentSnapshot NOTIFY AdjustmentSnapshotChanged)
  Q_PROPERTY(quint64 snapshotRevision READ snapshotRevision NOTIFY AdjustmentSnapshotChanged)
  /// The Inspect cards model of the editor session; null unless a test sets one.
  Q_PROPERTY(QObject* inspectCards READ inspectCards CONSTANT)

 public:
  explicit SnapshotSession(QVariantMap snapshot, quint64 revision, QObject* inspect_cards = nullptr)
      : snapshot_(std::move(snapshot)), revision_(revision), inspect_cards_(inspect_cards) {}

  auto inspectCards() const -> QObject* { return inspect_cards_; }

  auto adjustmentSnapshot() const -> QVariantMap { return snapshot_; }
  auto snapshotRevision() const -> quint64 { return revision_; }
  auto submitWrite(QString fieldKey, altraw::EditorParameterWrite write, bool settled)
      -> bool override {
    if (const auto* scalar = std::get_if<altraw::EditorScalarWrite>(&write)) {
      last_scalar_field_ = fieldKey;
      last_scalar_value_ = scalar->value;
    }
    last_settled_ = settled;
    if (settled) {
      ++settled_count_;
    }
    ++submit_count_;
    return true;
  }

  auto submitPatch(QString fieldKey, QString paramsJson, bool settled) -> bool override {
    static_cast<void>(fieldKey);
    static_cast<void>(paramsJson);
    static_cast<void>(settled);
    ++submit_count_;
    return true;
  }
  auto canEdit() const -> bool override { return true; }
  auto submitCount() const -> int { return submit_count_; }
  auto lastScalarField() const -> QString { return last_scalar_field_; }
  auto lastScalarValue() const -> float { return last_scalar_value_; }
  auto lastSettled() const -> bool { return last_settled_; }
  auto settledCount() const -> int { return settled_count_; }

 signals:
  void AdjustmentSnapshotChanged();

 private:
  QVariantMap snapshot_;
  quint64     revision_     = 0;
  QObject*    inspect_cards_ = nullptr;
  int         submit_count_ = 0;
  QString     last_scalar_field_;
  float       last_scalar_value_ = 0.0f;
  bool        last_settled_      = false;
  int         settled_count_     = 0;
};

/// The selection of EditorNodeController that the Detail page reads.
class FakeNodeController final : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString selectedNodeKind READ selectedNodeKind NOTIFY SelectionChanged)
  Q_PROPERTY(QString selectedNodeName READ selectedNodeName NOTIFY SelectionChanged)

 public:
  FakeNodeController(QString kind, QString name) : kind_(std::move(kind)), name_(std::move(name)) {}

  auto selectedNodeKind() const -> QString { return kind_; }
  auto selectedNodeName() const -> QString { return name_; }
  void Select(QString kind, QString name) {
    kind_ = std::move(kind);
    name_ = std::move(name);
    emit SelectionChanged();
  }

 signals:
  void SelectionChanged();

 private:
  QString kind_;
  QString name_;
};

auto QmlDirectory() -> QString {
  return QString::fromStdString(
      (std::filesystem::path(ALCEDO_TEST_SRC_DIR) / "ui" / "alcedo_main" / "qml").string());
}

auto AdjustmentStackUrl() -> QUrl {
  return QUrl::fromLocalFile(QmlDirectory() + QStringLiteral("/EditorAdjustmentStack.qml"));
}

void RegisterQmlTypesOnce() {
  static std::once_flag once;
  std::call_once(once, [] { RegisterEditorAdjustmentQmlTypes(); });
}

class AdjustmentSnapshotQmlHarness {
 public:
  explicit AdjustmentSnapshotQmlHarness(SnapshotSession*    session,
                                        FakeNodeController* node_controller = nullptr) {
    RegisterQmlTypesOnce();
    AppTheme::RegisterFonts();
    AppTheme::Instance().setReduceMotion(true);
    QQuickStyle::setStyle(QStringLiteral("Material"));

    engine_.addImportPath(QStringLiteral("qrc:/"));
    engine_.addImportPath(QmlDirectory());
    engine_.rootContext()->setContextProperty(QStringLiteral("appTheme"), &AppTheme::Instance());

    QQmlComponent component(&engine_, AdjustmentStackUrl());
    if (component.isError()) {
      errors_ = component.errors();
      return;
    }

    QVariantMap initial_properties;
    initial_properties.insert(QStringLiteral("editorSession"),
                              QVariant::fromValue(static_cast<QObject*>(session)));
    initial_properties.insert(QStringLiteral("controlsEnabled"), true);
    if (node_controller != nullptr) {
      initial_properties.insert(QStringLiteral("nodeController"),
                                QVariant::fromValue(static_cast<QObject*>(node_controller)));
    }
    root_.reset(
        qobject_cast<QQuickItem*>(component.createWithInitialProperties(initial_properties)));
    if (!root_) {
      errors_ = component.errors();
      return;
    }

    root_->setParentItem(window_.contentItem());
    window_.resize(500, 700);
    window_.show();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
  }

  auto root() const -> QQuickItem* { return root_.get(); }
  auto errors() const -> QString {
    QStringList text;
    for (const auto& error : errors_) {
      text.push_back(error.toString());
    }
    return text.join('\n');
  }

 private:
  QQmlEngine                  engine_;
  QQuickWindow                window_;
  std::unique_ptr<QQuickItem> root_;
  QList<QQmlError>            errors_;
};

/// The items under @p item, at any depth, whose objectName is @p name.
auto CountItemsNamed(QQuickItem* item, const QString& name) -> int {
  int count = 0;
  for (QQuickItem* child : item->childItems()) {
    count += (child->objectName() == name ? 1 : 0) + CountItemsNamed(child, name);
  }
  return count;
}

// #1588: both card areas show the rows of one model. The docked area at the top of the
// adjustment panel loads no plot of a card in the rail: a hidden copy would convert every scope
// snapshot a second time on the GUI thread.
TEST(EditorAdjustmentSnapshotQmlTest, DockedCardAreaLoadsOnlyThePlotsOfItsOwnCards) {
  QTemporaryDir settings_dir;
  ASSERT_TRUE(settings_dir.isValid());
  QCoreApplication::setOrganizationName(QStringLiteral("PuerhLabTest"));
  QCoreApplication::setApplicationName(QStringLiteral("EditorAdjustmentSnapshotQmlTest"));
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_dir.path());
  QSettings{}.clear();

  // The default layout: Navigator and Histogram, both in the rail.
  EditorInspectCardsModel      cards({QString::fromLatin1(EditorInspectCardsModel::kNavigatorType),
                                      QString::fromLatin1(EditorInspectCardsModel::kHistogramType)});
  SnapshotSession              session(QVariantMap{}, 0, &cards);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* docked = harness.root()->findChild<QQuickItem*>(QStringLiteral("editorDockedInspectCards"));
  ASSERT_NE(docked, nullptr);

  EXPECT_EQ(CountItemsNamed(docked, QStringLiteral("editorScopePlot")), 0);
  EXPECT_EQ(CountItemsNamed(docked, QStringLiteral("editorInspectNavigatorBody")), 0);

  ASSERT_TRUE(
      cards.moveCardTo(1, QString::fromLatin1(EditorInspectCardsModel::kDockAdjustments), 0));
  QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
  EXPECT_EQ(CountItemsNamed(docked, QStringLiteral("editorScopePlot")), 1);
  EXPECT_EQ(CountItemsNamed(docked, QStringLiteral("editorInspectNavigatorBody")), 0);
}

TEST(EditorAdjustmentSnapshotQmlTest, ExistingSnapshotIsAppliedOnFirstEditorBinding) {
  QVariantMap snapshot;
  snapshot.insert(QStringLiteral("exposure"), QVariantMap{{QStringLiteral("exposure"), -2.25}});
  snapshot.insert(QStringLiteral("contrast"), QVariantMap{{QStringLiteral("contrast"), 27.0}});
  SnapshotSession              session(std::move(snapshot), 0);
  AdjustmentSnapshotQmlHarness harness(&session);

  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* exposure = harness.root()->findChild<QObject*>(QStringLiteral("toneExposureModel"));
  auto* contrast = harness.root()->findChild<QObject*>(QStringLiteral("toneContrastModel"));
  ASSERT_NE(exposure, nullptr);
  ASSERT_NE(contrast, nullptr);

  EXPECT_DOUBLE_EQ(exposure->property("value").toDouble(), -2.25);
  EXPECT_DOUBLE_EQ(contrast->property("value").toDouble(), 27.0);
  EXPECT_EQ(session.submitCount(), 0);
}

TEST(EditorAdjustmentSnapshotQmlTest, QmlLoadFromTypedProjectionDoesNotSubmit) {
  altraw::EditorPanelProjection projection;
  projection.session_generation = 1;
  altraw::EditorPanelFieldPresentation exposure;
  exposure.field_key = "exposure";
  exposure.value     = altraw::EditorPanelScalarValue{"exposure", -1.5f};
  altraw::EditorPanelFieldPresentation saturation;
  saturation.field_key = "saturation";
  saturation.value     = altraw::EditorPanelScalarValue{"saturation", 1.4f};
  altraw::EditorPanelFieldPresentation lut;
  lut.field_key = "lut";
  lut.value     = altraw::EditorPanelLutValue{altraw::FileLutReference{"D:/luts/look.cube"}};
  projection.fields.push_back(std::move(exposure));
  projection.fields.push_back(std::move(saturation));
  projection.fields.push_back(std::move(lut));

  SnapshotSession              session(altraw::ui::PanelProjectionToVariantMap(projection), 1);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* tone_exposure = harness.root()->findChild<QObject*>(QStringLiteral("toneExposureModel"));
  auto* look_saturation =
      harness.root()->findChild<QObject*>(QStringLiteral("lookSaturationModel"));
  // The LUT field is read by the shared LUT target (LUT library plan L6A), not by the stack.
  auto* lut_panel =
      harness.root()->findChild<QObject*>(QStringLiteral("editorAdjustmentPanel_lut"));
  ASSERT_NE(tone_exposure, nullptr);
  ASSERT_NE(look_saturation, nullptr);
  ASSERT_NE(lut_panel, nullptr);
  EXPECT_DOUBLE_EQ(tone_exposure->property("value").toDouble(), -1.5);
  EXPECT_NEAR(look_saturation->property("value").toDouble(), 40.0, 1.0e-5);
  EXPECT_EQ(session.submitCount(), 0);
}

/// A snapshot with Clarity and Sharpen values of the DRT/Post finish and of the selected grade.
auto DetailSnapshot() -> QVariantMap {
  altraw::EditorPanelProjection projection;
  projection.session_generation = 1;
  const auto add = [&projection](const char* field_key, const char* model_key, float value) {
    altraw::EditorPanelFieldPresentation field;
    field.field_key = field_key;
    field.value     = altraw::EditorPanelScalarValue{model_key, value};
    projection.fields.push_back(std::move(field));
  };
  add("clarity", "clarity", 20.0f);
  add("sharpen_radius", "radius", 2.5f);
  add("grade_sharpen", "amount", -40.0f);
  add("grade_clarity_scale", "band_scale", 32.0f);
  return altraw::ui::PanelProjectionToVariantMap(projection);
}

TEST(EditorAdjustmentSnapshotQmlTest, DetailControlsLoadThePostFinishAndTheSelectedGradeWithoutSubmit) {
  SnapshotSession              session(DetailSnapshot(), 1);
  FakeNodeController           node(QStringLiteral("colorGrade"), QStringLiteral("Skin"));
  AdjustmentSnapshotQmlHarness harness(&session, &node);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* post_clarity = harness.root()->findChild<QObject*>(QStringLiteral("postClarityAmountModel"));
  auto* post_radius  = harness.root()->findChild<QObject*>(QStringLiteral("postSharpenRadiusModel"));
  auto* post_amount  = harness.root()->findChild<QObject*>(QStringLiteral("postSharpenAmountModel"));
  auto* grade_amount =
      harness.root()->findChild<QObject*>(QStringLiteral("gradeSharpenAmountModel"));
  auto* grade_scale = harness.root()->findChild<QObject*>(QStringLiteral("gradeClarityScaleModel"));
  auto* post_controls = harness.root()->findChild<QObject*>(QStringLiteral("postDetailControls"));
  auto* grade_controls =
      harness.root()->findChild<QObject*>(QStringLiteral("gradeDetailControls"));
  ASSERT_NE(post_clarity, nullptr);
  ASSERT_NE(post_radius, nullptr);
  ASSERT_NE(post_amount, nullptr);
  ASSERT_NE(grade_amount, nullptr);
  ASSERT_NE(grade_scale, nullptr);
  ASSERT_NE(post_controls, nullptr);
  ASSERT_NE(grade_controls, nullptr);

  // Each owner reads its own fields: `grade_sharpen` is not the Sharpen of the finish.
  EXPECT_DOUBLE_EQ(post_clarity->property("value").toDouble(), 20.0);
  EXPECT_DOUBLE_EQ(post_radius->property("value").toDouble(), 2.5);
  EXPECT_DOUBLE_EQ(post_amount->property("value").toDouble(), 0.0);
  EXPECT_DOUBLE_EQ(grade_amount->property("value").toDouble(), -40.0);
  EXPECT_DOUBLE_EQ(grade_scale->property("value").toDouble(), 32.0);
  // A value that the snapshot lacks shows its default.
  auto* grade_detail =
      harness.root()->findChild<QObject*>(QStringLiteral("gradeSharpenDetailModel"));
  auto* post_protection =
      harness.root()->findChild<QObject*>(QStringLiteral("postClarityEdgeProtectionModel"));
  ASSERT_NE(grade_detail, nullptr);
  ASSERT_NE(post_protection, nullptr);
  EXPECT_DOUBLE_EQ(grade_detail->property("value").toDouble(), 50.0);
  EXPECT_DOUBLE_EQ(post_protection->property("value").toDouble(), 60.0);
  // Only a grade sharpens with a negative amount.
  EXPECT_DOUBLE_EQ(post_amount->property("minimum").toDouble(), 0.0);
  EXPECT_DOUBLE_EQ(grade_amount->property("minimum").toDouble(), -100.0);
  EXPECT_EQ(post_controls->property("targetName").toString(), QStringLiteral("Whole Image"));
  EXPECT_EQ(grade_controls->property("targetName").toString(), QStringLiteral("Skin"));
  EXPECT_EQ(session.submitCount(), 0);
}

TEST(EditorAdjustmentSnapshotQmlTest, GradeDetailDragIsOneSettledWriteOfTheGradeField) {
  SnapshotSession              session(DetailSnapshot(), 1);
  FakeNodeController           node(QStringLiteral("colorGrade"), QStringLiteral("Skin"));
  AdjustmentSnapshotQmlHarness harness(&session, &node);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* radius = harness.root()->findChild<QObject*>(QStringLiteral("gradeSharpenRadiusModel"));
  ASSERT_NE(radius, nullptr);

  ASSERT_TRUE(QMetaObject::invokeMethod(radius, "beginDrag"));
  ASSERT_TRUE(QMetaObject::invokeMethod(radius, "updateDrag", Q_ARG(double, 4.0)));
  ASSERT_TRUE(QMetaObject::invokeMethod(radius, "updateDrag", Q_ARG(double, 6.0)));
  ASSERT_TRUE(QMetaObject::invokeMethod(radius, "finishDrag"));

  EXPECT_EQ(session.settledCount(), 1);
  EXPECT_EQ(session.lastScalarField(), QStringLiteral("grade_sharpen_radius"));
  EXPECT_FLOAT_EQ(session.lastScalarValue(), 6.0f);
  EXPECT_TRUE(session.lastSettled());
}

TEST(EditorAdjustmentSnapshotQmlTest, GradeDetailIsOffWithoutASelectedColorGrade) {
  // The snapshot still holds the values of the grade selected before.
  SnapshotSession              session(DetailSnapshot(), 1);
  FakeNodeController           node(QStringLiteral("drt"), QStringLiteral("Display Transform"));
  AdjustmentSnapshotQmlHarness harness(&session, &node);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* grade_amount =
      harness.root()->findChild<QObject*>(QStringLiteral("gradeSharpenAmountModel"));
  auto* grade_controls =
      harness.root()->findChild<QObject*>(QStringLiteral("gradeDetailControls"));
  auto* post_clarity = harness.root()->findChild<QObject*>(QStringLiteral("postClarityAmountModel"));
  ASSERT_NE(grade_amount, nullptr);
  ASSERT_NE(grade_controls, nullptr);
  ASSERT_NE(post_clarity, nullptr);

  EXPECT_FALSE(grade_amount->property("enabled").toBool());
  EXPECT_DOUBLE_EQ(grade_amount->property("value").toDouble(), 0.0);
  EXPECT_EQ(grade_controls->property("targetName").toString(), QStringLiteral("No Color Grade"));
  EXPECT_TRUE(post_clarity->property("enabled").toBool());
  EXPECT_DOUBLE_EQ(post_clarity->property("value").toDouble(), 20.0);

  node.Select(QStringLiteral("colorGrade"), QStringLiteral("Eyes"));
  QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  EXPECT_TRUE(grade_amount->property("enabled").toBool());
  EXPECT_DOUBLE_EQ(grade_amount->property("value").toDouble(), -40.0);
  EXPECT_EQ(grade_controls->property("targetName").toString(), QStringLiteral("Eyes"));
  EXPECT_EQ(session.submitCount(), 0);
}

TEST(EditorAdjustmentSnapshotQmlTest, ToneExposureAndContrastResetToZeroNotProductDefaultLook) {
  // The product Default document starts at +1.5 EV and +15 contrast, but the slider reset target
  // (double-click) is the neutral value 0 so user-created grades reset the same way.
  QVariantMap snapshot;
  snapshot.insert(QStringLiteral("exposure"), QVariantMap{{QStringLiteral("exposure"), 1.5}});
  snapshot.insert(QStringLiteral("contrast"), QVariantMap{{QStringLiteral("contrast"), 15.0}});
  SnapshotSession              session(std::move(snapshot), 0);
  AdjustmentSnapshotQmlHarness harness(&session);

  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* exposure = harness.root()->findChild<QObject*>(QStringLiteral("toneExposureModel"));
  auto* contrast = harness.root()->findChild<QObject*>(QStringLiteral("toneContrastModel"));
  ASSERT_NE(exposure, nullptr);
  ASSERT_NE(contrast, nullptr);
  EXPECT_DOUBLE_EQ(exposure->property("value").toDouble(), 1.5);
  EXPECT_DOUBLE_EQ(contrast->property("value").toDouble(), 15.0);
  EXPECT_DOUBLE_EQ(exposure->property("defaultValue").toDouble(), 0.0);
  EXPECT_DOUBLE_EQ(contrast->property("defaultValue").toDouble(), 0.0);

  ASSERT_TRUE(QMetaObject::invokeMethod(exposure, "reset"));
  EXPECT_DOUBLE_EQ(exposure->property("value").toDouble(), 0.0);
  EXPECT_EQ(session.lastScalarField(), QStringLiteral("exposure"));
  EXPECT_FLOAT_EQ(session.lastScalarValue(), 0.0f);
  EXPECT_TRUE(session.lastSettled());

  ASSERT_TRUE(QMetaObject::invokeMethod(contrast, "reset"));
  EXPECT_DOUBLE_EQ(contrast->property("value").toDouble(), 0.0);
  EXPECT_EQ(session.lastScalarField(), QStringLiteral("contrast"));
  EXPECT_FLOAT_EQ(session.lastScalarValue(), 0.0f);
  EXPECT_TRUE(session.lastSettled());
}

TEST(EditorAdjustmentSnapshotQmlTest, LookHlsLoadsCatalogUiValuesAndRanges) {
  // The Model stores lightness and chroma divided by the panel scale.
  // A stored HLS of the layout before EY4 with an adjustment: the panel keeps its centers.
  altraw::EditorPanelHlsValue hls;
  hls.hls_adj_table[2] = altraw::HlsVec3{12.0f, 0.02f, -0.04f};
  hls.bands = altraw::HlsPanelBands{altraw::HlsBandLayout::Uniform, altraw::kHlsUniformBandHues,
                                    altraw::kHlsUniformBandWidths};
  hls.bands.widths[2]  = 60.0f;
  hls.target_hls       = altraw::HlsVec3{90.0f, 0.5f, 0.5f};
  altraw::EditorPanelProjection projection;
  projection.session_generation = 1;
  altraw::EditorPanelFieldPresentation field;
  field.field_key = "hls";
  field.value     = hls;
  projection.fields.push_back(std::move(field));

  SnapshotSession              session(altraw::ui::PanelProjectionToVariantMap(projection), 1);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* model = harness.root()->findChild<QObject*>(QStringLiteral("lookHlsModel"));
  ASSERT_NE(model, nullptr);
  EXPECT_EQ(model->property("activeHueIndex").toInt(), 2);
  EXPECT_NEAR(model->property("hueShift").toDouble(), 12.0, 1.0e-4);
  EXPECT_NEAR(model->property("lightness").toDouble(), 20.0, 1.0e-4);
  EXPECT_NEAR(model->property("chroma").toDouble(), -40.0, 1.0e-4);
  EXPECT_NEAR(model->property("hueSmoothness").toDouble(), 60.0, 1.0e-4);
  EXPECT_FALSE(model->property("namedLayout").toBool());
  EXPECT_DOUBLE_EQ(model->property("targetHue").toDouble(), 90.0);
  EXPECT_EQ(session.submitCount(), 0);

  // The slider ranges come from the catalog in UI units.
  const auto range = [&](const char* object_name) -> std::pair<double, double> {
    auto* row = harness.root()->findChild<QObject*>(QString::fromLatin1(object_name));
    EXPECT_NE(row, nullptr) << object_name;
    return row != nullptr ? std::pair{row->property("from").toDouble(), row->property("to").toDouble()}
                          : std::pair{0.0, 0.0};
  };
  EXPECT_EQ(range("lookHlsHueShiftSlider"), (std::pair{-30.0, 30.0}));
  EXPECT_EQ(range("lookHlsLightnessSlider"), (std::pair{-100.0, 100.0}));
  EXPECT_EQ(range("lookHlsChromaSlider"), (std::pair{-100.0, 100.0}));
  EXPECT_EQ(range("lookHlsSmoothnessSlider"), (std::pair{1.0, 180.0}));
}

// #922: Shadows takes +150 and Highlights -150 past their +-100 soft limits; the rail shows the
// extra zone on that side only.
TEST(EditorAdjustmentSnapshotQmlTest, ToneShadowsAndHighlightsTakeTheExtendedValues) {
  SnapshotSession              session(QVariantMap{}, 1);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  struct Case {
    const char* slider;
    const char* field;
    double      typed;
    bool        extra_low;
    bool        extra_high;
  };
  for (const Case& c : {Case{"toneShadowsSlider", "shadows", 150.0, false, true},
                        Case{"toneHighlightsSlider", "highlights", -150.0, true, false}}) {
    auto* slider = harness.root()->findChild<QObject*>(QString::fromLatin1(c.slider));
    ASSERT_NE(slider, nullptr) << c.slider;
    EXPECT_DOUBLE_EQ(slider->property("softFrom").toDouble(), -100.0) << c.slider;
    EXPECT_DOUBLE_EQ(slider->property("softTo").toDouble(), 100.0) << c.slider;
    auto* rail = slider->findChild<QQuickItem*>(QStringLiteral("adjustmentSliderRail"));
    ASSERT_NE(rail, nullptr) << c.slider;
    // The extra zones are Repeater delegates: look them up in the item tree.
    const auto zone_visible = [rail](const char* name) {
      for (QQuickItem* child : rail->childItems()) {
        if (child->objectName() == QLatin1String(name)) return child->isVisible();
      }
      ADD_FAILURE() << "no " << name;
      return false;
    };
    EXPECT_EQ(zone_visible("adjustmentSliderExtraLow"), c.extra_low) << c.slider;
    EXPECT_EQ(zone_visible("adjustmentSliderExtraHigh"), c.extra_high) << c.slider;

    // A typed value: the field emits valueEntered with the value limited to [from, to].
    ASSERT_TRUE(QMetaObject::invokeMethod(slider, "valueEntered", Q_ARG(double, c.typed)));
    QCoreApplication::processEvents();
    EXPECT_EQ(session.lastScalarField(), QString::fromLatin1(c.field));
    EXPECT_FLOAT_EQ(session.lastScalarValue(), static_cast<float>(c.typed)) << c.slider;
    EXPECT_DOUBLE_EQ(slider->property("value").toDouble(), c.typed) << c.slider;
    EXPECT_TRUE(slider->property("beyondSoftRange").toBool()) << c.slider;
  }
}

// Every expanded card holds its whole content: the section body adds its insets to the height of
// the content column, so the last control (Tone Blacks, Selective Color Hue Smoothness) is not
// cut by the card below.
TEST(EditorAdjustmentSnapshotQmlTest, ExpandedCardsHoldTheirWholeContent) {
  SnapshotSession              session(QVariantMap{}, 1);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  const auto body_of = [](QQuickItem* item) -> QQuickItem* {
    for (QQuickItem* parent = item; parent != nullptr; parent = parent->parentItem()) {
      if (parent->objectName() == QLatin1String("collapsibleSectionBody")) {
        return parent;
      }
    }
    return nullptr;
  };
  for (const char* name : {"toneBlacksSlider", "lookHlsSmoothnessSlider"}) {
    auto* slider = harness.root()->findChild<QQuickItem*>(QString::fromLatin1(name));
    ASSERT_NE(slider, nullptr) << name;
    auto* body = body_of(slider);
    ASSERT_NE(body, nullptr) << name;
    const QPointF bottom = slider->mapToItem(body, QPointF(0, slider->height()));
    EXPECT_LE(bottom.y() + 4.0, body->height())
        << name << " ends at " << bottom.y() << " in a body of " << body->height();
  }

  int checked = 0;
  for (auto* body : harness.root()->findChildren<QQuickItem*>(
           QStringLiteral("collapsibleSectionBody"))) {
    auto* section = body->parentItem();
    while (section != nullptr && !section->property("foldProgress").isValid()) {
      section = section->parentItem();
    }
    if (section == nullptr || section->property("foldProgress").toReal() < 0.999) {
      continue;
    }
    auto* content = body->findChild<QQuickItem*>(QStringLiteral("collapsibleSectionBodyContent"));
    ASSERT_NE(content, nullptr);
    for (QQuickItem* column : content->childItems()) {
      // Cards of the panels that are not shown keep their layout, so they count too.
      if (column->height() <= 0.0) {
        continue;
      }
      const QPointF bottom = column->mapToItem(body, QPointF(0, column->height()));
      EXPECT_LE(bottom.y(), body->height() + 0.5) << section->objectName().toStdString();
      ++checked;
    }
  }
  EXPECT_GT(checked, 5);
}

// #922, EY4 (#1460): the Selective Color rails show the selected band. Each rail stop is the band
// color after the kernel adjustment for that slider value (EditorHlsModel rails): the center stop
// of a neutral band is its swatch color, Lightness runs dark to light, Chroma grey to full color.
// A new band selection recolors them.
TEST(EditorAdjustmentSnapshotQmlTest, LookHlsRailsFollowTheSelectedHue) {
  SnapshotSession              session(QVariantMap{}, 1);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* model = harness.root()->findChild<QObject*>(QStringLiteral("lookHlsModel"));
  ASSERT_NE(model, nullptr);

  const auto stop_color = [&](const char* slider_name, int stop) -> QColor {
    auto* slider = harness.root()->findChild<QObject*>(QString::fromLatin1(slider_name));
    EXPECT_NE(slider, nullptr) << slider_name;
    if (slider == nullptr) {
      return {};
    }
    QQmlExpression expression(qmlContext(slider), slider,
                              QStringLiteral("railGradient.stops[%1].color").arg(stop));
    const QVariant color = expression.evaluate();
    EXPECT_FALSE(expression.hasError()) << expression.error().toString().toStdString();
    return color.value<QColor>();
  };
  const auto expect_near = [](const QColor& actual, const QColor& expected, const char* what) {
    EXPECT_NEAR(actual.redF(), expected.redF(), 0.01) << what;
    EXPECT_NEAR(actual.greenF(), expected.greenF(), 0.01) << what;
    EXPECT_NEAR(actual.blueF(), expected.blueF(), 0.01) << what;
  };

  QColor previous_center;
  for (const int index : {2, 5}) {
    ASSERT_TRUE(QMetaObject::invokeMethod(model, "selectHueIndex", Q_ARG(int, index)));
    QCoreApplication::processEvents();
    const auto swatch = model->property("hueSwatches")
                            .toList()
                            .at(index)
                            .toMap()
                            .value(QStringLiteral("color"))
                            .value<QColor>();
    // Stop 4 of 9 is the slider value 0: the band color.
    expect_near(stop_color("lookHlsHueShiftSlider", 4), swatch, "hue shift center");
    expect_near(stop_color("lookHlsLightnessSlider", 4), swatch, "lightness center");
    expect_near(stop_color("lookHlsChromaSlider", 4), swatch, "chroma center");
    EXPECT_NE(stop_color("lookHlsHueShiftSlider", 0), stop_color("lookHlsHueShiftSlider", 8));
    EXPECT_LT(stop_color("lookHlsLightnessSlider", 0).lightnessF(),
              stop_color("lookHlsLightnessSlider", 8).lightnessF());
    EXPECT_LT(stop_color("lookHlsChromaSlider", 0).hslSaturationF(),
              stop_color("lookHlsChromaSlider", 8).hslSaturationF());
    EXPECT_NE(stop_color("lookHlsHueShiftSlider", 4), previous_center);
    previous_center = stop_color("lookHlsHueShiftSlider", 4);
  }
}

TEST(EditorAdjustmentSnapshotQmlTest, ToneCurveSectionLoadsFourCurvesAndMarksTheChangedChannels) {
  altraw::EditorPanelCurveValue curve;
  curve.points = {{0.0f, 0.0f}, {0.5f, 0.6f}, {1.0f, 1.0f}};
  curve.red    = {{0.0f, 0.1f}, {1.0f, 1.0f}};
  curve.green  = {{0.0f, 0.0f}, {1.0f, 1.0f}};
  curve.blue   = {{0.0f, 0.0f}, {0.3f, 0.2f}, {1.0f, 0.9f}};
  altraw::EditorPanelProjection projection;
  projection.session_generation = 1;
  altraw::EditorPanelFieldPresentation field;
  field.field_key = "curve";
  field.value     = curve;
  projection.fields.push_back(std::move(field));

  SnapshotSession              session(altraw::ui::PanelProjectionToVariantMap(projection), 1);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* model = harness.root()->findChild<QObject*>(QStringLiteral("toneCurveModel"));
  ASSERT_NE(model, nullptr);
  EXPECT_EQ(model->property("channel").toInt(), 0);
  EXPECT_EQ(model->property("pointCount").toInt(), 3);
  EXPECT_EQ(model->property("channelModified").toList(), (QVariantList{true, true, false, true}));
  EXPECT_EQ(model->property("blueLine").value<QList<QPointF>>().size(), 514);
  EXPECT_EQ(session.submitCount(), 0);

  // The channel selector marks the curves that are not the identity. The segments come from a
  // Repeater, whose items are not QObject children, so the search walks the item tree.
  auto* selector =
      harness.root()->findChild<QQuickItem*>(QStringLiteral("toneCurveChannelSelector"));
  ASSERT_NE(selector, nullptr);
  const auto find_item = [](QQuickItem* parent, const QString& name, auto& self) -> QQuickItem* {
    for (QQuickItem* child : parent->childItems()) {
      if (child->objectName() == name) {
        return child;
      }
      if (QQuickItem* found = self(child, name, self)) {
        return found;
      }
    }
    return nullptr;
  };
  const auto mark_visible = [&](const char* channel) {
    auto* mark = find_item(
        selector, QStringLiteral("toneCurveChannelMark_%1").arg(QString::fromLatin1(channel)),
        find_item);
    EXPECT_NE(mark, nullptr) << channel;
    return mark != nullptr && mark->isVisible();
  };
  EXPECT_TRUE(mark_visible("rgb"));
  EXPECT_TRUE(mark_visible("red"));
  EXPECT_FALSE(mark_visible("green"));
  EXPECT_TRUE(mark_visible("blue"));

  // The section shows the plot pane with the curve line of the selected channel.
  auto* curve_line = harness.root()->findChild<QObject*>(QStringLiteral("toneCurveLine"));
  ASSERT_NE(curve_line, nullptr);
  // 513 steps of x; the interior point of the RGB curve is at a step (x 0.5).
  EXPECT_EQ(curve_line->property("points").value<QList<QPointF>>().size(), 513);
  EXPECT_EQ(harness.root()->findChild<QObject*>(QStringLiteral("editorToneCurveItem")), nullptr);
}

TEST(EditorAdjustmentSnapshotQmlTest, ToneCurvePresetMenuNamesThePresetOfTheCurveAndAppliesOne) {
  // A document with the Cl. Digit RGB curve (the RAW import look) and a custom red
  // curve.
  const auto* cl_digital = altraw::FindToneCurvePreset("cl_digital");
  ASSERT_NE(cl_digital, nullptr);
  altraw::EditorPanelCurveValue curve;
  curve.points = cl_digital->PointList();
  curve.red    = {{0.0f, 0.1f}, {0.5f, 0.45f}, {1.0f, 1.0f}};
  curve.green  = altraw::IdentityCurvePoints();
  curve.blue   = altraw::IdentityCurvePoints();
  altraw::EditorPanelProjection projection;
  projection.session_generation = 1;
  altraw::EditorPanelFieldPresentation field;
  field.field_key = "curve";
  field.value     = curve;
  projection.fields.push_back(std::move(field));

  SnapshotSession              session(altraw::ui::PanelProjectionToVariantMap(projection), 1);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* model  = harness.root()->findChild<QObject*>(QStringLiteral("toneCurveModel"));
  auto* button = harness.root()->findChild<QObject*>(QStringLiteral("toneCurvePresetButton"));
  ASSERT_NE(model, nullptr);
  ASSERT_NE(button, nullptr);
  EXPECT_EQ(button->property("text").toString(), QStringLiteral("Cl. Digit"));

  model->setProperty("channel", 1);
  EXPECT_EQ(button->property("text").toString(), QStringLiteral("Custom"));

  // The menu item applies its preset to the selected curve: one settled write.
  auto* item = harness.root()->findChild<QObject*>(QStringLiteral("toneCurvePreset_kodak_2383"));
  ASSERT_NE(item, nullptr);
  EXPECT_FALSE(item->property("checked").toBool());
  ASSERT_TRUE(QMetaObject::invokeMethod(item, "triggered"));
  EXPECT_EQ(session.submitCount(), 1);
  EXPECT_EQ(button->property("text").toString(), QStringLiteral("Kodak 2383"));
  EXPECT_TRUE(item->property("checked").toBool());

  model->setProperty("channel", 0);
  EXPECT_EQ(button->property("text").toString(), QStringLiteral("Cl. Digit"));
  auto* film_item =
      harness.root()->findChild<QObject*>(QStringLiteral("toneCurvePreset_cl_digital"));
  ASSERT_NE(film_item, nullptr);
  EXPECT_TRUE(film_item->property("checked").toBool());
}

TEST(EditorAdjustmentSnapshotQmlTest, ToneCurveRightClickRemovesAnInteriorPointAndNoEndPoint) {
  altraw::EditorPanelCurveValue curve;
  curve.points = {{0.0f, 0.0f},  {0.2f, 0.15f}, {0.4f, 0.4f},
                  {0.6f, 0.65f}, {0.8f, 0.85f}, {1.0f, 1.0f}};
  curve.red    = altraw::IdentityCurvePoints();
  curve.green  = altraw::IdentityCurvePoints();
  curve.blue   = altraw::IdentityCurvePoints();
  altraw::EditorPanelProjection projection;
  projection.session_generation = 1;
  altraw::EditorPanelFieldPresentation field;
  field.field_key = "curve";
  field.value     = curve;
  projection.fields.push_back(std::move(field));

  SnapshotSession              session(altraw::ui::PanelProjectionToVariantMap(projection), 1);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* model = harness.root()->findChild<QObject*>(QStringLiteral("toneCurveModel"));
  auto* pane  = harness.root()->findChild<PlotPane*>(QStringLiteral("toneCurvePlotPane"));
  ASSERT_NE(model, nullptr);
  ASSERT_NE(pane, nullptr);
  QQuickWindow* window = pane->window();
  ASSERT_NE(window, nullptr);
  // The Tone Curve plot sits under the Tone sliders: a tall window shows it.
  window->resize(500, 1600);
  harness.root()->setSize(window->size());
  QCoreApplication::processEvents(QEventLoop::AllEvents, 100);

  const auto points       = [&] { return model->property("points").value<QList<QPointF>>(); };
  const auto point_count  = [&] { return model->property("pointCount").toInt(); };
  // The window point of a data position of the plot. The loaded points are float, so the clicks
  // go to the positions that the model holds.
  const auto window_point = [&](const QPointF& data) {
    const QPointF scene = pane->mapToScene(pane->mapFromData(data));
    EXPECT_TRUE(QRectF(QPointF(0, 0), window->size()).contains(scene)) << "plot outside window";
    return scene.toPoint();
  };
  const auto right_click = [&](const QPointF& data) {
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, window_point(data));
  };
  ASSERT_EQ(point_count(), 6);
  const QList<QPointF> loaded = points();

  // A right click on an interior point removes it with one settled write: one undo step.
  right_click(loaded[2]);
  EXPECT_EQ(points(), (QList<QPointF>{loaded[0], loaded[1], loaded[3], loaded[4], loaded[5]}));
  EXPECT_EQ(session.submitCount(), 1);
  EXPECT_TRUE(session.lastSettled());
  EXPECT_FALSE(model->property("dragActive").toBool());

  // On an end point, on the curve between points, and on the plot away from the curve, the
  // right click changes nothing and adds no point.
  right_click(loaded[0]);
  right_click(loaded[5]);
  double on_curve = 0.0;
  ASSERT_TRUE(QMetaObject::invokeMethod(model, "evaluate", Q_RETURN_ARG(double, on_curve),
                                        Q_ARG(int, 0), Q_ARG(double, 0.5)));
  right_click({0.5, on_curve});
  right_click({0.3, 0.8});
  EXPECT_EQ(points(), (QList<QPointF>{loaded[0], loaded[1], loaded[3], loaded[4], loaded[5]}));
  EXPECT_EQ(session.submitCount(), 1);

  // Two fast right clicks on a point remove that point only.
  QTest::mouseDClick(window, Qt::RightButton, Qt::NoModifier, window_point(loaded[3]));
  EXPECT_EQ(points(), (QList<QPointF>{loaded[0], loaded[1], loaded[4], loaded[5]}));
  EXPECT_EQ(session.submitCount(), 2);

  // The double click and the Delete key still remove a point.
  QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, window_point(loaded[1]));
  EXPECT_EQ(points(), (QList<QPointF>{loaded[0], loaded[4], loaded[5]}));
  EXPECT_EQ(session.submitCount(), 3);
  EXPECT_FALSE(model->property("dragActive").toBool());
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, window_point(loaded[4]));
  EXPECT_EQ(model->property("selectedIndex").toInt(), 1);
  QTest::keyClick(window, Qt::Key_Delete);
  EXPECT_EQ(points(), (QList<QPointF>{loaded[0], loaded[5]}));
  EXPECT_EQ(session.submitCount(), 4);
}

// Every text item under @p item, at any depth.
void CollectTextItems(QQuickItem* item, std::vector<QQuickItem*>& out) {
  for (QQuickItem* child : item->childItems()) {
    if (child->inherits("QQuickText") || child->inherits("QQuickTextInput")) {
      out.push_back(child);
    }
    CollectTextItems(child, out);
  }
}

TEST(EditorAdjustmentSnapshotQmlTest, ToneCurveSectionShowsAllTextInFullAtTheDefaultPanelWidth) {
  // Modified RGB and red curves show the modified dots. The selected end point at 1.0 has the
  // longest EV texts of the fields (+10.27 EV).
  altraw::EditorPanelCurveValue curve;
  curve.points = {{0.0f, 0.0f}, {0.06f, 0.03f}, {0.75f, 0.82f}, {1.0f, 1.0f}};
  curve.red    = {{0.0f, 0.1f}, {1.0f, 1.0f}};
  curve.green  = altraw::IdentityCurvePoints();
  curve.blue   = altraw::IdentityCurvePoints();
  altraw::EditorPanelProjection projection;
  projection.session_generation = 1;
  altraw::EditorPanelFieldPresentation field;
  field.field_key = "curve";
  field.value     = curve;
  projection.fields.push_back(std::move(field));

  SnapshotSession              session(altraw::ui::PanelProjectionToVariantMap(projection), 1);
  AdjustmentSnapshotQmlHarness harness(&session);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  const AppTheme& theme = AppTheme::Instance();
  auto*           model = harness.root()->findChild<QObject*>(QStringLiteral("toneCurveModel"));
  auto* section = harness.root()->findChild<QQuickItem*>(QStringLiteral("editorToneCurveGroup"));
  auto* pane    = harness.root()->findChild<PlotPane*>(QStringLiteral("toneCurvePlotPane"));
  auto* grid    = harness.root()->findChild<QObject*>(QStringLiteral("toneCurveGridLayer"));
  auto* selector =
      harness.root()->findChild<QQuickItem*>(QStringLiteral("toneCurveChannelSelector"));
  ASSERT_NE(model, nullptr);
  ASSERT_NE(section, nullptr);
  ASSERT_NE(pane, nullptr);
  ASSERT_NE(grid, nullptr);
  ASSERT_NE(selector, nullptr);
  QQuickWindow* window = pane->window();
  ASSERT_NE(window, nullptr);

  // The stack at the default editor panel width, tall enough to show the Tone Curve section.
  window->resize(theme.editorSidePanelWidth(), 1600);
  harness.root()->setSize(QSizeF(theme.editorSidePanelWidth(), 1600));
  model->setProperty("selectedIndex", 3);
  QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
  // The pointer over the plot shows the In and Out readout, here with long In and Out texts.
  const QPointF hover_point = pane->mapFromData({0.99, 0.05});
  QHoverEvent   hover(QEvent::HoverMove, hover_point, pane->mapToGlobal(hover_point), hover_point);
  QCoreApplication::sendEvent(pane, &hover);
  QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
  auto* readout = harness.root()->findChild<QQuickItem*>(QStringLiteral("toneCurvePointerReadout"));
  ASSERT_NE(readout, nullptr);
  ASSERT_TRUE(pane->property("pointerInside").toBool());
  EXPECT_TRUE(readout->isVisible());
  EXPECT_EQ(selector->property("titlePixelSize").toInt(), theme.fontSizeMicro());

  // No visible text of the section is elided or reaches past the clip of the section.
  const QRectF             section_rect(0.0, 0.0, section->width(), section->height());
  std::vector<QQuickItem*> texts;
  CollectTextItems(section, texts);
  int checked = 0;
  for (QQuickItem* text_item : texts) {
    const QString text = text_item->property("text").toString();
    if (!text_item->isVisible() || text.trimmed().isEmpty()) {
      continue;
    }
    ++checked;
    if (text_item->inherits("QQuickText")) {
      EXPECT_FALSE(text_item->property("truncated").toBool()) << text.toStdString();
    } else {
      EXPECT_LE(text_item->property("contentWidth").toReal(), text_item->width() + 0.5)
          << text.toStdString();
    }
    const QRectF content(0.0, 0.0, std::max(text_item->width(), text_item->implicitWidth()),
                         std::max(text_item->height(), text_item->implicitHeight()));
    const QRectF in_section = text_item->mapRectToItem(section, content);
    EXPECT_TRUE(section_rect.adjusted(-0.5, -0.5, 0.5, 0.5).contains(in_section))
        << text.toStdString() << " at " << in_section.x() << "," << in_section.y() << " "
        << in_section.width() << "x" << in_section.height() << " in section "
        << section_rect.width() << "x" << section_rect.height();
  }
  // The title, the channel titles, the preset name, the readout, and the two fields with their
  // labels and EV texts.
  EXPECT_GE(checked, 16);

  // The EV labels under the plot show in full at both ends of the X axis.
  const QFont font = grid->property("labelFont").value<QFont>();
  EXPECT_EQ(font.pixelSize(), theme.fontSizeMicro());
  const QFontMetricsF metrics(font);
  const QRectF        plot = pane->property("plotRect").toRectF();
  EXPECT_LE(plot.bottom() + grid->property("labelGap").toReal() + metrics.height(),
            pane->height() + 0.5);
  int labels = 0;
  for (const QVariant& tick : grid->property("xTicks").toList()) {
    const QVariantMap map   = tick.toMap();
    const QString     label = map.value(QStringLiteral("label")).toString();
    if (label.isEmpty()) {
      continue;
    }
    ++labels;
    const qreal x    = pane->mapFromData({map.value(QStringLiteral("value")).toDouble(), 0.0}).x();
    const qreal half = 0.5 * metrics.horizontalAdvance(label);
    EXPECT_GE(x - half, -0.5) << label.toStdString();
    EXPECT_LE(x + half, pane->width() + 0.5) << label.toStdString();
  }
  EXPECT_GE(labels, 8);
  EXPECT_TRUE(section_rect.contains(pane->mapRectToItem(section, pane->boundingRect())));
}

}  // namespace
}  // namespace altraw::ui::test

#include "editor_adjustment_snapshot_qml_test.moc"
