//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <QAccessible>
#include <QApplication>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QEventLoop>
#include <QKeyEvent>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRectF>
#include <QTest>
#include <QSettings>
#include <QTemporaryDir>
#include <QVariantMap>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <utility>
#include <variant>
#include <vector>

#include "ui/alcedo_main/album_backend/editor_adjustment_models.hpp"
#include "ui/alcedo_main/album_backend/editor_adjustment_submitter.hpp"
#include "ui/alcedo_main/album_backend/editor_behavior_preferences.hpp"
#include "ui/alcedo_main/app_theme.hpp"
#include "ui/edit_viewer/crop_geometry.hpp"

namespace alcedo::ui::test {
namespace {

class GeometrySession final : public QObject, public IEditorAdjustmentSubmitter {
  Q_OBJECT
  Q_PROPERTY(
      QVariantMap adjustmentSnapshot READ adjustmentSnapshot NOTIFY adjustmentSnapshotChanged)
  Q_PROPERTY(quint64 snapshotRevision READ snapshotRevision NOTIFY adjustmentSnapshotChanged)
  Q_PROPERTY(QString activeAdjustmentPanel READ activeAdjustmentPanel WRITE setActiveAdjustmentPanel
                 NOTIFY activeAdjustmentPanelChanged)
  Q_PROPERTY(bool canEdit READ canEdit NOTIFY canEditChanged)
  Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)

 public:
  struct Call {
    QString field_key;
    QString params;
    bool    settled = false;
    alcedo::EditorParameterWrite write = alcedo::EditorScalarWrite{};
  };

  explicit GeometrySession(QVariantMap snapshot = {}, quint64 revision = 0)
      : snapshot_(std::move(snapshot)), revision_(revision) {}

  [[nodiscard]] auto adjustmentSnapshot() const -> QVariantMap { return snapshot_; }
  void               present(QVariantMap snapshot) {
    snapshot_ = std::move(snapshot);
    ++revision_;
    emit adjustmentSnapshotChanged();
  }
  [[nodiscard]] auto lastError() const -> QString { return last_error_; }
  void               reportRenderError(QString message) {
    last_error_ = std::move(message);
    emit lastErrorChanged();
  }
  [[nodiscard]] auto snapshotRevision() const -> quint64 { return revision_; }

  void               publishProjection(QVariantMap projection) {
    snapshot_ = std::move(projection);
    ++revision_;
    emit adjustmentSnapshotChanged();
  }

  [[nodiscard]] auto activeAdjustmentPanel() const -> QString { return active_panel_; }
  void               setActiveAdjustmentPanel(const QString& panel) {
    if (active_panel_ == panel) {
      return;
    }
    active_panel_ = panel;
    actions.push_back(QStringLiteral("panel:") + panel);
    emit activeAdjustmentPanelChanged();
  }
  [[nodiscard]] auto canEdit() const -> bool override { return can_edit_; }

  auto submitWrite(QString fieldKey, alcedo::EditorParameterWrite write, bool settled)
      -> bool override {
    actions.push_back(QStringLiteral("submit:") + fieldKey);
    calls.push_back({fieldKey, QString(), settled, std::move(write)});
    return can_edit_;
  }

  Q_INVOKABLE bool submitPatch(QString fieldKey, QString paramsJson, bool settled) override {
    nlohmann::json parsed;
    try {
      parsed = paramsJson.isEmpty() ? nlohmann::json::object()
                                    : nlohmann::json::parse(paramsJson.toStdString());
    } catch (const std::exception&) {
      return false;
    }
    std::string error;
    auto        write = alcedo::ParseEditorParameterWrite(fieldKey.toStdString(), parsed, &error);
    if (!write.has_value()) {
      return false;
    }
    const auto ok = submitWrite(fieldKey, std::move(*write), settled);
    if (ok && !calls.empty()) {
      calls.back().params = std::move(paramsJson);
    }
    return ok;
  }

  std::vector<Call> calls;
  QStringList       actions;
  QStringList         geometry_commands;

  Q_INVOKABLE QString submitGeometryCommand(const QString& command) {
    geometry_commands.push_back(command);
    return {};
  }

 signals:
  void adjustmentSnapshotChanged();
  void activeAdjustmentPanelChanged();
  void canEditChanged();
  void lastErrorChanged();
  void geometryAdjustmentRejected(const QString& message);

 private:
  QVariantMap snapshot_;
  quint64     revision_     = 0;
  QString     active_panel_ = QStringLiteral("geometry");
  QString     last_error_;
  bool        can_edit_     = true;
};

// Stands in for EditorInteractionController: the source size comes from the
// presented frame, crop setters only show values, and pointer edits arrive as
// cropFrameEdited. clampCropRect uses the production constraint.
class FakeGeometryInteraction final : public QObject {
  Q_OBJECT
  Q_PROPERTY(QRectF cropRectNormalized READ cropRectNormalized WRITE setCropRectNormalized NOTIFY
                 cropChanged)
  Q_PROPERTY(float cropRotationDegrees READ cropRotationDegrees WRITE setCropRotationDegrees NOTIFY
                 cropChanged)
  Q_PROPERTY(int sourceImageWidth READ sourceImageWidth NOTIFY imageGeometryChanged)
  Q_PROPERTY(int sourceImageHeight READ sourceImageHeight NOTIFY imageGeometryChanged)

 public:
  [[nodiscard]] auto cropRectNormalized() const -> QRectF { return crop_rect_; }
  [[nodiscard]] auto cropRotationDegrees() const -> float { return rotation_degrees_; }
  [[nodiscard]] auto sourceImageWidth() const -> int { return source_width_; }
  [[nodiscard]] auto sourceImageHeight() const -> int { return source_height_; }
  [[nodiscard]] auto cropToolEnabled() const -> bool { return crop_tool_enabled_; }
  [[nodiscard]] auto cropOverlayVisible() const -> bool { return crop_overlay_visible_; }
  [[nodiscard]] auto aspectLocked() const -> bool { return aspect_locked_; }
  [[nodiscard]] auto aspectRatio() const -> float { return aspect_ratio_; }

  void               presentSource(int width, int height) {
    source_width_  = width;
    source_height_ = height;
    emit imageGeometryChanged();
  }
  Q_INVOKABLE void setCropToolEnabled(bool enabled) { crop_tool_enabled_ = enabled; }
  Q_INVOKABLE void setCropOverlayVisible(bool visible) { crop_overlay_visible_ = visible; }
  Q_INVOKABLE void setCropAspectLock(bool enabled, float aspectRatio) {
    aspect_locked_ = enabled;
    aspect_ratio_  = aspectRatio;
    emit cropChanged();
  }
  Q_INVOKABLE void setCropRectNormalized(const QRectF& rect) {
    crop_rect_ = rect;
    emit cropChanged();
  }
  Q_INVOKABLE void setCropRotationDegrees(float degrees) {
    rotation_degrees_ = degrees;
    emit cropChanged();
  }
  Q_INVOKABLE QRectF clampCropRect(const QRectF& rect, float degrees) const {
    if (source_width_ <= 0 || source_height_ <= 0) {
      return rect.normalized();
    }
    return CropGeometry::ClampCrop(rect, degrees,
                                   Extent2D{static_cast<std::uint32_t>(source_width_),
                                            static_cast<std::uint32_t>(source_height_)});
  }
  void editCropFrame(const QRectF& rect, float degrees, bool isFinal) {
    crop_rect_        = rect;
    rotation_degrees_ = degrees;
    emit cropChanged();
    emit cropFrameEdited(rect, degrees, isFinal);
  }

