# Use the Aobus CLI

Initialize, scan, inspect, query, export, and update an Aobus library from a shell or script without starting a graphical or terminal UI session.

## Run common CLI workflows

1. **Select the music root:** Pass `-C <path>` (`--root <path>`) on each command, or export `AOBUS_ROOT` once for your shell session. When neither is set, `aobus` uses the current working directory.

   The database defaults to `.aobus/library` inside the music folder. If you keep it elsewhere, pass `--database` on **every command**, including `init` and `scan`. Use an absolute path if you change working directories. For example, to check an existing library:

   ```bash
   aobus -C /music --database "/data/My Library" -O json lib show
   ```

   Check both paths and the library ID before scanning. The same database can open with a different music folder, making tracks appear missing. The revision tells you whether that library has changed, not which library you opened.

2. **Initialize a new library.** Preview the selected location first:

   ```bash
   aobus -C /music init --dry-run
   ```

   If you see `Would initialize library.` but expected an existing library, check `-C` or `AOBUS_ROOT` and any `--database` override. For a new library, create empty storage without scanning the folder and inspect the result:

   ```bash
   aobus -C /music init
   aobus -C /music lib show
   ```

3. **Index the music** with a separate [scan](manage-library.md#scan-for-file-changes). Repeat after files change. Skip the initial scan to add individual files with `track create` or [restore a backup that supplies Tracks](backup-and-restore.md#preview-and-apply-from-the-cli). For **Delta**, put the original audio files in place before import. For **Lists only**, index matching Tracks first to preserve Manual Order.

   ```bash
   aobus -C /music scan --dry-run --verbose
   ```

   If the changes match what you expected, apply them:

   ```bash
   aobus -C /music scan
   ```

4. **Query tracks** by explicit track IDs or a [predicate filter](../reference/query/predicate-language.md), optionally formatting rows with `--format` ([format language](../reference/query/format-language.md)):

   ```bash
   aobus -C /music track show --filter '$artist = "Miles Davis"'
   ```

5. **Produce machine-readable output** with `-O json` or `-O yaml` (`--output`):

   ```bash
   aobus -C /music -O json lib stats
   ```

   Structured commands emit one complete JSON or YAML document, except `track show -O json`, which emits JSON Lines (one JSON object per matched track, and empty standard output when zero tracks match).

6. **Preview changes to an existing library:** On commands such as `scan`, `track update`, `list delete`, or `lib import`, put `--dry-run` before options that take values (see [clearing a title](edit-metadata.md#keep-a-title-blank)). Verify the affected count, then rerun without `--dry-run` to commit.
7. **Inspect all commands:** Run `aobus --help-all` for the complete subcommand tree, or consult the [CLI command reference](../reference/cli/command.md).

## Streams and exit statuses

| Channel or exit code       | Behavior                                                                      |
| -------------------------- | ----------------------------------------------------------------------------- |
| Standard output (`stdout`) | Command result payloads only, keeping piped JSON, JSON Lines, and YAML clean. |
| Standard error (`stderr`)  | Error diagnostics and `--verbose` progress output.                            |
| Exit `0`                   | Command succeeded (including empty query results and no-op updates).          |
| Exit `1`                   | Library, validation, I/O, or runtime failure.                                 |
| Exit `2`                   | The CLI committed a revision but could not deliver the result.                |
| Nonzero parser code        | Invalid command-line flags or arguments rejected by the CLI parser.           |

**Do not retry a write automatically on exit `2`.** Check the library first. Stderr gives the last committed revision; stdout may be incomplete. Exit `1` can also follow a partial scan or a successful `init` whose output failed. See [streams and exit codes](../reference/cli/command.md#streams-and-exit-codes).

## Related documents

- [Manage a library](manage-library.md)
- [Edit track metadata](edit-metadata.md)
- [Back up and restore](backup-and-restore.md)
- [CLI command reference](../reference/cli/command.md)
- [Predicate language reference](../reference/query/predicate-language.md)
- [Format language reference](../reference/query/format-language.md)
