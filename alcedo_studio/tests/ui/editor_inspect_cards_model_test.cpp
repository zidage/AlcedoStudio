//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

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
auto Rail() -> QString { return QString::fromLatin1(EditorInspectCardsModel::kDockRail); }
auto Adjustments() -> QString {
  return QString::fromLatin1(EditorInspectCardsModel::kDockAdjustments);
}

/// Both card areas on screen, as in the editor with the left card area and the adjustment panel
/// open: the masks count every expanded card.
void ShowBothAreas(EditorInspectCardsModel& model) {
  model.setAreaShown(Rail(), true);
  model.setAreaShown(Adjustments(), true);
}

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
  // No card area is on screen yet: nothing computes.
  EXPECT_FALSE(model.any_area_shown());
  EXPECT_EQ(model.scope_mask(), 0U);
  model.setAreaShown(Rail(), true);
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
  ShowBothAreas(model);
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
  ShowBothAreas(reloaded);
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

auto SourceA() -> QString { return QString::fromLatin1(EditorInspectCardsModel::kSourceA); }
auto SourceB() -> QString { return QString::fromLatin1(EditorInspectCardsModel::kSourceB); }

auto SlotOfRow(const EditorInspectCardsModel& model, int row) -> int {
  return model.data(model.index(row), EditorInspectCardsModel::kSlotRole).toInt();
}

// #1379 step 5: outside a comparison every card shows slot 0, the editor. In a comparison each
// expanded scope card adds its bits to the mask of its source's slot, and the Navigator to slot
// 0; when the comparison ends, every mask goes back to slot 0.
TEST_F(EditorInspectCardsModelTest, TargetMasksFollowTheSourceOnlyInAComparison) {
  EditorInspectCardsModel model(AllTypes());
  ShowBothAreas(model);
  ASSERT_TRUE(model.addCard(Waveform()));
  ASSERT_TRUE(model.setCardSource(2, SourceA()));
  int mask_changes = 0;
  QObject::connect(&model, &EditorInspectCardsModel::ScopeMaskChanged,
                   [&mask_changes] { ++mask_changes; });

  // Navigator, Histogram (B), Waveform (A).
  EXPECT_FALSE(model.comparison_active());
  EXPECT_EQ(model.TargetScopeMask(0), kOverviewBit | kHistogramBit | kWaveformBit);
  EXPECT_EQ(model.TargetScopeMask(1), 0U);
  EXPECT_EQ(SlotOfRow(model, 1), 0);

  model.SetComparisonActive(true);
  EXPECT_EQ(mask_changes, 1);
  EXPECT_EQ(model.TargetScopeMask(0), kOverviewBit | kWaveformBit);
  EXPECT_EQ(model.TargetScopeMask(1), kHistogramBit);
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kHistogramBit | kWaveformBit);
  EXPECT_EQ(SlotOfRow(model, 0), 0);
  EXPECT_EQ(SlotOfRow(model, 1), 1);
  EXPECT_EQ(SlotOfRow(model, 2), 0);

  // A card that changes side moves its bits; a collapsed card is in neither mask.
  ASSERT_TRUE(model.setCardSource(2, SourceB()));
  EXPECT_EQ(model.TargetScopeMask(0), kOverviewBit);
  EXPECT_EQ(model.TargetScopeMask(1), kHistogramBit | kWaveformBit);
  ASSERT_TRUE(model.setCardCollapsed(1, true));
  EXPECT_EQ(model.TargetScopeMask(1), kWaveformBit);

  model.SetComparisonActive(false);
  EXPECT_EQ(model.TargetScopeMask(0), kOverviewBit | kWaveformBit);
  EXPECT_EQ(model.TargetScopeMask(1), 0U);
  EXPECT_EQ(SlotOfRow(model, 2), 0);
  // The choice stays with the card for the next comparison.
  EXPECT_EQ(model.cards()[2].source, SourceB());
  EXPECT_EQ(model.TargetScopeMask(2), 0U);
}