 signals:
  void cropChanged();
  void imageGeometryChanged();
  void cropFrameEdited(const QRectF& rect, float degrees, bool isFinal);

 private:
  QRectF crop_rect_{0.0, 0.0, 1.0, 1.0};
  float  rotation_degrees_     = 0.0F;
  float  aspect_ratio_         = 1.0F;
  bool   aspect_locked_        = false;
  bool   crop_tool_enabled_    = false;
  bool   crop_overlay_visible_ = false;
  int    source_width_         = 6000;
  int    source_height_        = 4000;
};

auto QmlDirectory() -> QString {
  return QString::fromStdString(
      (std::filesystem::path(ALCEDO_TEST_SRC_DIR) / "ui" / "alcedo_main" / "qml").string());
}

auto AdjustmentStackUrl() -> QUrl {
  return QUrl::fromLocalFile(QmlDirectory() + QStringLiteral("/EditorAdjustmentStack.qml"));
}

// The crop_rotate projection EditorPanelPresentation publishes.
auto MakeSnapshot(const QString& preset, double x, double y, double width, double height,
                  double angle, double aspect_width = 16.0, double aspect_height = 9.0,
                  const QString& orientation = QStringLiteral("identity"))
    -> QVariantMap {
  QVariantMap cropRect;
  cropRect.insert(QStringLiteral("x"), x);
  cropRect.insert(QStringLiteral("y"), y);
  cropRect.insert(QStringLiteral("w"), width);
  cropRect.insert(QStringLiteral("h"), height);

  QVariantMap aspect;
  aspect.insert(QStringLiteral("width"), aspect_width);
  aspect.insert(QStringLiteral("height"), aspect_height);

  QVariantMap crop;
  crop.insert(QStringLiteral("crop_rect"), cropRect);
  crop.insert(QStringLiteral("angle_degrees"), angle);
  crop.insert(QStringLiteral("orientation"), orientation);
  crop.insert(QStringLiteral("aspect_ratio_preset"), preset);
  crop.insert(QStringLiteral("aspect_ratio"), aspect);
  QVariantMap cropWrapper;
  cropWrapper.insert(QStringLiteral("crop_rotate"), crop);

  QVariantMap snapshot;
  snapshot.insert(QStringLiteral("crop_rotate"), cropWrapper);
  return snapshot;
}

/// Put the transform fields in the same nested map as the production projection.
auto WithTransform(QVariantMap snapshot, const QVariantMap& values) -> QVariantMap {
  snapshot.insert(QStringLiteral("geometry_transform"),
                  QVariantMap{{QStringLiteral("geometry_transform"), values}});
  return snapshot;
}

auto FindVisualItem(QQuickItem* item, const QString& name) -> QQuickItem* {
  if (!item || item->objectName() == name) return item;
  for (auto* child : item->childItems()) {
    if (auto* match = FindVisualItem(child, name)) return match;
  }
  return nullptr;
}

class AdjustmentStackHarness {
 public:
  AdjustmentStackHarness(GeometrySession* session, FakeGeometryInteraction* interaction,
                         int width = 400, int height = 700,
                         EditorBehaviorPreferences* preferences = nullptr) {
    static bool registered = false;
    if (!registered) {
      RegisterEditorAdjustmentQmlTypes();
      registered = true;
    }
    AppTheme::RegisterFonts();
    AppTheme::Instance().setReduceMotion(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    engine_.addImportPath(QStringLiteral("qrc:/"));
    engine_.addImportPath(QmlDirectory());
    engine_.rootContext()->setContextProperty(QStringLiteral("appTheme"), &AppTheme::Instance());

    QQmlComponent component(&engine_, AdjustmentStackUrl());
    if (component.isError()) {
      errors_ = component.errors();
      return;
    }

    QVariantMap initialProperties;
    initialProperties.insert(QStringLiteral("editorSession"),
                             QVariant::fromValue(static_cast<QObject*>(session)));
    initialProperties.insert(QStringLiteral("interaction"),
                             QVariant::fromValue(static_cast<QObject*>(interaction)));
    initialProperties.insert(QStringLiteral("controlsEnabled"), true);
    initialProperties.insert(QStringLiteral("editorBehavior"),
                             QVariant::fromValue(static_cast<QObject*>(preferences)));
    root_.reset(
        qobject_cast<QQuickItem*>(component.createWithInitialProperties(initialProperties)));
    if (!root_) {
      errors_ = component.errors();
      return;
    }
    root_->setWidth(width);
    root_->setHeight(height);
    root_->setParentItem(window_.contentItem());
    window_.resize(width, height);
    window_.show();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
  }

  [[nodiscard]] auto root() const -> QQuickItem* { return root_.get(); }
  [[nodiscard]] auto window() -> QQuickWindow* { return &window_; }
  [[nodiscard]] auto findVisual(const QString& name) const -> QQuickItem* {
    return FindVisualItem(root_.get(), name);
  }
  /// Resize the window and the adjustment stack to the same height.
  void SetHeight(int height) {
    root_->setHeight(height);
    window_.setHeight(height);
  }
  [[nodiscard]] auto errors() const -> QString {
    QStringList text;
    for (const auto& error : errors_) {
      text.push_back(error.toString());
    }
    return text.join('\n');
  }

  template <typename T>
  T* findObject(const QString& objectName) const {
    return root_ ? root_->findChild<T*>(objectName) : nullptr;
  }

 private:
  QQmlEngine                  engine_;
  QQuickWindow                window_;
  std::unique_ptr<QQuickItem> root_;
  QList<QQmlError>            errors_;
};

// The typed geometry write every submit carries (panel models submit typed
// writes; overlay edits submit JSON that the session parses to the same type).
auto GeometryOf(const GeometrySession::Call& call) -> alcedo::ImageGeometryUpdate {
  const auto* geometry = std::get_if<alcedo::ImageGeometryUpdate>(&call.write);
  EXPECT_NE(geometry, nullptr);
  return geometry != nullptr ? *geometry : alcedo::ImageGeometryUpdate{};
}

auto RectOf(const GeometrySession::Call& call) -> QRectF {
  const auto geometry = GeometryOf(call);
  EXPECT_TRUE(geometry.crop_rect.has_value());
  const auto rect = geometry.crop_rect.value_or(NormalizedRect{});
  return QRectF(rect.x, rect.y, rect.w, rect.h);
}

auto AngleOf(const GeometrySession::Call& call) -> double {
  return GeometryOf(call).rotation_degrees.value_or(0.0F);
}

auto PresetOf(const GeometrySession::Call& call) -> QString {
  return QString::fromStdString(GeometryOf(call).aspect_preset.value_or(std::string()));
}

/// Return the model index for a preset identifier, or -1 when it is absent.
auto FindPresetIndex(const QObject& model, const QString& id) -> int {
  const auto entries = model.property("entries").toList();
  for (int index = 0; index < entries.size(); ++index) {
    if (entries.at(index).toMap().value(QStringLiteral("value")).toString() == id) {
      return index;
    }
  }
  return -1;
}

}  // namespace

TEST(EditorGeometryPanelQmlTest, GeometryPanelExposesTypedModelsAndEnablesOverlay) {
  GeometrySession         session;
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);

  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  ASSERT_NE(harness.findObject<QObject>(QStringLiteral("editorAdjustmentPanel_geometry")), nullptr);
  ASSERT_NE(harness.findObject<QObject>(QStringLiteral("geometryAspectModel")), nullptr);
  ASSERT_NE(harness.findObject<QObject>(QStringLiteral("geometryRotationModel")), nullptr);
  EXPECT_EQ(harness.findObject<QObject>(QStringLiteral("geometryLensEnabledModel")), nullptr);
  EXPECT_EQ(harness.findObject<QObject>(QStringLiteral("editorAdjustmentGroupShell_geometry_lens")),
            nullptr);
  EXPECT_TRUE(interaction.cropToolEnabled());
  EXPECT_TRUE(interaction.cropOverlayVisible());
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, SnapshotProjectsCropAndSourceSizeComesFromThePresentedFrame) {
  GeometrySession session(MakeSnapshot(QStringLiteral("ratio_16_9"), 0.1, 0.2, 0.7, 0.6, 12.5), 4);
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* geometryPanel =
      harness.findObject<QObject>(QStringLiteral("editorAdjustmentPanel_geometry"));
  auto* xModel   = harness.findObject<QObject>(QStringLiteral("geometryCropXModel"));
  auto* wModel   = harness.findObject<QObject>(QStringLiteral("geometryCropWidthModel"));
  auto* rotation = harness.findObject<QObject>(QStringLiteral("geometryRotationModel"));
  auto* aspect   = harness.findObject<QObject>(QStringLiteral("geometryAspectModel"));
  ASSERT_NE(geometryPanel, nullptr);
  ASSERT_NE(xModel, nullptr);
  ASSERT_NE(wModel, nullptr);
  ASSERT_NE(rotation, nullptr);
  ASSERT_NE(aspect, nullptr);

  EXPECT_NEAR(xModel->property("value").toDouble(), 0.1, 1e-6);
  EXPECT_NEAR(wModel->property("value").toDouble(), 0.7, 1e-6);
  EXPECT_DOUBLE_EQ(rotation->property("value").toDouble(), 12.5);
  EXPECT_EQ(aspect->property("currentValue").toString(), QStringLiteral("ratio_16_9"));
  EXPECT_EQ(geometryPanel->property("sourceImageWidth").toInt(), 6000);
  EXPECT_EQ(geometryPanel->property("sourceImageHeight").toInt(), 4000);
  EXPECT_NEAR(interaction.cropRectNormalized().x(), 0.1, 1e-6);
  EXPECT_NEAR(interaction.cropRotationDegrees(), 12.5f, 1e-5f);
  EXPECT_TRUE(interaction.aspectLocked());
  EXPECT_NEAR(interaction.aspectRatio(), 16.0 / 9.0, 1e-4);

  // Another image's frame changes the source size; the snapshot never carries it.
  interaction.presentSource(3000, 4500);
  EXPECT_EQ(geometryPanel->property("sourceImageWidth").toInt(), 3000);
  EXPECT_EQ(geometryPanel->property("sourceImageHeight").toInt(), 4500);
  // Showing a snapshot is not an edit.
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, SavedPresetSelectionSurvivesLabelAndOrderChanges) {
  const auto              preset_id = QStringLiteral("ratio_1_5_1_native_vistavision");
  GeometrySession         session(MakeSnapshot(preset_id, 0.1, 0.15, 0.6, 0.6, 0.0, 1.5, 1.0), 4);
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* aspect  = harness.findObject<QObject>(QStringLiteral("geometryAspectModel"));
  auto* wrapper = harness.findObject<QObject>(QStringLiteral("geometryAspectCombo"));
  ASSERT_NE(aspect, nullptr);
  ASSERT_NE(wrapper, nullptr);
  const auto* combo = wrapper->findChild<QObject*>(QStringLiteral("geometryAspectControl"));
  ASSERT_NE(combo, nullptr);
  EXPECT_EQ(aspect->property("currentValue").toString(), preset_id);
  EXPECT_EQ(combo->property("currentIndex").toInt(), 4);
  EXPECT_EQ(combo->property("currentText").toString(), QStringLiteral("3:2"));
  const QRectF frame = interaction.cropRectNormalized();
  EXPECT_NEAR(frame.x(), 0.1, 1e-6);
  EXPECT_NEAR(frame.y(), 0.15, 1e-6);
  EXPECT_NEAR(frame.width(), 0.6, 1e-6);
  EXPECT_NEAR(frame.height(), 0.6, 1e-6);
  EXPECT_TRUE(interaction.aspectLocked());
  EXPECT_FLOAT_EQ(interaction.aspectRatio(), 1.5f);
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, AspectPopupShowsAllRowsWhenTheyFitAndScrollsInShortWindow) {
  GeometrySession         session;
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* wrapper = harness.findObject<QObject>(QStringLiteral("geometryAspectCombo"));
  ASSERT_NE(wrapper, nullptr);
  auto* combo = wrapper->findChild<QObject*>(QStringLiteral("geometryAspectControl"));
  ASSERT_NE(combo, nullptr);
  auto* popup = combo->property("popup").value<QObject*>();
  ASSERT_NE(popup, nullptr);
  auto* list = popup->property("contentItem").value<QQuickItem*>();
  ASSERT_NE(list, nullptr);
  ASSERT_TRUE(QMetaObject::invokeMethod(popup, "open"));
  ASSERT_TRUE(QTest::qWaitFor([&] {
    return popup->property("opened").toBool() && list->property("contentHeight").toReal() > 240.0;
  }));
  EXPECT_EQ(list->property("count").toInt(), combo->property("count").toInt());
  EXPECT_GE(list->height() + 1.0, list->property("contentHeight").toReal());

  constexpr int kShortWindowHeight = 260;
  harness.SetHeight(kShortWindowHeight);
  ASSERT_TRUE(QTest::qWaitFor([&] {
    return list->height() > 0.0 && list->height() < list->property("contentHeight").toReal();
  }));
  const QRectF viewport = list->mapRectToScene(list->boundingRect());
  EXPECT_GE(viewport.top(), 0.0);
  EXPECT_LE(viewport.bottom(), kShortWindowHeight);
  EXPECT_GE(viewport.height() + 2.0 + 2.0 * AppTheme::Instance().spaceSm(), kShortWindowHeight);
  ASSERT_TRUE(QMetaObject::invokeMethod(list, "positionViewAtEnd"));
  EXPECT_TRUE(QTest::qWaitFor([&] { return list->property("atYEnd").toBool(); }));
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, SliderDragSubmitsInteractivePatchesThenOneSettledPatch) {
  GeometrySession         session(MakeSnapshot(QStringLiteral("free"), 0.0, 0.0, 1.0, 1.0, 0.0));
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* widthModel = harness.findObject<QObject>(QStringLiteral("geometryCropWidthModel"));
  ASSERT_NE(widthModel, nullptr);
  ASSERT_TRUE(QMetaObject::invokeMethod(widthModel, "beginDrag"));
  ASSERT_TRUE(QMetaObject::invokeMethod(widthModel, "updateDrag", Q_ARG(double, 0.6)));
  ASSERT_TRUE(QMetaObject::invokeMethod(widthModel, "updateDrag", Q_ARG(double, 0.5)));
  ASSERT_TRUE(QMetaObject::invokeMethod(widthModel, "finishDrag"));

  ASSERT_EQ(session.calls.size(), 3u);
  EXPECT_FALSE(session.calls[0].settled);
  EXPECT_FALSE(session.calls[1].settled);
  EXPECT_TRUE(session.calls[2].settled);
  for (const auto& call : session.calls) {
    EXPECT_EQ(call.field_key, QStringLiteral("crop_rotate"));
    EXPECT_TRUE(GeometryOf(call).crop_rect.has_value());
  }
  EXPECT_NEAR(RectOf(session.calls.back()).width(), 0.5, 1e-6);
  const auto* geometry = std::get_if<alcedo::ImageGeometryUpdate>(&session.calls.back().write);
  ASSERT_NE(geometry, nullptr);
  ASSERT_TRUE(geometry->crop_rect.has_value());
  EXPECT_NEAR(geometry->crop_rect->w, 0.5f, 1e-5f);
  ASSERT_TRUE(geometry->aspect_preset.has_value());
  EXPECT_EQ(*geometry->aspect_preset, "free");
  // The overlay shows the value being edited.
  EXPECT_NEAR(interaction.cropRectNormalized().width(), 0.5, 1e-6);
}

