# Back up and restore library data

Export curated Aobus library data to a portable [version 1 YAML file](../reference/library/format/yaml.md) and import it to merge additions or replace a target scope.

## What a library backup contains

A library YAML file never copies audio files or embedded cover images: back up your music folder separately and preserve paths relative to the music root. Every mode except **Lists only** includes your play counts and last-played times, so keep backup files as private as your listening history.

| Export mode    | Included library data                                                                                                                                                                                                    |
| -------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| **Full**       | Curated metadata, tags, [deliberate blank titles](edit-metadata.md#keep-a-title-blank), audio properties, file sizes and modification times, cover content hashes, CUE segment ranges, play statistics, and saved Lists. |
| **Metadata**   | Curated metadata, tags, deliberate blank titles, play statistics, and saved Lists (omits technical audio properties and cover hashes).                                                                                   |
| **Delta**      | User edits relative to readable audio files (including blank titles when the file tag is non-empty), tags, play statistics, and saved Lists.                                                                             |
| **Lists only** | Saved Lists and Manual Order positions (referencing whole or CUE-split tracks by relative path and CUE track number), without track metadata records.                                                                    |

Keep these compatibility and boundary rules in mind:

- **Format version:** Only version 1 YAML backups and release databases are supported. Pre-release development databases and backups are not converted (rebuild them by scanning audio files directly), and databases or backups written by a newer Aobus version are refused without modifying your data.
- **Paths and CUE splits:** Track paths stay inside the music root (symlinks to existing files inside the root are accepted; links escaping the root are rejected). **Full** restores rebuild CUE-split tracks without opening the audio file; **Merge** never converts a whole-file track into CUE segments or vice versa ([Disc images and CUE sheets](manage-library.md#disc-images-and-cue-sheets)).
- **Cover art recovery:** After a **Full** restore, covers appear without rescanning as soon as a matching audio file is present under the music root or the machine's cover cache still holds the image. **Metadata** and **Delta** restores read cover art directly from the audio files on disk.

## Export a backup

- **GTK desktop:** Choose **File → Export Library Data…**, pick an export mode (**Delta**, **Metadata**, **Full**, or **Lists only**), choose **Next**, and save a `.yaml` file. Wait for **Library exported successfully**.
- **Windows desktop:** Choose **More → Export Library Data…** in Modern mode or **File → Export Library Data…** in Classic mode, pick an export mode, choose **Next**, and save a `.yaml` file.
- **CLI:**

  ```bash
  aobus -C /music lib export /backup/library.yaml --mode full
  ```

## Preview and import a backup

- **Merge** keeps target tracks and Lists absent from the backup, updates matched tracks, and adds backup Lists as new Lists.
- **Restore** replaces the backup's scope (**library tracks and Lists** for Full, Metadata, and Delta; **Lists** for Lists only).

Play statistics (play counts and last-played times) follow their own rule: **Merge** keeps the larger play count and the later last-played time of the library and the backup, so it never lowers them, while **Restore** sets them to the backup's values. The preview counts do not include them.

### Preview and apply from the CLI

1. Run a dry run in the exact mode you intend to apply:

   ```bash
   aobus -C /target -O json lib import /backup/library.yaml --mode restore --dry-run
   ```

   Inspect `payloadVersion`, `payloadMode`, `targetScope`, the track and List create/update/delete counts, `danglingReferencesIgnored`, and `invalidFiltersKept`. Lists counted under `invalidFiltersKept` restore with their filter text preserved and show zero members until you fix the filter.

2. Keep the backup file, target library, and audio files unchanged, then apply:

   ```bash
   # Replace the backup's scope (requires explicit confirmation):
   aobus -C /target lib import /backup/library.yaml --mode restore --confirm-destructive-restore

   # Or merge non-destructively (default mode):
   aobus -C /target lib import /backup/library.yaml --mode merge
   ```

### Apply from the desktop

- **GTK desktop (Restore only):** Choose **File → Import Library Data…**, select a `.yaml` file, review the scope and counts in **Confirm Restore**, and choose **Restore Library** or **Restore Lists**.
- **Windows desktop (Merge or Restore):** Choose **More → Import Library Data…** in Modern mode or **File → Import Library Data…** in Classic mode, select **Merge (keep records outside the backup)** or **Restore (replace the backup scope after preview)**, and choose **Next** to pick the `.yaml` file.
  - **Merge** applies immediately after you select the file without showing a preview dialog; run the CLI `--mode merge --dry-run` command first when you need a preview.
  - **Restore** opens **Confirm Restore** so you can verify counts before choosing **Restore Library** or **Restore Lists**.

Canceling any dialog or file chooser leaves the library unchanged.

## Verify after import

1. Check counts and manifest health from the CLI:

   ```bash
   aobus -C /target lib stats
   aobus -C /target lib verify
   ```

2. Confirm that restored audio files sit at the expected paths beneath `/target` and spot-check curated metadata, tags, covers, and List orders.

Keep these post-import behaviors in mind:

- **Track and List IDs:** **Restore** assigns new Track and List IDs, so scripts referencing old numeric IDs must look them up again, and saved UI state tied to previous IDs (open List views, per-List column layouts and presentations, and the saved playback position) resets. **Merge** preserves existing Track IDs for updated tracks and assigns new IDs to imported Lists.
- **Renaming files after import:** Before renaming audio files whose fingerprints are still pending, ensure their file records are current (`aobus -C /target scan` if size or timestamp differs, then `aobus -C /target lib fingerprint --pending`) so a subsequent scan reconnects your curated tracks rather than importing duplicates.

## Related documents

- [Manage a library](manage-library.md)
- [Edit track metadata](edit-metadata.md)
- [Library YAML format reference](../reference/library/format/yaml.md)
- [CLI command reference](../reference/cli/command.md)
