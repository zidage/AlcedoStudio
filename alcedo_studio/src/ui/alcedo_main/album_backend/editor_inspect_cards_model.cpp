//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_inspect_cards_model.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLatin1String>
#include <QSettings>
#include <utility>

#include "edit/scope/scope_analyzer.hpp"

namespace alcedo::ui {
namespace {

auto IsValidGain(int gain) -> bool { return gain == 1 || gain == 2; }

auto IsValidSource(const QString& source) -> bool {
  return source == QLatin1String(EditorInspectCardsModel::kSourceA) ||
         source == QLatin1String(EditorInspectCardsModel::kSourceB);
}

auto IsValidDock(const QString& dock) -> bool {
  return dock == QLatin1String(EditorInspectCardsModel::kDockRail) ||
         dock == QLatin1String(EditorInspectCardsModel::kDockAdjustments);
}

}  // namespace

EditorInspectCardsModel::EditorInspectCardsModel(QStringList available_types, QObject* parent)
    : QAbstractListModel(parent) {
  for (const QString& type : available_types) {
    if (IsKnownType(type) && !available_types_.contains(type)) {
      available_types_.push_back(type);
    }
  }
  Load();
  UpdateScopeMask();
}

auto EditorInspectCardsModel::IsKnownType(const QString& type) -> bool {
  return type == QLatin1String(kNavigatorType) || type == QLatin1String(kHistogramType) ||
         type == QLatin1String(kWaveformType) || type == QLatin1String(kRgbParadeType) ||
         type == QLatin1String(kVectorscopeType);
}

auto EditorInspectCardsModel::ScopeMaskOfType(const QString& type) -> std::uint32_t {
  if (type == QLatin1String(kNavigatorType)) {
    return static_cast<std::uint32_t>(alcedo::ScopeType::Overview);
  }
  if (type == QLatin1String(kHistogramType)) {
    return static_cast<std::uint32_t>(alcedo::ScopeType::Histogram);
  }
  if (type == QLatin1String(kWaveformType)) {
    return static_cast<std::uint32_t>(alcedo::ScopeType::Waveform);
  }
  if (type == QLatin1String(kRgbParadeType)) {
    return static_cast<std::uint32_t>(alcedo::ScopeType::RgbParade);
  }
  if (type == QLatin1String(kVectorscopeType)) {
    return static_cast<std::uint32_t>(alcedo::ScopeType::Vectorscope);
  }
  return 0U;
}

auto EditorInspectCardsModel::TypesForScopeMask(std::uint32_t supported_scope_mask) -> QStringList {
  QStringList types;
  for (const char* type :
       {kNavigatorType, kHistogramType, kWaveformType, kRgbParadeType, kVectorscopeType}) {
    const std::uint32_t mask = ScopeMaskOfType(QString::fromLatin1(type));
    if (mask != 0U && (mask & supported_scope_mask) == mask) {
      types.push_back(QString::fromLatin1(type));
    }
  }
  return types;
}

auto EditorInspectCardsModel::DefaultCards() -> std::vector<Card> {
  return {Card{QString::fromLatin1(kNavigatorType)}, Card{QString::fromLatin1(kHistogramType)}};
}

auto EditorInspectCardsModel::LayoutJson(const std::vector<Card>& cards, bool area_visible)
    -> QString {
  QJsonArray stored_cards;
  for (const Card& card : cards) {
    stored_cards.push_back(QJsonObject{
        {QStringLiteral("type"), card.type},
        {QStringLiteral("collapsed"), card.collapsed},
        {QStringLiteral("gain"), card.gain},
        {QStringLiteral("source"), card.source},
        {QStringLiteral("dock"), card.dock},
    });
  }
  const QJsonObject layout{
      {QStringLiteral("version"), kLayoutVersion},
      {QStringLiteral("visible"), area_visible},
      {QStringLiteral("cards"), stored_cards},
  };
  return QString::fromUtf8(QJsonDocument(layout).toJson(QJsonDocument::Compact));
}

void EditorInspectCardsModel::Load() {
  std::vector<Card> stored = DefaultCards();
  bool              visible = true;

  const QString text = QSettings{}.value(QLatin1String(kSettingKey)).toString();
  if (!text.isEmpty()) {
    QJsonParseError    error{};
    const auto         document = QJsonDocument::fromJson(text.toUtf8(), &error);
    const QJsonObject  layout   = document.object();
    const QJsonValue   cards    = layout.value(QStringLiteral("cards"));
    if (error.error == QJsonParseError::NoError && document.isObject() && cards.isArray()) {
      visible = layout.value(QStringLiteral("visible")).toBool(true);
      stored.clear();
      for (const QJsonValue& value : cards.toArray()) {
        const QJsonObject object = value.toObject();
        Card              card;
        card.type            = object.value(QStringLiteral("type")).toString();
        card.collapsed       = object.value(QStringLiteral("collapsed")).toBool(false);
        const int gain       = object.value(QStringLiteral("gain")).toInt(1);
        card.gain            = IsValidGain(gain) ? gain : 1;
        // A layout of an earlier step has no source: B, the side the scope followed.
        const QString source = object.value(QStringLiteral("source")).toString();
        if (IsValidSource(source)) {
          card.source = source;
        }
        // A layout before #1588 has no dock: every card was in the rail.
        const QString dock = object.value(QStringLiteral("dock")).toString();
        if (IsValidDock(dock)) {
          card.dock = dock;
        }
        stored.push_back(std::move(card));
      }
    }
  }

  area_visible_ = visible;
  cards_.clear();
  for (Card& card : stored) {
    if (!IsAvailable(card.type) || IsOpen(card.type) ||
        cardCount(card.dock) >= dockCapacity(card.dock)) {
      continue;
    }
    cards_.push_back(std::move(card));
  }
}

void EditorInspectCardsModel::Save() const {
  QSettings{}.setValue(QLatin1String(kSettingKey), LayoutJson(cards_, area_visible_));
}

auto EditorInspectCardsModel::SlotOfCard(const Card& card, bool comparison_active) -> int {
  if (!comparison_active || card.type == QLatin1String(kNavigatorType)) {
    return 0;
  }
  return card.source == QLatin1String(kSourceA) ? 0 : 1;
}

auto EditorInspectCardsModel::TargetScopeMask(int slot) const -> uint {
  return slot >= 0 && slot < kSlotCount ? target_scope_masks_[static_cast<std::size_t>(slot)] : 0U;
}

void EditorInspectCardsModel::UpdateScopeMask() {
  uint                         mask = 0U;
  std::array<uint, kSlotCount> target_masks{};
  for (const Card& card : cards_) {
    if (!card.collapsed && areaShown(card.dock)) {
      const uint card_mask = ScopeMaskOfType(card.type);
      mask |= card_mask;
      target_masks[static_cast<std::size_t>(SlotOfCard(card, comparison_active_))] |= card_mask;
    }
  }
  if (mask == scope_mask_ && target_masks == target_scope_masks_) {
    return;
  }
  scope_mask_         = mask;
  target_scope_masks_ = target_masks;
  emit ScopeMaskChanged();
}

void EditorInspectCardsModel::SetComparisonActive(bool active) {
  if (comparison_active_ == active) {
    return;
  }
  comparison_active_ = active;
  if (!cards_.empty()) {
    emit dataChanged(index(0), index(count() - 1), {kSlotRole});
  }
  UpdateScopeMask();
  emit ComparisonActiveChanged();
}

auto EditorInspectCardsModel::DockIndex(const QString& dock) -> int {
  if (dock == QLatin1String(kDockRail)) {
    return 0;
  }
  return dock == QLatin1String(kDockAdjustments) ? 1 : -1;
}

auto EditorInspectCardsModel::cardCount(const QString& dock) const -> int {
  int cards = 0;
  for (const Card& card : cards_) {
    if (card.dock == dock) {
      ++cards;
    }
  }
  return cards;
}

auto EditorInspectCardsModel::dockCapacity(const QString& dock) const -> int {
  switch (DockIndex(dock)) {
    case 0:
      return kMaxCards;
    case 1:
      return kMaxDockedCards;
    default:
      return 0;
  }
}

auto EditorInspectCardsModel::rail_count() const -> int {
  return cardCount(QString::fromLatin1(kDockRail));
}

auto EditorInspectCardsModel::docked_count() const -> int {
  return cardCount(QString::fromLatin1(kDockAdjustments));
}

auto EditorInspectCardsModel::any_area_shown() const -> bool {
  return area_shown_[0] || area_shown_[1];
}

auto EditorInspectCardsModel::areaShown(const QString& dock) const -> bool {
  const int dock_index = DockIndex(dock);
  return dock_index >= 0 && area_shown_[static_cast<std::size_t>(dock_index)];
}

void EditorInspectCardsModel::setAreaShown(const QString& dock, bool shown) {
  const int dock_index = DockIndex(dock);
  if (dock_index < 0 || area_shown_[static_cast<std::size_t>(dock_index)] == shown) {
    return;
  }
  const bool any_was_shown                          = any_area_shown();
  area_shown_[static_cast<std::size_t>(dock_index)] = shown;
  UpdateScopeMask();
  if (any_area_shown() != any_was_shown) {
    emit AreaShownChanged();
  }
}

auto EditorInspectCardsModel::IsAvailable(const QString& type) const -> bool {
  return available_types_.contains(type);
}

auto EditorInspectCardsModel::IsOpen(const QString& type) const -> bool {
  for (const Card& card : cards_) {
    if (card.type == type) {
      return true;
    }
  }
  return false;
}

auto EditorInspectCardsModel::IsValidIndex(int index) const -> bool {
  return index >= 0 && index < count();
}

auto EditorInspectCardsModel::rowCount(const QModelIndex& parent) const -> int {
  return parent.isValid() ? 0 : count();
}

auto EditorInspectCardsModel::data(const QModelIndex& index, int role) const -> QVariant {
  if (!index.isValid() || !IsValidIndex(index.row())) {
    return {};
  }
  const Card& card = cards_[static_cast<std::size_t>(index.row())];
  switch (role) {
    case kTypeRole:
      return card.type;
    case kCollapsedRole:
      return card.collapsed;
    case kGainRole:
      return card.gain;
    case kSourceRole:
      return card.source;
    case kSlotRole:
      return SlotOfCard(card, comparison_active_);
    case kDockRole:
      return card.dock;
    default:
      return {};
  }
}

auto EditorInspectCardsModel::roleNames() const -> QHash<int, QByteArray> {
  return {
      {kTypeRole, QByteArrayLiteral("cardType")},  {kCollapsedRole, QByteArrayLiteral("collapsed")},
      {kGainRole, QByteArrayLiteral("gain")},      {kSourceRole, QByteArrayLiteral("source")},
      {kSlotRole, QByteArrayLiteral("scopeSlot")}, {kDockRole, QByteArrayLiteral("dock")},
  };
}

void EditorInspectCardsModel::setAreaVisible(bool visible) {
  if (area_visible_ == visible) {
    return;
  }
  area_visible_ = visible;
  Save();
  emit AreaVisibleChanged();
}

auto EditorInspectCardsModel::can_add_card() const -> bool {
  if (rail_count() >= kMaxCards) {
    return false;
  }
  for (const QString& type : available_types_) {
    if (!IsOpen(type)) {
      return true;
    }
  }
  return false;
}

auto EditorInspectCardsModel::open_types() const -> QStringList {
  QStringList types;
  types.reserve(count());
  for (const Card& card : cards_) {
    types.push_back(card.type);
  }
  return types;
}

bool EditorInspectCardsModel::addCard(const QString& type) {
  if (rail_count() >= kMaxCards || !IsAvailable(type) || IsOpen(type)) {
    return false;
  }
  const int row = count();
  beginInsertRows(QModelIndex(), row, row);
  cards_.push_back(Card{type});
  endInsertRows();
  Save();
  emit LayoutChanged();
  UpdateScopeMask();
  return true;
}

bool EditorInspectCardsModel::setCardType(int index, const QString& type) {
  if (!IsValidIndex(index) || !IsAvailable(type)) {
    return false;
  }
  Card& card = cards_[static_cast<std::size_t>(index)];
  if (card.type == type) {
    return true;
  }
  if (IsOpen(type)) {
    return false;
  }
  card.type = type;
  card.gain = 1;
  const QModelIndex changed = this->index(index);
  emit              dataChanged(changed, changed, {kTypeRole, kGainRole, kSlotRole});
  Save();
  emit LayoutChanged();
  UpdateScopeMask();
  return true;
}

bool EditorInspectCardsModel::moveCard(int from, int to) {
  if (!IsValidIndex(from) || !IsValidIndex(to)) {
    return false;
  }
  if (from == to) {
    return true;
  }
  // beginMoveRows names the row before which the moved row lands, in the old order.
  const int destination = to > from ? to + 1 : to;
  if (!beginMoveRows(QModelIndex(), from, from, QModelIndex(), destination)) {
    return false;
  }
  Card moved = std::move(cards_[static_cast<std::size_t>(from)]);
  cards_.erase(cards_.begin() + from);
  cards_.insert(cards_.begin() + to, std::move(moved));
  endMoveRows();
  Save();
  emit LayoutChanged();
  return true;
}

bool EditorInspectCardsModel::moveCardTo(int index, const QString& dock, int position) {
  if (!IsValidIndex(index) || !IsValidDock(dock)) {
    return false;
  }
  const bool same_dock = cards_[static_cast<std::size_t>(index)].dock == dock;
  const int  others    = cardCount(dock) - (same_dock ? 1 : 0);
  if (position < 0 || position > others || (!same_dock && cardCount(dock) >= dockCapacity(dock))) {
    return false;
  }

  // The row the card takes: before the position-th other card of the dock, or after the last
  // one; a dock without other cards takes it at the end.
  int to         = count() - 1;
  int dock_index = 0;
  int last_other = -1;
  for (int row = 0; row < count(); ++row) {
    if (row == index || cards_[static_cast<std::size_t>(row)].dock != dock) {
      continue;
    }
    if (dock_index == position) {
      to = row > index ? row - 1 : row;
      break;
    }
    last_other = row;
    ++dock_index;
  }
  if (dock_index == position && dock_index == others && last_other >= 0) {
    to = last_other > index ? last_other : last_other + 1;
  }

  if (to != index) {
    const int destination = to > index ? to + 1 : to;
    if (!beginMoveRows(QModelIndex(), index, index, QModelIndex(), destination)) {
      return false;
    }
    Card moved = std::move(cards_[static_cast<std::size_t>(index)]);
    cards_.erase(cards_.begin() + index);
    cards_.insert(cards_.begin() + to, std::move(moved));
    endMoveRows();
  } else if (same_dock) {
    return true;
  }
  if (!same_dock) {
    cards_[static_cast<std::size_t>(to)].dock = dock;
    const QModelIndex changed                 = this->index(to);
    emit              dataChanged(changed, changed, {kDockRole});
  }
  Save();
  emit LayoutChanged();
  UpdateScopeMask();
  return true;
}

bool EditorInspectCardsModel::setCardCollapsed(int index, bool collapsed) {
  if (!IsValidIndex(index)) {
    return false;
  }
  Card& card = cards_[static_cast<std::size_t>(index)];
  if (card.collapsed == collapsed) {
    return true;
  }
  card.collapsed            = collapsed;
  const QModelIndex changed = this->index(index);
  emit dataChanged(changed, changed, {kCollapsedRole});
  Save();
  UpdateScopeMask();
  return true;
}

bool EditorInspectCardsModel::removeCard(int index) {
  if (!IsValidIndex(index)) {
    return false;
  }
  beginRemoveRows(QModelIndex(), index, index);
  cards_.erase(cards_.begin() + index);
  endRemoveRows();
  Save();
  emit LayoutChanged();
  UpdateScopeMask();
  return true;
}

bool EditorInspectCardsModel::setCardGain(int index, int gain) {
  if (!IsValidIndex(index) || !IsValidGain(gain)) {
    return false;
  }
  Card& card = cards_[static_cast<std::size_t>(index)];
  if (card.gain == gain) {
    return true;
  }
  card.gain                 = gain;
  const QModelIndex changed = this->index(index);
  emit dataChanged(changed, changed, {kGainRole});
  Save();
  return true;
}

bool EditorInspectCardsModel::setCardSource(int index, const QString& source) {
  if (!IsValidIndex(index) || !IsValidSource(source)) {
    return false;
  }
  Card& card = cards_[static_cast<std::size_t>(index)];
  if (card.type == QLatin1String(kNavigatorType)) {
    return false;
  }
  if (card.source == source) {
    return true;
  }
  card.source               = source;
  const QModelIndex changed = this->index(index);
  emit              dataChanged(changed, changed, {kSourceRole, kSlotRole});
  Save();
  UpdateScopeMask();
  return true;
}

}  // namespace alcedo::ui