TEST(EditorGeometryPanelQmlTest, InvalidGuidePreferenceRequiresExplicitReset) {
  QTemporaryDir settings_dir;
  ASSERT_TRUE(settings_dir.isValid());
  QCoreApplication::setOrganizationName(QStringLiteral("AlcedoTests"));
  QCoreApplication::setApplicationName(QStringLiteral("EditorGeometryPanelQmlTest"));
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_dir.path());
  QSettings{}.setValue(EditorBehaviorPreferences::kCropGuideSettingsKey,
                       QVariantMap{{"spiralOrientation", 4}});
  EditorBehaviorPreferences preferences;
  GeometrySession           session;
  FakeGeometryInteraction   interaction;
  AdjustmentStackHarness    harness(&session, &interaction, 400, 700, &preferences);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* selector    = harness.findObject<QQuickItem>(QStringLiteral("cropGuideSelector"));
  auto* visibility  = harness.findObject<QQuickItem>(QStringLiteral("cropGuideVisibilitySelector"));
  auto* error       = harness.findObject<QQuickItem>(QStringLiteral("cropGuidePreferenceError"));
  auto* reset       = harness.findObject<QQuickItem>(QStringLiteral("cropGuideResetButton"));
  auto* orientation = harness.findObject<QQuickItem>(QStringLiteral("cropGuideOrientationButton"));
  ASSERT_TRUE(selector && visibility && error && reset && orientation);
  EXPECT_FALSE(selector->isVisible());
  EXPECT_FALSE(visibility->isVisible());
  EXPECT_TRUE(error->isVisible());
  EXPECT_TRUE(reset->isVisible());
  ASSERT_TRUE(QMetaObject::invokeMethod(reset, "clicked"));
  EXPECT_FALSE(error->isVisible());
  EXPECT_FALSE(reset->isVisible());
  EXPECT_TRUE(selector->isVisible());
  EXPECT_TRUE(visibility->isVisible());
  EXPECT_EQ(selector->property("currentText").toString(), QStringLiteral("Thirds"));
  EXPECT_EQ(visibility->property("currentText").toString(), QStringLiteral("Always"));
  EXPECT_FALSE(orientation->isEnabled());
  const QStringList labels{QStringLiteral("None"), QStringLiteral("Thirds"),
                           QStringLiteral("Fifths"), QStringLiteral("Grid"),
                           QStringLiteral("Golden Ratio"), QStringLiteral("Center"),
                           QStringLiteral("Diagonal"), QStringLiteral("Gold Spiral")};
  ASSERT_EQ(selector->property("count").toInt(), labels.size());
  for (int row = 0; row < labels.size(); ++row) {
    QString label;
    ASSERT_TRUE(QMetaObject::invokeMethod(selector, "textAt", Q_RETURN_ARG(QString, label),
                                          Q_ARG(int, row)));
    EXPECT_EQ(label, labels.at(row));
  }
  const int spiral_row = static_cast<int>(labels.size() - 1);
  ASSERT_TRUE(QMetaObject::invokeMethod(selector, "activated", Q_ARG(int, spiral_row)));
  EXPECT_EQ(selector->property("currentText").toString(), QStringLiteral("Gold Spiral"));
  EXPECT_TRUE(orientation->isEnabled());
  ASSERT_TRUE(QMetaObject::invokeMethod(orientation, "clicked"));
  EXPECT_EQ(preferences.cropGuideOrientation(), 1);
  ASSERT_TRUE(QMetaObject::invokeMethod(visibility, "activated",
                                        Q_ARG(int, static_cast<int>(CropGuideVisibility::Never))));
  EXPECT_EQ(visibility->property("currentText").toString(), QStringLiteral("Never"));
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, SliderInputStaysActiveThroughKeyboardCommit) {
  GeometrySession         session;
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* rotation =
      harness.findObject<EditorAdjustmentValueModel>(QStringLiteral("geometryRotationModel"));
  ASSERT_NE(rotation, nullptr);
  EXPECT_FALSE(harness.root()->property("cropPanelInputActive").toBool());
  rotation->beginDrag();
  EXPECT_TRUE(harness.root()->property("cropPanelInputActive").toBool());
  rotation->finishDrag();
  EXPECT_FALSE(harness.root()->property("cropPanelInputActive").toBool());
  rotation->setDebounceIntervalMs(0);
  rotation->editValue(10.0);
  EXPECT_TRUE(harness.root()->property("cropPanelInputActive").toBool());
  QCoreApplication::processEvents();
  EXPECT_FALSE(harness.root()->property("cropPanelInputActive").toBool());
  ASSERT_EQ(session.calls.size(), 2u);
  EXPECT_TRUE(session.calls.back().settled);
}

