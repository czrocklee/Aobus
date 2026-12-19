# Keyboard map

Aobus expresses keyboard shortcuts in a platform-neutral `KeyChord` text syntax shared across GTK, TUI, and Windows `shortcuts` override groups. Runtime merge, conflict detection, shortcut editors, and shell dispatch belong to [application shell](../../system/shell.md).

## Chord syntax

A canonical chord consists of zero or more modifiers in fixed order followed by one key token:

```text
[Ctrl+][Shift+][Alt+][Super+]key
```

Modifier parsing is case-insensitive and normalizes aliases to the canonical spelling:

| Canonical | Accepted aliases                         |
| --------- | ---------------------------------------- |
| `Ctrl`    | `Ctrl`, `Control`, `Primary`             |
| `Shift`   | `Shift`                                  |
| `Alt`     | `Alt`, `Option`                          |
| `Super`   | `Super`, `Meta`, `Cmd`, `Win`, `Windows` |

Single ASCII letters normalize to uppercase (`c` -> `C`), digits and punctuation are preserved verbatim, and the literal plus key is written `+` (unmodified) or `Ctrl++` (modified; `Ctrl+` is invalid because it lacks a key token). Named keys and `F1`–`F24` match case-insensitively:

| Canonical                  | Accepted aliases               |
| -------------------------- | ------------------------------ |
| `Enter`                    | `Enter`, `Return`              |
| `Escape`                   | `Escape`, `Esc`                |
| `Delete`                   | `Delete`, `Del`                |
| `Backspace`                | `Backspace`                    |
| `Tab`, `Space`             | `Tab`, `Space`                 |
| `Insert`                   | `Insert`, `Ins`                |
| `Left` `Right` `Up` `Down` | Exact names (case-insensitive) |
| `Home` `End`               | Exact names (case-insensitive) |
| `PageUp`                   | `PageUp`, `PgUp`               |
| `PageDown`                 | `PageDown`, `PgDown`, `PgDn`   |
| `F1`–`F24`                 | `F1`–`F24` (e.g. `f12`)        |

Transport media keys use `Media:<Name>`. Known suffixes `Play`, `Pause`, `Stop`, `Next`, and `Prev` normalize case-insensitively (`media:play` -> `Media:Play`). Bare `Media:` is not a transport key, and any unrecognized key or `Media:` suffix preserves its exact authored case (for example, `F25` and `f25` remain distinct tokens).

## Shipped defaults

### Desktop defaults (GTK and Windows)

| Action ID                      | Default chords                        |
| ------------------------------ | ------------------------------------- |
| `playback.playPause`           | `Ctrl+P`, `Media:Play`, `Media:Pause` |
| `playback.stop`                | `Media:Stop`                          |
| `playback.next`                | `Ctrl+Right`, `Media:Next`            |
| `playback.previous`            | `Ctrl+Left`, `Media:Prev`             |
| `playback.toggleShuffle`       | `Ctrl+U`                              |
| `playback.cycleRepeat`         | `Ctrl+R`                              |
| `workspace.revealCurrentTrack` | `Ctrl+L`                              |
| `track.orderMoveUp`            | `Alt+Up`                              |
| `track.orderMoveDown`          | `Alt+Down`                            |
| `track.orderMoveToTop`         | `Alt+Home`                            |
| `track.orderMoveToBottom`      | `Alt+End`                             |

`Ctrl+,` is a fixed GTK application accelerator for Preferences outside the editable keymap.

### TUI defaults

TUI defines an independent terminal keymap (where canonical `C` means unmodified `c`, and `Shift+C` means uppercase `C`):

