# Use the terminal frontend

Open an Aobus library from a terminal (`aobus-tui`), browse Lists and presentations, control playback and audio outputs, run palette commands, and edit track metadata or Lists with keyboard or optional mouse controls.

## Open, scan, and play a library

If you omit `--library`, the TUI uses the current directory, even if you set `AOBUS_ROOT` for the CLI. Use `-l music` or `--library=music`. With `-l=music`, the `=` is part of the folder name.

For scripts, run `aobus -C /music init` instead of piping answers to the TUI. Then run `aobus -C /music scan` to [index the music](manage-library.md#scan-for-file-changes). For a [custom database](../reference/tui/command.md#startup-options), pass the same `--database` path to `init`, `scan`, and the TUI. Use absolute paths without `..` for both directories so the CLI and TUI follow symbolic links to the same locations.

1. Launch the TUI against your music root:

   ```bash
   aobus-tui --library /music
   ```

   To use the TUI in monochrome, set `NO_COLOR` to a nonempty value before launching, for example `NO_COLOR=1 aobus-tui --library /music` in a POSIX shell. Covers appear in grayscale or as shaded characters. To hide them, use `--cover-art-mode off`. In **Tracks**, the focused row is underlined and marked rows use reverse video. A row can show both.

   If prompted to create a library, check the music folder and database paths. Press `Enter` to exit without writing anything, or type `y` and press `Enter` to create the library. At the next prompt, type `y` and press `Enter` to scan for music, or press `Enter` to open the empty library and run `:scan` later.

2. Navigate rows with `Up`/`Down` (or `j`/`k`), `PageUp`/`PageDown`, `Home`/`End`, and `{`/`}` for previous/next group.
3. Press `Enter` to start playback from the focused track (group headings are skipped as playback follows the flat sort order).
   - `Space` pauses or resumes active playback regardless of table focus; when nothing is restorable, `Space` starts the focused track.
   - `s` stops playback; `<` and `>` (`Ctrl+Left` / `Ctrl+Right`) jump to previous or next; `Left`/`Right` or `[`/`]` seeks backward or forward (five seconds by default, configurable under **Settings → Interaction → Keyboard seek step**; disabled when duration is `--:--`).
   - Adjust volume with `-` and `+`/`=`. Press `Shift+M` or run `:mute` to mute or unmute without changing the level.
   - `Shift+S` toggles shuffle and `r` cycles repeat (clicking the four-character mode badge cycles presets; see [TUI command reference](../reference/tui/command.md)).
4. Press `l` for the **Lists** chooser, `Shift+L` to pin or unpin the Lists sidebar, `p` for **Views** (presentations), and `?` or `F1` for **Help** (which reflects your active shortcut bindings).

Track rows show the library's recorded file status: `?` for a missing file or `!` for a file error. A scan warning or failure alone does not add `!`. Focus the track and press `Shift+D` to see the explanation in **Detail**. If you scrolled down, press `k` to return to **Metadata**. After restoring a missing file, run `:scan` to update its status.

In saved Lists using **Manual Order**, rearrange tracks with `Alt+Up`, `Alt+Down`, `Alt+Home`, `Alt+End`, or `:order up|down|top|bottom|reset` (reselect **Manual Order** via `p` to clear a blocking column sort; see [Organize music with Lists and Playlists](organize-with-lists.md)).

Run `:list new` for a blank List or `:playlist new` for a [tag-backed Playlist](organize-with-lists.md#create-a-tag-backed-playlist). In the **Lists** sidebar or chooser, highlight the parent and press `Shift+N` or `Shift+P`, respectively, outside search. If the key is already bound, run the command from the sidebar. In the chooser, open the parent first, or close the chooser and select **Based on** in the editor. Edit or delete either with `:list edit` or `:list delete`.

## Filter and run commands

Press `/` to start a new **Quick Filter** in the status bar. To refine the current filter, press `Shift+F`, run `:filter` without text, or click the active filter. For example, after `:filter Bach`, press `Shift+F` and append ` cello` to narrow the results. [Understand filtering and suggestions](manage-library.md#understand-filtering-and-suggestions).

- `Up`/`Down` highlights suggestions and `Tab` inserts a suggestion without closing.
- After editing, press `Enter` to accept the highlighted suggestion or `Escape` to use exactly what you typed. Both close the editor.
- Before editing, `Escape` keeps the current filter. `Enter` clears it if you opened with `/`. If you opened the current filter instead, `Enter` leaves it unchanged unless you chose a suggestion.
- The **Quick Filter · Expression** title means Aobus reads the text as an expression. A prefilled expression stays in this mode as you edit. For example, shortening it to the Boolean constant `true` matches every track. Clear the field to return to automatic detection, or start a new search with `/` or `:filter <text>`. With `:filter true`, Aobus searches for the word `true` instead.
- To [save the current filter as a List](manage-library.md#save-a-filter-as-a-list), run `:list from-filter`.
- With focus on the track table, press `Shift+C` to clear the filter. In the editor, erase the text instead (`End`, then `Ctrl+U`).

Press `:` to open **Command Palette** ([TUI command reference](../reference/tui/command.md)). Leading colons are optional and command names are case-insensitive:

```text
:filter $composer = "Bach"
:view classical-works
:sort display-track-number
:scan
:scan cancel
```

- Type `:view`, a space, then the start of a key or a name from **Views**. Matches with the same name show distinct keys. Choose a row with `Up`/`Down`, press `Tab` to insert its key, then `Enter` to switch views.
- Run `:view auto` to unpin the presentation and use the recommendation for the current List, even with a Quick Filter active.
- `:sort` takes a stable column ID (case-insensitive) rather than a localized column header; pressing `Enter` on `:sort` alone opens eligible column completions (`Tab` inserts, `Enter` runs).
- `:scan` runs an eager scan that indexes audio identity immediately; `:scan cancel` requests cancellation without reporting an error or queuing a follow-up scan.
- Common commands include `:lists`, `:detail`, `:quality`, `:output`, `:views`, `:notifications`, `:settings`, `:edit`, `:tags`, `:current`, `:back`, `:forward`, and `:quit`.

## Find another recording

Focus a track and press `g` then `Shift+W` (or run `:focused work`). **All Tracks** opens at that work, with recordings by the same composer grouped together. Press `d` to open **Detail** and compare credits as you move between tracks. Use `g` then `Shift+C` to browse the composer's other works.

To start from what you're listening to instead, press `g` then lowercase `w` or `c`. [Go to](../reference/tui/command.md#go-to-menu) ignores marks and leaves playback alone. Press `g` then `[` to return to your previous view and filter.

## Select and edit tracks

Track Properties, Credits, quick tags, and Playlist membership commands use marked tracks, or the focused track if none are marked. Check the [target shown in the editor](../reference/tui/command.md#quick-tag-popover-and-track-properties-editor-keys) before saving, especially after moving away from a marked row.

- `m` toggles the mark on the focused row; `v` starts or confirms a visual range (`Escape` cancels); `Shift+A` marks all rows in the view; `u` clears all marks (`Enter` still plays the focused row).
- **[Playlist membership](organize-with-lists.md#add-and-remove-playlist-tracks):** Run `:playlist add` to choose or create a Playlist. In the active Playlist, `:playlist remove` also forgets the selected tracks’ saved positions.
- **Quick tags (`t` or `:tags`):** Type to filter or create a tag, move with `Up`/`Down`, press `Space` to toggle state, and press `Enter` to apply (`Escape` discards). In narrow rows, `[+]` means add to all selected tracks and `[-]` means remove from all.
- **Track Properties (`e`, `:edit`, or `:properties`):**
  - `Tab`/`Shift+Tab` switches among **Metadata**, **Tags**, **Properties**, and multi-track **Tracks** pages (except while the Credits child editor is open, where `Tab` navigates its controls).
  - On **Metadata**, `Ctrl+D` clears a field across all target tracks and `Ctrl+G` restores that field's loaded state. Press `Enter` on **Conductor**, **Ensemble**, or **Soloist** to edit that category's Credits, or `Ctrl+O` to edit all Credit kinds (`Ctrl+S` stages Credits into **Track Properties**; `Escape` cancels only the Credits child; see [Edit Credits](edit-metadata.md#edit-credits)).
  - With no child editor open, `Ctrl+S` commits scalar fields, staged Credits, and tags together. If the library changed while the editor was open, press `Ctrl+R` to reload current values (prompting before discarding unsaved edits).

## Inspect panels, audio outputs, and system media

| Default key     | Surface or action                                                                                            |
| --------------- | ------------------------------------------------------------------------------------------------------------ |
| `d` / `Shift+D` | Toggle track **Detail** / show and focus **Detail**                                                          |
| `a`             | Open **Pipeline** (playback quality; see [Inspect playback quality](play-music.md#inspect-playback-quality)) |
| `o`             | Open **Output Devices**                                                                                      |
| `p`             | Open **Views** (presentations)                                                                               |
| `n`             | Open **Notifications**                                                                                       |
| `g`             | Open **Go to** for the playing track, the focused track, or view history                                     |
| `c`             | Reveal playing track in its source List (`:back` returns with filter intact)                                 |

- **Notifications:** Use `j`/`k` or `Down`/`Up` to choose a dismissible row, then `x` to hide it. Hiding the compact status leaves any details available. Scrolling with `PageUp`/`PageDown` or the wheel keeps your selection. If it scrolls out of view, `x` does nothing until it is visible again. Press `Escape` to close the panel.
- **Covers in Detail:** Check **Settings → Appearance → Current renderer**. [Automatic detection](../reference/tui/command.md#startup-options) selects `kitty` for recognized Ghostty, Kitty, and WezTerm sessions and `blocks` for detected Vim terminals and multiplexers. If covers are blank or switching tracks feels slow over SSH, try `--cover-art-mode blocks`. If you see blocks but the entire session supports Kitty graphics, try `--cover-art-mode kitty`. This includes [Zellij 0.45 or later](https://zellij.dev/news/nested-sessions-kitty-graphics-new-ui/) with Kitty graphics enabled in a compatible terminal.
- **Editing from Detail:** Press `e` for Properties or `t` for quick tags. The status line shows your current bindings when space permits. Press `Ctrl+K` for all Credits or [use a digit](../reference/tui/command.md#workspace-keys) for a single Credit kind.
- **Linux audio outputs (`o` or `:output`):** Select PipeWire outputs (and toggle **Let system use other outputs**) or reselect invalidated direct ALSA endpoints ([Configure PipeWire and ALSA outputs](play-music.md#configure-pipewire-and-alsa-outputs)). When a previously saved ALSA device is absent, verify which row is focused before pressing `Enter`—Aobus does not switch outputs until you confirm a row.
- **System media (`--system-media`):** Linux TUI sessions appear as **Aobus TUI** on the D-Bus session bus ([Linux MPRIS reference](../reference/linux/mpris.md)). Windows TUI publishes Now Playing information and accepts system Play, Pause, Stop, Previous, and Next commands. Pass `--system-media=off` to opt out for one launch:

  ```bash
  aobus-tui --library /music --system-media=off
  ```

  Without a usable system media service, the TUI still works. Default macOS TUI builds accept the option but do not register a session.

## Customize workspace, mouse, Settings, and exit

- **Resize panes:** Press `Shift+Left`/`Right` while **Lists** or **Detail** is focused, or press `Ctrl+W` to enter divider resize mode (`Tab` selects divider, `Left`/`Right` moves, `Enter` applies, `Escape` cancels).
- **Persisted state ([managed file locations](../reference/persistence/location.md)):**
  - `<root>/.aobus/tui-workspace.yaml` stores open views, filters, custom presets, and idle restorable playback state (override with `--config <path>`).
  - `<root>/.aobus/tui_layout.yaml` stores per-library pane visibility/widths, column widths, and preferred presentations (independent of `--config`).
  - `<config>/tui.yaml` stores global TUI preferences, preferred output device, and shortcut overrides.
- **Mouse control:** Turn on **Mouse control** under **Settings → Interaction** to click/double-click rows, `Ctrl+click` / `Shift+click` marks, scroll with the wheel, click column headers to sort, drag column edges to resize, and click outside overlays to dismiss them (note: turning **Mouse control** off disables mouse clicks inside **Settings** too; re-enable it with the keyboard).
- **Settings (`,` or `:settings`):** Use `Tab`/`Shift+Tab` across **General**, **Appearance**, **Interaction**, and **Keyboard** ([keymap reference](../reference/shell/keymap.md)). Changes save immediately; if saving fails, press `Ctrl+R` to retry or `Ctrl+G` to discard.
- **Quit safely:** Press `Shift+Q`, run `:quit`, or press `Ctrl+C` to stop active scans and playback and save committed workspace and layout state (if a metadata save is already in flight, the TUI waits for completion unless you press `Ctrl+C` again).

## Related documents

- [Manage a library](manage-library.md)
- [Organize music with Lists and Playlists](organize-with-lists.md)
- [Edit track metadata](edit-metadata.md)
- [Play music](play-music.md)
- [TUI command reference](../reference/tui/command.md)
- [Keymap reference](../reference/shell/keymap.md)
- [Linux MPRIS reference](../reference/linux/mpris.md)
- [Managed file locations](../reference/persistence/location.md)
