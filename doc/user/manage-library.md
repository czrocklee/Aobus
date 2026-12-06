# Manage a music library

Keep your library synchronized with the [supported audio files](../reference/media/audio-file.md) beneath its music root, split multi-track FLAC or WAV disc images with CUE sheets, verify audio fingerprints, and save track searches as reusable Lists.

## Scan for file changes

A scan imports new supported audio files, refreshes technical audio properties for modified files, reconnects moved or renamed files when identity matches uniquely, and marks missing files without deleting track records. Curated metadata and tags remain authoritative after initial import: rescanning never overwrites your library edits with file tags.

- **GTK desktop:** Open the library with **File → Open Library…**, then choose **File → Scan Library**. While background status shows **Indexing audio identity**, **Scan Library** stays unavailable and cannot be canceled; if you add files during a scan, run **Scan Library** again once it finishes (a second request is not queued).
- **Windows desktop:** Choose **More → Scan Library** in Modern mode, or **File → Scan** (or the toolbar **Scan** button) in Classic mode. A failed scan leaves the folder open so you can resolve the issue and scan again.
- **TUI:** Run `:scan` to start an eager scan, or `:scan cancel` to request cancellation.
- **CLI:** Preview planned changes before applying them:

  ```bash
  aobus -C /music scan --dry-run --verbose
  aobus -C /music scan
  ```

  In verbose dry-run output, `moved` and `spelling-changed` items show `old -> new` and reconnect existing tracks without creating duplicates; `missing-segments` indicates a split disc image will regain a deleted CUE track.

If a case-only rename involves a cloud placeholder or link that prevents safe file-ID matching, or if its audio fingerprint is still pending, keep or restore the filename stored in the library, backfill pending fingerprints (`aobus -C /music lib fingerprint --pending`), and verify that `scan --dry-run --verbose` reports `moved` or `spelling-changed` before applying.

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

To backfill pending fingerprints in bulk for available files whose size and modification time still match the library:

```bash
aobus -C /music lib fingerprint --pending
```

To check whether encoded audio changed in place without altering file size or modification time—or to fill a pending fingerprint for one root-relative path before renaming the file:

```bash
aobus -C /music lib fingerprint --verify 'Album/Track.flac'
```

- `--verify` compares encoded audio (not file tags) and reports `match`, `mismatch`, or `pending` without modifying the library (`pending` means no fingerprint is stored yet). If the file is missing or its size or modification time changed, preview `scan` instead.
- When `--verify` offers a confirmation token and you want to record the observed audio identity, rerun the command with `--confirm <TOKEN>` before renaming the file. Confirming updates the stored fingerprint and keeps your track edits, though whole-file technical properties (such as duration or sample rate) are not refreshed when file size and timestamp are unchanged.
- For a library-wide manifest check without modifying the database, run `aobus -C /music lib verify`.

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
