//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/editor_inspect_cards_model.hpp"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <vector>

#include "edit/scope/scope_analyzer.hpp"

namespace alcedo::ui::test {
namespace {

using Card = EditorInspectCardsModel::Card;

constexpr auto kHistogramBit = static_cast<uint>(ScopeType::Histogram);
constexpr auto kWaveformBit  = static_cast<uint>(ScopeType::Waveform);
constexpr auto kOverviewBit  = static_cast<uint>(ScopeType::Overview);
constexpr auto kParadeBit    = static_cast<uint>(ScopeType::RgbParade);
constexpr auto kVectorscopeBit = static_cast<uint>(ScopeType::Vectorscope);

auto Histogram() -> QString { return QString::fromLatin1(EditorInspectCardsModel::kHistogramType); }
auto Waveform() -> QString { return QString::fromLatin1(EditorInspectCardsModel::kWaveformType); }
auto Navigator() -> QString { return QString::fromLatin1(EditorInspectCardsModel::kNavigatorType); }
auto Vectorscope() -> QString {
  return QString::fromLatin1(EditorInspectCardsModel::kVectorscopeType);
}
auto RgbParade() -> QString { return QString::fromLatin1(EditorInspectCardsModel::kRgbParadeType); }

/// All five card types, as the editor offers them once every step of #1379 is in.
auto AllTypes() -> QStringList {
  return {Navigator(), Histogram(), Waveform(), RgbParade(), Vectorscope()};
}

auto StoredLayout() -> QJsonObject {
  return QJsonDocument::fromJson(QSettings{}
                                     .value(QLatin1String(EditorInspectCardsModel::kSettingKey))
                                     .toString()
                                     .toUtf8())
      .object();
}

class EditorInspectCardsModelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(settings_dir_.isValid());
    QCoreApplication::setOrganizationName("PuerhLabTest");
    QCoreApplication::setApplicationName("EditorInspectCardsModelTest");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_dir_.path());
    QSettings settings;
    settings.clear();
    settings.sync();
  }

  QTemporaryDir settings_dir_;
};

TEST_F(EditorInspectCardsModelTest, DefaultLayoutIsNavigatorAndHistogramWithTheAreaShown) {
  EditorInspectCardsModel model(AllTypes());
  EXPECT_TRUE(model.area_visible());
  EXPECT_EQ(model.cards(), (std::vector<Card>{Card{Navigator()}, Card{Histogram()}}));
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kHistogramBit);
  // Loading the default writes nothing.
  EXPECT_FALSE(QSettings{}.contains(QLatin1String(EditorInspectCardsModel::kSettingKey)));
}

TEST_F(EditorInspectCardsModelTest, DefaultLayoutLeavesOutATypeTheEditorCannotShow) {
  EditorInspectCardsModel model({Histogram(), Waveform()});
  EXPECT_EQ(model.cards(), (std::vector<Card>{Card{Histogram()}}));
  EXPECT_EQ(model.available_types(), (QStringList{Histogram(), Waveform()}));
}

TEST_F(EditorInspectCardsModelTest, AreaHoldsAtMostThreeCardsOfDifferentTypes) {
  EditorInspectCardsModel model(AllTypes());
  EXPECT_FALSE(model.addCard(Histogram()));  // Open on another card.
  EXPECT_TRUE(model.addCard(Waveform()));
  EXPECT_EQ(model.count(), 3);
  EXPECT_FALSE(model.can_add_card());
  EXPECT_FALSE(model.addCard(Vectorscope()));
  EXPECT_EQ(model.open_types(), (QStringList{Navigator(), Histogram(), Waveform()}));

  ASSERT_TRUE(model.removeCard(0));
  EXPECT_TRUE(model.can_add_card());
  EXPECT_TRUE(model.addCard(Vectorscope()));
  EXPECT_EQ(model.open_types(), (QStringList{Histogram(), Waveform(), Vectorscope()}));
}

TEST_F(EditorInspectCardsModelTest, AddIsRefusedForATypeTheEditorCannotShow) {
  EditorInspectCardsModel model({Histogram(), Waveform()});
  EXPECT_FALSE(model.addCard(Vectorscope()));
  EXPECT_FALSE(model.addCard(QStringLiteral("unknown")));
  ASSERT_TRUE(model.addCard(Waveform()));
  // Every available type is open: the Add row goes away below three cards.
  EXPECT_EQ(model.count(), 2);
  EXPECT_FALSE(model.can_add_card());
}

