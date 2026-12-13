# Alcedo Studio QML per-file VI

This catalog records approved visual decisions for individual QML files. It
complements the global token, spacing, typography, icon, and motion rules in
[`DESIGN.md`](../../alcedo_studio/src/ui/alcedo_main/DESIGN.md). `AppTheme`
remains the runtime source of truth for values. This file records how each QML
surface must use those values.

## Project recovery

### `ProjectLaunchController.qml`

- Use `cardSurfaceColor`, `cardBorderColor`, and `panelRadius` for the recovery dialog.
- Use a single column of `DialogActionButton` actions so labels can wrap in narrow windows.
  Recover as Copy uses the neutral light style. Cancel dismisses the decision.
- Show the entry selector only when several local recovery records are available. Show the
  error above the actions when a choice fails, using the existing danger color and body type.

## Project Maintenance

- Put the default-on **Save source-change icons on Library thumbnails** checkbox below the
  scan action. Use `ThemeCheckBox`. Explain that the review lists source changes in both
  modes. A review-only scan keeps the saved icons visible.
- In the classic, justified, and grouped Library layouts, show the crossed-photo icon at the
  top-left of the photo with the tooltip **Source changed since import**. Keep the thumbnail
  visible. Use `SourceChangedThumbnailIcon.qml` and the existing thumbnail scrim and icon tokens.

### `CollectionsPanel.qml`

- Put Project Maintenance directly below Background Tasks in the same utility-row delegate as Search and Background Tasks. All three share the icon slot, label edge, row height, and vertical centering.
- Keep one Project Maintenance launcher in the project/library sidebar. It opens the application-owned `ProjectMaintenanceDialog.qml` and controller.
- Disable the launcher without a loaded project. Explain the disabled sidebar action in its tooltip.
- Use the existing body/caption fonts, neutral text, compact control height, and focus outline.
  Project Maintenance uses the user-approved Tabler `database-cog` SVG, normalized to a 24 x 24 viewBox, white source stroke, and 1.5 px stroke width. Source and MIT license remain in the SVG.

### `ProjectMaintenanceDialog.qml`

- Use `cardSurfaceColor` for the dialog and `bgBaseColor` for review rows.
- Place Scan project at the body's left edge, above the full `.alcd` project path.
- Wrap full paths above a wrapping metadata row of entry ID, rating, history counts, and retained ID. Put reasons below that row. Each value keeps its own label; no separator characters join independent values.
- Use `ThemeCheckBox` for row selection. A selected row has a neutral `textColor` outline.
- Use `DialogActionButton` for scan, selection, paging, confirmation, and backup-folder actions. Put the three selection actions in equal-width columns; paging stays left and the matching count stays right. The backup-folder action stays left of the right-aligned confirmation actions.
- Use the Search palette X (`IconActionButton`, compact and transparent) at the right of the title row. The same margins align the header, fields, results, and footer. Filter and search fields share a height.
- During removal, show the compact import-style progress view: shared ImportProgressRing, RotatingTaskBorder, current owner stage, and processed/selected counts. Actual transaction work drives the ring; saving, verification, publication, activation, and restoration remain indeterminate. The count is work progress, not a durable removal result. Closing hides the view and leaves the task running.
- Use `AlertBadge` only for actual source/project errors. Neutral duplicate findings use plain text.
- A page has at most 100 rows. The complete selected count remains visible across filters and pages.
- Hiding the dialog preserves the task and selection. Removal requires a separate confirmation.
- Review both themes, keyboard access, long paths, narrow windows, cancellation, hidden selection,
  backup failure, successful reopening, and recovery errors before recording manual acceptance.

### Review evidence (2026-11-09)

The native Windows test host showed the real dialog in Alcedo and Classic at 1200 x 760.
Long Unicode paths wrap; the rated survivor stays unselected; a missing source uses AlertBadge.
Space toggles a row. A search hiding all rows preserves the 105-entry count and the confirmation's
104-duplicate / one-missing split. Cancel applies no removal. The editor launcher reopens the same
review. Scanning from an empty selected album still finds all 106 project entries.

The filter reuses AdjustmentCombo; search text, placeholder, selection, and selected text use theme
tokens. The initial editor text action used zero button padding; the subsequent icon revision uses the standard editor RailButton.
The native host did not resize during this review, so 960 x 640 appearance is not yet verified.
Backup/restore error states and scan cancellation were verified through C++ owner/controller tests.


The revised dialog was reviewed natively in Alcedo and Classic after the UI revision. Sidebar icons,
labels, and vertical centers align; the X closes and reopening retains the scan. The compact progress
card showed the real backup stage and `0 / 105`; successful reopening reported 105 removed and one
retained, with a verified backup. The four-star survivor remained, and a repeat scan had no findings.
The editor caption `Maintenance` was too wide for its fixed rail, so the compact caption is `Maintain`;
accessibility and the tooltip retain the full feature name. All testing used a disposable copy. The final rebuilt rail caption was checked natively on one line, with the full accessible action name unchanged.

Update the relevant file entry whenever an approved visual decision changes.
Do not add automated tests whose purpose is to freeze colors, fills, borders,
icon tint, shadows, or screenshots. Functional tests can verify interaction,
state ownership, accessibility, clipping, and persistence. Review appearance
manually in all documented states and in both Alcedo and Classic themes.

## Mask Groups panel

### `EditorWorkspaceRail.qml`

- Use `qrc:/panel_icons/pipeline.svg` for the Nodes page. This is the
  user-provided Tabler pipeline icon.
- Use `qrc:/panel_icons/nodes.svg` for the Mask Groups page. Despite the legacy
  filename, this asset is the approved Tabler `stack-2` layer icon.
- Do not use `masks.svg` for the Mask Groups navigation entry. Reserve it for
  individual Mask meaning and Mask previews.
- Both entries use the existing compact rail hit, chrome, optical, tint, hover,
  focus, and selected-outline treatment. Do not add per-icon geometry.