TEST(EditorGeometryPanelQmlTest, OverlayDragSubmitsInteractivePatchesThenOneSettledPatch) {
  GeometrySession         session;
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* geometryPanel =
      harness.findObject<QObject>(QStringLiteral("editorAdjustmentPanel_geometry"));
  ASSERT_NE(geometryPanel, nullptr);
  interaction.editCropFrame(QRectF(0.2, 0.1, 0.4, 0.5), 3.0F, false);
  EXPECT_TRUE(geometryPanel->property("overlayInputActive").toBool());
  interaction.editCropFrame(QRectF(0.3, 0.15, 0.5, 0.7), 5.0F, true);
  EXPECT_FALSE(geometryPanel->property("overlayInputActive").toBool());

  ASSERT_EQ(session.calls.size(), 2u);
  EXPECT_FALSE(session.calls[0].settled);
  EXPECT_TRUE(session.calls[1].settled);
  EXPECT_NEAR(RectOf(session.calls[1]).x(), 0.3, 1e-6);
  EXPECT_NEAR(AngleOf(session.calls[1]), 5.0, 1e-6);
  auto* xModel        = harness.findObject<QObject>(QStringLiteral("geometryCropXModel"));
  auto* rotationModel = harness.findObject<QObject>(QStringLiteral("geometryRotationModel"));
  ASSERT_NE(xModel, nullptr);
  ASSERT_NE(rotationModel, nullptr);
  EXPECT_DOUBLE_EQ(xModel->property("value").toDouble(), 0.3);
  EXPECT_NEAR(rotationModel->property("value").toDouble(), 5.0, 1e-6);
}