| Action ID                             | Default chords     |
| ------------------------------------- | ------------------ |
| `tui.shell.openSettings`              | `,`                |
| `tui.shell.quit`                      | `Shift+Q`          |
| `tui.shell.toggleListChooser`         | `L`                |
| `tui.shell.toggleTrackDetail`         | `D`                |
| `tui.detail.focus`                    | `Shift+D`          |
| `tui.shell.toggleAudioQuality`        | `A`                |
| `tui.shell.toggleOutputDevices`       | `O`                |
| `tui.shell.togglePresentationChooser` | `P`                |
| `tui.shell.toggleNotifications`       | `N`                |
| `tui.shell.showHelp`                  | `?`, `F1`          |
| `tui.shell.openCommandPalette`        | `:`                |
| `tui.workspace.switchFocus`           | `Tab`, `Shift+Tab` |
| `tui.workspace.beginPanelResize`      | `Ctrl+W`           |
| `tui.workspace.togglePinnedLists`     | `Shift+L`          |
| `tui.navigation.openGoTo`             | `G`                |
| `tui.navigation.currentArtist`        | _(unbound)_        |
| `tui.navigation.currentAlbum`         | _(unbound)_        |
| `tui.navigation.back`                 | _(unbound)_        |
| `tui.navigation.forward`              | _(unbound)_        |
| `tui.library.openQuickFilter`         | `/`                |
| `tui.library.editQuickFilter`         | `Shift+F`          |
| `tui.library.clearFilter`             | `Shift+C`          |
| `tui.library.reloadActiveList`        | `Shift+R`          |
| `tui.library.scan`                    | _(unbound)_        |
| `tui.library.scanCancel`              | _(unbound)_        |
| `tui.library.selectToggle`            | `M`                |
| `tui.library.selectVisual`            | `V`                |
| `tui.library.selectAll`               | `Shift+A`          |
| `tui.library.selectClear`             | `U`                |
| `tui.library.editProperties`          | `E`                |
| `tui.library.editTags`                | `T`                |
| `tui.library.playSelection`           | `Enter`            |
| `track.orderMoveUp`                   | `Alt+Up`           |
| `track.orderMoveDown`                 | `Alt+Down`         |
| `track.orderMoveToTop`                | `Alt+Home`         |
| `track.orderMoveToBottom`             | `Alt+End`          |
| `tui.library.previousRow`             | `K`                |
| `tui.library.nextRow`                 | `J`                |
| `tui.library.previousSection`         | `{`                |
| `tui.library.nextSection`             | `}`                |
| `tui.playback.seekBackward`           | `Left`, `[`        |
| `tui.playback.seekForward`            | `Right`, `]`       |
| `tui.playback.volumeDown`             | `-`                |
| `tui.playback.volumeUp`               | `+`, `=`           |
| `tui.playback.toggleMute`             | `Shift+M`          |
| `playback.playPause`                  | `Space`            |
| `playback.stop`                       | `S`                |
| `playback.previous`                   | `<`, `Ctrl+Left`   |
| `playback.next`                       | `>`, `Ctrl+Right`  |
| `playback.toggleShuffle`              | `Shift+S`          |
| `playback.cycleRepeat`                | `R`                |
| `workspace.revealCurrentTrack`        | `C`                |