### Shared state language

| State | Required treatment |
| --- | --- |
| Default | Neutral card or transparent row surface with existing text and muted SVG colors. |
| Hover | `hoverColor` wash. Hover never replaces persistent selection. |
| Selected group | Keep the card surface unchanged. Draw only the outer card outline with `graphSelectionOutlineColor` and `graphSelectionOutlineWidth`. Do not invert text or SVG colors. |
| Group owns selected Mask | Use a quiet header wash and strong group name. Do not add a second selection outline around the group. |
| Selected Mask | Keep the row surface unchanged. Draw only the row outline with `graphSelectionOutlineColor` and `graphSelectionOutlineWidth`. Do not outline the preview well. Do not invert text or SVG colors. |
| Keyboard focus | Use the existing neutral focus outline or hover wash. Focus remains visible independently from selection. |
| Disabled content | Keep the normal disabled/muted colors. Selection does not promote disabled text or SVGs to selected ink. |

Theme blue is not a selection color for this panel. Selection must not add a
blue fill, blue outline, side bar, glow, or thumbnail frame.

### `EditorMaskGroupsPanel.qml`

- Own the page shell, toolbar, list track, empty/loading/error states, and the
  ordered list of group delegates.
- Use the existing panel, card, spacing, typography, and compact hit-area
  tokens. Do not introduce local color or size literals.
- Present groups from downstream to upstream: the downstream Color Grade is at
  the top and the upstream Color Grade is at the bottom.
- Pass `graphSelectionOutlineColor` and `graphSelectionOutlineWidth` to group
  delegates. The panel does not paint a second selection layer.
- Preserve list scroll while model data refreshes. Opening this page must not
  reposition a visible selected row without need.

### `EditorMaskGroupDelegate.qml`

- Paint one `cardSurfaceColor` group card with the standard
  `cardBorderColor` outline.
- For a selected group, replace only that outer outline with the neutral
  selection outline. Keep the header, preview well, label, lock icon, delete
  icon, and Mask SVG at their default colors.
- A selected child Mask makes `ownerActive` a secondary state: show the quiet
  header wash and strong group label, while leaving the group card on its
  standard outline.
- Keep one disclosure chevron at the leading edge. Activating the main header
  selects the group and toggles its drawer. Clicking the chevron toggles the
  drawer without invoking an action button. Lock and delete hit areas remain
  exclusive and never toggle the drawer.
- The header stays visible in both drawer states. The body clips and changes
  height through the existing fold tokens; it does not animate its base color.
- Do not add selected-state SVG recoloring. `masks.svg`, lock, and trash icons
  keep their normal semantic tint when the group becomes selected.

### `EditorMaskGroupMaskRow.qml`

- Keep each Mask row flat and transparent over the group card body.
- For a selected Mask, draw only the neutral outline around the complete row.
  Keep the interior transparent except for transient hover or focus wash.
- Keep the preview well independent from selection. It must not gain a nested
  selected border.
- Keep the Mask type SVG, lock icon, and trash icon at their normal tints when
  the row becomes selected. The type SVG stays muted; lock state alone can use
  the established locked/unlocked semantic treatment.
- Use strong label weight to support selection recognition without changing
  label color. Disabled Mask text remains muted.
- Keep lock and delete hit areas exclusive. Clicking those buttons must not
  also select the Mask row.

### Manual review

Review the panel at 260 px, 320 px, and 460 px widths in both themes:

1. Select a group with an open drawer and with a closed drawer. Confirm that
   only the outer group outline changes and every SVG keeps the same color.
2. Select a Mask. Confirm that only its row outline becomes persistent, its
   preview has no nested selection frame, and its owner group uses only quiet
   header emphasis.
3. Hover and keyboard-focus selected and unselected rows. Confirm that hover,
   focus, and persistent selection remain distinguishable.
4. Click the main group header once in each drawer state. Confirm that it
   closes when open and opens when closed. Confirm that lock and delete clicks
   do not toggle it.

## Adjustment Transfer dialog

### `AdjustmentTransferDialog.qml`

- Own only the modal shell: header, backdrop, footer actions, and the pane
  `RowLayout`. Pane visuals live in the three pane files below.
- The footer holds only the fixed `Cancel` and mode action
  (`Copy Adjustments` / `Paste Adjustments`) `DialogActionButton`s. No numeric
  summaries, counts, or dynamic action labels.
- All enabled action-button text stays white; the primary action keeps the
  documented accent CTA fill. Never pair a blue or accent fill with dark text.

### `AdjustmentTransferVersionPane.qml`

- Read-only Version catalog rows: initial-letter tile, display name, timestamp,
  and a separate trailing `Active` caption. Do not use compound-dot labels such
  as `Active · time`.
- Selected Version row uses `editorListSelectedFillColor` with
  `editorListSelectedInkColor` for every glyph and label. Hover stays the quiet
  `buttonHoveredFillColor` wash; keyboard focus is a 1 px `textColor` outline
  owned by the list, independent from selection.

### `AdjustmentTransferNodePane.qml`

- Copy mode shows a `Select All` three-state `ThemeCheckBox` and a `Clear`
  `DialogActionButton` in the pane header; paste mode hides that row and every
  row checkbox (`readOnly`).
- The focused node uses the monochrome selected well + ink. Row checkboxes are
  box-only `ThemeCheckBox` instances; the row body still owns node focus, so
  the checkbox must not fill the row.
- Focus and inclusion stay independent: clicking a row body focuses the node;
  clicking its checkbox toggles the derived node check state.

### `AdjustmentTransferItemPane.qml`

- Same `Select All` / `Clear` header language as the node pane, scoped to the
  focused node only. Paste mode hides the header and renders read-only rows
  with no checkbox.
- Each Color Grade exposes exactly one all-or-none `Masks` row; it is disabled
  when the grade owns no Masks. Never render one checkbox per Mask.
