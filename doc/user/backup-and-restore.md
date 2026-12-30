# Back up and restore library data

Export curated Aobus library data to a portable [version 1 YAML file](../reference/library/format/yaml.md) and import it to merge additions or replace a target scope.

## What a library backup contains

A library YAML file never copies audio files or embedded cover images: back up your music folder separately and preserve paths relative to the music root.

| Export mode    | Included library data                                                                                                                                                                                   |
| -------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| **Full**       | Curated metadata, tags, [deliberate blank titles](edit-metadata.md#keep-a-title-blank), audio properties, file sizes and modification times, cover content hashes, CUE segment ranges, and saved Lists. |
| **Metadata**   | Curated metadata, tags, deliberate blank titles, and saved Lists (omits technical audio properties and cover hashes).                                                                                   |
| **Delta**      | User edits relative to readable audio files (including blank titles when the file tag is non-empty), tags, and saved Lists.                                                                             |
| **Lists only** | Saved Lists and Manual Order positions (referencing whole or CUE-split tracks by relative path and CUE track number), without track metadata records.                                                   |

Keep these compatibility and boundary rules in mind:

- **Format version:** Only version 1 YAML backups and release databases are supported. Pre-release development databases and backups are not converted (rebuild them by scanning audio files directly), and databases or backups written by a newer Aobus version are refused without modifying your data.
- **Paths and CUE splits:** Track paths stay inside the music root (symlinks to existing files inside the root are accepted; links escaping the root are rejected). **Full** restores rebuild CUE-split tracks without opening the audio file; **Merge** never converts a whole-file track into CUE segments or vice versa ([Disc images and CUE sheets](manage-library.md#disc-images-and-cue-sheets)).
- **Cover art recovery:** After a **Full** restore, covers appear without rescanning as soon as a matching audio file is present under the music root or the machine's cover cache still holds the image. **Metadata** and **Delta** restores read cover art directly from the audio files on disk.

## Export a backup

Choose a `.yaml` file in an existing folder, preferably outside your library. **Check the filename before exporting.** Aobus refuses [supported audio extensions](../reference/media/audio-file.md#supported-extensions-and-codecs), but can replace a recording saved under a different extension.

Export replaces an existing backup. If the filename is a symbolic link, export replaces the link itself, not the file it points to. To update that file, select it directly. Aobus rejects links to folders and to the open library's database or lock files.

- **GTK desktop:** Choose **File → Export Library Data…**, pick an export mode (**Delta**, **Metadata**, **Full**, or **Lists only**), choose **Next**, and save a `.yaml` file. Wait for **Library exported successfully**.
- **Windows desktop:** Choose **More → Export Library Data…** in Modern mode or **File → Export Library Data…** in Classic mode, pick an export mode, choose **Next**, and save a `.yaml` file.
- **CLI:** Check both paths and the library ID with `lib show` before replacing your only backup. For a [custom database](use-cli.md#run-common-cli-workflows), repeat `--database` on every command. Export refuses a missing library, but a different initialized library, even an empty one, can replace the file.

  ```bash
  aobus -C /music lib show
  ```

  If the ID matches the library you want to back up, export it:

  ```bash
  aobus -C /music lib export /backup/library.yaml --mode full
  ```

### Non-UTF-8 filenames

One Track path that is not valid UTF-8 can block **Full**, **Metadata**, and **Delta** exports. It also blocks **Lists only** if a Manual Order entry resolves to that path. Aobus leaves the previous backup intact rather than substitute bytes that could point to another file.

**Keep the original backup.** Use plain CLI output, not JSON or YAML. The Track ID and any escaped path are diagnostic clues, not filenames. Locate the exact file on disk and use its actual root-relative filename bytes, for example through shell completion. Never paste the escaped text as a path or guess which file it means.

Follow the [pre-rename checks](manage-library.md#before-renaming-files) to backfill pending fingerprints and verify a match at the original path. Rename the file to a valid UTF-8 name, confirm the move in the scan preview, then apply the scan and retry export.

## Preview and import a backup

- **Merge** keeps target tracks and Lists absent from the backup, updates matched tracks, and adds backup Lists as new Lists.
- **Restore** replaces the backup's scope (**library tracks and Lists** for Full, Metadata, and Delta; **Lists** for Lists only).

### Preview and apply from the CLI

The examples use the default database. For a [custom database](use-cli.md#run-common-cli-workflows), repeat `--database` on every command, from initialization through verification. Before previewing, check both paths and the target library ID with `lib show`.

Both preview and import require an existing library. For a **new** destination, run `aobus -C /target init` first. This creates an empty library without scanning the music folder. If you expected existing edits, check the target path instead of creating a replacement.

Before previewing an import into an empty library, check the backup's export mode. Skip the initial scan for **Full**, **Metadata**, and **Delta**: the backup supplies Tracks.

- **Full:** You can restore Tracks while the audio files are offline.
- **Metadata:** Put the audio files at their original relative paths so Aobus can read technical properties and embedded covers.
- **Delta:** Put the original audio files at the same relative paths under `/target` and make sure they're readable. Aobus uses them to fill in metadata omitted from the backup. If a file is missing, unreadable, or different, import can silently leave fields such as title and artist blank or use the wrong values. Scanning later won't recover those fields.
- **Lists only:** [Scan](manage-library.md#scan-for-file-changes) or restore the matching Tracks first. Manual Order positions match by relative path and, for CUE segments, CUE track number.

1. Preview the mode you intend to apply. For **Merge**, substitute `--mode merge` for `--mode restore`:

   ```bash
   aobus -C /target -O json lib import --dry-run /backup/library.yaml --mode restore
   ```

   Inspect `payloadVersion`, `payloadMode`, `targetScope`, the track and List create/update/delete counts, `danglingReferencesIgnored`, and `invalidFiltersKept`. Lists counted under `invalidFiltersKept` restore with their filter text preserved and show zero members until you fix the filter.

   If `danglingReferencesIgnored` is nonzero for **Lists only**, check for missing Tracks or mismatched paths and CUE track numbers. Add missing Tracks, correct any mismatches, and preview again. Import drops unresolved positions; scanning later won't recover them.

   If the CLI warns about [non-UTF-8 filenames](#non-utf-8-filenames), **keep the original backup**. Import preserves legacy path bytes on filesystems that accept them. The warning also applies when a **Lists only** import resolves a Manual Order entry to such a path.

2. Keep the backup file, target library, and audio files unchanged, then apply. The command builds a new plan; it does not check against the earlier `--dry-run`.

   **Restore** replaces the backup's scope:

   ```bash
   aobus -C /target lib import /backup/library.yaml --mode restore --confirm-destructive-restore
   ```

   Or, for **Merge** (the default):

   ```bash
   aobus -C /target lib import /backup/library.yaml --mode merge
   ```

### Apply from the desktop

- **GTK desktop (Restore only):** Choose **File → Import Library Data…**, select a `.yaml` file, review the scope and counts in **Confirm Restore**, and choose **Restore Library** or **Restore Lists**.
- **Windows desktop (Merge or Restore):** Choose **More → Import Library Data…** in Modern mode or **File → Import Library Data…** in Classic mode, select **Merge (keep records outside the backup)** or **Restore (replace the backup scope after preview)**, and choose **Next** to pick the `.yaml` file.
  - **Merge** applies immediately after you select the file without showing a preview dialog; use `lib import --dry-run` with `--mode merge` first when you need a preview.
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
- **Renaming files after Restore:** `lib verify` can report `changed` and still exit successfully. If a file is marked `Missing` or its size or modification time differs, scan at its original path before backfilling fingerprints. Follow the [pre-rename checks](manage-library.md#before-renaming-files) before any scan. If you already moved files, [diagnose the moves](manage-library.md#recover-a-move-without-a-stored-fingerprint) before scanning to avoid importing duplicates.

## Related documents

- [Manage a library](manage-library.md)
- [Edit track metadata](edit-metadata.md)
- [Library YAML format reference](../reference/library/format/yaml.md)
- [CLI command reference](../reference/cli/command.md)
