# Shell layout schema

GTK and Windows (WinUI) validate [version-1 layout documents](layout-document.md) against registered component and action schemas ([application shell](../../system/shell.md), [decision 0004](../../decision/0004-adopt-layout-documents-for-winui-shell-composition.md)). A shared component vocabulary fixes cross-shell type IDs, child counts, persistent-state participation, base action slots, and shared properties; each shell registers its supported shared subset alongside shell-specific types, property extensions, styling fields, and actions.

## Shared component vocabulary

### Shared component types

`template` is expanded before schema validation ([shell layout document](layout-document.md#template-expansion)) and is not a component type. Every shared type defaults to the `Main` surface:

| Type ID                         | Display name           | Category      | Children | Persistent state | Shared properties           | Base action slots                                            |
| ------------------------------- | ---------------------- | ------------- | -------- | :--------------: | --------------------------- | ------------------------------------------------------------ |
| `box`                           | Box                    | `Container`   | `0..*`   |        No        | `orientation`, `spacing`    | None                                                         |
| `split`                         | Split Pane             | `Container`   | `2..2`   |       Yes        | `orientation`               | None                                                         |
| `label`                         | Label                  | `Generic`     | `0..0`   |        No        | `text`                      | None                                                         |
| `actionButton`                  | Action Button          | `Generic`     | `0..0`   |        No        | `text`                      | `primaryAction`, `primaryLongPressAction`                    |
| `menuButton`                    | Menu Button            | `Generic`     | `0..0`   |        No        | `text`                      | None                                                         |
| `app.menuBar`                   | Menu Bar               | `Application` | `0..0`   |        No        | —                           | None                                                         |
| `track.table`                   | Track Table            | `Track`       | `0..0`   |        No        | —                           | None                                                         |
| `track.quickFilter`             | Quick Filter           | `Track`       | `0..0`   |        No        | —                           | None                                                         |
| `track.presentationButton`      | Presentation Button    | `Track`       | `0..0`   |        No        | `variant`                   | None                                                         |
| `track.coverArt`                | Cover Art              | `Track`       | `0..0`   |        No        | `placeholderStyle`          | None                                                         |
| `playback.transportButton`      | Transport Button       | `Playback`    | `0..0`   |        No        | `command`                   | None                                                         |
| `playback.soulButton`           | Soul Button            | `Playback`    | `0..0`   |        No        | `strokeWidth`, `glyphScale` | `primaryAction`, `primaryLongPressAction`, `secondaryAction` |
| `playback.seekSlider`           | Seek Slider            | `Playback`    | `0..0`   |        No        | —                           | None                                                         |
| `playback.timeLabel`            | Time Label             | `Playback`    | `0..0`   |        No        | `mode`                      | None                                                         |
| `playback.volumeControl`        | Volume Control         | `Playback`    | `0..0`   |        No        | —                           | None                                                         |
| `playback.outputDeviceSelector` | Output Device Selector | `Playback`    | `0..0`   |        No        | —                           | None                                                         |
| `status.activity`               | Activity Status        | `Status`      | `0..0`   |        No        | —                           | None                                                         |
| `status.trackCount`             | Track Count            | `Status`      | `0..0`   |        No        | —                           | None                                                         |
| `status.selectionInfo`          | Selection Info         | `Status`      | `0..0`   |        No        | —                           | None                                                         |
| `status.message`                | Status Message         | `Status`      | `0..0`   |        No        | —                           | None                                                         |

### Shared properties and action slots

| Component                             | Property           | Kind     | Accepted values                                                                          | Default     |
| ------------------------------------- | ------------------ | -------- | ---------------------------------------------------------------------------------------- | ----------- |
| `box`, `split`                        | `orientation`      | `Enum`   | `vertical`, `horizontal`                                                                 | `vertical`  |
| `box`                                 | `spacing`          | `Int`    | Any integer                                                                              | `0`         |
| `label`, `actionButton`, `menuButton` | `text`             | `String` | Literal visible text                                                                     | `""`        |
| `track.presentationButton`            | `variant`          | `Enum`   | `default`, `title`, `compact`                                                            | `default`   |
| `track.coverArt`                      | `placeholderStyle` | `Enum`   | `monogram`, `note`, `vinyl`, `equalizer`, `soul`                                         | `vinyl`     |
| `playback.transportButton`            | `command`          | `Enum`   | `play`, `pause`, `playPause`, `stop`, `next`, `previous`, `toggleShuffle`, `cycleRepeat` | `playPause` |
| `playback.soulButton`                 | `strokeWidth`      | `Double` | Any integer or floating-point number                                                     | `9.0`       |
| `playback.soulButton`                 | `glyphScale`       | `Double` | Any integer or floating-point number                                                     | `1.0`       |
| `playback.timeLabel`                  | `mode`             | `Enum`   | `combined`, `elapsed`, `duration`                                                        | `combined`  |

Action-capable components expose `primaryAction`, `primaryLongPressAction`, `secondaryAction`, and `secondaryLongPressAction` in `props` according to their enabled slot mask. Authoring `""` or `none` explicitly leaves a slot unbound and suppresses any shell default action. Action entries may declare `RequiresAnchor` and `PresentsMenu` capabilities.

### Shell extensions on shared types

Shells may add disjoint properties or widen action slots on shared types, but must never redefine a shared property name:

| Shared type                                 | GTK extensions                                                                               | Windows extensions                                                   |
| ------------------------------------------- | -------------------------------------------------------------------------------------------- | -------------------------------------------------------------------- |
| `box`                                       | `homogeneous`                                                                                | —                                                                    |
| `split`                                     | `position`, `initialPositionPercent`, `resizeStart`, `shrinkStart`, `resizeEnd`, `shrinkEnd` | `initialPositionPercent`                                             |
| `label`                                     | —                                                                                            | `textResourceKey`                                                    |
| `actionButton`                              | `icon`, `size`, `style`                                                                      | `glyph`, `textResourceKey`, plus `secondaryAction` slot              |
| `menuButton`                                | `icon`, `style`                                                                              | `menuId`, `glyph`, `textResourceKey`                                 |
| `track.table`                               | `view`, `groupCoverPlaceholderStyle`                                                         | —                                                                    |
| `track.coverArt`                            | `targetSize`, `forceSquare`, plus `widthRequest`, `heightRequest`, `cssClasses` layout props | —                                                                    |
| `playback.transportButton`                  | `showLabel`, `size`                                                                          | —                                                                    |
| `playback.soulButton`                       | `glyph` (`none`, `sigil`, `seal`), `showFullLogo`, plus `secondaryLongPressAction` slot      | `showGlyph`, plus default `secondaryAction`/`primaryLongPressAction` |
| `playback.seekSlider`                       | —                                                                                            | `presentation`                                                       |
| `playback.volumeControl`                    | `orientation`                                                                                | `presentation`                                                       |
| `status.activity`                           | `variant`, `idleBehavior`, `maxTextChars`                                                    | —                                                                    |
| `status.trackCount`, `status.selectionInfo` | —                                                                                            | `variant`                                                            |

## GTK layout schema

GTK compiles built-in `classic` (`default_layout.yaml`) and `modern` (`modern_layout.yaml`) presets and supports user-customized presets in `<config>/layouts/<preset-id>.yaml`.

### GTK component types

Shared types are shown in **bold**:

| Family                        | Registered type IDs                                                                                                                                                                                                                                                                                                                                          |
| ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| Container and decorator       | **`box`**, `centerBox`, `collapsibleSplit`, `responsiveClass`, `scroll`, `separator`, `spacer`, **`split`**, `tabs`                                                                                                                                                                                                                                          |
| Generic, application, library | **`actionButton`**, **`app.menuBar`**, **`label`**, **`menuButton`**, `library.listTree`, `library.openLibraryButton`, `workspace.withDetailPane`                                                                                                                                                                                                            |
| Track                         | **`track.coverArt`**, `track.detailScope`, `track.detailUndoBar`, `track.fieldGrid`, **`track.presentationButton`**, **`track.quickFilter`**, `track.selectionRegion`, **`track.table`**, `track.tagEditor`                                                                                                                                                  |
| Playback                      | `playback.audioPipelinePanel`, `playback.currentArtistLabel`, `playback.currentTitleLabel`, `playback.image`, **`playback.outputDeviceSelector`**, `playback.qualityIndicator`, **`playback.seekSlider`**, **`playback.soulButton`**, `playback.soulPlayPauseButton`, **`playback.timeLabel`**, **`playback.transportButton`**, **`playback.volumeControl`** |
| Status                        | **`status.activity`**, **`status.message`**, `status.nowPlaying`, `status.playbackDetails`, **`status.selectionInfo`**, **`status.trackCount`**                                                                                                                                                                                                              |

GTK dialect rules:

- **Split sizing:** Without a saved divider position, `split` uses an integer `position` from `0` through `2147483647` in logical pixels. If `position` is missing or outside that range, GTK uses `initialPositionPercent` as a fraction of the allocation, or automatic sizing if the fraction is absent. Set **Position** to `-1` in the editor to clear a fixed position without losing the percentage. For `split` and `collapsibleSplit`, GTK clamps fractions to `[0, 1]` and rounds to the nearest logical pixel before applying pane constraints.
- **Tab labels:** A non-empty `layout.icon` displays an icon instead of the title. Set it to `""` to clear an inherited icon. A missing `layout.title` falls back to the node ID, then `[Untitled]`; an explicit `""` leaves the title blank.
- **Styling and surfaces:** Accepts `layout.cssClasses` (`string` or `sequence<string>`) and rejects Windows-only `styleKey` and `surface`. `tooltip` subtrees admit only components whose surface mask includes `Tooltip`, and never attach interactive action bindings.
- **Cover-art placeholders:** `track.table` defaults `groupCoverPlaceholderStyle` to `monogram`, `track.coverArt` defaults `placeholderStyle` to `vinyl`, and `playback.image` defaults `placeholderStyle` to `equalizer` (unknown tokens fall back to the component default; `playback.image` on a `Tooltip` surface hides when no decoded artwork is available).

### GTK action IDs

| Action ID                           | Category  | Capabilities                     |
| ----------------------------------- | --------- | -------------------------------- |
| `playback.play`                     | Playback  | None                             |
| `playback.pause`                    | Playback  | None                             |
| `playback.playPause`                | Playback  | None                             |
| `playback.stop`                     | Playback  | None                             |
| `playback.next`                     | Playback  | None                             |
| `playback.previous`                 | Playback  | None                             |
| `playback.toggleShuffle`            | Playback  | None                             |
| `playback.cycleRepeat`              | Playback  | None                             |
| `playback.showOutputDeviceSelector` | Playback  | `RequiresAnchor`, `PresentsMenu` |
| `shell.showSystemMenu`              | Shell     | `RequiresAnchor`, `PresentsMenu` |
| `shell.showSoul`                    | Shell     | None                             |
| `shell.editLayout`                  | Shell     | None                             |
| `workspace.revealCurrentTrack`      | Workspace | None                             |
| `track.presentProperties`           | Tracks    | None                             |
| `track.editTags`                    | Tracks    | `RequiresAnchor`, `PresentsMenu` |
| `track.orderMoveUp`                 | Tracks    | None                             |
| `track.orderMoveDown`               | Tracks    | None                             |
| `track.orderMoveToTop`              | Tracks    | None                             |
| `track.orderMoveToBottom`           | Tracks    | None                             |
| `track.orderReset`                  | Tracks    | None                             |
| `track.orderForgetHidden`           | Tracks    | None                             |

Gio action export skips `RequiresAnchor` and `PresentsMenu` actions unless the context provider supplies a valid anchor widget.

## Windows layout schema

### Shipped Windows presets

WinUI ships two version-1 layout documents on disk beside the executable (with no templates, disjoint node IDs, and no user layout editor):

| Preset  | Preset ID         | Packaged path beside executable             |
| ------- | ----------------- | ------------------------------------------- |
| Modern  | `windows.modern`  | `Assets\Layout\windows_modern_layout.yaml`  |
| Classic | `windows.classic` | `Assets\Layout\windows_classic_layout.yaml` |

### Windows component types and properties

Shared types are shown in **bold**:

| Family    | Registered type IDs                                                                                                                                                                                          |
| --------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| Container | **`box`**, **`split`**                                                                                                                                                                                       |
| Shell     | **`app.menuBar`**, `windows.inspectorPane`, `windows.libraryPath`, `windows.navigationPane`, `windows.statusBar`, `windows.titleBar`                                                                         |
| Track     | **`track.coverArt`**, `track.detail`, **`track.presentationButton`**, **`track.quickFilter`**, **`track.table`**                                                                                             |
| Playback  | `playback.nowPlayingInfo`, **`playback.outputDeviceSelector`**, **`playback.seekSlider`**, **`playback.soulButton`**, **`playback.timeLabel`**, **`playback.transportButton`**, **`playback.volumeControl`** |
| Status    | **`status.activity`**, **`status.message`**, **`status.selectionInfo`**, **`status.trackCount`**                                                                                                             |
| Generic   | **`actionButton`**, **`label`**, **`menuButton`**                                                                                                                                                            |

Windows-specific component properties:

| Component                                   | Property                 | Kind     | Accepted values                                                                             | Default          |
| ------------------------------------------- | ------------------------ | -------- | ------------------------------------------------------------------------------------------- | ---------------- |
| `split`                                     | `initialPositionPercent` | `Double` | Any integer or floating-point number                                                        | `0.5`            |
| `windows.navigationPane`                    | `presentation`           | `Enum`   | `navigationView`, `tree`                                                                    | `navigationView` |
| `playback.seekSlider`                       | `presentation`           | `Enum`   | `overlay`, `inline`                                                                         | `inline`         |
| `playback.volumeControl`                    | `presentation`           | `Enum`   | `flyout`, `inline`                                                                          | `flyout`         |
| `status.trackCount`, `status.selectionInfo` | `variant`                | `Enum`   | `status`, `summary`                                                                         | `status`         |
| `actionButton`, `menuButton`                | `glyph`                  | `String` | Glyph string                                                                                | `""`             |
| `label`, `actionButton`, `menuButton`       | `textResourceKey`        | `String` | MRT resource key (falls back to `text`; sets tooltip/automation name when `glyph` is shown) | `""`             |
| `playback.soulButton`                       | `showGlyph`              | `Bool`   | `true`, `false`                                                                             | `true`           |
| `menuButton`                                | `menuId`                 | `Enum`   | `modernOverflow`, `nowPlayingOverflow`                                                      | `modernOverflow` |

Structural invariants in Windows documents:

- **Child counts:** `box`, `windows.titleBar`, and `windows.statusBar` accept `0..*` children; `split` requires `2`; `windows.inspectorPane` requires `1`; `windows.navigationPane` requires `1` in `navigationView` presentation and `0` in `tree` presentation; all other types require `0`.
- **Required node IDs:** `track.detail`, `track.table`, `windows.inspectorPane`, and `windows.navigationPane` must declare a non-empty unique `id` so shell switches can reconcile view state.
- **Width-owning panes:** `windows.inspectorPane` and `tree`-mode `windows.navigationPane` size and collapse themselves from [Windows desktop state](../windows/desktop-state.md); author them inside a `box` without `hexpand` or `widthRequest`.

### Windows action IDs

| Action ID                           | Category | Capabilities                     |
| ----------------------------------- | -------- | -------------------------------- |
| `library.open`                      | Library  | `RequiresAnchor`                 |
| `library.rescan`                    | Library  | None                             |
| `shell.toggleInspector`             | Shell    | None                             |
| `shell.showSystemMenu`              | Shell    | `RequiresAnchor`, `PresentsMenu` |
| `shell.showSoul`                    | Shell    | None                             |
| `playback.play`                     | Playback | None                             |
| `playback.pause`                    | Playback | None                             |
| `playback.playPause`                | Playback | None                             |
| `playback.stop`                     | Playback | None                             |
| `playback.next`                     | Playback | None                             |
| `playback.previous`                 | Playback | None                             |
| `playback.toggleShuffle`            | Playback | None                             |
| `playback.cycleRepeat`              | Playback | None                             |
| `playback.showOutputDeviceSelector` | Playback | `RequiresAnchor`, `PresentsMenu` |

WinUI also registers `workspace.revealCurrentTrack` and `track.orderMove*` directly in its accelerator action handler map without exposing them as layout action slots ([keyboard map](keymap.md)).

Only `actionButton` and `playback.soulButton` accept action slots (`primaryAction` -> `Click`/`Tapped`, `secondaryAction` -> `RightTapped`, `primaryLongPressAction` -> completed `Holding`; `secondaryLongPressAction` is unsupported on Windows). `playback.soulButton` defaults `secondaryAction` to `shell.showSystemMenu` and `primaryLongPressAction` to `shell.showSoul`; leaving `primaryAction` unbound preserves its native play/pause gesture, whereas binding `primaryAction` replaces play/pause.

### Windows layout fields, XAML elements, and themed surfaces

In addition to common `layout` fields (`hexpand`/`vexpand` -> star vs auto Grid slot; `halign`/`valign` -> XAML alignment; `widthRequest`/`heightRequest` -> `MinWidth`/`MinHeight`; `visible` -> collapse gate), Windows accepts `styleKey` (a non-empty XAML `Style` key in `RootGrid.Resources` compatible with the constructed element's type) and `surface` (a themed background slot), and rejects `cssClasses` and authored `tooltip` subtrees.

| Constructed XAML element | Component types                                                                                                                                                                        |
| ------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Grid`                   | `box`, `split`, `windows.titleBar`, `windows.statusBar`, `windows.inspectorPane`, `windows.navigationPane` (`tree`), `track.quickFilter`, `playback.nowPlayingInfo`, `status.activity` |
| `ScrollViewer`           | `track.detail`, `track.table`                                                                                                                                                          |
| `Border`                 | `track.coverArt`                                                                                                                                                                       |
| `NavigationView`         | `windows.navigationPane` (`navigationView`)                                                                                                                                            |
| `MenuBar`                | `app.menuBar`                                                                                                                                                                          |
| `Button`                 | `track.presentationButton`, `playback.transportButton`, `playback.soulButton`, `playback.outputDeviceSelector`, `playback.volumeControl` (`flyout`), `actionButton`, `menuButton`      |
| `Slider`                 | `playback.seekSlider`, `playback.volumeControl` (`inline`)                                                                                                                             |
| `TextBlock`              | `label`, `playback.timeLabel`, `status.message`, `status.selectionInfo`, `status.trackCount`, `windows.libraryPath` _(owns no background; rejects `surface`)_                          |

Shipped `RootGrid.Resources` style keys are `ChromeLessButtonStyle` (`Button`), `ModernTitleBarStyle`, `ModernTrackControlsStyle`, `ModernInspectorStyle`, `ModernNowPlayingStyle`, `ModernNowPlayingRowStyle`, `ClassicPlaybackStripStyle`, `ClassicToolbarStyle`, `ClassicInspectorStyle`, `ClassicStatusBarStyle` (`Grid`), `ModernInspectorCoverStyle`, `ClassicInspectorCoverStyle` (`Border`), `ModernSeekOverlayStyle` (`Slider`), and `ModernLibraryPathStyle`, `ModernSubduedTextStyle`, `ModernTimeLabelStyle` (`TextBlock`). `track.table` additionally requires frame-owned `TrackHeaderCellTemplate` and `TrackRowTemplate`.

Themed `layout.surface` slots resolve against `windows-theme.yaml` ([Windows desktop state](../windows/desktop-state.md)):

| `layout.surface` slot | Theme token                   | Default stock fallback                |
| --------------------- | ----------------------------- | ------------------------------------- |
| `window`              | `shared.windowBackground`     | Stock chrome                          |
| `surface`             | `shared.surface`              | Stock chrome                          |
| `modern.navigation`   | `modern.navigationBackground` | Stock chrome                          |
| `modern.inspector`    | `modern.inspectorBackground`  | `CardBackgroundFillColorDefaultBrush` |
| `modern.nowPlaying`   | `modern.nowPlayingBackground` | `CardBackgroundFillColorDefaultBrush` |
| `classic.toolbar`     | `classic.toolbarBackground`   | `CardBackgroundFillColorDefaultBrush` |
| `classic.tree`        | `classic.treeBackground`      | `ApplicationPageBackgroundThemeBrush` |
| `classic.statusBar`   | `classic.statusBackground`    | `CardBackgroundFillColorDefaultBrush` |

Windows validates a preset as one atomic candidate in deterministic pre-order (`actions` -> `props` -> `layout` -> `children` count -> child traversal), rejecting the whole document on `UnknownComponentType`, `UnsupportedLayoutField`, `InvalidLayoutFieldValue`, `UnknownProperty`, `InvalidPropertyValue`, `ChildCountBelowMinimum`, `ChildCountAboveMaximum`, `MissingRequiredId`, `DuplicateNodeId`, `UnsupportedActionSlot`, `UnknownAction`, or `UnsupportedSurface`.

## Compatibility

Component type IDs, property names, and action IDs carry no separate schema version; renaming or removing an ID invalidates customized GTK layouts or `shortcuts` overrides and requires coordinated schema and preset updates.

## Related documents

- [Shell layout document](layout-document.md)
- [Keyboard map](keymap.md)
- [Windows desktop state](../windows/desktop-state.md)
- [Application shell](../../system/shell.md)
- [Windows desktop frontend](../../system/frontend/windows.md)
- [Decision 0004: Adopt layout documents for WinUI shell composition](../../decision/0004-adopt-layout-documents-for-winui-shell-composition.md)