TEST(EditorGeometryPanelQmlTest, RotationSliderShrinksTheCropToStayInsideTheSource) {
  GeometrySession         session(MakeSnapshot(QStringLiteral("free"), 0.0, 0.0, 1.0, 1.0, 0.0));
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* rotationModel = harness.findObject<QObject>(QStringLiteral("geometryRotationModel"));
  ASSERT_NE(rotationModel, nullptr);
  ASSERT_TRUE(QMetaObject::invokeMethod(rotationModel, "beginDrag"));
  ASSERT_TRUE(QMetaObject::invokeMethod(rotationModel, "updateDrag", Q_ARG(double, 10.0)));
  ASSERT_TRUE(QMetaObject::invokeMethod(rotationModel, "finishDrag"));

  ASSERT_EQ(session.calls.size(), 2u);
  const QRectF rect = RectOf(session.calls.back());
  EXPECT_LT(rect.width(), 1.0);
  EXPECT_NEAR(rect.center().x(), 0.5, 1e-5);
  EXPECT_NEAR(rect.center().y(), 0.5, 1e-5);
  EXPECT_NEAR(AngleOf(session.calls.back()), 10.0, 1e-6);
  const QRectF expected = interaction.clampCropRect(QRectF(0.0, 0.0, 1.0, 1.0), 10.0F);
  EXPECT_NEAR(rect.width(), expected.width(), 1e-5);
  EXPECT_NEAR(rect.height(), expected.height(), 1e-5);
}

TEST(EditorGeometryPanelQmlTest, RotationLimitsNewEditsAndRestoresOlderAngles) {
  GeometrySession         session(MakeSnapshot(QStringLiteral("free"), 0.2, 0.2, 0.6, 0.6, 60.0));
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* rotation = harness.findObject<QObject>(QStringLiteral("geometryRotationModel"));
  ASSERT_NE(rotation, nullptr);
  EXPECT_DOUBLE_EQ(rotation->property("minimum").toDouble(), -45.0);
  EXPECT_DOUBLE_EQ(rotation->property("maximum").toDouble(), 45.0);
  EXPECT_DOUBLE_EQ(rotation->property("value").toDouble(), 60.0);
  EXPECT_FLOAT_EQ(interaction.cropRotationDegrees(), 60.0f);
  EXPECT_TRUE(session.calls.empty());

  ASSERT_TRUE(QMetaObject::invokeMethod(rotation, "beginDrag"));
  ASSERT_TRUE(QMetaObject::invokeMethod(rotation, "updateDrag", Q_ARG(double, -70.0)));
  ASSERT_TRUE(QMetaObject::invokeMethod(rotation, "finishDrag"));
  ASSERT_EQ(session.calls.size(), 2u);
  EXPECT_NEAR(AngleOf(session.calls.front()), -45.0, 1e-6);
  EXPECT_NEAR(AngleOf(session.calls.back()), -45.0, 1e-6);
}

TEST(EditorGeometryPanelQmlTest, SelectingAspectPresetSubmitsOneSettledCropOfThatShape) {
  GeometrySession         session(MakeSnapshot(QStringLiteral("free"), 0.0, 0.0, 1.0, 1.0, 0.0));
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* aspect = harness.findObject<QObject>(QStringLiteral("geometryAspectModel"));
  ASSERT_NE(aspect, nullptr);
  const int index = FindPresetIndex(*aspect, QStringLiteral("ratio_16_9"));
  ASSERT_GE(index, 0);
  ASSERT_TRUE(QMetaObject::invokeMethod(aspect, "selectIndex", Q_ARG(int, index)));

  ASSERT_EQ(session.calls.size(), 1u);
  EXPECT_TRUE(session.calls.back().settled);
  EXPECT_EQ(PresetOf(session.calls.back()), QStringLiteral("ratio_16_9"));
  const QRectF rect = RectOf(session.calls.back());
  EXPECT_NEAR((rect.width() * 6000.0) / (rect.height() * 4000.0), 16.0 / 9.0, 1e-4);
  EXPECT_NEAR(rect.center().x(), 0.5, 1e-4);
  EXPECT_TRUE(interaction.aspectLocked());
}

TEST(EditorGeometryPanelQmlTest, SelectingLandscapePresetOrientsCropForPortraitImage) {
  GeometrySession         session(MakeSnapshot(QStringLiteral("free"), 0.0, 0.0, 1.0, 1.0, 0.0));
  FakeGeometryInteraction interaction;
  interaction.presentSource(3000, 4000);
  AdjustmentStackHarness harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* aspect = harness.findObject<QObject>(QStringLiteral("geometryAspectModel"));
  ASSERT_NE(aspect, nullptr);
  const int index = FindPresetIndex(*aspect, QStringLiteral("ratio_1_5_1_native_vistavision"));
  ASSERT_GE(index, 0);
  ASSERT_TRUE(QMetaObject::invokeMethod(aspect, "selectIndex", Q_ARG(int, index)));

  ASSERT_EQ(session.calls.size(), 1u);
  EXPECT_TRUE(session.calls.back().settled);
  EXPECT_EQ(PresetOf(session.calls.back()), QStringLiteral("ratio_1_5_1_native_vistavision"));
  const QRectF rect = RectOf(session.calls.back());
  EXPECT_NEAR((rect.width() * 3000.0) / (rect.height() * 4000.0), 2.0 / 3.0, 1e-4);
  EXPECT_NEAR(rect.center().x(), 0.5, 1e-4);
}