TEST_F(EditorInspectCardsModelTest, TypeChangeRefusesATypeOpenOnAnotherCardAndResetsTheGain) {
  EditorInspectCardsModel model(AllTypes());
  ASSERT_TRUE(model.setCardType(0, Vectorscope()));
  ASSERT_TRUE(model.setCardGain(0, 2));

  EXPECT_FALSE(model.setCardType(0, Histogram()));
  EXPECT_EQ(model.cards()[0].type, Vectorscope());
  EXPECT_TRUE(model.setCardType(0, Vectorscope()));
  EXPECT_EQ(model.cards()[0].gain, 2);

  ASSERT_TRUE(model.setCardType(0, Waveform()));
  EXPECT_EQ(model.cards()[0].gain, 1);
  EXPECT_FALSE(model.setCardGain(0, 3));
  EXPECT_FALSE(model.setCardType(5, RgbParade()));
}

TEST_F(EditorInspectCardsModelTest, MoveCardReordersTheCards) {
  EditorInspectCardsModel model(AllTypes());
  ASSERT_TRUE(model.addCard(Waveform()));

  ASSERT_TRUE(model.moveCard(0, 2));
  EXPECT_EQ(model.open_types(), (QStringList{Histogram(), Waveform(), Navigator()}));
  ASSERT_TRUE(model.moveCard(2, 0));
  EXPECT_EQ(model.open_types(), (QStringList{Navigator(), Histogram(), Waveform()}));
  ASSERT_TRUE(model.moveCard(1, 2));
  EXPECT_EQ(model.open_types(), (QStringList{Navigator(), Waveform(), Histogram()}));
  EXPECT_FALSE(model.moveCard(0, 3));
}

TEST_F(EditorInspectCardsModelTest, ScopeMaskIsTheUnionOfTheExpandedCards) {
  EditorInspectCardsModel model(AllTypes());
  int                     mask_changes = 0;
  QObject::connect(&model, &EditorInspectCardsModel::ScopeMaskChanged, &model,
                   [&mask_changes]() { ++mask_changes; });

  ASSERT_TRUE(model.addCard(Waveform()));
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kHistogramBit | kWaveformBit);
  EXPECT_EQ(mask_changes, 1);

  ASSERT_TRUE(model.setCardCollapsed(1, true));  // Histogram.
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kWaveformBit);
  // A collapsed Navigator computes no Overview.
  ASSERT_TRUE(model.setCardCollapsed(0, true));
  EXPECT_EQ(model.scope_mask(), kWaveformBit);
  EXPECT_EQ(mask_changes, 3);

  ASSERT_TRUE(model.removeCard(2));  // Waveform.
  EXPECT_EQ(model.scope_mask(), 0U);
  ASSERT_TRUE(model.setCardCollapsed(1, false));
  EXPECT_EQ(model.scope_mask(), kHistogramBit);
  ASSERT_TRUE(model.setCardType(1, Waveform()));
  EXPECT_EQ(model.scope_mask(), kWaveformBit);
  ASSERT_TRUE(model.setCardCollapsed(0, false));
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kWaveformBit);
  // The RGB Parade card computes the parade, apart from the waveform.
  ASSERT_TRUE(model.addCard(RgbParade()));
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kWaveformBit | kParadeBit);
  ASSERT_TRUE(model.setCardType(1, Histogram()));
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kHistogramBit | kParadeBit);
  // The Vectorscope card computes the Vectorscope; its gain changes the plot, not the mask.
  ASSERT_TRUE(model.setCardType(2, Vectorscope()));
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kHistogramBit | kVectorscopeBit);
  ASSERT_TRUE(model.setCardGain(2, 2));
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kHistogramBit | kVectorscopeBit);
  EXPECT_EQ(mask_changes, 10);
}