// The Navigator always shows side A; a source other than A or B is refused.
TEST_F(EditorInspectCardsModelTest, NavigatorHasNoSourceAndTheSourceIsAOrB) {
  EditorInspectCardsModel model(AllTypes());
  ShowBothAreas(model);
  model.SetComparisonActive(true);
  EXPECT_FALSE(model.setCardSource(0, SourceB()));
  EXPECT_FALSE(model.setCardSource(1, QStringLiteral("c")));
  EXPECT_FALSE(model.setCardSource(5, SourceA()));
  EXPECT_EQ(SlotOfRow(model, 0), 0);
  EXPECT_EQ(model.TargetScopeMask(0), kOverviewBit);

  // A scope card that becomes the Navigator moves to slot 0.
  ASSERT_TRUE(model.removeCard(0));
  EXPECT_EQ(model.TargetScopeMask(1), kHistogramBit);
  ASSERT_TRUE(model.setCardType(0, Navigator()));
  EXPECT_EQ(model.TargetScopeMask(0), kOverviewBit);
  EXPECT_EQ(model.TargetScopeMask(1), 0U);
}

// The source is saved with the layout; a layout without one, or with an unknown one, reads B.
TEST_F(EditorInspectCardsModelTest, SourceRoundTripsAndDefaultsToB) {
  {
    EditorInspectCardsModel model(AllTypes());
    ASSERT_TRUE(model.setCardSource(1, SourceA()));
  }
  const QJsonArray stored = StoredLayout().value(QStringLiteral("cards")).toArray();
  ASSERT_EQ(stored.size(), 2);
  EXPECT_EQ(stored.at(1).toObject().value(QStringLiteral("source")).toString(), SourceA());
  EditorInspectCardsModel reloaded(AllTypes());
  EXPECT_EQ(reloaded.cards()[1].source, SourceA());

  QSettings{}.setValue(QLatin1String(EditorInspectCardsModel::kSettingKey),
                       QStringLiteral(R"({"version":1,"visible":true,"cards":[)"
                                      R"({"type":"histogram"},)"
                                      R"({"type":"waveform","source":"x"}]})"));
  EditorInspectCardsModel earlier(AllTypes());
  ASSERT_EQ(earlier.open_types(), (QStringList{Histogram(), Waveform()}));
  EXPECT_EQ(earlier.cards()[0].source, SourceB());
  EXPECT_EQ(earlier.cards()[1].source, SourceB());
}

auto DockOfRow(const EditorInspectCardsModel& model, int row) -> QString {
  return model.data(model.index(row), EditorInspectCardsModel::kDockRole).toString();
}

/// The types of the cards of @p dock, in their order.
auto TypesIn(const EditorInspectCardsModel& model, const QString& dock) -> QStringList {
  QStringList types;
  for (const Card& card : model.cards()) {
    if (card.dock == dock) {
      types.push_back(card.type);
    }
  }
  return types;
}