TEST(EditorGeometryPanelQmlTest, KeyboardActivatesOriginalEvenWhenAlreadySelected) {
  GeometrySession         session(MakeSnapshot(QStringLiteral("free"), 0.1, 0.2, 0.4, 0.4, 6.0));
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* combo = harness.findObject<QQuickItem>(QStringLiteral("geometryAspectControl"));
  auto* model = harness.findObject<QObject>(QStringLiteral("geometryAspectModel"));
  ASSERT_NE(combo, nullptr);
  ASSERT_NE(model, nullptr);
  auto* window = combo->window();
  ASSERT_NE(window, nullptr);
  const int original = FindPresetIndex(*model, QStringLiteral("original"));
  ASSERT_EQ(original, 2);
  ASSERT_EQ(combo->property("currentIndex").toInt(), 0);

  combo->forceActiveFocus();
  QTest::keyClick(window, Qt::Key_Space);
  QTest::keyClick(window, Qt::Key_Down);
  QTest::keyClick(window, Qt::Key_Down);
  ASSERT_EQ(combo->property("highlightedIndex").toInt(), original);
  QTest::keyClick(window, Qt::Key_Return);
  EXPECT_EQ(combo->property("currentIndex").toInt(), 0);
  EXPECT_EQ(session.geometry_commands, QStringList{QStringLiteral("geometry.reset_original_crop")});

  session.publishProjection(MakeSnapshot(QStringLiteral("original"), 0.1, 0.2, 0.4, 0.4, 6.0,
                                         1.5, 1.0, QStringLiteral("rotate_90_cw")));
  ASSERT_EQ(combo->property("currentIndex").toInt(), original);
  EXPECT_EQ(combo->property("currentText").toString(), QStringLiteral("Original"));
  EXPECT_FLOAT_EQ(interaction.aspectRatio(), 1.5f);
  EXPECT_TRUE(interaction.aspectLocked());
  const auto frame = interaction.cropRectNormalized();
  EXPECT_NEAR(frame.width(), 0.4, 1e-6);
  EXPECT_NEAR(frame.height(), 0.4, 1e-6);
  ASSERT_EQ(session.geometry_commands.size(), 1);

  combo->forceActiveFocus();
  QTest::keyClick(window, Qt::Key_Space);
  QTest::keyClick(window, Qt::Key_Return);
  EXPECT_EQ(combo->property("currentIndex").toInt(), original);
  EXPECT_EQ(session.geometry_commands,
            (QStringList{QStringLiteral("geometry.reset_original_crop"),
                         QStringLiteral("geometry.reset_original_crop")}));
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, AspectControlsSendOwnerCommandsAndRestoreWithoutAnEdit) {
  GeometrySession session(MakeSnapshot(QStringLiteral("ratio_16_9"), 0.1, 0.2, 0.5, 0.3, 6.0));
  FakeGeometryInteraction interaction;
  interaction.presentSource(0, 0);
  AdjustmentStackHarness harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* swap = harness.findObject<QQuickItem>(QStringLiteral("geometrySwapAspectButton"));
  auto* lock = harness.findObject<QObject>(QStringLiteral("geometryLockAspectCheckBox"));
  ASSERT_NE(swap, nullptr);
  ASSERT_NE(lock, nullptr);
  EXPECT_FALSE(swap->isEnabled());
  EXPECT_FALSE(lock->property("enabled").toBool());
  EXPECT_TRUE(lock->property("checked").toBool());

  interaction.presentSource(3000, 4000);
  EXPECT_NEAR(interaction.aspectRatio(), 9.0 / 16.0, 1e-6);
  EXPECT_TRUE(swap->isEnabled());
  EXPECT_TRUE(swap->activeFocusOnTab());
  EXPECT_EQ(swap->property("actionName").toString(), QStringLiteral("Swap Aspect"));
  EXPECT_TRUE(lock->property("enabled").toBool());
  EXPECT_TRUE(session.geometry_commands.isEmpty());
  ASSERT_TRUE(QMetaObject::invokeMethod(swap, "clicked"));
  ASSERT_TRUE(QMetaObject::invokeMethod(lock, "toggle"));
  EXPECT_EQ(session.geometry_commands, (QStringList{QStringLiteral("geometry.swap_aspect"),
                                                    QStringLiteral("geometry.unlock_aspect")}));
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, SectionResetsPreserveExpansionAndSubmitOneSettledCommand) {
  GeometrySession session(MakeSnapshot(QStringLiteral("ratio_16_9"), 0.1, 0.2, 0.5, 0.3, 6.0));
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* transform =
      harness.findVisual(QStringLiteral("editorAdjustmentGroupShell_geometry_transform"));
  auto* crop = harness.findVisual(QStringLiteral("editorAdjustmentGroupShell_geometry_crop"));
  ASSERT_NE(transform, nullptr);
  ASSERT_NE(crop, nullptr);
  ASSERT_TRUE(transform->property("expanded").toBool());
  ASSERT_TRUE(crop->property("expanded").toBool());
  EXPECT_LT(crop->y(), transform->y());
  transform->setProperty("expanded", false);
  const std::pair<const char*, GeometryResetScope> resets[] = {
      {"geometryResetTransformButton", GeometryResetScope::Transform},
      {"geometryResetButton", GeometryResetScope::CropAndRotate},
      {"geometryResetAllButton", GeometryResetScope::All},
  };
  for (const auto& [name, scope] : resets) {
    SCOPED_TRACE(name);
    auto* button = harness.findVisual(QString::fromLatin1(name));
    ASSERT_NE(button, nullptr);
    const auto calls_before = session.calls.size();
    ASSERT_TRUE(QMetaObject::invokeMethod(button, "clicked"));
    ASSERT_EQ(session.calls.size(), calls_before + 1);
    const auto& call = session.calls.back();
    EXPECT_EQ(call.field_key, QStringLiteral("geometry_transform"));
    EXPECT_TRUE(call.settled);
    const auto* reset = std::get_if<GeometryResetScope>(&call.write);
    ASSERT_NE(reset, nullptr);
    EXPECT_EQ(*reset, scope);
    EXPECT_FALSE(transform->property("expanded").toBool());
    EXPECT_TRUE(crop->property("expanded").toBool());
    EXPECT_TRUE(interaction.aspectLocked());  // The owner has yet to publish the reset.
  }
}

TEST(EditorGeometryPanelQmlTest, TransformPanelRestoreDoesNotSubmitEdits) {
  auto                    snapshot = WithTransform({}, {{QStringLiteral("vertical"), -21.5},
                                                        {QStringLiteral("scale"), 112.3},
                                                        {QStringLiteral("constrain_crop"), false}});
  GeometrySession         session(snapshot);
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  auto* vertical  = harness.findVisual(QStringLiteral("geometryTransformSlider_vertical"));
  auto* rail      = harness.findVisual(QStringLiteral("geometryTransformSlider_verticalRail"));
  auto* scale     = harness.findVisual(QStringLiteral("geometryTransformSlider_scale"));
  auto* constrain = harness.findVisual(QStringLiteral("geometryConstrainCrop"));
  ASSERT_NE(vertical, nullptr);
  ASSERT_NE(rail, nullptr);
  ASSERT_NE(scale, nullptr);
  ASSERT_NE(constrain, nullptr);
  EXPECT_DOUBLE_EQ(vertical->property("value").toDouble(), -21.5);
  auto* accessible = QAccessible::queryAccessibleInterface(rail);
  ASSERT_NE(accessible, nullptr);
  EXPECT_EQ(accessible->text(QAccessible::Name), QStringLiteral("Vertical"));
  const auto* range = accessible->valueInterface();
  ASSERT_NE(range, nullptr);
  EXPECT_DOUBLE_EQ(range->currentValue().toDouble(), -21.5);
  EXPECT_DOUBLE_EQ(range->minimumValue().toDouble(), -100.0);
  EXPECT_DOUBLE_EQ(range->maximumValue().toDouble(), 100.0);
  EXPECT_DOUBLE_EQ(range->minimumStepSize().toDouble(), 0.1);
  EXPECT_DOUBLE_EQ(scale->property("value").toDouble(), 112.3);
  EXPECT_FALSE(constrain->property("checked").toBool());
  EXPECT_DOUBLE_EQ(vertical->property("from").toDouble(), -100.0);
  EXPECT_DOUBLE_EQ(vertical->property("softFrom").toDouble(), -100.0);
  EXPECT_DOUBLE_EQ(scale->property("to").toDouble(), 150.0);
  EXPECT_DOUBLE_EQ(scale->property("softTo").toDouble(), 150.0);
  EXPECT_DOUBLE_EQ(scale->property("stepSize").toDouble(), 0.1);
  EXPECT_EQ(scale->property("precision").toInt(), 1);
  EXPECT_TRUE(session.calls.empty());

  interaction.presentSource(0, 0);
  EXPECT_FALSE(scale->isEnabled());
  EXPECT_FALSE(constrain->isEnabled());
  session.present({});
  QCoreApplication::processEvents();
  EXPECT_DOUBLE_EQ(vertical->property("value").toDouble(), 0.0);
  EXPECT_DOUBLE_EQ(scale->property("value").toDouble(), 100.0);
  EXPECT_TRUE(constrain->property("checked").toBool());
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, TransformDragCreatesOneSettledHistoryEntry) {
  if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
    GTEST_SKIP() << "The Qt offscreen platform did not deliver this drag to the slider. "
                    "EditorSessionHistoryPortTest verifies the settled history entry.";
  }
  for (const auto* part : {"RailInput", "ValueInputArea"}) {
    SCOPED_TRACE(part);
    GeometrySession         session;
    FakeGeometryInteraction interaction;
    AdjustmentStackHarness  harness(&session, &interaction);
    ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
    auto* crop = harness.findVisual(QStringLiteral("editorAdjustmentGroupShell_geometry_crop"));
    ASSERT_NE(crop, nullptr);
    ASSERT_TRUE(crop->setProperty("expanded", false));
    QCoreApplication::processEvents();
    auto* input = harness.findVisual(QStringLiteral("geometryTransformSlider_vertical") +
                                     QString::fromLatin1(part));
    auto* panel = harness.findVisual(QStringLiteral("editorAdjustmentPanel_geometry"));
    ASSERT_NE(input, nullptr);
    ASSERT_NE(panel, nullptr);
    ASSERT_TRUE(input->isVisible());
    const QPoint start = input->mapToScene({input->width() / 2, input->height() / 2}).toPoint();
    QTest::mousePress(harness.window(), Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(harness.window(), start + QPoint(8, 0));
    EXPECT_TRUE(panel->property("inputActive").toBool());
    QTest::mouseMove(harness.window(), start + QPoint(15, 0));
    QTest::mouseRelease(harness.window(), Qt::LeftButton, Qt::NoModifier, start + QPoint(15, 0));
    EXPECT_FALSE(panel->property("inputActive").toBool());

    ASSERT_EQ(session.calls.size(), 3u);
    EXPECT_FALSE(session.calls[0].settled);
    EXPECT_FALSE(session.calls[1].settled);
    EXPECT_TRUE(session.calls[2].settled);
    for (const auto& call : session.calls) {
      EXPECT_EQ(call.field_key, QStringLiteral("geometry_transform"));
      const auto update = GeometryOf(call);
      ASSERT_TRUE(update.vertical.has_value());
      EXPECT_GT(*update.vertical, 0.0);
      EXPECT_FALSE(update.horizontal.has_value());
      EXPECT_FALSE(update.scale.has_value());
      EXPECT_FALSE(update.constrain_crop.has_value());
    }
    EXPECT_EQ(GeometryOf(session.calls[2]).vertical, GeometryOf(session.calls[1]).vertical);
  }
}