- Item rows group under caption section headers (`Tone`, `Look`, `LUT`,
  `Display Transform`, `Masks`) separated by `dividerColor` hairlines.
- Replay errors surface as a `dangerColor` caption above the item well; an
  empty item list shows `No transferable adjustments.` in muted text.

### Shared state language

| State | Required treatment |
| --- | --- |
| Selected / focused row | `editorListSelectedFillColor` well + `editorListSelectedInkColor` ink; no accent fill, border, or stripe. |
| Checked / partial checkbox | Bone well + ink mark via `ThemeCheckBox`; partial uses the ink dash mark. |
| Disabled checkbox | `ThemeCheckBox` with `enabled: false`: hairline `cardBorderColor` box, `textMutedColor` mark and label; no parent opacity. |
| Hover | `buttonHoveredFillColor` wash; never replaces selection. |
| Keyboard focus | 1 px `textColor` outline on the focused list row; visible independently from selection. |
| Disabled row | Muted text and disabled checkbox state; the Masks row dims rather than disappearing. |

### Manual review

Review the dialog at 260 px / 320 px / 460 px pane widths, in both Alcedo and
Classic themes, and at DPR 1.0, 1.5, and 2.0:

1. Copy mode: confirm the Version, node, and item panes render with stable
   widths and that `Select All` / `Clear` act on their own scope only.
2. Confirm focus and inclusion are independent: a focused node keeps its
   checkbox state; a checked node stays checked when focus moves.
3. Confirm the Masks row is a single all-or-none checkbox.
4. Confirm scroll positions in all three lists survive checkbox and focus
   changes.
5. Confirm Tab reaches the Version, node, and item lists and then the footer
   actions, and that Space / Enter behave as documented.
6. Paste mode: confirm read-only node and item panes with no selection
   controls and no numeric footer.

## LUT browser (LUT library plan L6A)

### `EditorWorkspaceRail.qml`

- The `LUTs` rail entry uses the existing `qrc:/panel_icons/box.svg`, the same
  LUT icon as the adjustment navbar. It uses the shared compact rail treatment.
- The `luts` page opens at `editorLutBrowserPanelWidth` in the standard card
  shell and is capped so the viewport keeps its minimum width. A grip on the
  panel's trailing edge (`SizeHorCursor`; a 1 px `textMutedColor` line fades in
  on hover or drag) resizes it live down to `editorLutBrowserPanelWidthMin`; a
  double click restores the default. The rail keeps the width and the
  grid/list choice while the page unloads.

### `EditorLutBrowserPanel.qml`

- The toolbar spans the top of the page: the sunken `bgBaseColor` search track
  (search glyph, native text input, a compact clear action while text is
  present), the favorites toggle (`panel_icons/star.svg`, neutral
  `buttonSelectedFillColor` fill and `editorListFavoriteActiveColor` glyph while
  on), sort, and the grid/list segments.
- Grid/list segments follow the monochrome segmented family at toolbar height:
  `bgBaseColor` track, `editorListSelectedFillColor` well under the current
  segment, `editorListSelectedInkColor` glyph. Icons are the user-provided
  Tabler `layout-grid` and `layout-list` (`panel_icons/view-grid.svg`,
  `panel_icons/view-list.svg`).
- Below the toolbar, one row of filter combo boxes (Category, Source, Brand,
  Print) at toolbar height, wrapping to two per row when four do not fit at
  104 px each. Each is a sunken `bgBaseColor` field with a 1 px
  `cardBorderColor` border (`textMutedColor` on hover or keyboard focus), caption
  text, and a `▾` indicator. At All it shows the dimension name in muted text; a
  chosen value shows its label in `textColor` with no outline, fill, or weight
  change. The popup lists only All, the chosen value, and values with matching
  LUTs, without counts; the chosen value carries a `✓`. A compact close action
  after the row clears every filter while one is active.
### `EditorLutResultCard.qml`

- No card chrome of its own and no target block above the tiles. The footer
  line reads `<LUT> applied to <node>` in `textColor` (or `Choose a LUT to
  apply to <node>`, or the controller's reason without a target, in muted
  text), followed by the compact `IconActionButton` library actions (import,
  refresh, open user folder) and the `EditorInfoHint` that names the user
  folder. The Missing explanation, apply errors, and library and favorite
  errors are `AlertBadge`s above the footer. Choosing the applied tile again
  removes the LUT. The sort menu marks the current order with the 1 px
  outline.
- Opening the page and clearing the filters scroll the applied LUT's row into
  view.
- Tiles sit in a sunken `bgBaseColor` well with `spaceXs` gaps. A tile shows the
  approved Tabler `cube` icon (`panel_icons/lut-cube.svg`,
  `editorLutTileIconSize`), the full title (wrapped, never elided), the print on
  its own line, and an `AlertBadge` for invalid or 1D entries. Every tile in a
  row takes the height of the row's tallest tile.
- The applied tile has a 1 px outline (`graphSelectionOutlineColor`,
  `graphSelectionOutlineWidth`) and no fill; its text, icon, and star keep their
  normal colors. Hover and keyboard focus use `buttonHoveredFillColor`.
  Unselectable tiles are muted.
- The favorite star is a glyph only (no hover well), shown when starred or while
  the tile is hovered, with the `editorListFavorite*` tokens.
- The list layout is the same view with one column: compact rows without the
  cube placeholder, title (`fontSizeBody`) and print left-aligned, and the star
  always shown in its trailing column. Selection, hover, and muted states match
  the tiles.
- Empty, loading, and zero-result states are centered text with
  `DialogActionButton` actions.

### `EditorLutControlPanel.qml`

- Adjustment page title `LUT` (`fontSizeTitle`, `fontWeightHeading`), the LUT
  name, its print line, the Missing line, the shared `AdjustmentSlider` for
  strength, then `Browse LUTs` and `Remove` as compact `DialogActionButton`s.