// #1588: the adjustment panel takes at most two cards and the rail keeps its three; each type is
// still on one card, and Add puts a card in the rail.
TEST_F(EditorInspectCardsModelTest, AdjustmentPanelHoldsAtMostTwoCardsAndAddGoesToTheRail) {
  EditorInspectCardsModel model(AllTypes());
  ASSERT_TRUE(model.addCard(Waveform()));
  ASSERT_TRUE(model.moveCardTo(0, Adjustments(), 0));  // Navigator.
  ASSERT_TRUE(model.moveCardTo(0, Adjustments(), 1));  // Histogram, after the Navigator.
  EXPECT_EQ(model.docked_count(), 2);
  EXPECT_EQ(model.rail_count(), 1);
  EXPECT_EQ(TypesIn(model, Adjustments()), (QStringList{Navigator(), Histogram()}));
  // A full adjustment panel takes no third card.
  const int waveform_row = static_cast<int>(model.open_types().indexOf(Waveform()));
  EXPECT_FALSE(model.moveCardTo(waveform_row, Adjustments(), 0));
  EXPECT_EQ(DockOfRow(model, waveform_row), Rail());

  // The rail fills to three beside the two docked cards; Add then stops.
  EXPECT_TRUE(model.can_add_card());
  ASSERT_TRUE(model.addCard(RgbParade()));
  ASSERT_TRUE(model.addCard(Vectorscope()));
  EXPECT_EQ(model.rail_count(), 3);
  EXPECT_EQ(model.count(), 5);
  EXPECT_FALSE(model.can_add_card());
  EXPECT_EQ(TypesIn(model, Rail()), (QStringList{Waveform(), RgbParade(), Vectorscope()}));

  // A full rail takes no docked card back; with room it does.
  EXPECT_FALSE(
      model.moveCardTo(static_cast<int>(model.open_types().indexOf(Navigator())), Rail(), 0));
  ASSERT_TRUE(model.removeCard(static_cast<int>(model.open_types().indexOf(Vectorscope()))));
  ASSERT_TRUE(
      model.moveCardTo(static_cast<int>(model.open_types().indexOf(Histogram())), Rail(), 0));
  EXPECT_EQ(TypesIn(model, Rail()), (QStringList{Histogram(), Waveform(), RgbParade()}));
  EXPECT_EQ(TypesIn(model, Adjustments()), (QStringList{Navigator()}));
}

// moveCardTo counts the position among the other cards of the target dock, inside one dock and
// between the two; positions past the end and unknown docks are refused.
TEST_F(EditorInspectCardsModelTest, MoveCardToPlacesTheCardAmongTheCardsOfTheDock) {
  EditorInspectCardsModel model(AllTypes());
  ASSERT_TRUE(model.addCard(Waveform()));  // Rail: Navigator, Histogram, Waveform.

  ASSERT_TRUE(model.moveCardTo(0, Rail(), 2));
  EXPECT_EQ(TypesIn(model, Rail()), (QStringList{Histogram(), Waveform(), Navigator()}));
  ASSERT_TRUE(model.moveCardTo(2, Rail(), 0));
  EXPECT_EQ(TypesIn(model, Rail()), (QStringList{Navigator(), Histogram(), Waveform()}));
  EXPECT_FALSE(model.moveCardTo(0, Rail(), 3));
  EXPECT_FALSE(model.moveCardTo(0, QStringLiteral("viewport"), 0));
  EXPECT_FALSE(model.moveCardTo(5, Adjustments(), 0));

  // Into the empty adjustment panel, then the next card before it.
  ASSERT_TRUE(model.moveCardTo(1, Adjustments(), 0));  // Histogram.
  EXPECT_FALSE(model.moveCardTo(0, Adjustments(), 2));
  ASSERT_TRUE(
      model.moveCardTo(static_cast<int>(model.open_types().indexOf(Waveform())), Adjustments(), 0));
  EXPECT_EQ(TypesIn(model, Adjustments()), (QStringList{Waveform(), Histogram()}));
  EXPECT_EQ(TypesIn(model, Rail()), (QStringList{Navigator()}));
  for (int row = 0; row < model.count(); ++row) {
    EXPECT_EQ(DockOfRow(model, row), model.cards()[static_cast<std::size_t>(row)].dock);
  }

  // Back to the rail, after the Navigator.
  ASSERT_TRUE(
      model.moveCardTo(static_cast<int>(model.open_types().indexOf(Histogram())), Rail(), 1));
  EXPECT_EQ(TypesIn(model, Rail()), (QStringList{Navigator(), Histogram()}));
  EXPECT_EQ(TypesIn(model, Adjustments()), (QStringList{Waveform()}));
}