TEST(EditorGeometryPanelQmlTest, NarrowTransformPanelScrollsAndAcceptsTypedValues) {
  GeometrySession         session;
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction, 260, 430);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* scroll = harness.findVisual(QStringLiteral("editorGeometryPanelScroll"));
  auto* value =
      harness.findVisual(QStringLiteral("geometryTransformSlider_verticalValueInputArea"));
  auto* input = harness.findVisual(QStringLiteral("geometryTransformSlider_verticalValueInput"));
  auto* error = harness.findVisual(QStringLiteral("geometryError"));
  auto* constrain = harness.findVisual(QStringLiteral("geometryConstrainCrop"));
  ASSERT_NE(scroll, nullptr);
  ASSERT_NE(value, nullptr);
  ASSERT_NE(input, nullptr);
  ASSERT_NE(error, nullptr);
  ASSERT_NE(constrain, nullptr);
  EXPECT_GT(scroll->property("contentHeight").toDouble(), scroll->height());
  EXPECT_LE(value->mapToScene({value->width(), 0.0}).x(), harness.root()->width());

  const auto focus_value = [&] {
    input->forceActiveFocus(Qt::TabFocusReason);
    QCoreApplication::processEvents();
  };
  focus_value();
  ASSERT_TRUE(input->hasActiveFocus());
  for (const auto key : {Qt::Key_Return, Qt::Key_Enter}) {
    QKeyEvent override_event(QEvent::ShortcutOverride, key, Qt::NoModifier);
    override_event.ignore();
    QCoreApplication::sendEvent(harness.window(), &override_event);
    EXPECT_TRUE(override_event.isAccepted()) << key;
  }
  input->setProperty("text", QStringLiteral("invalid value"));
  QTest::keyClick(harness.window(), Qt::Key_Return);
  EXPECT_TRUE(session.calls.empty());
  EXPECT_EQ(error->property("text").toString(), QStringLiteral("Invalid number"));

  focus_value();
  ASSERT_TRUE(input->hasActiveFocus());
  input->setProperty("text", QStringLiteral("-5.2"));
  QTest::keyClick(harness.window(), Qt::Key_Return);
  ASSERT_EQ(session.calls.size(), 2u);
  EXPECT_FALSE(session.calls.front().settled);
  EXPECT_TRUE(session.calls.back().settled);
  const auto typed_value = GeometryOf(session.calls.back()).vertical;
  ASSERT_TRUE(typed_value.has_value());
  EXPECT_NEAR(*typed_value, -5.2, 1e-10);
  EXPECT_TRUE(error->property("text").toString().isEmpty());

  ASSERT_TRUE(QMetaObject::invokeMethod(constrain, "toggle"));
  ASSERT_EQ(session.calls.size(), 3u);
  EXPECT_TRUE(session.calls.back().settled);
  EXPECT_EQ(GeometryOf(session.calls.back()).constrain_crop, false);
  EXPECT_FALSE(GeometryOf(session.calls.back()).vertical.has_value());
  EXPECT_TRUE(constrain->property("checked").toBool());
  session.present(WithTransform({}, {{QStringLiteral("constrain_crop"), false}}));
  QCoreApplication::processEvents();
  EXPECT_FALSE(constrain->property("checked").toBool());
  EXPECT_EQ(session.calls.size(), 3u);
}

TEST(EditorGeometryPanelQmlTest, TransformRejectionRestoresAcceptedValueAndShowsError) {
  auto                    snapshot = WithTransform({}, {{QStringLiteral("horizontal"), 16.0}});
  GeometrySession         session(snapshot);
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* slider = harness.findVisual(QStringLiteral("geometryTransformSlider_horizontal"));
  auto* error  = harness.findVisual(QStringLiteral("geometryError"));
  ASSERT_NE(slider, nullptr);
  ASSERT_NE(error, nullptr);
  auto* model =
      qobject_cast<EditorAdjustmentValueModel*>(slider->property("model").value<QObject*>());
  ASSERT_NE(model, nullptr);
  model->editValue(60.0);
  model->commitImmediately();
  EXPECT_DOUBLE_EQ(model->value(), 60.0);

  const auto validation = QStringLiteral("The transformed image has no valid crop");
  emit       session.geometryAdjustmentRejected(validation);
  EXPECT_DOUBLE_EQ(model->value(), 16.0);
  EXPECT_EQ(error->property("text").toString(), validation);
  ASSERT_EQ(session.calls.size(), 2u);

  session.present(WithTransform({}, {{QStringLiteral("horizontal"), -10.0}}));
  QCoreApplication::processEvents();
  EXPECT_DOUBLE_EQ(model->value(), -10.0);
  ASSERT_TRUE(QMetaObject::invokeMethod(slider, "valueEntered", Q_ARG(double, -12.0)));
  const auto render_error = QStringLiteral("CUDA could not present the geometry frame");
  session.reportRenderError(render_error);
  EXPECT_EQ(error->property("text").toString(), render_error);
  EXPECT_DOUBLE_EQ(model->value(), -12.0);
}

