# TUI command reference

This page defines the Aobus TUI startup options, Command Palette prefixes and aliases, keyboard bindings, modal editor inputs, playback mode codes, and mouse gestures.
Command aliases and fixed modal keys are unversioned; modal workflows and rendering contracts belong to the [TUI frontend specification](../../system/frontend/tui.md).

## Startup options

| Option                    | Default and meaning                                                                                                                                        |
| ------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `-l, --library <root>`    | Music folder; defaults to the working directory, ignores `AOBUS_ROOT`, and rejects an empty argument                                                       |
| `--database <path>`       | Library database directory; defaults to `<root>/.aobus/library`; normalized to an absolute path                                                            |
| `--config <path>`         | Workspace and playback-session file; defaults to `<root>/.aobus/tui-workspace.yaml`; normalized to an absolute path; must not alias another TUI state file |
| `--cover-art-mode <mode>` | `auto`, `kitty`, `blocks`, or `off`; overrides the saved cover-art renderer for this session (default preference: `auto`)                                  |
| `--system-media <mode>`   | `auto` (default) or `off`; `off` creates no adapter, native session, media thread, or system-media artwork request                                         |
| `--log-level <level>`     | `trace`, `debug`, `info`, `warn`, `error`, `critical`, or `off` (case-insensitive)                                                                         |
| `--version`               | Prints `Aobus TUI <version>` and exits                                                                                                                     |

In `auto` mode, the first matching rule selects the cover renderer. SSH alone does not change the choice. The TUI does not probe whether images reach the display.

1. Use `blocks` in a detected Vim terminal or multiplexer: `VIM_TERMINAL`, `TMUX`, `STY`, or `ZELLIJ` is nonempty, `TERM` starts with `tmux` or `screen`, or `TERM_PROGRAM=tmux`.
2. Use `kitty` if `TERM` contains `xterm-kitty` or equals `xterm-ghostty`, `ghostty`, `kitty`, `kitty-direct`, or `wezterm`.
3. Use `blocks` for any other nonempty `TERM` that does not start with `xterm`.
4. Use `kitty` if `TERM_PROGRAM` is `kitty` or `WezTerm`. If `TERM_PROGRAM` is unset or empty, a nonempty `KITTY_WINDOW_ID` or `WEZTERM_EXECUTABLE` also selects `kitty`.
5. Otherwise use `blocks`.

Ghostty detection relies on `TERM`. Nested terminals such as Neovim's `:terminal` can inherit `TERM_PROGRAM=ghostty` and `GHOSTTY_RESOURCES_DIR` without supporting graphics.

Selecting `kitty`, `blocks`, or `off` in Settings or on the command line bypasses detection. The command line takes precedence. Forcing `kitty` does not enable multiplexer passthrough.

A nonempty `NO_COLOR` environment variable (including `0`) selects monochrome mode without changing the cover renderer. `kitty` displays a grayscale image, `blocks` uses shaded characters in the terminal's default colors, and `off` still hides covers. In `blocks` mode, brighter pixels use denser characters, so the image looks inverted on a light background. The saved preference and system media artwork are unaffected. Unset `NO_COLOR` or leave it empty for normal color output.

Omit `--library`, `--database` or `--config` to use its default. Each rejects an empty value. Only long options use `=` as a separator: `-l=music` selects `=music`. The TUI resolves relative paths against the working directory, not the music folder, and normalizes all three to absolute paths. Brackets are literal: `--database '[[aabb]]'` selects `[[aabb]]`, not `[ab]`.

The TUI exits with `114` before opening a library when a required value is missing and another startup option follows. This includes `--config --help`, `--config --database=store`, short options with attached values such as `-lmusic`, and, on Windows, forms such as `/database:store`. To use an option as a literal path, attach it to a long option, as in `--config=--help`.