TEST_F(EditorInspectCardsModelTest, AvailableTypesFollowTheAnalyzerMask) {
  // Every analyzer: the histogram and the waveform.
  EXPECT_EQ(EditorInspectCardsModel::TypesForScopeMask(kBaseScopeMask),
            (QStringList{Histogram(), Waveform()}));
  // Vulkan and Metal add the Overview of the Navigator, first in the menu.
  EXPECT_EQ(EditorInspectCardsModel::TypesForScopeMask(kBaseScopeMask | kOverviewBit),
            (QStringList{Navigator(), Histogram(), Waveform()}));
  EXPECT_EQ(EditorInspectCardsModel::TypesForScopeMask(kOverviewBit), (QStringList{Navigator()}));
  // Vulkan and Metal also compute the RGB Parade, after the waveform in the menu.
  EXPECT_EQ(EditorInspectCardsModel::TypesForScopeMask(kBaseScopeMask | kOverviewBit | kParadeBit),
            (QStringList{Navigator(), Histogram(), Waveform(), RgbParade()}));
  // And the Vectorscope, last in the menu.
  EXPECT_EQ(EditorInspectCardsModel::TypesForScopeMask(kBaseScopeMask | kOverviewBit | kParadeBit |
                                                       kVectorscopeBit),
            AllTypes());
  EXPECT_EQ(EditorInspectCardsModel::TypesForScopeMask(0xFFFFFFFFU), AllTypes());
  EXPECT_EQ(EditorInspectCardsModel::TypesForScopeMask(kVectorscopeBit),
            (QStringList{Vectorscope()}));
  EXPECT_TRUE(EditorInspectCardsModel::TypesForScopeMask(0U).isEmpty());
}

TEST_F(EditorInspectCardsModelTest, LayoutRoundTripsThroughSettings) {
  {
    EditorInspectCardsModel model(AllTypes());
    ASSERT_TRUE(model.setCardType(0, Vectorscope()));
    ASSERT_TRUE(model.setCardGain(0, 2));
    ASSERT_TRUE(model.addCard(Waveform()));
    ASSERT_TRUE(model.setCardCollapsed(1, true));
    ASSERT_TRUE(model.moveCard(2, 0));
    model.setAreaVisible(false);
  }

  const QJsonObject stored = StoredLayout();
  EXPECT_EQ(stored.value(QStringLiteral("version")).toInt(), 1);
  EXPECT_FALSE(stored.value(QStringLiteral("visible")).toBool(true));
  EXPECT_EQ(stored.value(QStringLiteral("cards")).toArray().size(), 3);

  EditorInspectCardsModel reloaded(AllTypes());
  EXPECT_FALSE(reloaded.area_visible());
  EXPECT_EQ(reloaded.cards(), (std::vector<Card>{Card{Waveform()}, Card{Vectorscope(), false, 2},
                                                 Card{Histogram(), true, 1}}));
  EXPECT_EQ(reloaded.scope_mask(), kWaveformBit | kVectorscopeBit);
}

TEST_F(EditorInspectCardsModelTest, LoadKeepsTheRulesAndWritesNothing) {
  const QString stored = EditorInspectCardsModel::LayoutJson(
      {Card{Histogram()}, Card{QStringLiteral("unknown")}, Card{Histogram(), true, 1},
       Card{Vectorscope(), false, 2}, Card{Waveform()}, Card{Navigator()}},
      true);
  QSettings{}.setValue(QLatin1String(EditorInspectCardsModel::kSettingKey), stored);

  // A backend without the vectorscope kernel: the vectorscope card is not in the model, the
  // repeated histogram is left out, and the fourth card is past the limit.
  EditorInspectCardsModel model({Navigator(), Histogram(), Waveform()});
  EXPECT_EQ(model.cards(),
            (std::vector<Card>{Card{Histogram()}, Card{Waveform()}, Card{Navigator()}}));
  EXPECT_EQ(QSettings{}.value(QLatin1String(EditorInspectCardsModel::kSettingKey)).toString(),
            stored);
}

TEST_F(EditorInspectCardsModelTest, UnreadableStoredLayoutReadsAsTheDefault) {
  QSettings{}.setValue(QLatin1String(EditorInspectCardsModel::kSettingKey),
                       QStringLiteral("{not json"));
  EditorInspectCardsModel model(AllTypes());
  EXPECT_TRUE(model.area_visible());
  EXPECT_EQ(model.cards(), EditorInspectCardsModel::DefaultCards());
}

TEST_F(EditorInspectCardsModelTest, StoredGainOutsideOneAndTwoReadsAsOne) {
  QSettings{}.setValue(
      QLatin1String(EditorInspectCardsModel::kSettingKey),
      QStringLiteral(R"({"version":1,"visible":true,"cards":[{"type":"vectorscope","gain":7}]})"));
  EditorInspectCardsModel model(AllTypes());
  ASSERT_EQ(model.count(), 1);
  EXPECT_EQ(model.cards()[0].gain, 1);
}

}  // namespace
}  // namespace alcedo::ui::test
