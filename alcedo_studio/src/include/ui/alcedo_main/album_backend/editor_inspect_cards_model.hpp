//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QAbstractListModel>
#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <array>
#include <cstdint>
#include <vector>

namespace altraw::ui {

/**
 * @brief Layout of the Inspect cards of the editor's left panel (#1379) and of the top of its
 * adjustment panel (#1588).
 *
 * Owns the ordered list of cards (type, collapsed, gain, source, dock) and whether the rail's
 * card area is shown.
 * Rules: at most kMaxCards cards in the rail and kMaxDockedCards at the top of the adjustment
 * panel, each type on one card only, and only the types the editor can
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
 * `scopeMask` is the union of the `altraw::ScopeType` bits of the expanded cards of the shown
 * areas (the Navigator computes the Overview). A collapsed card computes nothing.
 *
 * Source (#1379 step 5): in a comparison, a scope card shows side A (photo slot 0) or side B
 * (photo slot 1); the default is B. The Navigator always shows A. Outside a comparison every
 * card shows slot 0, the editor. `TargetScopeMask(slot)` is the union of the expanded cards that
 * show @p slot now; the scope controller computes these plots on the tap of that slot. The
 * session gives the model the comparison state (SetComparisonActive); it is not saved.
 *
 * Dock (#1588): a card is in the card area of the left panel (kDockRail) or at the top of the
 * adjustment panel (kDockAdjustments). The rail holds at most kMaxCards cards, the adjustment
 * panel at most kMaxDockedCards; each type is still on one card. Add puts a card in the rail;
 * moveCardTo moves a card between the two and inside one. The dock is saved with the card; a
 * layout without it reads every card as kDockRail.
 *
 * Shown areas: each card area tells the model whether it is on screen (setAreaShown); this is
 * not saved, and both start hidden. The masks count only the expanded cards of a shown area, and
 * `anyAreaShown` is the scope controller's visualActive (the session connects them), so a card
 * area off screen computes nothing and with both off the scope stops.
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
  /// Whether a comparison shows two photo slots; scope cards then show their source.
  Q_PROPERTY(bool comparisonActive READ comparison_active NOTIFY ComparisonActiveChanged)
  /// Cards in the rail's card area and at the top of the adjustment panel.
  Q_PROPERTY(int railCount READ rail_count NOTIFY LayoutChanged)
  Q_PROPERTY(int dockedCount READ docked_count NOTIFY LayoutChanged)
  /// Whether a card area is on screen (setAreaShown).
  Q_PROPERTY(bool anyAreaShown READ any_area_shown NOTIFY AreaShownChanged)

 public:
  enum Role : int {
    kTypeRole = Qt::UserRole + 1,
    kCollapsedRole,
    kGainRole,
    /// kSourceA or kSourceB.
    kSourceRole,
    /// The photo slot the card shows now: 0 or 1.
    kSlotRole,
    /// kDockRail or kDockAdjustments.
    kDockRole,
  };

  static constexpr int  kMaxCards        = 3;
  static constexpr int  kMaxDockedCards  = 2;
  static constexpr auto kDockRail        = "rail";
  static constexpr auto kDockAdjustments = "adjustments";
  static constexpr int  kLayoutVersion   = 1;
  static constexpr auto kSettingKey      = "editor/inspectCards";
  static constexpr auto kNavigatorType   = "navigator";
  static constexpr auto kHistogramType   = "histogram";
  static constexpr auto kWaveformType    = "waveform";
  static constexpr auto kRgbParadeType   = "rgbParade";
  static constexpr auto kVectorscopeType = "vectorscope";
  static constexpr auto kSourceA         = "a";
  static constexpr auto kSourceB         = "b";
  static constexpr int  kSlotCount       = 2;

  struct Card {
    QString type;
    bool    collapsed                             = false;
    int     gain                                  = 1;
    /// The side of a comparison a scope card shows; the Navigator ignores it.
    QString source                                = QString::fromLatin1(kSourceB);
    /// The card area that holds the card.
    QString dock                                  = QString::fromLatin1(kDockRail);

    auto    operator==(const Card&) const -> bool = default;
  };

  /// Read the layout from QSettings. @p available_types lists the card types the editor can
  /// show, in type-menu order; other types are not in the model.
  explicit EditorInspectCardsModel(QStringList available_types, QObject* parent = nullptr);

  [[nodiscard]] auto rowCount(const QModelIndex& parent = QModelIndex()) const -> int override;
  [[nodiscard]] auto data(const QModelIndex& index, int role = Qt::DisplayRole) const
      -> QVariant override;
  [[nodiscard]] auto roleNames() const -> QHash<int, QByteArray> override;

  [[nodiscard]] auto        area_visible() const -> bool { return area_visible_; }
  void                      setAreaVisible(bool visible);
  [[nodiscard]] auto        count() const -> int { return static_cast<int>(cards_.size()); }
  [[nodiscard]] auto        can_add_card() const -> bool;
  [[nodiscard]] auto        open_types() const -> QStringList;
  [[nodiscard]] auto        available_types() const -> QStringList { return available_types_; }
  [[nodiscard]] auto        scope_mask() const -> uint { return scope_mask_; }
  /// The union of the `altraw::ScopeType` bits of the expanded cards that show photo slot
  /// @p slot now; 0 for an invalid slot.
  [[nodiscard]] auto        TargetScopeMask(int slot) const -> uint;
  [[nodiscard]] auto        comparison_active() const -> bool { return comparison_active_; }
  /// Whether a comparison shows two photo slots. Moves the scope cards to their source, or
  /// back to slot 0.
  void                      SetComparisonActive(bool active);
  [[nodiscard]] auto        cards() const -> const std::vector<Card>& { return cards_; }
  [[nodiscard]] auto        rail_count() const -> int;
  [[nodiscard]] auto        docked_count() const -> int;
  [[nodiscard]] auto        any_area_shown() const -> bool;
  /// The cards of @p dock; 0 for another value.
  Q_INVOKABLE int           cardCount(const QString& dock) const;
  /// The most cards @p dock holds: kMaxCards or kMaxDockedCards; 0 for another value.
  Q_INVOKABLE int           dockCapacity(const QString& dock) const;
  /// Whether the card area of @p dock is on screen. Changes the masks; not saved.
  Q_INVOKABLE void          setAreaShown(const QString& dock, bool shown);
  Q_INVOKABLE bool          areaShown(const QString& dock) const;

  /// Append a card of @p type to the rail. False when the rail holds kMaxCards cards, the type is
  /// open on another card, or the type is not available.
  Q_INVOKABLE bool   addCard(const QString& type);
  /// Show @p type on the card at @p index; the gain goes back to 1. False when the type is open
  /// on another card or not available. Choosing the type the card shows changes nothing.
  Q_INVOKABLE bool   setCardType(int index, const QString& type);
  /// Move the card at @p from to @p to (both in [0, count)).
  Q_INVOKABLE bool   moveCard(int from, int to);
  /// Put the card at @p index into @p dock at @p position, counted among the other cards of
  /// that dock (0 puts it first; their count puts it last). False when @p dock is not a dock, the
  /// position is outside that range, or the card comes from the other dock and @p dock is full.
  Q_INVOKABLE bool          moveCardTo(int index, const QString& dock, int position);
  Q_INVOKABLE bool   setCardCollapsed(int index, bool collapsed);
  Q_INVOKABLE bool   removeCard(int index);
  /// The plot gain of the card at @p index: 1 or 2.
  Q_INVOKABLE bool          setCardGain(int index, int gain);
  /// The side of a comparison the scope card at @p index shows: kSourceA or kSourceB. False
  /// for the Navigator, which always shows A, and for another value.
  Q_INVOKABLE bool          setCardSource(int index, const QString& source);

  /// The `altraw::ScopeType` bits a card of @p type computes (Navigator: the Overview); 0 for a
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
  /// The photo slot a card shows: slot 0 outside a comparison and for the Navigator, else the
  /// slot of its source.
  [[nodiscard]] static auto SlotOfCard(const Card& card, bool comparison_active) -> int;
  /// The JSON text that kSettingKey stores for @p cards and @p area_visible.
  [[nodiscard]] static auto LayoutJson(const std::vector<Card>& cards, bool area_visible)
      -> QString;

 signals:
  void AreaVisibleChanged();
  void LayoutChanged();
  /// The union mask or a TargetScopeMask changed.
  void ScopeMaskChanged();
  void ComparisonActiveChanged();
  void AreaShownChanged();

 private:
  /// The index of @p dock in area_shown_; -1 for another value.
  [[nodiscard]] static auto    DockIndex(const QString& dock) -> int;
  void                         Load();
  void                         Save() const;
  void                         UpdateScopeMask();
  [[nodiscard]] auto           IsAvailable(const QString& type) const -> bool;
  [[nodiscard]] auto           IsOpen(const QString& type) const -> bool;
  [[nodiscard]] auto           IsValidIndex(int index) const -> bool;

  QStringList                  available_types_;
  std::vector<Card>            cards_;
  bool                         area_visible_      = true;
  bool                         comparison_active_ = false;
  /// Rail, adjustments.
  std::array<bool, 2>          area_shown_{};
  uint                         scope_mask_        = 0;
  std::array<uint, kSlotCount> target_scope_masks_{};
};

}  // namespace altraw::ui