`--database` and `--config` are independent. Use a dedicated database directory. LMDB can overwrite an unrelated file named [`lock.mdb`](../library/storage/database.md#environment) even if opening the database fails.

If the database or `data.mdb` is missing, or `data.mdb` is empty, the TUI shows the music folder and database paths and asks before creating a library, even with explicit paths. Only `y` or `yes` (ASCII case-insensitive) followed by `Enter` confirms. Any other complete answer exits without writing.

The TUI checks paths without writing, but the prompt does not guarantee that creation will succeed. For example, the filesystem may reject an overlong name only after its parent directory exists. If creation fails after confirmation, newly created parent directories may remain.

Confirmation requires terminal output and interactive input. On POSIX, redirected standard input uses `/dev/tty` instead. If the creation prompt cannot be shown or input ends before a complete answer, the TUI exits nonzero without creating the library. After creation, a separate prompt offers the first `:scan`. End of input (`Ctrl+D` on an empty line on POSIX) at this second prompt skips the scan and opens the library.

For noninteractive setup, run `aobus -C /music init` and then `aobus -C /music scan` to use the default database. For a [custom database](../cli/command.md#global-options), pass the same paths to both commands and the TUI:

```sh
aobus -C /music --database /data/db init
aobus -C /music --database /data/db scan
aobus-tui --library /music --database /data/db
```

Use direct absolute paths without `..` for both directories. On POSIX the TUI collapses `..` before following links, while the CLI follows links first. Recovery depends on the database location:

- **Default database:** If the TUI reports a missing library schema and suggests `init`, enter the music folder it shows, run `aobus -C . init`, then reopen the TUI. Run `:scan` when you want to index the music. On Windows, use an [ordinary drive path](../cli/command.md#global-options) for the working directory.
- **Custom database:** Check `--database`. If initialization failed, fix the error and retry. Choose a fresh path only if the retry reports a missing schema. A writer conflict alone does not require a new database.

Per-library List navigation visibility, column layouts, and presentation preferences always use `<root>/.aobus/tui_layout.yaml` (not relocated by `--config`). Startup exits with a diagnostic if it cannot prepare the workspace configuration directory or if `--config` aliases `tui_layout.yaml` or global `<config>/tui.yaml`.
`--system-media` is accepted on every platform. With built-in support, `auto` enables [Linux MPRIS](../linux/mpris.md), registers Windows System Media Transport Controls (SMTC), or publishes through the experimental macOS Now Playing adapter. A missing Linux bus never causes autolaunch or reconnect; Windows registration failure leaves the TUI usable and logs the failure. On builds without support, including default macOS TUI builds, both modes do nothing. See [optional frontend features](../../development/build.md#optional-frontend-features) for the macOS opt-in.

## Shortcut overrides and Settings

At startup, the TUI loads the `shortcuts` group from global `<config>/tui.yaml` over the defaults in the [keyboard map reference](../shell/keymap.md), independent of `--library` and `--config`. Saving on the Settings Keyboard page persists accepted bindings before replacing the active dispatch/hint plan; ordinary shutdown does not rewrite untouched shortcuts, and sibling groups in `tui.yaml` are preserved.

Open Settings with `,` (`tui.shell.openSettings`), the status-bar `Settings` button, or `:settings` / `:config`:

- `Tab` / `Shift+Tab` switches pages; `Escape` closes Settings (confirming if a failed save is pending) or cancels an unconfirmed language/chord capture.
- Preference rows use `Left` / `Right` or `Enter`; Language uses a chooser confirmed with `Enter`.
- Keyboard uses `Left` / `Right` to select a chord, `a` or `Insert` to add, `Enter` to replace, `Delete` to remove, and `r` to restore defaults. Adding or replacing a chord checks only the new chord, so a warning about another saved binding on the same row does not block the edit. Restoring defaults checks all default chords for that action.
- Failed preference or shortcut saves offer `Ctrl+R` (retry) and `Ctrl+G` (discard).

## Commands

### Command prefixes

Enter commands in the Command Palette (`:` by default). Command names are ASCII case-insensitive after trimming, with or without a leading `:`; `/` is reserved for Quick Filter. The palette also searches localized action names and aliases (one row per action); `Enter` runs a complete typed command or activates the highlighted search result, while an unmatched draft warns without changing the active filter.

| Prefix              | Action                 |
| ------------------- | ---------------------- |
| `filter <text>`     | Set Quick Filter       |
| `presentation <id>` | Set track presentation |
| `preset <id>`       | Set track presentation |
| `view <id>`         | Set track presentation |
| `sort <column-id>`  | Sort the active view   |

- **Presentation commands (`presentation`, `preset`, `view`):** Completion matches prefixes of [preset keys](../presentation/track-preset.md) (ASCII case-insensitive) and localized or custom names (Unicode case folding). Matching ignores leading ASCII whitespace in the argument and the name. Each row shows the key and original name. An exact key comes first, then full name matches, then other prefix matches. `Tab` replaces the argument with the highlighted key.
  - `Enter` on the command alone opens view choices. After a space, `Enter` applies the highlighted view if the argument is empty or you moved the highlight. Otherwise it requires an exact key (a built-in slug, 16 lowercase hex digits for a custom preset, or `auto`), not a name.
  - `:view auto`, `:preset auto`, and `:presentation auto` apply the recommendation for the underlying List, even with a Quick Filter active. The TUI clears the List's pin only after applying the recommendation successfully. The literal `auto` takes precedence over a custom preset named **Auto**; use its hex key to select that preset.
  - The TUI reports invalid, unknown, or unavailable keys without changing the view, workspace history, or saved preference. On All Tracks, `list-order` (`Manual Order`) appears in completion but is unavailable.
- **Sort command (`sort`):** Accepts a visible sortable [track-field id](../library/model/track-field.md) (such as `title` or `display-track-number`, not localized labels or sort-field ids; `display-track-number` and `track-number` record their own column and direction arrow). The parser ASCII-lowercases `sort` arguments without Unicode case folding; completion matches ASCII-insensitive id prefixes or Unicode-caseless header prefixes and inserts the stable id. `Enter` on bare `:sort` opens column choices without sorting. When choosing a column, `Enter` uses a typed eligible id unless `Up`, `Down`, `PageUp`, `PageDown`, or a click moved the highlight; `Tab` inserts the highlighted completion and keeps the palette open. Repeating the active column id reverses sort direction; unknown/hidden ids warn without sorting.

### Command aliases

| Aliases                                  | Action                                                                                         |
| ---------------------------------------- | ---------------------------------------------------------------------------------------------- |
| `lists`                                  | Focus pinned Lists, or toggle the Lists chooser popup when undocked                            |
| `sidebar`                                | Toggle the pinned Lists preference                                                             |
| `detail`, `details`                      | Toggle the Detail sidebar                                                                      |
| `quality`, `audio`, `pipeline`           | Toggle the Audio Pipeline popover                                                              |
| `output`, `outputs`, `device`, `devices` | Toggle the Output Devices popover                                                              |
| `views`                                  | Toggle the Views presentation popover                                                          |
| `notifications`, `notification`          | Toggle the Notifications popover                                                               |
| `close`, `hide`, `esc`                   | Close the active overlay                                                                       |
| `help`                                   | Toggle Help                                                                                    |
| `goto`                                   | Open the [Go to menu](#go-to-menu)                                                             |
| `current`, `now`, `reveal`               | Reveal the playing track in its [playback source](../../system/workspace.md)                   |
| `artist`, `focused artist`               | Filter All Tracks by the playing or focused track's exact artist                               |
| `album`, `focused album`                 | Reveal the playing or focused track in `albums`                                                |
| `composer`, `focused composer`           | Reveal the playing or focused track in `classical-composers`                                   |
| `work`, `focused work`                   | Reveal the playing or focused track in `classical-works`                                       |
| `filter`                                 | Edit the current Quick Filter                                                                  |
| `clear`                                  | Clear Quick Filter                                                                             |
| `reload`, `refresh`                      | Reload the active List                                                                         |
| `scan`, `rescan`                         | Start an eager library scan                                                                    |
| `scan cancel`                            | Request cooperative cancellation of the running scan                                           |
| `select toggle`                          | Mark or unmark the focused track                                                               |
| `select visual`                          | Start a visual range selection at the focus, or confirm the running one                        |
| `select all`                             | Mark every track in the current view                                                           |
| `select clear`                           | Clear all marked tracks                                                                        |
| `order up` / `order down`                | Move the selection one unselected position up/down in the active saved List's manual order     |
| `order top` / `order bottom`             | Move the selection to the top/bottom of the active saved List's manual order                   |
| `order reset`                            | Clear all saved positions in the active saved List's manual order                              |
| `edit`, `properties`                     | Open the `Track Properties` editor over the selection                                          |
| `tags`                                   | Open the quick tag popover over the selection                                                  |
| `list new`                               | Open the Saved-List editor for a new List under the target List (or root when on `All Tracks`) |
| `playlist new`                           | Open the Playlist template under the same parent as `list new` (no arguments)                  |
| `playlist add`                           | Choose a Playlist or create one for the selected tracks                                        |
| `playlist remove`                        | Confirm removal of the selected tracks from the active writable Playlist                       |
| `list from-filter`                       | Open a new List seeded from the active source's committed Quick Filter                         |
| `list edit`                              | Open the Saved-List editor for the target List (refuses `All Tracks`)                          |
| `list delete`                            | Preview and confirm deletion of the target List (refuses `All Tracks`)                         |
| `play`                                   | Start playback from the focused track, even if another track is paused                         |
| `pause`, `toggle`, `space`               | Invoke [primary Play/Pause](../../system/playback/application-commit.md) (not pause-only)      |
| `stop`                                   | Stop playback                                                                                  |
| `mute`                                   | Toggle mute without changing the volume level                                                  |
| `previous`, `next`                       | Play the previous/next track in the playback sequence                                          |
| `shuffle`                                | Toggle shuffle                                                                                 |
| `repeat`                                 | Cycle repeat `Off` → `All` → `One` → `Off`                                                     |
| `back`, `forward`                        | Navigate workspace history (including views left by reveal)                                    |
| `settings`, `config`                     | Open global TUI Settings                                                                       |
| `quit`                                   | Request normal checkpoint-and-stop exit                                                        |

`list new`, `playlist new`, `list edit`, and `list delete` target the highlighted row when the Lists pane has focus and the active List otherwise.

`list from-filter` takes no arguments. Apply a valid, nonempty Quick Filter first. It can match zero tracks. The [List editor](#saved-list-editor-keys) starts with the applied expression, not the search text or a pending edit. **Based on** starts at the active saved List or **All Tracks**, regardless of which row is highlighted.

Outside search in the Lists pane or chooser, `N` starts a blank List and `P` starts a Playlist under the highlighted row. `f` runs `list from-filter`. Existing bindings take precedence over `N`, `P`, and `f`. In the docked pane, `tui.library.editProperties` (`e` by default) edits the focused List and `Delete` starts its deletion.

## Keyboard bindings

### Workspace keys

Rows not marked **fixed protocol** are configurable via their stable action ids in the [keyboard map reference](../shell/keymap.md); visible hints reflect the active projected binding. Uppercase defaults require Shift (spelled `Shift+C`, `Shift+R`, `Shift+S`, etc. in configuration).

| Default key                           | Action                                                                                                       | Ownership                                             |
| ------------------------------------- | ------------------------------------------------------------------------------------------------------------ | ----------------------------------------------------- |
| `Up`, `Down`, `PageUp`, `PageDown`    | Row and viewport navigation                                                                                  | Fixed protocol                                        |
| `Home`, `End`                         | First/last row                                                                                               | Fixed protocol                                        |
| `Enter`                               | Play focused track at root; activate inside overlays                                                         | Configurable at root; fixed protocol inside overlays  |
| `j` / `k`                             | Next/previous row                                                                                            | Configurable                                          |
| `Space`                               | Toggle play/pause                                                                                            | Configurable                                          |
| `s`                                   | Stop playback                                                                                                | Configurable                                          |
| `<` / `>`, `Ctrl+Left` / `Ctrl+Right` | Previous/next playback track                                                                                 | Configurable                                          |
| `S` (`Shift+S`)                       | Toggle shuffle                                                                                               | Configurable                                          |
| `r`                                   | Cycle repeat `Off` → `All` → `One` → `Off`                                                                   | Configurable                                          |
| `Left` / `Right`, `[` / `]`           | Seek backward/forward by the configured step (default: 5 s)                                                  | Configurable                                          |
| `{` / `}`                             | Previous/next presentation group                                                                             | Configurable                                          |
| `-` / `+` / `=`                       | Lower/raise volume by the configured step (default: 5 percentage points)                                     | Configurable                                          |
| `M` (`Shift+M`)                       | Toggle mute without changing the volume level                                                                | Configurable                                          |
| `l` / `L` (`Shift+L`)                 | Focus docked Lists or toggle chooser (`l`); toggle pinned Lists sidebar (`L`)                                | Configurable                                          |
| `d` / `D` (`Shift+D`)                 | Toggle Detail sidebar (`d`); show and focus Detail (`D`)                                                     | Configurable                                          |
| `Ctrl+K`, `1`–`9` (in Detail)         | Open Credits editor for all kinds (`Ctrl+K`) or one of the first nine kinds (`Conductor` through `Engineer`) | Fixed protocol inside Detail                          |
| `g`                                   | Open the [Go to menu](#go-to-menu)                                                                           | Configurable entry; fixed keys inside menu            |
| `Ctrl+W`                              | Enter panel resize mode (`Tab` selects divider, `Left`/`Right` resizes, `Enter` commits, `Escape` cancels)   | Configurable entry; fixed protocol inside resize mode |
| `Shift+Left` / `Shift+Right`          | Resize focused Lists or Detail sidebar                                                                       | Fixed protocol                                        |
| `a`, `o`, `p`, `n`                    | Toggle Audio Pipeline (`a`), Output (`o`), Views (`p`), or Notifications (`n`) popover                       | Configurable                                          |
| `,`                                   | Open Settings                                                                                                | Configurable at root                                  |
| `?`, `F1`                             | Toggle Help                                                                                                  | Configurable                                          |
| `c` / `C` (`Shift+C`)                 | Reveal current track (`c`); clear Quick Filter (`C`)                                                         | Configurable                                          |
| `R` (`Shift+R`)                       | Reload active List                                                                                           | Configurable                                          |
| `Tab`, `Shift+Tab`                    | Switch Lists/Tracks focus when docked; return to Tracks from Detail                                          | Configurable                                          |
| `m`, `v`, `Shift+A`, `u`              | Toggle mark (`m`), start/confirm visual range (`v`), mark all in view (`Shift+A`), clear marks (`u`)         | Configurable                                          |
| `Alt+Up` / `Alt+Down`                 | Move selection one unselected position up/down in manual order                                               | Configurable                                          |
| `Alt+Home` / `Alt+End`                | Move selection to top/bottom in manual order                                                                 | Configurable                                          |
| `e` / `t`                             | Open `Track Properties` (`e`) or quick tags (`t`) from Tracks or Detail                                      | Configurable                                          |
| `/` / `:`                             | Open empty live Quick Filter (`/`) or Command Palette (`:`)                                                  | Configurable                                          |
| `F` (`Shift+F`)                       | Edit the current Quick Filter                                                                                | Configurable                                          |
| `Q` (`Shift+Q`)                       | Request normal exit                                                                                          | Configurable                                          |
| `Ctrl+C`                              | Request graceful exit through the App exit gate                                                              | Fixed protocol                                        |
| `Escape`                              | Close overlay, cancel active input, or cancel running visual selection                                       | Fixed protocol                                        |

Playback shortcuts remain active in browse panels after panel-local navigation/activation. Active panel search, Quick Filter, Command Palette, Settings, and modal editors consume input exclusively.

### Go to menu

Press `g` or run `:goto`, then press a case-sensitive key below. You can also choose with `Up`/`Down` or `k`/`j` and press `Enter`. `Escape` cancels. The menu has no timeout.

| Target                             | Keys                                                                            |
| ---------------------------------- | ------------------------------------------------------------------------------- |
| Now playing                        | `t` track in its playback source, `a` artist, `b` album, `c` composer, `w` work |
| Focused track, regardless of marks | `A` artist, `B` album, `C` composer, `W` work                                   |
| View history                       | `[` back, `]` forward                                                           |

The [commands](#command-aliases) without `focused` use the playing track. Artist applies an exact, case-sensitive filter. Album, Composer and Work open unfiltered **All Tracks** and reveal the track in its group. After a successful metadata jump, **Tracks** has keyboard focus and an open **Detail** sidebar stays visible. Use `{` and `}` for neighboring groups. These jumps leave playback and saved presentation preferences unchanged.

Artist, Composer and Work require the corresponding field. Work groups use both composer and work, ignoring case. Tracks with a work but no composer form a separate group for that work.

A dash marks an unavailable action. The Command Palette explains missing tracks and fields when you highlight a metadata command. The TUI checks the Artist filter when you run the command, not during preview. If the filter is too long, the view stays unchanged.

The menu captures both tracks when it opens. When you choose a track action, its target must match the captured track. For playback, the source list and playback occurrence must also match. Replaying the same track starts a new occurrence. Metadata actions check the captured fields too, but `t` can locate a renamed track. Reopen the menu to refresh a stale target.

On narrow screens, the Command Palette may show only the field name. If the category and shortcut are both clipped, type the full command, for example `:composer` for playback or `:focused composer` for the cursor.

### Quick Filter and Command Palette keys

Both single-line shell inputs share grapheme editing (`Backspace`, `Delete`, `Left`, `Right`, click to place caret), line/word movement and deletion (`Home`/`End`/`Ctrl+A`/`Ctrl+E`, `Alt+B`/`Alt+F`/`Ctrl+Left`/`Ctrl+Right`, `Ctrl+W`, `Ctrl+U`, `Ctrl+K`), session history (`Ctrl+P`/`Ctrl+N`, restoring the unfinished draft past the newest entry), and completion navigation (`Up`/`Down`, `PageUp`/`PageDown`, `Tab` to insert and continue editing).

They differ on confirmation and cancellation:

- **Quick Filter** opens in the bottom status bar. `/` starts empty without clearing the current filter. `Shift+F`, bare `:filter`, or a click on the active filter opens it for editing with the caret at the end. The editor shows your original text when available, otherwise the view's expression (for example, after a restart).
  - Before you edit, `Escape` preserves the filter. `Enter` clears it after `/`. On a prefilled draft, `Enter` leaves the filter unchanged unless you explicitly select a suggestion.
  - The panel title shows **Quick Filter · Expression** when the draft is interpreted as an expression. A prefilled expression keeps its syntax through edits, completion, and live updates. `Ctrl+P`/`Ctrl+N` restore each draft's text and syntax together. Clearing the field to blank restores automatic detection. `/` and `:filter <text>` also use automatic detection: `true` searches for the word rather than acting as a Boolean constant.
  - Edits apply after 200 ms without further changes. `Enter` accepts the highlighted suggestion, if any, then applies the draft immediately and closes. `Escape` ignores suggestions, applies the literal draft, and closes. Erasing all text clears the filter with either key. Quick searches with no terms (such as whitespace or empty quotes) also clear the filter, even if the text appears in session history.
  - If the active workspace view changes while the editor is open, the pending live update cannot apply the draft, even if you switch back. Until you edit the text again, `Enter`, `Escape`, and an outside left-click close Quick Filter without applying the draft. Editing the text binds the draft to the active view; moving the caret does not count as an edit.
- **Command Palette** opens centered with no live effect. `Enter` executes a complete typed command or activates the highlighted candidate (leaving argument prefixes open); `Escape` discards the draft and closes.

### Quick tag popover and Track Properties editor keys

Properties, including Credits, and quick tags capture the marked tracks when opened, or the focused track when none are marked. Reload keeps those targets. For a single track, check its title, filename, or track ID. If a different track has focus, a warning follows the name when space permits. For a batch, the editor shows the count and warns when the focused track is excluded.

Tag rows show `[x]` for all targets, `[ ]` for none, or `[~]` for some. Both editors give the tag name priority over the count and action label. In compact rows, `[+]` means add to all targets and `[-]` means remove from all targets. An ellipsis marks a shortened name.

`t` / `:tags` opens the quick tag popover:

- Type to filter tags or propose a new tag (spaces remain query text); `Tab` / `Shift+Tab` switches between query and results; `Up`/`Down` and `PageUp`/`PageDown` navigate results.
- `Space` (in results) or clicking a row cycles that tag's pending state; `Ctrl+G` restores the focused tag's baseline state.
- `Enter` submits pending changes and closes (adding the new-tag candidate first while querying, or when the new-tag row is focused in results).
- `Escape`, the close/discard footer, or an outside click discards pending edits and closes; `Ctrl+R` reloads captured targets in failed or stale states.

`e` / `:edit` / `:properties` opens the modal `Track Properties` editor (`Metadata`, `Tags`, read-only `Properties`, and multi-track `Tracks` pages), trapping keyboard and mouse events:

| Key                                                                  | Action                                                                                                                 |
| -------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------- |
| `Tab`, `Shift+Tab`                                                   | Switch editor page (`Metadata`, `Tags`, `Properties`, `Tracks`)                                                        |
| `Up`, `Down`, `PageUp`, `PageDown`                                   | Navigate fields/tag rows, scroll read-only pages by viewport, or move completion candidates (page = 6 rows)            |
| `j`, `k`, `Home`, `End`                                              | Scroll read-only `Properties` and `Tracks` pages (`Home`/`End` also move text carets with `Ctrl+A`/`Ctrl+E`)           |
| `Left`, `Right`, `Alt+B`/`Alt+F`, `Ctrl+Left`/`Ctrl+Right`           | Grapheme and space-delimited word caret motion (dismisses completion popup)                                            |
| Printable UTF-8, `Backspace`, `Delete`, `Ctrl+W`, `Ctrl+U`, `Ctrl+K` | Edit focused metadata field or live tag query                                                                          |
| `Ctrl+N`                                                             | Open metadata value completion popup on supported fields                                                               |
| `Enter`                                                              | Accept completion candidate; cycle selected tag or create queried tag; confirm discard/reload prompt                   |
| `Ctrl+D`                                                             | Explicitly clear the focused metadata field across all captured targets (dismiss completion/diagnostic first if shown) |
| `Ctrl+G`                                                             | Restore focused metadata field or tag to its baseline                                                                  |
| `Ctrl+S`                                                             | Submit unified metadata-and-tag patch for all captured targets                                                         |
| `Ctrl+R`                                                             | Re-read captured targets and replace baselines (prompts if dirty; advertised on stale/unavailable/error states)        |
| `Escape`                                                             | Close completion popup; clear nonempty tag query; close editor (prompts `Enter`/`Escape` confirmation if dirty)        |

In multi-track edits, erasing typed text withdraws that field's replacement so each track keeps its own value; use `Ctrl+D` then `Ctrl+S` to clear the field across all targets (typing after `Ctrl+D` replaces the clear, and erasing that replacement keeps original values). While a write is in flight, both editors remain visible and consume all input without a cancel control.

### Saved-List editor keys

- `Up`/`Down` move between **Name**, **Description**, **Expression**, and **Based on**. `Enter` advances to the next field.
- In the Playlist template, **Membership Tag** replaces **Expression**. It follows **Name** until edited. Enter a literal tag name with at least one graphic character, not query syntax.
- In **Expression**, press `Ctrl+N` to request suggestions. While suggestions are open, `Up`/`Down` select one, `Enter` accepts it, and `Escape` dismisses the popup.
- On **Based on**, use `Left`/`Right` or click the arrows to choose **All Tracks** or a saved List. You cannot choose the List being edited or its descendants. The preview updates immediately and includes filters from all ancestors.
- `Ctrl+S` rechecks the draft and saves it. `playlist new` opens the saved List in **Manual Order**. `list new` and `list from-filter` open it with **Auto**, even for a single tag. Editing preserves the presentation preference and leaves you in the current view. `Escape` closes the editor, asking before discarding changes.

### Playlist membership keys

`:playlist add` and `:playlist remove` capture marked tracks in view order, or the focused track if none are marked. A writable Playlist is any saved List whose local filter is one positive tag.

- **Choose:** Use `Up`/`Down` or `j`/`k` to inspect the tag and membership of the selection (**None**, **Partial**, **All**). Only tracks within the parent List count. If any fall outside it, nothing is added. An invalid parent filter makes the target unavailable instead.
- **Add:** `Enter` or a single click on an eligible row adds the tracks immediately. If other Lists use the tag or the row is too narrow to show any of the tag name, review the tag and press `Enter` to confirm. `N` or the last row opens the [Playlist template](#saved-list-editor-keys) with the active base List as parent.
- **Confirmation and retry:** If the tag spans several pages, use `Page Up` and `Page Down` or the mouse wheel to inspect it. `Home` and `End` jump to the first and last pages. Confirm with `Enter` when the last page is visible. If the terminal is too small to show the decision, enlarge it and wait for the panel to redraw.
- **After adding:** The panel distinguishes newly tagged tracks from [current members](../../user/organize-with-lists.md#add-and-remove-playlist-tracks). `Enter` or `Escape` keeps the source view. Lowercase `o` is available only when at least one captured track is a confirmed member. It opens the Playlist unfiltered, marks only captured tracks that remain members and focuses the first in capture order. If a concurrent change prevents verification, you stay in the source view with your marks and history intact. Reusing an open view preserves its presentation and sort. Playback is unchanged.
- **Remove:** Only available in the active writable Playlist. `Enter` confirms removal of the tag and saved positions in that Playlist. The result distinguishes tracks changed from positions forgotten.
- **Retry:** When **Retry** appears, `Enter` retries the add or removal with the same tracks and Playlist. `Escape` cancels without deleting a newly created Playlist. If another write deletes the Playlist, changes its name or membership tag, or leaves any captured track missing or out of scope, close the panel and restart the command instead.

Outside clicks do not dismiss the panel. Press `Escape` to cancel. If the panel is too small to submit, enlarge the terminal.

### Panel search, Lists layouts, and overlays

Pickers and read-only modal pages accept `Up`/`Down`, `j`/`k`, `PageUp`/`PageDown`, and `Home`/`End`. Pressing `/` inside Lists, Views, or Settings Keyboard searches within that panel (`Enter` activates a match; `Escape` clears search before closing; `Tab`/`Shift+Tab` exits Lists search to Tracks). Lists search matches names and ancestor paths, showing context-only ancestors as non-activatable rows; outside search, `Left`/`Right` collapses/expands tree nodes.

Lists docks as a sidebar when pinned (`L` / `:sidebar`) and its width (26 columns in automatic mode) leaves at least 72 track-content columns after Detail; at narrower widths the pin preference is preserved and the chooser popup remains available. Clicking the already active List preserves its filter and marks.

Track rows show the library's recorded file status before the data columns: `?` for missing, `!` for error, and no symbol for available. The playback caret `>` can appear alongside either symbol.

Overlay-specific controls:

- **Detail sidebar (`d` or divider arrow):** Stays open across `Escape`, temporary popovers, and workspace table gestures. Detail explains the focused track's `?` or `!` above **Metadata**, even when the section is collapsed. When Detail has focus and a track is selected, the status line shows the active Properties and quick-tag shortcuts as space permits. Click either shortcut to open its editor.
- **Output (`o`):** `*` marks the active device/profile and `•` marks other choices. The picker opens on the confirmed device/profile when listed, leaving focus clear during a pending request or missing named PipeWire route (`Enter` is a no-op until a row is focused). `Enter` on a device/profile selects it and closes; `Enter` on `Let system use other outputs` toggles route permission and keeps the popover open.
- **Notifications (`n`):** The workspace status bar can shorten activity labels to `…` for work in progress, `!` for a warning, and `X` for an error. In very narrow terminals, labels can still be clipped when Detail has focus or while you resize a panel. Focus in the panel starts on the dismissible compact status or the first clearable detail. `Up`/`Down` or `k`/`j` move between dismissible rows, skipping pinned details and running tasks. At either end they scroll one line instead. `PageUp`/`PageDown`, `Home`/`End`, and the wheel scroll without moving focus. `x` hides the focused row only while it is visible. Clicking a dismissible row hides it directly. Hiding the compact status leaves the details available. `Escape` closes the panel.
- **Views (`p`), Pipeline (`a`), Help (`?` / `F1`):** `Escape` closes; `Enter` activates in Views; navigation keys scroll Help.

### Playback mode codes

The playback bar displays a locale-neutral four-character ASCII code (`SEQ`/`SHF` order plus `-` off, `*` repeat all, or `1` repeat one); hover shows localized names:

| Code   | Ordering   | Repeat    |
| ------ | ---------- | --------- |
| `SEQ-` | Sequential | Off       |
| `SEQ*` | Sequential | All       |
| `SHF-` | Shuffle    | Off       |
| `SHF*` | Shuffle    | All       |
| `SEQ1` | Sequential | One track |
| `SHF1` | Shuffle    | One track |

## Mouse targets

Left-clicking outside a floating menu or centered Help dismisses it and consumes the click; outside left-clicks during Command Palette or Quick Filter apply their `Escape` rules (counting the Quick Filter status-bar field as inside). Modal editors block workspace mouse gestures; Detail does not.

In the playback bar, `·` introduces an artist link and `/` introduces an album link, even when only one of the two fields is present. Click the name, not the separator.

| Target / gesture                      | Action                                                                                                      |
| ------------------------------------- | ----------------------------------------------------------------------------------------------------------- |
| Track-table wheel                     | Move selection by the configured wheel step (default: 3 rows)                                               |
| Table scrollbar press/drag            | Map visual position to selected track                                                                       |
| Sortable column header click          | Toggle sort on that column (including stationary clicks within the edge resize slop)                        |
| Column header edge drag/release       | Preview terminal-cell width on drag and persist canonical list layout on release; rollback if canceled      |
| Group header click                    | Select first track in section                                                                               |
| Seek rail press/drag/release          | Preview and commit seek (inert when duration is zero)                                                       |
| Playback mode button hover / click    | Show localized mode summary in status bar / advance the [playback-mode cycle](../../system/frontend/tui.md) |
| Soul button click / hover             | Toggle playback / show quality hover panel                                                                  |
| Volume indicator click                | Toggle mute without changing the volume level                                                               |
| Playback title / artist / album click | Reveal current track / filter All Tracks by exact artist / open All Tracks `albums` and reveal track        |
| Active filter in the status bar       | Edit the current Quick Filter                                                                               |
| Shell indicators and picker rows      | Open corresponding panel; select or activate picker row                                                     |

## Validation rules

- Command prefixes match before aliases. Multi-word aliases (such as `scan cancel`) require exact single-space spelling after trimming; bare `select` is not a command. Non-`sort` prefix arguments preserve internal whitespace byte-for-byte.
- Quick Filter and `:filter <text>` share a completer. Expressions get structured query completions; plain search terms get frequency-ranked suggestions from live titles, artists, albums, album artists, genres, composers, works, and tags (excluding List names and other fields).
- Opening `Track Properties` or the quick tag popover is refused with a warning when the selection is empty, the library is busy/unavailable, or any captured target no longer exists.
- Opening or closing an overlay, entering text input, switching Lists, pressing another mouse button, or shutting down cancels an in-progress column-width drag without saving.
- Fixed protocol keys take precedence in their active scopes, including Detail's `Ctrl+K` and `1`–`9`, so custom root bindings cannot override them or trap an overlay or input. Empty shortcut sequences unbind both root dispatch and hints; unsupported terminal chords and later projected collisions omit only those entries.
- Manual-order commands and keys require a saved List in a flat unsorted presentation (if a temporary header sort blocks ordering, the notification prompts re-selecting the current view to clear it). They move marked tracks in current view order (or the focused track when unmarked) and drop commands arriving while an order write is already in flight.

## Compatibility and versioning

Command aliases and fixed modal keys are unversioned.
Stable `tui.*` (and shared `playback.*` / `track.*`) action ids and canonical neutral chord strings in `<config>/tui.yaml` are persisted compatibility surfaces; changing them requires an explicit migration decision.

## Examples

```text
:filter $composer = "Bach"
:view classical-works
:sort display-track-number
:scan
:scan cancel
:edit
:notifications
```

## Related documents

- [TUI frontend specification](../../system/frontend/tui.md)
- [Keyboard maps](../shell/keymap.md)
- [Predicate expression language](../query/predicate-language.md)
- [Built-in track presets](../presentation/track-preset.md)