### Empty state link to Settings (L6B)

- The empty-library state adds `Download official LUTs` (`DialogActionButton`),
  which opens Settings on the LUTs page.

### Manual review

Check both themes at 1.0 and 1.5 DPR: empty library, loading, many results,
zero results, long names, applied tile, focused tile, favorite on applied and
idle tiles, no target (RAW or DRT selected), Missing LUT, an apply error badge,
grid and list layouts, the filter row wrapped on a narrow page, a chosen filter
value, and a drag resize down to the minimum width.

## LUT Settings (LUT library plan L6B)

### `LutSettingsPanel.qml` (Settings > LUTs)

- The page follows the other Settings pages: `SettingsSection` titles
  (`fontSizeSection`, `fontWeightHeading`) with a divider, a 160 px label
  column, and a 176 px indent for detail lines under it. The nav entry uses
  `panel_icons/lut-cube.svg`.
- `LUT library`: the root path in `dataFontFamily` (wraps anywhere), the LUT
  count and verification state in muted caption text, then four compact
  `DialogActionButton`s (Open folder, Refresh, Use another folder, Move
  library) in a wrapping row.
- A chosen folder opens an inline confirmation card (`dividerColor` 1 px
  border, `panelRadius`, no fill): the question, the folder path, and what the
  operation does, or the reason it cannot start in `dangerColor`. Only the
  confirm button (`accent`) starts the operation. The reason is an
  `AlertBadge`.
- A running library operation shows its name and an indeterminate
  `ThemedProgressBar`; a move adds Cancel. Library errors are `AlertBadge`s;
  files kept after a move are listed in muted caption text.
- `Official LUT packages`: a failed check is an `AlertBadge` beside
  `Check again`, then one bordered card per package: name, status, LUT count,
  revision, and size, a determinate `ThemedProgressBar` while downloading
  (indeterminate while verifying, installing, and removing), the card error as
  an `AlertBadge`, and at most one action button (`accent`; `Retry` uses the
  normal kind) plus Cancel for the running card. An installed card adds the
  shared `panel_icons/trash.svg` as an `IconButton` in the GitHub action's
  chrome (tooltip `Remove package`); it opens an inline confirmation on the
  card: caption text, an `AlertBadge` stating that photos with these LUTs
  applied lose that look, then `Keep` and a `danger` `Remove`. Installed packages the feed does not
  list get a card with status `Installed` so they can still be removed.

### Manual review

Check both themes: package cards in every status, a failed check, a long
Unicode root path, the move confirmation with and without an error, a running
move with Cancel, the removal confirmation, and a removal error badge.

## Welcome surface (welcome overview plan Phase 2)

### `WelcomeDialog.qml`

- Owns the modal shell (blur backdrop + `overlayColor`), the card, the left
  column, and the right column switch: overview, no-recent-project well, or
  the new-project form. It reads project data only from
  `WelcomeProjectPreviewAdapter` and `recentProjects` and reports every action
  through a signal.
- The items are declared in Tab order: Open Project…, New Project…, the right
  column, the language selector, Quit. Do not reorder them for layout reasons;
  the footer is positioned with anchors.
- `serviceMessage` shows only after the user starts an open or create action
  on the surface. The startup preview messages never show.
- The language selector is a dark sunken `ComboBox` (`bgBaseColor`, 1 px
  `cardBorderColor`) with the monochrome selected well in its popup.

### `WelcomeProjectOverview.qml`

- Heading, cover block, information block (name, path elided in the middle,
  statistics, Continue Editing). Statistics are separate caption labels and
  Manrope values; the capture-date value spans both columns.
- Loading: skeleton bars in place of the values. Failed: the statistics hide and
  the real error text shows in `dangerColor`; Continue Editing is disabled.

### `WelcomeCoverMosaic.qml`

- Three tiles under one rounded mask. A tile with a cover row shows an
  animated skeleton until its thumbnail is ready. A tile without a photo, and
  every tile in the failed state, is a static `bgBaseColor` tile.

### `WelcomeRecentProjectList.qml`

- Sunken `bgBaseColor` well, `spaceXs` inset and row gap. A row shows the
  name, the folder path, and the relative time (Manrope, right aligned). No
  photo count. Hover is `hoverColor`; keyboard focus is a 1 px
  `textMutedColor` outline.

### `WelcomeNewProjectForm.qml`

- Back (quiet), title, name field (`bgBaseColor` field, `cardBorderColor`
  outline, `textMutedColor` outline on focus), storage folder
  (`FolderPathField`), and the primary Create Project action.

### Manual review

Review at 1280 x 800 and at the minimum window size, in both Alcedo and
Classic themes, in Simplified Chinese and English:

1. Ready state with three cover thumbnails, with fewer than three photos, and
   with no capture date.
2. Loading state after a row click: skeleton tiles and bars move; with
   `reduceMotion` on they are static.
3. Failed state with a damaged package.
4. No recent project: the well with New Project… and Open Existing Project….
5. New-project form: Back restores the previous column; Create shows the ring.
6. Tab order and Enter / Space on rows and on Continue Editing.

## Editor comparison (comparison plan Phase 3)

### `EditorComparisonView.qml`

- One opaque `cardSurfaceColor` surface covers the editor viewport, its
  photograph, and its overlays. It takes every pointer and wheel event. The
  viewport item stays alive and bound underneath.
- Areas of the reference canvas without image pixels show the same
  `cardSurfaceColor`. Do not add a frame, shadow, or checkerboard around a
  cropped image: the empty area shows the crop footprint.
- Side captions are plain text: a muted `fontWeightStrong` side name (`A` or
  `B`) and the source label in `textColor`, both `fontSizeCaption`. The first
  side is at the top left. The second side is at the top right (left/right) or
  bottom left (top/bottom). Source labels wrap. No pill, badge, or dot.