- **Go to menu (`tui.navigation.openGoTo` / `:goto`):** Opens a modal menu with fixed single-key suffixes (`t` playing track, `a` artist, `b` album, `[` back, `]` forward; arrows/`j`/`k` + `Enter` also select, `Escape` cancels, no timeout). Direct bindings on `tui.navigation.*` take precedence in Help and Command Palette hints over `<prefix> + <suffix>`.
- **Play vs Play/Pause:** `tui.library.playSelection` starts playback from the cursor row; `playback.playPause` follows primary Play/Pause policy ([playback application commit](../../system/playback/application-commit.md)).
- **Contextual TUI keys:** `Shift+Left` and `Shift+Right` nudge the focused Lists or Detail divider without being rebindable actions; `tui.workspace.beginPanelResize` (`Ctrl+W`) enters modal divider adjustment ([TUI commands and keys](../tui/command.md#workspace-keys)), while `Ctrl+W` inside text inputs still deletes a word.

## Per-shell projection

| Action family                  | GTK       | TUI                        | Windows         | AppKit                             |
| ------------------------------ | --------- | -------------------------- | --------------- | ---------------------------------- |
| `playback.*` keyboard chords   | Installed | Installed                  | Installed       | Native menu/table input            |
| `playback.*` `Media:*` chords  | Installed | Omitted                    | Handled by SMTC | Handled by `MPRemoteCommandCenter` |
| `workspace.revealCurrentTrack` | Installed | Installed                  | Installed       | Native menu                        |
| `track.orderMove*`             | Installed | Installed                  | Installed       | Not applicable                     |
| `tui.*`                        | Ignored   | Installed when projectable | Ignored         | Not applicable                     |

- **GTK:** Installs GDK accelerators for all bound actions without `RequiresAnchor` or `PresentsMenu`, handles unmodified `Space` as Play/Pause outside text focus, and suppresses OS key-repeat on `track.orderMove*` so one physical press commits at most one reorder ([MPRIS](../../system/frontend/mpris.md)).
- **Windows:** Skips actions without a registered handler, actions declaring `RequiresAnchor`, and `Media:*` chords (because Windows SMTC handles hardware media keys globally, leaving `playback.stop` with no keyboard accelerator under default bindings). Character keys resolve against the active UI-thread keyboard layout at installation (`Ctrl+P` without Shift vs `Ctrl+Shift+P` with Shift; layout-dependent shifted punctuation such as `Ctrl++` stays distinct from `Ctrl+=`; dead, AltGr, or unavailable keys are skipped). When two actions map to the same Windows key/modifier pair, the first declared action wins and the collision is logged.
- **AppKit:** Uses native macOS menus and table input (`Space` toggles Play/Pause outside type-select; `Return` plays the selected track) rather than `shortcuts`.
- **TUI terminal projection:** Projects printable ASCII, unmodified `Enter`/`Escape`/`Space`/`Tab`/`Backspace`/`Insert`/`Delete`/arrows/`Home`/`End`/`PageUp`/`PageDown`/`F1`–`F12`, `Shift` + ASCII letter or `Tab`, `Ctrl` + ASCII letter or arrows or `[`, and `Alt` + `Up`/`Down`/`Home`/`End` (via CSI sequences). Terminal aliases collapse (`Ctrl+I` -> `Tab`, `Ctrl+H` -> `Backspace`, `Ctrl+J`/`Ctrl+M` -> `Enter`, `Ctrl+[` -> `Escape`). Fixed root protocol keys (`Ctrl+C`, `Escape`/`Ctrl+[`, `Up`/`Down`, `Home`/`End`, `PageUp`/`PageDown`) are never claimed by root shortcuts, and descriptor order followed by chord order resolves collisions deterministically while preserving secondary chords for overlay hints (such as skipping `Enter` in chooser overlays and `x` in notifications).

## Override surface

GTK (`<config>/config.yaml`), TUI (`<config>/tui.yaml`), and Windows (`<config>\windows-settings.yaml`) read and write overrides in the protected `shortcuts` group ([application managed state](../persistence/application-config.md)):

```yaml
shortcuts:
  version: 1
  bindings:
    playback.playPause:
      - Ctrl+Shift+P
    playback.cycleRepeat: []
```

Each entry replaces that action's complete default chord list (`[]` unbinds; omitted actions retain defaults), and saves emit only actions whose effective chord list differs from defaults.

## Validation rules

- `shortcuts` requires `version: 1` (checked first; newer versions return `NotSupported`, remain untouched on disk, and post a startup warning) and a `bindings` mapping of non-empty unique action IDs to sequences of non-null scalar strings.
- Unknown action IDs survive round-trip persistence in the override table without appearing in schema-driven editors; TUI and Windows ignore unknown IDs during dispatch planning.
- Unparseable chord strings inside a valid `bindings` sequence are skipped with diagnostics rather than rejecting sibling bindings.
- Actions declaring `RequiresAnchor` or `PresentsMenu` ([shell layout schema](layout-schema.md)) are excluded from shortcut editors.

## Compatibility and versioning

Canonical `KeyChord` spellings and action IDs are persisted compatibility tokens; no automatic migration rewrites renamed action IDs or non-canonical unknown key spellings.

## Related documents

- [Application shell](../../system/shell.md)
- [Shell layout schema](layout-schema.md)
- [Application managed-state surface](../persistence/application-config.md)
- [Playback application commit](../../system/playback/application-commit.md)