TEST(EditorGeometryPanelQmlTest, RotationButtonsWorkOnFullFrameAndRequireSourceSize) {
  GeometrySession         session;
  FakeGeometryInteraction interaction;
  interaction.presentSource(0, 0);
  AdjustmentStackHarness harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* left  = harness.findObject<QQuickItem>(QStringLiteral("geometryRotateLeftButton"));
  auto* right = harness.findObject<QQuickItem>(QStringLiteral("geometryRotateRightButton"));
  ASSERT_NE(left, nullptr);
  ASSERT_NE(right, nullptr);
  EXPECT_FALSE(left->isEnabled());
  EXPECT_FALSE(right->isEnabled());
  EXPECT_EQ(left->property("actionName").toString(), QStringLiteral("Rotate Left"));
  EXPECT_EQ(right->property("actionName").toString(), QStringLiteral("Rotate Right"));
  EXPECT_TRUE(left->activeFocusOnTab());
  EXPECT_TRUE(right->activeFocusOnTab());
  ASSERT_TRUE(QMetaObject::invokeMethod(right, "clicked"));
  EXPECT_TRUE(session.geometry_commands.empty());

  interaction.presentSource(750, 500);
  EXPECT_TRUE(left->isEnabled());
  EXPECT_TRUE(right->isEnabled());
  EXPECT_EQ(interaction.cropRectNormalized(), QRectF(0.0, 0.0, 1.0, 1.0));
  ASSERT_TRUE(QMetaObject::invokeMethod(left, "clicked"));
  ASSERT_TRUE(QMetaObject::invokeMethod(right, "clicked"));
  EXPECT_EQ(session.geometry_commands, (QStringList{QStringLiteral("geometry.rotate_left"),
                                                    QStringLiteral("geometry.rotate_right")}));
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, FlipButtonsExposeAccessibleNamesAndFollowTheRotationButtons) {
  GeometrySession         session;
  FakeGeometryInteraction interaction;
  interaction.presentSource(0, 0);
  AdjustmentStackHarness harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* right      = harness.findObject<QQuickItem>(QStringLiteral("geometryRotateRightButton"));
  auto* horizontal = harness.findObject<QQuickItem>(QStringLiteral("geometryFlipHorizontalButton"));
  auto* vertical   = harness.findObject<QQuickItem>(QStringLiteral("geometryFlipVerticalButton"));
  ASSERT_NE(right, nullptr);
  ASSERT_NE(horizontal, nullptr);
  ASSERT_NE(vertical, nullptr);
  ASSERT_EQ(horizontal->parentItem(), right->parentItem());
  ASSERT_EQ(vertical->parentItem(), right->parentItem());
  const auto actions = right->parentItem()->childItems();
  EXPECT_LT(actions.indexOf(right), actions.indexOf(horizontal));
  EXPECT_LT(actions.indexOf(horizontal), actions.indexOf(vertical));
  for (auto* button : {horizontal, vertical}) {
    EXPECT_FALSE(button->isEnabled());
    EXPECT_TRUE(button->activeFocusOnTab());
    ASSERT_TRUE(QMetaObject::invokeMethod(button, "clicked"));
  }
  EXPECT_TRUE(session.geometry_commands.empty());

  interaction.presentSource(750, 500);
  EXPECT_EQ(interaction.cropRectNormalized(), QRectF(0.0, 0.0, 1.0, 1.0));
  ASSERT_TRUE(horizontal->isEnabled());
  ASSERT_TRUE(vertical->isEnabled());
  const auto* horizontal_accessible = QAccessible::queryAccessibleInterface(horizontal);
  const auto* vertical_accessible   = QAccessible::queryAccessibleInterface(vertical);
  ASSERT_NE(horizontal_accessible, nullptr);
  ASSERT_NE(vertical_accessible, nullptr);
  EXPECT_EQ(horizontal_accessible->text(QAccessible::Name), QStringLiteral("Flip Horizontal"));
  EXPECT_EQ(vertical_accessible->text(QAccessible::Name), QStringLiteral("Flip Vertical"));
  ASSERT_TRUE(QMetaObject::invokeMethod(horizontal, "clicked"));
  ASSERT_TRUE(QMetaObject::invokeMethod(vertical, "clicked"));
  EXPECT_EQ(session.geometry_commands, (QStringList{QStringLiteral("geometry.flip_horizontal"),
                                                    QStringLiteral("geometry.flip_vertical")}));
  EXPECT_TRUE(session.calls.empty());
}

TEST(EditorGeometryPanelQmlTest, RotatedCropDisplaysSwappedAxesAndKeepsOverlayInStoredAxes) {
  GeometrySession         session(MakeSnapshot(QStringLiteral("custom"), 0.1, 0.2, 0.5, 0.3, 6.0,
                                               16.0, 9.0, QStringLiteral("rotate_90_cw")));
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  const auto value = [&](const QString& name) {
    auto* model = harness.findObject<QObject>(name);
    EXPECT_NE(model, nullptr);
    return model == nullptr ? 0.0 : model->property("value").toDouble();
  };
  EXPECT_NEAR(value(QStringLiteral("geometryCropWidthModel")), 0.3, 1e-6);
  EXPECT_NEAR(value(QStringLiteral("geometryCropHeightModel")), 0.5, 1e-6);
  EXPECT_NEAR(value(QStringLiteral("geometryAspectWidthModel")), 9.0, 1e-6);
  EXPECT_NEAR(value(QStringLiteral("geometryAspectHeightModel")), 16.0, 1e-6);
  EXPECT_NEAR(value(QStringLiteral("geometryRotationModel")), 6.0, 1e-6);
  EXPECT_NEAR(interaction.cropRectNormalized().x(), 0.1, 1e-6);
  EXPECT_NEAR(interaction.cropRectNormalized().width(), 0.5, 1e-6);
  EXPECT_TRUE(session.calls.empty());

  interaction.editCropFrame(QRectF(0.15, 0.2, 0.4, 0.3), 5.0f, true);
  ASSERT_EQ(session.calls.size(), 1u);
  EXPECT_NEAR(RectOf(session.calls.front()).width(), 0.4, 1e-6);
  EXPECT_NEAR(RectOf(session.calls.front()).height(), 0.3, 1e-6);
  EXPECT_FALSE(GeometryOf(session.calls.front()).orientation.has_value());
}

TEST(EditorGeometryPanelQmlTest, LeavingGeometryHidesTheOverlayWithoutSubmitting) {
  GeometrySession         session;
  FakeGeometryInteraction interaction;
  AdjustmentStackHarness  harness(&session, &interaction);
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();

  ASSERT_TRUE(QMetaObject::invokeMethod(harness.root(), "returnFromGeometryToTone"));
  QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
  EXPECT_EQ(session.activeAdjustmentPanel(), QStringLiteral("tone"));
  EXPECT_TRUE(session.calls.empty());
  EXPECT_FALSE(interaction.cropToolEnabled());
  EXPECT_FALSE(interaction.cropOverlayVisible());
}

}  // namespace alcedo::ui::test

#include "editor_geometry_panel_qml_test.moc"