- Complete images: the two regions are separated by a `spaceXs` gap. Divider:
  a 1 px `textColor` line with a centered grip. The grip is a `bgBaseColor`
  well with a 1 px `textColor` outline and `controlRadiusSmall`; hover, drag,
  and keyboard focus change only its fill to `buttonHoveredFillColor`. The grip
  hit area is `iconButtonHitSizeCompact`.
- Loading text is muted `fontSizeBody`. Error text uses `dangerColor`. No
  partial pair is shown while one image is loading.

### `EditorComparisonCanvas.qml`

- No chrome. The image is drawn with the placement transform and clipped to
  the canvas. The canvas never stretches an image to the reference rectangle.

### `EditorComparisonPanel.qml`

- Adjustment page title `Compare` (`fontSizeTitle`, `fontWeightHeading`).
- Comparison kind, display mode, and orientation use `SegmentedCardSwitcher`
  (monochrome selected well). The A and B selectors use `AdjustmentCombo`
  without a reset action.
- `Swap A and B`, `Close`, and `Retry` are `DialogActionButton`s of the normal
  kind. Retry appears only after a failure.
- Status text is muted for loading and HDR-unavailable reasons and uses
  `dangerColor` for errors. The fixed-sensor-settings explanation is muted
  `fontSizeCaption` and wraps.

### Comparison entry and Compare page (comparison plan Phase 4)

- `EditorWorkspace.qml`: one text action `Compare` at the top left of the
  viewport (`spaceSm` margin), a `DialogActionButton` of the normal kind with
  `iconButtonHitSizeCompact` height and `fontSizeBody` text. It is hidden while a
  comparison is open. When entry is not admitted (for example HDR output), the
  action is disabled and its tooltip states the reason. The comparison view
  covers the viewport above every viewport overlay; the viewport stays visible
  underneath.
- `EditorVersionsPanel.qml`: the header has the same text action `Compare`
  before the icon actions. It opens Version comparison.
- `EditorAdjustmentStack.qml`: the Compare page is the only entry on nav page 2,
  like Mask on page 1. Its icon is `panel_icons/compare.svg` (Tabler
  `columns-2`, MIT, stroke-width 1.5, approved by the user on 2026-10-01). The
  entry is enabled and scrolled into the track only while a comparison is open.
  While comparing, the nav stays enabled so the other pages can be read; their
  controls are disabled.

### Manual review

Check both themes at 1.0 and 1.5 DPR, at the minimum window width and a wide
window: the viewport and Versions Compare actions, the HDR-disabled action
tooltip, Escape closing the comparison (and not a focused text field), each layout (complete left/right, complete top/bottom, divider
left/right, divider top/bottom), a half crop and a rotated crop on one side,
swap, divider drag to both ends, keyboard focus on the divider (arrows, Shift
arrows, Home, End), loading, error with Retry, HDR unavailable, and long source
labels.

## Library sort, group, and sections (album sort and group plan, Phase 3)

### `InspectorFieldActions.qml`

- One row per Album Inspector field header: an ascending and a descending sort
  action (`sort-ascending.svg`, `sort-descending.svg`) and a Group action
  (`category-plus.svg`). The sort icons mean photo sort; the Group icon means
  group. Do not name the Group action Order by.
- Each action is `inspectorHeaderActionSize` square with `badgeRadius` corners.
  A selected action uses `editorListSelectedFillColor` with
  `editorListSelectedInkColor` ink; idle actions use `textMutedColor` ink, hover
  uses `buttonHoveredFillColor` and `textColor` ink. Keyboard focus is a 1 px
  `textMutedColor` outline. No accent fill, outline, or side stripe.
- Icons are `iconOpticalSizeCompact` tinted through `ColorImage`. Every action
  has a full accessible name and a tooltip; date tooltips explain the full-time order inside a day.
- Bind to the accepted LibraryModule options only. At most one sort action and one
  Group action are active across the Inspector.

### `StatsCard.qml`, `DateFilterSection.qml`, `StarRatingFilter.qml`

- Optional `headerActions` slot beside the title, loaded apart from the content,
  so a collapsed section keeps its actions. The slot is empty for other callers.
- Titles wrap. When the title and the actions do not fit on one line, the whole
  action row moves below the title. Do not clip the checkbox hit area.
- No theme accent and no `accentColor` property. Bars are `textMutedColor`; lens
  rank dots are `textColor`, then `textMutedColor`. The selected chip, row, or
  day tile is the `editorListSelectedFillColor` well with
  `editorListSelectedInkColor` text. Hover stays a `hoverColor` wash.
- `StarRatingFilter`: filled stars `textColor`, hover preview `textMutedColor`,
  other stars `ratingStarEmptyColor`.

### `DateCommitGraph.qml`

- Day cells use the neutral `dateGraphLevel0Color`..`dateGraphLevel4Color` ramp
  (`bgBaseColor` toward `textColor`). The selected day adds a 1 px `textColor`
  outline. No theme accent.

### `AlbumInspectorPanel.qml`

- Field order: capture date, import time, camera model, labels, rating, lens.
- The import-time section reuses `DateFilterSection` with `activityAvailable:
  false`: calendar tiles only, no activity graph and no style switch. It has its
  own day selection; it shares the renderer, not the selected value.
- The cards get no accent color. The active search filter row has no marker
  dot; its text names the filter.

### `ImageInspectorPanel.qml`

- The rating stars use the same inks as the rating filter. The AI description
  mark (`sparkles.svg`) is `textMutedColor` and its rule is `dividerColor`.

### `CollectionsPanel.qml`

