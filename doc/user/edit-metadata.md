# Edit track metadata

Update built-in fields, structured Credits, tags, and custom key-value metadata for single or multiple tracks across GTK, the Windows desktop, the TUI, and the CLI. All edits are stored in the Aobus library database and carried in [library backups](backup-and-restore.md); Aobus never writes to your audio files on disk.

## Batch-edit and clear fields

When selected tracks have different values for a field, Properties and detail views display `<Multiple Values>` (a display marker that is never written literally as text). Read-only **Audio Properties** cannot be edited or cleared.

- **Replace across selected tracks:** Type a new value into the field and save. Note that spaces count as text and will replace existing values.
- **Keep each track's original value:** Leave `<Multiple Values>` untouched—or erase every character you typed before saving.
- **Clear a field across selected tracks:**
  - **GTK and Windows:** Turn on **Clear _Field_ for _N_ tracks** (where _N_ matches your selection), then choose **Save**. Turn it off before saving to keep original values.
  - **TUI:** Focus the field in **Track Properties** and press `Ctrl+D` to mark it for clearing, or `Ctrl+G` to restore the loaded state for that field while keeping other edits intact. Typing after `Ctrl+D` replaces the clear; erasing that text returns to keeping original values.

### Keep a title blank

Deleting the text in single-track Properties (GTK or Windows) and saving records a deliberate blank title. Leaving an already-blank **Title** untouched does not record an explicit clear.

To record a deliberate blank title across multiple tracks—or on a single track whose title is already blank—so [library backups](backup-and-restore.md#export-a-backup) preserve the intentional clear:

- **GTK or Windows:** Open **Properties** / **Properties…**, turn on **Clear Title for _N_ track(s)**, and choose **Save**.
- **TUI:** Open **Track Properties** (`e`), focus **Title**, press `Ctrl+D`, and press `Ctrl+S`.
- **CLI:** Preview with `aobus -C /music track update --dry-run 42 --title ""` (replace `42` with the track ID or `--filter` and a predicate). Keep `--dry-run` before the [field options](../reference/cli/command.md#command-inventory). Verify the preview, then remove `--dry-run` to commit.

## Edit Credits

Credits support twelve kinds: **Conductor**, **Ensemble**, **Soloist**, **Performer**, **Lyricist**, **Arranger**, **Writer**, **Producer**, **Engineer**, **Mixer**, **DJ-mixer**, and **Remixer**. **Artist**, **Album Artist**, and **Composer** remain separate scalar fields ([track field reference](../reference/library/model/track-field.md)).

- **Previews and detail visibility:** Summary cells show the first name plus `+N` for additional entries (including duplicates). Detail views list every name and optional role when selected tracks agree, or `<Multiple Values>` when they differ. Kinds after **Performer** appear in detail views only when populated or when **Show empty fields** is enabled; add the first entry for a hidden kind from the full Credits editor.
- **Scoped vs full editor:** Opening a single category (such as **Credits scope: Conductor**) locks **Kind** to that category. Opening **Credits scope: All credit kinds** lets you change **Kind** (moving the entry to the end of its new category); **Move up** and **Move down** reorder entries within a category. Every entry requires a non-blank **Name**; leaving **Role or instrument (optional)** blank stores no role.
- **Multi-track Credit scopes:** A category shared identically across all selected tracks loads its full list. When selected tracks disagree in a scope, choose **Replace this scope on all selected tracks** before authoring replacements, or choose **Clear this scope**. Untouched categories keep each track's existing entries.
- **Staging inside Properties:** In GTK, Windows, and TUI Properties dialogs, **Save credits** stages that scope into the parent dialog without writing to the database yet. Close or finish the active Credits editor before parent **Save** becomes available; saving Properties commits all staged Credit scopes, scalar fields, custom metadata, and tags together.

## Edit by frontend

### GTK desktop

1. Select one or more tracks and open the detail pane, or right-click the selection and choose **Properties** (multi-field dialog) or **Edit Tags** (tag popover).
2. In the detail pane:
   - Click **Edit Value** beside a scalar field; press `Enter` or click outside to commit, or `Escape` to cancel.
   - Click a **Conductor**, **Ensemble**, or **Soloist** summary for a scoped Credits editor, or open the full Credits action for all kinds.
   - Click the **Custom Metadata** (`+`) button, enter a **Key** and **Value** (custom keys must not duplicate built-in or existing keys), and choose **Add**.
   - Add or remove tags in the tag-chip editor.

Deleting a custom metadata entry or running **Clear this scope → Save credits** in the GTK detail pane offers **Undo** only when every selected track previously shared the exact same non-empty value or credit list in that scope. Windows and TUI Properties dialogs do not offer Credits Undo.

### Windows desktop

1. Select one or more track rows and press `Alt+Enter`, right-click a row and choose **Properties…**, or choose **More → Properties…** (Modern) / **View → Properties…** (Classic).
2. Edit writable scalar fields, open **Credits scope: _Scope_** or **Credits scope: All credit kinds** (also available directly from **Track Details**), edit shared tags, and add, edit, or delete custom metadata.
   - **Properties** always targets the tracks that were selected when the dialog opened, even if table selection changes later.
   - If **Save** remains disabled because unfinished text is sitting in the tag, **New key**, or **New value** input, click **Add** or clear that input box.
3. Choose **Save**. If the library changed while **Properties** was open, **Save** disables while preserving your draft: choose **Reload → Discard Changes** to load current values for the same tracks, or close and reopen **Properties…**. If **Library is busy. Try again.** appears, retry **Save** once background work finishes.

### TUI

Press `t` (`:tags`) for quick tag editing, or press `e` (`:edit` / `:properties`) for **Track Properties** (`Enter` on a category summary opens scoped Credits; `Ctrl+O` on **Metadata** opens all Credit kinds; `Ctrl+S` stages child Credits and then commits parent Properties). See [Use the terminal frontend](use-tui.md#select-and-edit-tracks).

### CLI

Preview a filtered or single-track update with `--dry-run`, verify the matched track count, and rerun without `--dry-run` to commit ([CLI command reference](../reference/cli/command.md)):

```bash
aobus -C /music -O json track update --dry-run --filter '$album = "Kind of Blue"' \
  --album-artist "Miles Davis" --set source=curated
```

## Related documents

- [Use the Windows desktop](use-windows-desktop.md)
- [Use the terminal frontend](use-tui.md)
- [Use the Aobus CLI](use-cli.md)
- [Back up and restore](backup-and-restore.md)
- [Track field reference](../reference/library/model/track-field.md)
- [CLI command reference](../reference/cli/command.md)
