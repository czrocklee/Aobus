# Track browsing and layout

Interactive browsing projects library Lists and track sources into navigable trees, grouped and sorted track tables, per-List preset preferences, and responsive column layouts without mutating source membership. Built-in preset slugs live in [track presets](../../reference/presentation/track-preset.md), field capabilities in [track fields](../../reference/library/model/track-field.md), and persisted YAML schemas in [persisted presentation state](../../reference/presentation/persisted-state.md).

## List-navigation tree

`buildListTreeProjection(snapshot)` (`ListTreeProjection` under `app/uimodel/include/ao/uimodel/library/list/`) synchronously converts a runtime `rt::ListNode` snapshot into a disposable hierarchy consumed by GTK, WinUI, and TUI without frontend-specific parent traversal or cycle risks:

- **System root and saved roots:** every projection starts with one independent `All Tracks` system root (`rt::kAllTracksListId`) with an invalid parent and no saved-List children, followed by saved roots in ascending `ListId` order. Saved Lists share one node shape; hierarchy comes solely from `parentId`, not a separate Folder kind.
- **Parent validation and cycle breaking:** a snapshot `parentId` becomes the effective navigation parent only when it names another retained saved List and is not self. Missing, invalid, virtual, or self parents become invalid effective parents (promoting the List to a saved root while its runtime track source still derives from `All Tracks`). Every parent cycle is broken deterministically by promoting the lowest `ListId` in that cycle to a saved root while preserving the remaining cycle edges.
- **Reciprocity and sibling order:** every non-root saved row's `parentId` matches its parent's `childIds`, every root appears in `rootIds` and in no `childIds`, siblings sort by ascending `ListId` regardless of snapshot order or display name, and each retained ID appears at most once.
- **Frontend tree updates:** GTK builds native tree models with a visual root separator; TUI flattens the projection in preorder with indentation and local expression captions; WinUI rebuilds `NavigationView` / `TreeView` only after a committed library reset, List upsert (including saved-order edits), or List deletion while suppressing selection callbacks, preserving surviving expansion, expanding ancestors of the active List, and falling back to `All Tracks` if the active List was deleted.

## Track-list presentation, grouping, and sorting

A `TrackPresentationSpec` shapes grouping, sorting, visible fields, and redundant-field suppression without changing track-source membership:

- **Base sort and header override:** each spec carries a `presetId`, base `sortBy` (`TrackSortTerm` list), and optional `optColumnSort` (`TrackField` + direction, allowed in workspace view snapshots but excluded from custom-preset definitions). `effectiveSortBy()` maps `optColumnSort` through `trackSortFieldForColumn` ahead of remaining base terms; columns whose sort key is `TrackNumber` (including `DisplayTrackNumber`) insert `DiscNumber` ahead of `TrackNumber` in the same direction, while the header indicator stays on the clicked column. Empty effective sort on a flat view preserves source order, and all sorts are stable relative to source order.
- **Structured group headings:** runtime group headers populate three structured slots (`MissingTrackValueKind`, `VariousArtists`, raw text, or numeric year) resolved by UIModel through `MessageCatalog`. `Album` groups key by `(album artist, album)` and `Work` groups by `(composer, work)`. An `Album` group with an empty album artist keeps that empty identity (merging distinct same-titled albums that lack an album artist), while its secondary slot shows the artist held by strictly more than half of the group's artist-bearing tracks (using its first row's spelling), `VariousArtists` when no artist has a strict majority, or the missing-artist label when no track names an artist.
- **Group identity versus collation keys:** text display, group merging, and sort order use distinct representations:

  ```text
  display text             = admitted NFC text
  group identity           = NFC(Default_Case_Folding(unstripped text))
  ordering input           = NFC(Default_Case_Folding(article-stripped text))
  interactive ordering key = ICU(locale, secondary, non-ignorable punctuation, case-off, numeric-off).sortKey(ordering input)
  non-locale ordering key  = UTF-8 bytes(ordering input)
  ```

  Group identity is locale-independent (first row in final projection order supplies visible casing), whereas leading English articles (`the`, `a`, `an`) are stripped only from `ordering input` so `The Doors` and `Doors` sort adjacent without merging into one group. GTK and WinUI bind their startup locale; TUI may replace the ordering policy live, causing `ViewService` to rebuild active projections. Grouped sorting compares configured grouping keys first (filling missing compound keys in the first grouping term's direction, or ascending), then full unstripped group identity (keeping secondary-strength width/kana ties contiguous), then effective row sort with grouping fields removed.

- **Section order, playback launch, and custom-view capture:** group section order uses `trackGroupSortBy` over base `sortBy`, so a header override sorts rows within sections without reversing sections. Launching playback detaches a flat `effectiveSortBy()` projection without groups. `CustomPresentationEditorModel` (GTK Create Custom View) folds a non-grouping `optColumnSort` into the new base `sortBy` only if section order is unchanged, and clears `optColumnSort`.
- **Field-specific comparators and row projections:** numeric fields (including movement number) use typed numeric comparators, never lexical collation; manifest file size and modified time are display-only. `RecordingYear` compares year, while `RecordingDate` compares `(year, month, day)` (`0` for unknown parts, present dates preceding absent dates in both directions). Credit category columns (`Conductor`, `Ensemble`, `Soloist`) store, sort, and group only by first-name text plus localized `+N` duplicate-inclusive count, are never suppressed as heading-redundant, and never cache full credit lists on rows. Classical presets prefix `Composer -> Work -> RecordingYear -> Year -> Album -> Movement -> DiscNumber -> TrackNumber -> Title` with their grouping key so performances stay contiguous and movements sort numerically.
- **Row display fallbacks and GTK row caching:** `TrackRowField` formats raw values (and [tag labels](authoring.md#tag-display)) without placeholder text. AppKit displays stored titles verbatim; WinUI and TUI fall back from empty title → resolved filename → localized track-ID label, dimming only empty-cell `-` placeholders. AppKit and WinUI build `TrackDisplayIndex` over contiguous non-empty group sections so group headers occupy display coordinates without becoming selectable or playable tracks. GTK keys `TrackListItem` weakly by `TrackId` without loading metadata until cell bind, and `TrackRowCache` omits path resolution unless `File Path` is visible — upgrading shared `TrackRowObject`s in place from a fresh snapshot (or refreshing the whole row if the revision advanced) and closing read transactions before emitting GTK notifications.

## Per-List presentation preferences and recommendation

`ListPresentations` maps a base `ListId` (never `(ListId, filterExpression)` and never stored inside library List records) to a preferred `TrackPresetId`; `Auto` is the absence of an entry.

- **Eligibility and source-aware recommendation:** built-in `list-order` (`Manual Order`) is ineligible on `All Tracks`, while custom flat unsorted presets remain eligible. When a List has no saved preference or its stored preset is unavailable or ineligible, opening resolves a source-aware recommendation without erasing a stored custom key:

  | Parsed local-filter variable signal (first match wins)       | Recommended preset    |
  | ------------------------------------------------------------ | --------------------- |
  | `Work`                                                       | `Classical Works`     |
  | `Composer`                                                   | `Classical Composers` |
  | `Sample rate`, `bit depth`, or `bitrate`                     | `Technical`           |
  | `Tag`                                                        | `Tagging`             |
  | `Genre` or `year`                                            | `Albums`              |
  | `Album artist`                                               | `Artists`             |
  | `Artist`, `album`, empty/invalid expression, or `All Tracks` | `Albums`              |

  `Manual Order` is never auto-recommended; users select it explicitly or via the New Playlist template.

- **Workspace navigation precedence:** plain-list navigation passes the resolved preference or recommendation to `WorkspaceService` as `NewViewDefault` (ignored when reusing an unfiltered view, applied when creating one; see [workspace](../workspace.md)). Workspace session restore and Back/Forward replay exact recorded `TrackPresentationSpec`s without consulting or writing preferences. Selecting a preset in a picker commits to workspace history before pinning the base List's preference; column-header sorts and quick filters change neither. WinUI's List editor writes the preference after saving the List and navigates with `Override` so even a reused view adopts the edited choice; TUI and AppKit List editors have no preset picker and preserve existing pins.
- **Deletion cleanup and persistence:** committed `LibraryChangeSet` List deletions remove matching preference keys (full library resets clear the map), and `restore()` prunes IDs absent from live library Lists while keeping virtual List IDs; loading a file whose `libraryId` differs retains only virtual-List entries. Preferences persist in `trackView.presentations` (`version: 1` + `libraryId`) inside per-library `gtk_layout.yaml`, `tui_layout.yaml`, `winui_layout.yaml`, and AppKit's shared `appkit-workspace.yaml` (borrowing the runtime `ConfigStore` so sibling groups survive, suppressing save callbacks during bulk startup load, and never overwriting a group that failed validation on load).

## Track-column layout and width solving

UIModel owns platform-neutral column alignment, sizing roles, visibility merging, and width allocation (`TrackColumnDefaults`, `TrackColumnWidthSolver`, and `TrackColumnLayouts`):

- **Alignment and canonical sizing:** bounded numeric, duration, technical scalar, timestamp, and display-track-number fields end-align; text and composite fields start-align. Each field is either fixed-width (`width > 0`, `weight = -1`) or flexible (`width = -1`, finite `weight > 0` rounded to `0.001` steps with minimum `0.001`); persisted entries whose dimensions disagree with the field's sizing role are rejected.
- **Presentation availability, visibility, and order:** the active presentation's authored spec defines available fields, default order, and heading-redundant fields (available to show, hidden by default unless authored in the visible list). Per-List `TrackColumnState` records `visibility` (`default`, `show`, or `hide`; version 1 deserialization also accepts legacy boolean `visible` where `true` = `default` and `false` = `hide`) and optional canonical geometry. Positioned entries appear first in stored order, followed by unpositioned visible fields in presentation order. Toggling visibility preserves existing dimensions and order without creating a position; WinUI's `Columns…` menu rejects hiding the last visible column.
- **Solver and user resize:** the solver allocates fixed widths, reserves flexible minimums, and distributes remaining viewport width by normalized weight, pinning shares that fall below minimum and redistributing the remainder (preserving horizontal overflow when minimums exceed the viewport, leaving trailing space unassigned when all visible columns are fixed, and using preferred widths before a valid viewport exists). Resizing a flexible column absorbs the delta from flexible columns on the right first and then the left without violating minimums; resizing a fixed column updates its fixed width directly.
- **Per-library persistence and unit isolation:** `trackView.columnLayouts` (`version: 1` + `libraryId`, using the same live-List and `libraryId` pruning rules as `ListPresentations`) stores desktop geometry in `gtk_layout.yaml` and `winui_layout.yaml`, and terminal-cell geometry (clamped to `[8, 160]` cells and committed only on uncancelled pointer release) in `tui_layout.yaml`, with no pixel-to-cell conversion between desktop and terminal stores.

## Related documents

- [Presentation](README.md)
- [Filtering and completion](filtering-and-completion.md)
- [Track and List-order authoring](authoring.md)
- [Workspace](../workspace.md)
- [Sources and projections](../library/sources-and-projections.md)
- [Track presentation presets](../../reference/presentation/track-preset.md)
- [Persisted presentation state](../../reference/presentation/persisted-state.md)