- One `colBgPanel` surface (#1028): wordmark, the Search, Background Tasks,
  and All Photos rows, the Collections section with its tree, and the Import
  button at the foot. The edge in the gap to the workspace sets the width;
  a double-click sets the default width.
- The "Alcedo" wordmark keeps the theme accent (documented use).
- The selected row (tree or navigation) is the quiet `controlHoveredFillColor`
  well with unchanged `textColor` text in `fontWeightStrong`. No side stripe.
- Tree rows: chevron column, icon column (`folder-symlink.svg` for a mount
  root, `folder.svg` otherwise), name, count. Indent guides in
  `collectionsTreeGuideColor`; the guide of the collection that holds the
  selection in `collectionsTreeGuideActiveColor`. On hover the more button
  (`dots.svg`) takes the place of the count.
- Every icon of the sidebar and its rail (navigation rows, tree rows, sort,
  New collection, more button) is `textMutedColor`, as the editor side panel
  icons; selection or hover makes it `textColor`. The Import button keeps its
  filled-action ink. No pure white icon.
- The new-collection name field has a 1 px `textMutedColor` focus border and a
  neutral text selection.
- Import is the neutral filled action: `editorListSelectedFillColor` fill
  (darker on hover and press), text and icon in `editorListSelectedInkColor`.
  Its menu opens above it.
- States to check: no project; a project with no collection; deep tree with a
  long name; a selected mount root; an offline mount; the Collections section
  folded; a row menu open; a file drag over All Photos and over a row; a
  collection drag onto All Photos; the narrowest and the widest width.

### `CollectionsRail.qml`

- The folded sidebar in the Library: compact `IconActionButton`s on a
  `colBgPanel` rail. Import keeps the neutral filled action fill.
- A hover on All Photos or Collections shows the sidebar over the workspace
  with a 1 px `glassStrokeColor` outline.

### `ThumbnailEditMark.qml`, `ThumbnailStarRating.qml`

- Shared by the Library cards and the filmstrip tiles (DESIGN.md "Library
  thumbnail cards").
- The edit mark is a small chip on the top-right corner of the painted photo:
  `panel_icons/adjustments.svg` in `textColor` on a
  `thumbnailEditMarkFillColor` fill (12 px icon, 18 px chip; 10 px and 14 px
  when `compact`). It shows only for an edited photo, at every zoom level. Its
  tooltip has two lines: the relative edit time and the active Version name.
- The stars are `★`/`☆` in `dataFontFamily`: filled `textColor`, empty
  `ratingStarEmptyColor`, hover preview `textMutedColor`. As a control, the
  empty stars of an unrated photo fade in on card hover, and the filled stars
  of a new rating appear 30 ms apart with a short scale settle (a cut with
  `reduceMotion`). As display, only the filled stars show.

### `PhotoStackDisclosure.qml` and `PhotoStackActions.qml`

- Shared by classic, grouped, and justified Library cards. The display owner supplies the
  occurrence identity, matching counts, saved total, expansion, and temporary-cover state.
  QML retains no member list and never derives stack membership.
- User review (2026-11-13) requests the white `photo-stack.svg` icon and a bold number on
  a rounded dark translucent control. Use 24 px `inspectorHeaderActionSize` height,
  `spaceXs` padding, `photoStackBadgeFillColor` (black, alpha 180), and
  `photoStackBadgeTextColor` (white). Both themes use the same photo-overlay colors.
  Numbers use Manrope, strong title/body sizes, and tabular figures. Collapsed: `3`;
  expanded: `2/3`; filtered: `3 matched` or `2/3 matched`. Positions count only matching
  members in this group. If the full label cannot fit, keep the ratio and move matched
  status to the tooltip, as explicitly approved. Tooltip/accessibility text retain exact
  fragment, query, and saved counts and identify a temporary cover.
- The pointer overlay reserves disclosure presses before rating, drag selection, or photo
  activation. A keyboard-focused disclosure handles Space and Enter itself. Group-header
  collapse remains a separate action.
- All stack actions live in one `Stack` submenu. Group into Stack, Ungroup Stack,
  Add Selected to Stack, Remove from Stack, Set as Stack Cover, Move Up/Down in Stack,
  Split Stack, and the two Expand/Collapse actions. The two stack-selection entries were
  removed by the user review of 2026-11-14.
  The all-stacks action says All Matched Stacks with a filter. Split uses the right-clicked
  member in cover-first order; singleton sides become ordinary photos. Both surviving stacks
  expand after a split. Set as Stack Cover moves the photo first, and moving across the first
  position updates the cover.
- Menu validity comes from the C++ command owner. Confirm full saved totals before ungrouping
  hidden members. Cover tooltips explain project-wide scope.
- Review classic and justified flat layouts and grouped classic, both themes, English and
  Chinese, all eight zoom levels, a narrow window, pointer and keyboard, `reduceMotion`,
  temporary covers, hidden selection, command refusal, and failed save with Retry Save.

### `ThumbnailGridView.qml`

- Selected card: the normal card fill and a 2 px `textColor` outline, the same
  as `AlbumSectionView`. No `selectedTintColor` wash and no accent border.
- The edit mark chip is on the top-right corner of the photo at every zoom
  level, left of the problem dot when the source is missing.
- 2 to 6 columns: the file name; the camera line; the date
  line with the capture date and labels on the left, the HDR chip, and the
  five-star control on the right. The input overlay hit-tests the stars: hover
  previews, a click rates that photo only, and a click on the current star
  clears it.
- 8 and 11 columns: one line with the file name and the filled stars; the file
  name elides first. A click on the stars selects the card.
- 14 columns: no caption.
- While the thumbnail loads, a 27 px `StaggeredGridMark` stands at the centre
  of the photo area (the same mark on justified tiles).
- A rating change updates the card in place: no model reset, so the cards and
  the scroll position stay (unless the rating sort, the rating group, or a
  rating filter is active).
- The HDR chip is neutral: `bgBaseColor` fill, 1 px `textMutedColor` border,
  `textColor` icon.

### `AlbumSectionView.qml`

- One vertical `ListView`: full-width group header rows of
  `librarySectionHeaderHeight` and photo rows whose height follows the zoom
  column metrics of `ThumbnailGridView.qml`.
- Headers have separate disclosure (`▸`/`▾` text action), title, and count
  roles. The title is one elided line with the full text as accessible name;
  the count is muted `dataFontFamily` caption text. No pill, badge, or dot.
- Photo cells use `cardSurfaceColor`, `hoverColor` on hover, and a neutral
  selection outline (2 px `textColor`); keyboard focus without selection is a
  1 px `textMutedColor` outline. No blue frame or tint.
- Photo cell: the edit mark chip on the top-right corner of the photo. Caption:
  at 2 to 6 columns the file name, and the capture date with the five-star
  control; at 8 and 11 columns one line with the file name and the filled stars
  (display only); at 14 columns no caption.
- Expand all and Collapse all are muted caption text actions above the list.

### `LibraryWorkspace.qml`

- The grouped mode loads `AlbumSectionView`; the flat mode keeps
  `ThumbnailGridView`.
- The header shows the path of the current collection (#1028): All Photos,
  then each collection, with a 12 px `chevron-right.svg` in `textMutedColor`
  between the parts. The parts above the current collection are muted and
  select their collection on click; the current collection is `textColor`
  in `fontWeightStrong`. A path of more than four parts folds its middle
  into "...".
- A query that replaces the result shows `StaggeredGridLoader` 150 ms after it
  starts (DESIGN.md "Library loading"). With no result shown (a collection
  switch), placeholder cards fill the grid area at the current zoom level and
  the empty state stays hidden. Over a kept result (a filter or search change),
  the grid dims to 30 % and a 72 px panel card at its centre holds the 3 x 3
  mark. An in-place refresh, such as a stack toggle or rating write, keeps
  the grid in place while the query runs. A failed query shows the error in
  `dangerColor` with a compact Retry `DialogActionButton`. A successful empty
  filtered result shows No Matching Photos.
- Load Project (empty Library) and the Export queue button are the neutral
  filled action of `CollectionsPanel.qml` (Import). No gradient and
  no `#457B9D`.
- The grid zoom slider has a `textColor` fill and handle on the `bgBaseColor`
  track. The Inspector resize handle shows `textMutedColor` on hover and drag.

### `EditorFilmstripThumbnailCard.qml`

- One caption line: the file name (middle elision). On the editing tile the
  caption sits on the `editorListSelectedFillColor` well and uses
  `editorListSelectedInkColor`.
- Edit mark: the chip on the top-right corner of the photo.
- Rating overlay: only the filled stars, white, at the bottom-right corner of
  the photo, on a short `bgDeepColor` shade over the bottom part of the image.
  No overlay and no shade for an unrated photo. Display only.
- The image is about 94 px high at the 168 px dock minimum.
- While the thumbnail loads, an `iconOpticalSize` `StaggeredGridMark` stands at
  the centre of the photo.

### Manual review

Review in Alcedo and Classic themes, at a narrow Inspector width, with the
Inspector closed, with collapsed groups, with a failed query, and with an empty
filtered result. Switch to a large collection and change a filter on it: the
placeholder grid and the compact mark appear, never No Photos Yet. No accent color is visible in the Library workspace except the
wordmark and the import progress ring. Check the cards at 4, 8, and 14 columns
in the flat and the grouped view (edit mark chip, stars, hover preview, star
click, no scroll jump after a rating),
and the filmstrip tiles (edit mark after a commit and after an undo to the
image root, star overlay, editing tile ink).


## Folder import (large folder import refactor)

### `FolderImportConfirmDialog.qml`

- The dialog opens as soon as a folder is chosen and starts
  `ImportExportHandler.folderScan` on a worker thread. It never waits for the
  scan before it appears.
- While the scan runs: a strong `dataFontFamily` summary with the live file
  count, the folder being read on one muted caption line (`ElideMiddle`, the
  documented exception: the text changes several times a second and must not
  change the dialog height), and an indeterminate `ThemedProgressBar`.
- Until the first batch of files arrives, the list well shows `SkeletonBlock`
  rows. Rows show the file name and, in a separate muted caption, the folder
  relative to the chosen folder. Rows are uniform-height, so both labels elide.
- After the scan: `%1 file(s) found` plus the muted note that only RAW files
  are imported. An empty or unreadable folder shows its message in the summary
  line and keeps the Import action disabled.
- The accent action reads `Scanning...` and stays disabled while the scan runs.

### `ImportProgressOverlay.qml`

- Ring and large count measure photos imported out of photos expected
  (`importTotal - importFailed - importDuplicates`). Rejected files and
  duplicates leave the expected total as the import runs.
- The phase caption and the `ThemedProgressBar` below it measure files checked
  out of all files. Phases: `Preparing files... a of b`, `Reading photos... a of
  b files checked`, `Saving to the library...`.
- The ring is indeterminate (render-thread `RotationAnimator`) at the start of
  preparing and while saving; the progress track is indeterminate while saving.
- Files that are not RAW are reported in a muted caption as skipped; only real
  failures use `dangerColor`. Cancel is hidden while saving.

### Manual review

Import a folder with tens of thousands of files of which most are not RAW, in
Alcedo and Classic themes: the dialog appears at once, the count and folder
line move while scanning, Import is available only after the scan, the overlay
appears immediately after Import, the expected total shrinks, the track keeps
moving, and the saving phase shows a spinning ring.

## Search palette (global search redesign plan, Phase GS4)

### `SearchPalette.qml`

- A modal panel on the blurred `overlayColor` backdrop. The shell is
  `bgDeepColor` with a 1 px `cardBorderColor` outline and `panelRadius`. The
  palette is `min(window width - 2 * searchPaletteWindowMarginX,
  searchPaletteMaxWidth)` wide and stays horizontally centered; the settings
  drawer opens inside that width. The height follows the content, up to
  `window height - 2 * searchPaletteWindowMarginY`, and the shell stays
  vertically centered.
- Input row: muted search icon, `fontSizeSection` text field, the muted
  caption `Natural language` for the semantic route (plain text, no pill), the
  settings `IconActionButton` (compact, `buttonSelectedFillColor` while the
  drawer is open), and the compact close `IconActionButton`
  (`qrc:/panel_icons/close.svg`). The Escape key also closes the palette.
- Section headers are uppercase muted captions (`fontWeightStrong`). Rows are
  `iconButtonHitSizeCompact` high, `controlRadiusSmall`, and use one quiet
  `hoverColor` highlight that both the pointer and Up / Down move. A filter row
  shows the category, the value, and the count (`dataFontFamily`) as three
  labels. The command row shows `Enter` at its right end.
- Photos: up to three 4:3 frames (`bgBaseColor`, 1 px `cardBorderColor`,
  `textMutedColor` outline on hover, never accent) with a
  `PreserveAspectCrop` thumbnail and the middle-elided file name below. Loading
  shows three `SkeletonBlock` frames. A missing source shows the muted `!` mark
  with a tooltip. Errors use `AlertBadge`; the hint and the empty text are muted
  body copy.
- Settings drawer: below the input row, above the sections. The muted
  `Search in` caption, the four `ThemeCheckBox` columns in one row, a divider,
  the `ThemeSwitch` row, and its muted caption. A divider closes the drawer.
  While natural-language search is on, the check boxes show the
  `ThemeCheckBox` disabled state; no reason text. The drawer folds with
  `motionFoldOpenMs` / `motionFoldCloseMs` (clip, height, and opacity, no
  slide); `reduceMotion` snaps.
- Footer: the `Enter` / `Search` key hint only, as a `textColor` key label and
  a muted action label.

### `ThemeSwitch.qml`

- Shared switch row: label left, track right. On: `editorListSelectedFillColor`
  track with an `editorListSelectedInkColor` knob. Off: `bgBaseColor` track,
  `cardBorderColor` hairline, `textMutedColor` knob. The knob moves in
  `motionFadeMs`. Hover uses the `buttonHoveredFillColor` well; keyboard focus
  a 1 px `textMutedColor` outline.

### Manual review

In Alcedo and Classic themes: open the palette with and without the settings
drawer, in a wide and in a narrow window; the disabled check boxes with
natural-language search on; empty query with and without recent
searches; a field query (loading frames, three previews, no matches, error); a
natural-language query (hint, rejected Enter); hover and Up / Down highlight;
a recommendation row, a recent search, and a photo click.

## Viewport render alert (#1056)

### `ViewportRenderAlert.qml`

- The whole editor viewport blurs (`BlurredOverlay` with the viewport stage as
  its source) and dims with `viewportAlertScrimColor`. A centered column of
  `viewportAlertWidth` stands on it with no card: `photo-off.svg`, the title
  in the empty-state headline style, one muted sentence, Show Details, and the
  buttons. The user chose this direction from three mocks (quiet card, frosted
  viewport, bottom bar) and asked for no red badge.
- Show Details opens the detail well under the toggle: the raw error text in
  `monoFontFamily`, selectable, eight lines, then an `AlcedoScrollBar` that
  stays shown. Copy (`clipboard.svg`) at the top right copies the whole text
  and its tooltip reads "Copied".
- Buttons are `DialogActionButton`s of `viewportAlertButtonHeight`: the main
  action `light` at the right, a second action `normal` at its left.

### `EditorAiDenoiseErrorCard.qml`

- Shows the `ai_denoise_*` error records of `editorSession.renderError`
  (#1304): the record title, the message of the category, and the raw error
  text as the detail of `ViewportRenderAlert`. Model not installed: Manage
  (main) and Turn Off AI Denoise. Every other category: Turn Off AI Denoise.

### `EditorWorkspace.qml` render error alert (#1299)

- A render error record of the photo scope (`editorSession.renderError`) shows
  in a second `ViewportRenderAlert` with the title of the record and its detail;
  no message line and no buttons. The AI Denoise card takes precedence.

### Manual review

In Alcedo and Classic themes, English and Chinese: each AI Denoise kind over a
light and a dark photo, and over a viewport with no frame yet; the minimum
window (960 x 640) and a wide window; Show Details closed and open with a long
error (the well scrolls), Copy, and a narrow viewport where the title wraps.

## Backend error dialog and error notice (#1299)

### `BackendErrorDialog.qml`

- A modal popup over the blurred window, the size of the viewport alert column
  plus `spaceLg` on each side, on `bgPanelColor` with `panelRadius`: the title
  (one sentence that names the condition), Show Details with the detail well of
  the viewport alert (no Copy icon in the well), and the buttons at the right
  (#1300): Copy Details (`normal`), Retry (`normal`, a record with a possible
  retry only), Quit (`normal`), and Use <backend> and Restart (`light`, the
  main action, a session on Vulkan only). Without another backend Quit is
  `light`. The dialog has no Close.
- A start record (#1302: the Vulkan start check failed, and the session runs on
  the fallback backend) has Copy Details, Try Vulkan Again (`normal`), and
  Continue (`light`, the main action) in place of Quit and Use <backend> and
  Restart.
- Settings > Acceleration: a stored Vulkan start override shows as one row,
  "Vulkan", the title of its error category, and Try Vulkan Again (`normal`).
- `appModules.errorRecords` opens it: one dialog for each category in a
  session; a second category shows after the first closes.

### `NotificationSnackbar.qml`

- `showError` shows the message in an `AlertBadge` inside the snackbar: the
  notice of an error record of the function scope. `show` keeps the neutral
  text.

### Manual review

In Alcedo and Classic themes, English and Chinese: the dialog with a short and
a long detail (the well scrolls), Copy Details, and the narrow window; two
backend categories one after the other; the error notice over the Library and
over the editor. `alcedo_main --test-error-record=device_lost` opens the dialog
with Use <backend> and Restart (#1300); the restart comes up on the fallback
backend, and Settings > Acceleration shows the override row.