// #1588: a card computes while its area is on screen; anyAreaShown changes only when the first
// area shows or the last one goes.
TEST_F(EditorInspectCardsModelTest, MasksCountOnlyTheCardsOfAShownArea) {
  EditorInspectCardsModel model(AllTypes());
  ASSERT_TRUE(model.moveCardTo(1, Adjustments(), 0));  // Histogram docked; Navigator in the rail.
  int shown_changes = 0;
  QObject::connect(&model, &EditorInspectCardsModel::AreaShownChanged,
                   [&shown_changes] { ++shown_changes; });

  EXPECT_EQ(model.scope_mask(), 0U);
  model.setAreaShown(Adjustments(), true);
  EXPECT_TRUE(model.any_area_shown());
  EXPECT_EQ(model.scope_mask(), kHistogramBit);
  model.setAreaShown(Rail(), true);
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kHistogramBit);
  EXPECT_EQ(model.TargetScopeMask(0), kOverviewBit | kHistogramBit);
  model.setAreaShown(Adjustments(), false);
  EXPECT_EQ(model.scope_mask(), kOverviewBit);
  EXPECT_TRUE(model.any_area_shown());
  model.setAreaShown(Rail(), false);
  EXPECT_FALSE(model.any_area_shown());
  EXPECT_EQ(model.scope_mask(), 0U);
  EXPECT_EQ(shown_changes, 2);

  // A card that moves to a shown area starts computing; an unknown dock changes nothing.
  model.setAreaShown(QStringLiteral("viewport"), true);
  EXPECT_FALSE(model.any_area_shown());
  model.setAreaShown(Rail(), true);
  ASSERT_TRUE(
      model.moveCardTo(static_cast<int>(model.open_types().indexOf(Histogram())), Rail(), 1));
  EXPECT_EQ(model.scope_mask(), kOverviewBit | kHistogramBit);
}

// The dock is saved with the card; a layout of an earlier build without it, or with an unknown
// dock, reads the rail; each dock keeps its own limit when the layout loads.
TEST_F(EditorInspectCardsModelTest, DockRoundTripsAndALayoutWithoutOneReadsTheRail) {
  {
    EditorInspectCardsModel model(AllTypes());
    ASSERT_TRUE(model.moveCardTo(1, Adjustments(), 0));
  }
  const QJsonArray stored = StoredLayout().value(QStringLiteral("cards")).toArray();
  ASSERT_EQ(stored.size(), 2);
  EXPECT_EQ(stored.at(0).toObject().value(QStringLiteral("dock")).toString(), Rail());
  EXPECT_EQ(stored.at(1).toObject().value(QStringLiteral("dock")).toString(), Adjustments());
  {
    EditorInspectCardsModel reloaded(AllTypes());
    EXPECT_EQ(TypesIn(reloaded, Adjustments()), (QStringList{Histogram()}));
    EXPECT_EQ(TypesIn(reloaded, Rail()), (QStringList{Navigator()}));
  }

  QSettings{}.setValue(QLatin1String(EditorInspectCardsModel::kSettingKey),
                       QStringLiteral(R"({"version":1,"visible":true,"cards":[)"
                                      R"({"type":"histogram"},)"
                                      R"({"type":"waveform","dock":"viewport"}]})"));
  {
    EditorInspectCardsModel earlier(AllTypes());
    EXPECT_EQ(TypesIn(earlier, Rail()), (QStringList{Histogram(), Waveform()}));
    EXPECT_EQ(earlier.docked_count(), 0);
  }

  Card navigator{Navigator()};
  Card histogram{Histogram()};
  Card waveform{Waveform()};
  Card parade{RgbParade()};
  Card vectorscope{Vectorscope()};
  for (Card* card : {&navigator, &histogram, &waveform}) {
    card->dock = Adjustments();
  }
  QSettings{}.setValue(QLatin1String(EditorInspectCardsModel::kSettingKey),
                       EditorInspectCardsModel::LayoutJson(
                           {navigator, histogram, waveform, parade, vectorscope}, true));
  // The third docked card is past the limit of the adjustment panel; the rail keeps its two.
  EditorInspectCardsModel limited(AllTypes());
  EXPECT_EQ(TypesIn(limited, Adjustments()), (QStringList{Navigator(), Histogram()}));
  EXPECT_EQ(TypesIn(limited, Rail()), (QStringList{RgbParade(), Vectorscope()}));
}

}  // namespace
}  // namespace alcedo::ui::test
