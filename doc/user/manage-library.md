# Manage a music library

Keep your library synchronized with the [supported audio files](../reference/media/audio-file.md) beneath its music root, split multi-track FLAC or WAV disc images with CUE sheets, verify audio fingerprints, and save track searches as reusable Lists.

## Scan for file changes

A scan imports new supported audio files, refreshes technical audio properties for modified files, reconnects moved or renamed files when identity matches uniquely, and marks missing files without deleting track records. Curated metadata and tags remain authoritative after initial import: rescanning never overwrites your library edits with file tags.

- **GTK desktop:** Open the library with **File → Open Library…**, then choose **File → Scan Library**. While background status shows **Indexing audio identity**, **Scan Library** stays unavailable and cannot be canceled; if you add files during a scan, run **Scan Library** again once it finishes (a second request is not queued).
- **Windows desktop:** Choose **More → Scan Library** in Modern mode, or **File → Scan** (or the toolbar **Scan** button) in Classic mode. A failed scan leaves the folder open so you can resolve the issue and scan again.
- **TUI:** Run `:scan` to start an eager scan, or `:scan cancel` to request cancellation.
- **CLI:** For a new library, [initialize it](use-cli.md#run-common-cli-workflows) first. Preview planned changes before applying them:

  ```bash
  aobus -C /music scan --dry-run --verbose
  ```

  In verbose dry-run output, `moved` and `spelling-changed` items show `old -> new` and reconnect existing tracks without creating duplicates; `missing-segments` indicates a split disc image will regain a deleted CUE track.

  If a preview shows `new` and `missing` for a rename, **do not apply the scan yet**. A case-only rename involving a cloud placeholder or link can prevent safe file-ID matching. [Diagnose the move](#recover-a-move-without-a-stored-fingerprint) before scanning to avoid importing a duplicate.

  If the preview matches the changes you expected, apply the scan:

  ```bash
  aobus -C /music scan
  ```

On POSIX systems, even an ordinary scan can import a filename that is not valid UTF-8 without warning. A single such path can [block a backup](backup-and-restore.md#non-utf-8-filenames).

## Disc images and CUE sheets

Place a UTF-8 `.cue` file beside a FLAC or WAV file of the same base name to split that file into one track per CUE audio track ([CUE sheet reference](../reference/media/cue-sheet.md)):

- `Album.flac.cue` applies only to `Album.flac` and takes precedence over `Album.cue`; the `FILE` name inside the sheet is ignored.
- Legacy text encodings are rejected rather than guessed; convert the `.cue` file to UTF-8 and scan again.
- Only FLAC and WAV files are split. For other formats, remove or rename the `.cue` file to import the audio file as a single track.

Scanning never deletes tracks, alters stored segment ranges, or splits an audio file already imported as a single track:

- To split an already-imported whole file—or to replace stored CUE ranges after editing a sheet—delete its existing track records first and scan again.
- Deleting one track of a split file and rescanning recreates that missing CUE track while the audio file remains unchanged.
- Editing titles in the `.cue` sheet after import does not overwrite curated library metadata. Track details display **CUE Track Number**, **Start Time**, and **End Time (exclusive)**.

## Verify or backfill audio fingerprints from the CLI

Close any other Aobus session that has the library open before running `lib fingerprint`; even read-only verification acquires the library writer lease.

To check whether encoded audio changed in place without altering file size or modification time, use the file's path relative to the music root:

```bash
aobus -C /music lib fingerprint --verify 'Album/Track.flac'
```

- `--verify` compares encoded audio (not file tags) and reports `match`, `mismatch`, or `pending` without modifying the library (`pending` means no fingerprint is stored yet). If the file is missing or its size or modification time changed, preview `scan` instead.
- When `--verify` offers a confirmation token and you want to record the observed audio identity, rerun the command with `--confirm <TOKEN>` before renaming the file. Confirming updates the stored fingerprint and keeps your track edits, though whole-file technical properties (such as duration or sample rate) are not refreshed when file size and timestamp are unchanged.
- For a library-wide manifest check without modifying the database, run `aobus -C /music lib verify`.

### Before renaming files

Fingerprints can be pending after `scan --defer-fingerprint` or **Restore**. Use plain CLI output and the same music root throughout.

1. Keep each file at its original path. If it is available and its size and modification time match the library, skip to step 2. Otherwise, including when a file is marked `Missing`, refresh its record at the original path. **A scan covers the entire root.** Restore all pending moves or keep other moved files outside the root, then review `aobus -C /music scan --dry-run`. Stop on unexpected `new` or `missing` entries. If the preview shows only intended changes, run `aobus -C /music scan`.
2. Run `aobus -C /music lib fingerprint --pending` to backfill available files whose size and modification time match the library. It can skip files and still exit successfully. Before renaming, require `match` from `aobus -C /music lib fingerprint --verify <old-uri>` for **each file**.
3. After renaming, preview `aobus -C /music scan --dry-run --verbose`. Apply the scan only if the intended paths show `moved` or `spelling-changed` and there are no unexpected `new` or `missing` entries. If a move is unresolved, follow the steps below instead.

### Recover a move without a stored fingerprint

Use the same music root throughout. `aobus -C /music lib dump --manifest` shows which paths have entries, not whether fingerprints are pending. If the destination already has its own entry, `lib relink` cannot merge the records. `--verify` cannot check an absent original file. For an unbound destination, try:

```bash
aobus -C /music lib relink --dry-run --from 'Old/Track.flac' --to 'New/Track.flac'
```

- **No audio signature:** Identify the original audio independently, for example from a trusted backup. If unsure, stop: a new fingerprint cannot authenticate the file you restore. Return it to its original path and follow the [pre-rename steps](#before-renaming-files).
- **Ambiguous matches:** Identical audio can match several old paths to several new ones. Preview only a pair you trust with the command above. If the preview confirms that pair, repeat without `--dry-run` to apply it, then preview the remaining moves with `aobus -C /music scan --dry-run`.

## Filter tracks and save a List

### Understand filtering and suggestions

GTK, the Windows desktop, and the TUI track filter share the same search rules ([predicate language reference](../reference/query/predicate-language.md)):

| Mode                | How to trigger                                                                            | Matching behavior                                                                                                                                                               |
| ------------------- | ----------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| **Quick mode**      | Enter plain words (default). Punctuation inside names such as `P!nk` stays in Quick mode. | Every term must match across common metadata fields (case-insensitive, accent-sensitive) or exact tag names. Quote phrases such as `"Massive Attack"` to keep them as one term. |
| **Expression mode** | Start with `$`, `@`, `#`, or `%` (optionally preceded by `(`, `not`, or `!`).             | Evaluates field-specific predicates such as `$composer ~ "Bach"` or `#"jazz" and $year >= 1960`.                                                                                |

Suggestions insert existing library values:

- Typing an ASCII prefix of at least three letters or digits also matches supported romanized aliases—Mandarin pinyin for Han text and romanized Kana for Kana text (for example, typing `zhoujielun` can suggest `周杰倫`).
- Accept the suggestion to insert the library's original text. Submitting `zhoujielun` without accepting a suggestion searches for that literal ASCII string; filtering itself never transliterates.
- An empty suggestion popup does not mean the filter matches zero tracks.

### Save a filter as a List

1. In GTK or the Windows desktop, enter a Quick search or predicate expression and verify the matching rows.
2. When the resolved filter is non-empty and valid, choose **Create List from current filter** (or right-click **All Tracks** or a saved parent List and choose **New List…**).
3. Enter a **Name**, review the effective filter and preview count, pick an initial presentation, and select **Create**.

Creating from **All Tracks** makes a root List; creating from a saved List nests the new List under that parent. Saved Lists store the filter expression so their membership updates automatically as tracks and metadata change; see [Organize music with Lists and Playlists](organize-with-lists.md).

## Related documents

- [Organize music with Lists and Playlists](organize-with-lists.md)
- [Predicate language reference](../reference/query/predicate-language.md)
- [CUE sheet reference](../reference/media/cue-sheet.md)
- [Supported audio files](../reference/media/audio-file.md)
- [CLI command reference](../reference/cli/command.md)
