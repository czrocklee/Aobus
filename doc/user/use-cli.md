# Use the Aobus CLI

Initialize, scan, inspect, query, export, and update an Aobus library from a shell or script without starting a graphical or terminal UI session.

## Run common CLI workflows

1. **Select the music root:** Pass `-C <path>` (`--root <path>`) on each command, or export `AOBUS_ROOT` once for your shell session. When neither is set, `aobus` uses the current working directory.
2. **Initialize and inspect a library** (`init` creates `.aobus/library/` and runs the initial scan):

   ```bash
   aobus -C /music init
   aobus -C /music lib show
   ```

3. **Preview and apply scans** after files beneath the root change ([Manage a library](manage-library.md)):

   ```bash
   aobus -C /music scan --dry-run --verbose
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

6. **Preview mutations safely:** On commands such as `scan`, `track update`, `list delete`, or `lib import`, put `--dry-run` before options that take values (see [clearing a title](edit-metadata.md#keep-a-title-blank)). Verify the affected count, then rerun without `--dry-run` to commit.
7. **Inspect all commands:** Run `aobus --help-all` for the complete subcommand tree, or consult the [CLI command reference](../reference/cli/command.md).

## Streams and exit statuses

| Channel or exit code       | Behavior                                                                      |
| -------------------------- | ----------------------------------------------------------------------------- |
| Standard output (`stdout`) | Command result payloads only, keeping piped JSON, JSON Lines, and YAML clean. |
| Standard error (`stderr`)  | Error diagnostics and `--verbose` progress output.                            |
| Exit `0`                   | Command succeeded (including empty query results and no-op updates).          |
| Exit `1`                   | Library, validation, I/O, or runtime failure.                                 |
| Exit `2`                   | The library changed, but the CLI could not deliver the result.                |
| Nonzero parser code        | Invalid command-line flags or arguments rejected by the CLI parser.           |

**Do not retry a write automatically on exit `2`.** Check the library first. Stderr gives the last committed revision; stdout may be incomplete. A scan can also commit some tracks and exit `1` if other files fail. See [streams and exit codes](../reference/cli/command.md#streams-and-exit-codes).

## Related documents

- [Manage a library](manage-library.md)
- [Edit track metadata](edit-metadata.md)
- [Back up and restore](backup-and-restore.md)
- [CLI command reference](../reference/cli/command.md)
- [Predicate language reference](../reference/query/predicate-language.md)
- [Format language reference](../reference/query/format-language.md)
