//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QAbstractListModel>
#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <vector>

namespace alcedo::ui {

/**
 * @brief Layout of the Inspect cards at the top of the editor's left panel (#1379).
 *
 * Owns the ordered list of cards (type, collapsed, gain) and whether the card area is shown.
 * Rules: at most kMaxCards cards, each type on one card only, and only the types the editor can
 * show (`availableTypes`). The layout is a global setting, stored as JSON in QSettings under
 * kSettingKey; it is not stored with an image.
 *
 * Load: a missing or unreadable value gives the default layout (Navigator + Histogram, area
 * shown). Cards of an unknown or unavailable type, repeated types, and cards past kMaxCards are
 * left out. Loading writes nothing, so a layout saved on a backend with more card types stays in
 * QSettings until the user changes the layout here.
 *
 * Save: every accepted change writes the whole layout.
 *
 * `scopeMask` is the union of the `alcedo::ScopeType` bits of the expanded cards (the Navigator
 * computes the Overview); the scope controller computes only these plots. A collapsed card
 * computes nothing. The card area itself stops the scope through the controller's visualActive,
 * not through this mask.
 *
 * Threading: GUI thread only.
 */
class EditorInspectCardsModel final : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(bool areaVisible READ area_visible WRITE setAreaVisible NOTIFY AreaVisibleChanged)
  Q_PROPERTY(int count READ count NOTIFY LayoutChanged)
  Q_PROPERTY(bool canAddCard READ can_add_card NOTIFY LayoutChanged)
  Q_PROPERTY(QStringList openTypes READ open_types NOTIFY LayoutChanged)
  Q_PROPERTY(QStringList availableTypes READ available_types CONSTANT)
  Q_PROPERTY(uint scopeMask READ scope_mask NOTIFY ScopeMaskChanged)

 public:
  enum Role : int {
    kTypeRole = Qt::UserRole + 1,
    kCollapsedRole,
    kGainRole,
  };

  static constexpr int  kMaxCards        = 3;
  static constexpr int  kLayoutVersion   = 1;
  static constexpr auto kSettingKey      = "editor/inspectCards";
  static constexpr auto kNavigatorType   = "navigator";
  static constexpr auto kHistogramType   = "histogram";
  static constexpr auto kWaveformType    = "waveform";
  static constexpr auto kRgbParadeType   = "rgbParade";
  static constexpr auto kVectorscopeType = "vectorscope";

  struct Card {
    QString type;
    bool    collapsed = false;
    int     gain      = 1;

    auto    operator==(const Card&) const -> bool = default;
  };

  /// Read the layout from QSettings. @p available_types lists the card types the editor can
  /// show, in type-menu order; other types are not in the model.
  explicit EditorInspectCardsModel(QStringList available_types, QObject* parent = nullptr);

  [[nodiscard]] auto rowCount(const QModelIndex& parent = QModelIndex()) const -> int override;
  [[nodiscard]] auto data(const QModelIndex& index, int role = Qt::DisplayRole) const
      -> QVariant override;
  [[nodiscard]] auto roleNames() const -> QHash<int, QByteArray> override;

  [[nodiscard]] auto area_visible() const -> bool { return area_visible_; }
  void               setAreaVisible(bool visible);
  [[nodiscard]] auto count() const -> int { return static_cast<int>(cards_.size()); }
  [[nodiscard]] auto can_add_card() const -> bool;
  [[nodiscard]] auto open_types() const -> QStringList;
  [[nodiscard]] auto available_types() const -> QStringList { return available_types_; }
  [[nodiscard]] auto scope_mask() const -> uint { return scope_mask_; }
  [[nodiscard]] auto cards() const -> const std::vector<Card>& { return cards_; }

  /// Append a card of @p type. False when the area holds kMaxCards cards, the type is open on
  /// another card, or the type is not available.
  Q_INVOKABLE bool   addCard(const QString& type);
  /// Show @p type on the card at @p index; the gain goes back to 1. False when the type is open
  /// on another card or not available. Choosing the type the card shows changes nothing.
  Q_INVOKABLE bool   setCardType(int index, const QString& type);
  /// Move the card at @p from to @p to (both in [0, count)).
  Q_INVOKABLE bool   moveCard(int from, int to);
  Q_INVOKABLE bool   setCardCollapsed(int index, bool collapsed);
  Q_INVOKABLE bool   removeCard(int index);
  /// The plot gain of the card at @p index: 1 or 2.
  Q_INVOKABLE bool   setCardGain(int index, int gain);

  /// The `alcedo::ScopeType` bits a card of @p type computes (Navigator: the Overview); 0 for a
  /// type that computes nothing.
  [[nodiscard]] static auto ScopeMaskOfType(const QString& type) -> std::uint32_t;
  /// The card types, in type-menu order, whose `ScopeMaskOfType` bits are all in
  /// @p supported_scope_mask (`IScopeAnalyzer::SupportedScopeMask`). A type without bits is not
  /// in the list: its kernel does not exist yet.
  [[nodiscard]] static auto TypesForScopeMask(std::uint32_t supported_scope_mask) -> QStringList;
  /// Whether @p type names a card type of any step of #1379.
  [[nodiscard]] static auto IsKnownType(const QString& type) -> bool;
  /// The cards of the default layout, before the available types filter them.
  [[nodiscard]] static auto DefaultCards() -> std::vector<Card>;
  /// The JSON text that kSettingKey stores for @p cards and @p area_visible.
  [[nodiscard]] static auto LayoutJson(const std::vector<Card>& cards, bool area_visible)
      -> QString;

 signals:
  void AreaVisibleChanged();
  void LayoutChanged();
  void ScopeMaskChanged();

 private:
  void               Load();
  void               Save() const;
  void               UpdateScopeMask();
  [[nodiscard]] auto IsAvailable(const QString& type) const -> bool;
  [[nodiscard]] auto IsOpen(const QString& type) const -> bool;
  [[nodiscard]] auto IsValidIndex(int index) const -> bool;

  QStringList        available_types_;
  std::vector<Card>  cards_;
  bool               area_visible_ = true;
  uint               scope_mask_   = 0;
};

}  // namespace alcedo::ui
