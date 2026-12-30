# CLI command reference

This page defines the `aobus` command-line syntax, validation rules, plain status lines, and YAML/JSON output schemas.
The command surface and output shapes are unversioned; execution behavior belongs to the [CLI frontend specification](../../system/frontend/cli.md).

## Global options

| Option                                 | Meaning                                                            |
| -------------------------------------- | ------------------------------------------------------------------ |
| `-C, --root <dir>`                     | Music root; falls back to `AOBUS_ROOT`, then the current directory |
| `--database <dir>`                     | Database directory; defaults to `<root>/.aobus/library`            |
| `-O, --output <plain \| yaml \| json>` | Output format; default `plain`; names are case-insensitive         |
| `--help-all`                           | Recursive complete command help                                    |
| `--version`                            | Application version                                                |

An unset or empty `AOBUS_ROOT` falls back to the current directory when `-C` is omitted. An explicitly empty `-C ""` or `--database ""` is rejected before opening or creating storage. The CLI treats brackets literally in all filesystem paths and manifest URIs, including `AOBUS_ROOT`. Quote these arguments to prevent shell expansion: `aobus lib export '[[aabb]]'` writes `[[aabb]]`, not `[ab]`.

Relative `--database` paths resolve against the working directory, not the music root. The override applies to this invocation only. Once the CLI parses `--database`, a missing or invalid directory never makes it fall back to default storage. Use a dedicated directory: LMDB can overwrite an unrelated file named [`lock.mdb`](../library/storage/database.md#environment).

In scripts, put `--root="$root" --database="$db"` before the command. For `-C`, `--root` and `--database`, prefix any path starting with `-` with `./`, even when attached (`--root=./-music`). `AOBUS_ROOT` needs no such prefix.

A library selector cannot serve as a separate required option value. For example, `list create --name --database=db` fails with exit `114` rather than writing to the default library. To use the literal name, attach it: `list create --name=--database=db`. This rule covers `--database`, `--root` and `-C` with or without attached paths, including Windows `/database`, `/root` and `/C` forms. It does not apply to the three literal arguments of [`--credit`](#track-update-options).

The meaning of `--` depends on what the command still expects:

- In `--title --`, the `--` is a literal value. `track update 1 --title -- --database=db` sets the title of Track 1 in `db` to `--`.
- Before a required positional argument, `--` makes the following text literal. `tag add -- --database=db 1` adds the tag `--database=db` to Track 1.
- After a [metadata or tag vector](#track-update-options), `--` ends only that vector. Option parsing resumes, so `track update 1 --add-tag live -- --database=db` **does** update `db`.
- Once the command has its positional arguments and no option is consuming a value, `--` returns to its parent. `track delete 1 -- --help` shows help, but `track delete 1 -- --database=db` exits `114` without opening either library. A leading `--` cannot introduce a command.

On Windows, use ordinary local drive paths such as `C:\Music` for the music root and database directory. Namespace-prefixed paths (`\\?\C:\Music`, `\\?\Volume{…}\Music`, or a relative path resolved against a namespace-prefixed working directory) are rejected before opening or creating the database; the [database storage requirements](../library/storage/database.md) also apply. Individual media path arguments may use extended DOS paths (`\\?\C:\Music\track.flac`) subject to library-root and file checks, while volume GUID paths and `\\.\` device namespace paths are rejected.

Specify exactly one complete command, such as `list create` or `list.create`. Put dotted options after the command (`list create --list.create.name=Alpha`). Both `--list.create.name=Alpha` and `list --create.name=Alpha` are usage errors. Selecting multiple commands in one invocation is also a usage error, even with `++` between them. In either case, the CLI rejects the invocation before running any command.

## Opening and creating a library

Only `init` without `--dry-run` creates a library. It initializes empty storage in the selected database directory without scanning the music folder. If the music root does not exist yet, keep its path clear of the [database and lock files](../library/storage/database.md#environment). For example, `-C db/data.mdb --database db init` can create a file where the music folder should be. Repeating `init` preserves the library ID and contents. Run `scan` separately to index the folder, `track create` to add individual files, or `lib import` to load a backup.

`init --dry-run` checks whether initialization is needed and whether a writer is active, without creating the music folder or initializing storage. If another session holds the writer lease, both `init` and `init --dry-run` exit `1` without a status report, even for an existing library.

A preview does not reserve the destination or guarantee that creation will succeed. If resolving `..` would require creating a missing directory first, use a direct path instead. Opening nonempty data can create or update [lock files](../library/storage/database.md#environment), even during a preview.

All other library operations, including scans, imports, queries, verification, edits, exports and previews, require an existing schema. A missing database, zero-length data file or empty catalog causes exit `1` with no payload. Export leaves its destination untouched in these cases. An initialized library with no Tracks is valid and can replace a backup. Help and version do not open storage.

## Command inventory

| Command                    | Arguments and options                                                                                                             |
| -------------------------- | --------------------------------------------------------------------------------------------------------------------------------- |
| `init`                     | `[--dry-run]`                                                                                                                     |
| `scan`                     | `[--dry-run] [--verbose] [--defer-fingerprint]`                                                                                   |
| `track show`               | `[<id>... \| -f, --filter <expr>] [-l, --limit N] [-o, --offset N] [--format <expr>]`                                             |
| `track create`             | `<path> [--dry-run]`                                                                                                              |
| `track update`             | `(<id>... \| -f, --filter <expr>) [<field-option>...] [--add-tag <tag>...] [--remove-tag <tag>...] [--dry-run]`                   |
| `track delete`             | `<id> [--dry-run]`                                                                                                                |
| `track dump`               | `[--id <id>] [--raw]`                                                                                                             |
| `list show`                | `[<id>]`                                                                                                                          |
| `list create`              | `-n, --name <name> [-f, --filter <expr>] [-d, --desc <text>] [-p, --parent <id>] [--dry-run]`                                     |
| `list update`              | `<id> [--name <name>] [--desc <text>] [--filter <expr>] [--parent <id>] [--dry-run]`                                              |
| `list add`                 | `<listId> <trackId>... [--dry-run]`                                                                                               |
| `list remove`              | `<listId> <trackId>... [--dry-run]`                                                                                               |
| `list order move`          | `<listId> <trackId>... [--before <trackId>]`                                                                                      |
| `list order reset`         | `<listId>`                                                                                                                        |
| `list order forget-hidden` | `<listId>`                                                                                                                        |
| `list delete`              | `<id> [--descendants] [--dry-run]`                                                                                                |
| `list dump`                | `[--raw]`                                                                                                                         |
| `tag list`                 | none                                                                                                                              |
| `tag show`                 | `(<id>... \| -f, --filter <expr>)`                                                                                                |
| `tag add`                  | `<tag> (<id>... \| -f, --filter <expr>) [--dry-run]`                                                                              |
| `tag remove`               | `<tag> (<id>... \| -f, --filter <expr>) [--dry-run]`                                                                              |
| `lib show`                 | none                                                                                                                              |
| `lib stats`                | none                                                                                                                              |
| `lib verify`               | none                                                                                                                              |
| `lib relink`               | `[--from <old-uri> --to <new-uri>] [--dry-run]`                                                                                   |
| `lib fingerprint`          | `--pending [--verbose]` or `--verify <uri> [--confirm <token>]`                                                                   |
| `lib export`               | `(<output> \| -o, --output-file <file>) [-m, --mode delta \| metadata \| full \| list-only]`; default mode `full`                 |
| `lib import`               | `(<input> \| -i, --input <file>) [-m, --mode restore \| merge] [--dry-run] [--confirm-destructive-restore]`; default mode `merge` |
| `lib dump`                 | `[--dict] [--manifest] [--meta] [--resources] [--raw]`                                                                            |
| `lib resource list`        | none                                                                                                                              |
| `lib resource export`      | `<id> -o, --output-file <file>`                                                                                                   |

General option rules:

- Attach values with `--name=value` or, on Windows, `/name:value`. Slash options reject `=` in place of `:` even in dotted names. `/list.create.name:A=B` sets the name to `A=B`; `/list.create.name=A:B` fails. A short option that takes a value uses the rest of its token literally: `-d=` sets the description to `=`.
- Options that take one value reject an empty attached value (`--title=` or `/title:`) with exit `114` before execution. In Bash, `--title=""` is the same as `--title=`. Where allowed, pass an empty value as a separate argument. To preview a title clear, use `--dry-run --title ""`. Put `--dry-run` first in case the shell drops the empty argument: `--title --dry-run` writes the literal title `--dry-run`.
- Presence flags (`--dry-run`, `--descendants`, `--clear-credits`, `--confirm-destructive-restore`, `--verbose`, `--defer-fingerprint`, `--pending`, `--raw`, `--dict`, `--manifest`, `--meta`, `--resources`) take no value. Attached `=true` (`:true` for Windows slash options) matches the bare flag. Any other attached value (`=`, `={}`, `=false`) fails with CLI11 argument-mismatch status `114` before execution.
- `--output` is reserved by the global format option; file destinations use `-o, --output-file`.
- `track dump` (with or without `--raw`), `list dump --raw`, and `lib dump --raw` support only `plain` output. `track dump` without `--id` dumps all tracks; an explicit `--id` must identify an existing track, including with `--raw`.
- `--from` and `--to` on `lib relink` must be supplied together. The CLI checks relative manifest URIs before opening the library and resolves absolute file paths against the selected music root before scanning. Neither operand may escape the root.
- `lib fingerprint` requires `--pending` or `--verify <uri>`, not both. `--verbose` applies only to `--pending`; `--confirm <token>` applies only to `--verify`. `<uri>` must be a nonempty music-root-relative manifest path (not an absolute path or Track id), and `<token>` must not be empty.
- The CLI compiles track and tag selection filters and `track show` format expressions before opening the library. An explicitly empty `--filter ""` on these commands is rejected rather than selecting every track. A valid mutating `--filter` that matches no tracks is a successful no-op reporting zero counts; `track update` still validates patch fields, NFC custom-key uniqueness, and tag conflicts before returning.
- On `list update`, an explicitly empty `--filter ""` installs the identity predicate so the List inherits all parent members.

### `track update` options

```text
--title --artist --album --album-artist --genre
--composer --work --movement
--recording-date <date> --credit KIND NAME ROLE --credit-scope KIND --clear-credits
--year --track-number --track-total --disc-number --disc-total
--movement-number --movement-total
--set key=value --unset key
```

At least one field or tag option is required. Unrecognized legacy flags (`--musician`, `--clear-musicians`, `--conductor`, `--ensemble`, `--soloist`) are rejected.

- **Custom metadata and tags:** `--set`, `--unset`, `--add-tag`, and `--remove-tag` are repeatable and each accepts one or more literal text arguments per occurrence until the next recognized option, subcommand boundary, or `--` delimiter (which ends the vector and is consumed before option parsing resumes). The first operand is mandatory. It may look like an option, but attach a literal [library selector](#global-options) with `--option=VALUE` or, on Windows, `/option:VALUE`. For example, `--add-tag=--database` adds the tag `--database`. Both `--add-tag=` and `--add-tag ""` add the empty tag. Further space-separated operands are allowed. Brackets and commas (`[live]`, `[]`, `[[aabb]]`, `a,b`) remain literal text. `--set` splits at the first `=` (`--set '[source=manual]'` sets key `[source` to `manual]`); empty keys in `--set` or `--unset` are rejected, while empty custom values and empty tag names are valid. `--set` and `--unset` apply in argument order, so the last occurrence for an NFC-normalized key wins; distinct raw keys that collide under NFC normalization fail the command. `--set` rejects reserved [track-field ids](../library/model/track-field.md) (including `soloist`) and `credits` with `InvalidInput`; `musicians` is not reserved.
- **Atomic tag and metadata edits:** Supplying `--add-tag` or `--remove-tag` commits metadata and tags as one atomic properties mutation. Naming the same tag in both `--add-tag` and `--remove-tag`, or combining tag options with `--dry-run`, fails with `InvalidInput`.
- **Title and scalar text:** `--title ""` records an explicit clear even when the title is already blank (repeating an already recorded clear is a no-op). Omitting `--title` preserves both text and clear state; nonempty text replaces the title and removes the clear. Scalar text whitespace is not trimmed.
- **Recording date:** `--recording-date` trims surrounding ASCII whitespace, accepts canonical `YYYY`, `YYYY-MM`, or `YYYY-MM-DD`, clears the date when empty, and rejects invalid literals with `InvalidInput` before binding targets.
- **Credits:** `--credit` is repeatable and consumes the next three literal process arguments (`KIND NAME ROLE`), including empty or option-like `NAME` and `ROLE` text. Fewer than three arguments or any attached spelling (`--credit=...` or `/credit:...`) fails with CLI11 status `114`.
  - **Warning:** `--credit performer Name --database 2` stores `--database` as the role and can add Track `2` to the edit instead of selecting a database. Put the library selectors before the command. `--credit performer Name --dry-run` stores the literal role `--dry-run` and commits the edit; the same shift occurs if the invoking shell drops an empty role argument. Place `--dry-run` before `--credit` or after an explicit empty role (`--dry-run --credit performer Name ''`).
  - Valid `KIND` tokens are `conductor`, `ensemble`, `soloist`, `performer`, `lyricist`, `arranger`, `writer`, `producer`, `engineer`, `mixer`, `dj-mixer`, and `remixer`.
  - Punctuation and brackets in `NAME` and `ROLE` have no separator or escape meaning. Both values trim the six ASCII whitespace characters and normalize to NFC; malformed UTF-8 or a blank `NAME` rejects the command, while a blank `ROLE` means no role.
  - Without `--credit-scope`, all credit kinds are replaced. Repeated `--credit-scope KIND` options select their union (duplicates are idempotent; there is no `all` token), and every `--credit` entry must belong to that scope. Replacement overwrites the selected kind segments in supplied within-kind order (preserving duplicates) and leaves unselected kinds untouched on each track.
  - `--clear-credits` clears the selected scope and cannot be combined with `--credit`. Supplying `--credit-scope` without `--credit` or `--clear-credits` fails. Replacing identical normalized scoped credits or clearing an empty scope is a no-op (`updated: 0`).

### `track show` selection and pagination

Select tracks by explicit ids or `--filter`, not both; omitting both selects all tracks.
All output modes select first, skip `--offset` rows, and emit up to `--limit` rows (`0`, the default, emits all remaining rows).
Only `plain` output without `--format` appends the `... (N more)` footer when rows remain after the page; skipped `--offset` rows are excluded from `N`.
A nonempty `--format` requires `plain` output; an explicitly empty `--format ""` is treated as omitted in all output modes.

## Structured output rules

YAML and JSON share identical field names: strings are double-quoted, numbers and booleans are scalars, empty containers are emitted, and absent optional fields are omitted.

Every command except `track show -O json` emits one document (`track show -O yaml` wraps a `tracks` sequence, including `tracks: []` when empty).
`track show -O json` emits JSON Lines (one object per track, zero bytes when empty).
Each track object contains:

```text
id, title, artist, album, albumArtist, genre, composer,
work, movement, recordingDate, credits, year,
trackNumber, trackTotal, discNumber, discTotal, movementNumber,
movementTotal, tags, duration, sampleRate, uri, segment?, custom
```

- Zero or empty sentinel scalar track fields are omitted; `duration` is in milliseconds.
- `tags` contains literal tag names (`[""]` for a single empty-name tag, `[]` for none).
- `segment` is present only for CUE segments: `{ordinal, startFrame, frameCount, endFrame, startTime, endTime}`, where `endFrame` is exclusive and `startTime`/`endTime` format `m:ss.mmm` floored to whole milliseconds from the hot sample rate. Plain `track show` prints `CUE Track Number`, `Start Time`, and `End Time (exclusive)`.
- `recordingDate` uses stored precision (`YYYY`, `YYYY-MM`, or `YYYY-MM-DD`) and is omitted when absent.
- `credits` is always present (including `[]`) as `{name, kind, role?}` entries grouped in canonical kind order (`conductor` through `remixer`), preserving duplicates and within-kind order and omitting `role` when absent. No separate `conductor`, `ensemble`, or `soloist` keys are emitted.

Mutation and administrative document shapes:

| Command                          | Top-level fields                                                                                                                                                                               |
| -------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `init`                           | `action` (`init`), `dryRun`, `status` (`would-initialize`, `initialized` or `already-initialized`)                                                                                             |
| `scan`                           | `dryRun, new, changed, missingSegments, moved, missing, unchanged, errors, warnings, spellingChanged`; dry-run adds `items[{type, uri, oldUri?, message?}]`                                    |
| `track create`                   | `action, dryRun, trackId?, trackIds, uri, title, artist`                                                                                                                                       |
| `track update`                   | `dryRun, matched, updated, trackIds, changes, tagChanges?`                                                                                                                                     |
| `track delete`                   | `action, dryRun, trackId, uri, title, removedFromListIds`                                                                                                                                      |
| `list show`                      | Collection: `lists[{id, name, description, parentId, filter, order}]`; detail (`<id>`): `list{id, name, description, parentId, filter, order, tracks[{id, title, artist, album}]}`             |
| `list create`                    | `action, dryRun, listId?, name, parentId, filter`                                                                                                                                              |
| `list update`                    | `action, dryRun, listId, changed, fields`                                                                                                                                                      |
| `list add`, `list remove`        | `action, dryRun, listId, listName, tag, changed, targetTrackIds, changes, forgottenPositionTrackIds`                                                                                           |
| `list order move`                | `action, listId, status, selectedTrackIds, beforeTrackId?`                                                                                                                                     |
| `list order reset/forget-hidden` | `action, listId, status, selectedTrackIds, forgottenPositionCount`                                                                                                                             |
| `list delete`                    | Single: `action, dryRun, listId, name, forgottenPositionCount`; `--descendants`: `action, dryRun, rootListId, deletedLists`                                                                    |
| `list dump` (non-raw)            | `lists[{id, name, description, parentId, filter, order}]`                                                                                                                                      |
| `tag list`                       | `tags[{name, count}]`                                                                                                                                                                          |
| `tag show`                       | `trackId?` (single target) or `trackIds?` (multiple or zero targets), plus `tags`                                                                                                              |
| `tag add`, `tag remove`          | `action, tag, dryRun, updated, trackIds, changes`                                                                                                                                              |
| `lib show`                       | `libraryId, libraryVersion, flags, createdTime, musicRoot, databasePath, libraryRevision`                                                                                                      |
| `lib stats`                      | `tracks, lists, resources, resourceBytes, manifest, dictionary, tags, diskBytes, highWaterBytes, mapBytes`                                                                                     |
| `lib verify`                     | `ok, issues[{type, uri, message?}]`                                                                                                                                                            |
| `lib relink` (list)              | `missing, newFiles, candidates[{oldUri, newUri, trackId, audioPayloadLength, trackIds?}]`                                                                                                      |
| `lib relink` (apply)             | `dryRun, oldUri, newUri, trackId, trackIds?`                                                                                                                                                   |
| `lib fingerprint --pending`      | `completed, skipped, failures`                                                                                                                                                                 |
| `lib fingerprint --verify`       | `uri, status, stored?, observed, confirmation?, updated`                                                                                                                                       |
| `lib import`                     | `action, path, mode, payloadVersion, payloadMode, targetScope, dryRun, tracksCreated, tracksUpdated, tracksDeleted, listsCreated, listsDeleted, danglingReferencesIgnored, invalidFiltersKept` |
| `lib export`                     | `action, path, mode`                                                                                                                                                                           |
| `lib resource list`              | `resources[{id, size}]` (`size` is described byte length)                                                                                                                                      |
| `lib resource export`            | `id, output, size`                                                                                                                                                                             |
| `lib dump` (non-raw)             | Selected `meta`, `dictionary`, `manifest`, `resources` sections (all four when no section flag is given)                                                                                       |

Field-level notes for structured reports:

- **`lib show`:** `musicRoot` and `databasePath` are the absolute paths selected for this invocation, not a stored association. `libraryVersion` identifies the database format. `libraryRevision` is the latest committed revision, starting at `0`. Compare `libraryId` before comparing revisions: different libraries can have the same revision. If either path is not valid UTF-8, use plain output to inspect the escaped paths. `lib dump --meta` reports only the stored header fields (`libraryId`, `libraryVersion`, `flags`, `createdTime`).
- **Carrier vs whole-file rows (`lib relink`, `lib dump --manifest`):** Whole-file rows set `trackId` to that Track's id and omit `trackIds` (and `segmentCount`/`totalFrames` in `manifest`). Carrier rows keep physical binding `trackId: 0` and emit `trackIds` in stored segment order (plus `segmentCount` and `totalFrames` in `manifest`). Plain `lib relink` prints `candidate {old} -> {new}` or `relinked {old} -> {new}`, appending ` trackIds {id}, {id}` for carriers (before ` (dry-run)`). Non-raw plain `lib dump --manifest` always prints `Track ID:` and adds `Track IDs:`, `Segment Count:`, and `Total Frames:` only for carriers.
- **`lib fingerprint --verify`:** `uri` is normalized; `status` is `match`, `mismatch`, or `pending` (before any update). `stored` is omitted for `pending`. Both `stored` and `observed` contain `{payloadLength, signature}` (`signature` is 32 lowercase hex digits in canonical byte order). `confirmation` appears only in an actionable preview; `updated` is `true` only after a confirmed write.
- **`list add` and `list remove`:** Top-level `tag` preserves the unnormalized tag spelling decoded from the List's local filter, whereas `changes[].addedTags` and `changes[].removedTags` use NFC-normalized tag names. `targetTrackIds` lists each requested Track once. Plain output counts Tracks whose tag actually changes (`changes`), separately from forgotten positions. `list add` leaves `forgottenPositionTrackIds` empty. Neither command rewrites the stored List filter.
- **`list delete --descendants`:** `deletedLists` is root-first `{listId, name, forgottenPositionCount, tagImpact?}`. Only the root entry can carry `tagImpact` (`{tag, taggedTrackCount, removedFromTrackCount, otherListReferences[{listId, name}]}` with NFC `tag`) when its local filter is one positive writable-tag predicate. CLI deletion keeps track tags, so `removedFromTrackCount` is `0`.
- **String maps:** Custom metadata keys and values are strings, including names such as `nan`, `.nan`, `true` and `007`. The same rule applies to custom metadata in library YAML exports. In `lib dump --dict`, dictionary IDs are string keys in both JSON and YAML. YAML readers that previously inferred integer keys should now look up `"1"` instead of `1`.
- **`track update`:** `changes` holds metadata field diffs (`recordingDate` as canonical date text; `credits` as diagnostic-only text, never edit input). Recording an explicit title clear on an already empty title counts as an update and adds `reason: explicitClearRecorded` with `oldValue: ""` and `newValue: ""`; clearing a nonempty title omits `reason`. `tagChanges` is present only when tag options were supplied, and `updated`/`trackIds` then report the sorted deduplicated union of metadata- and tag-mutated tracks.
- **`lib import`:** `payloadMode` is `delta`, `metadata`, `full`, or `list-only`; `targetScope` is `library` or `lists`.
- **`lib stats`:** `resources` counts descriptor rows (never deleted), while `resourceBytes` sums the described byte lengths of descriptors currently referenced by tracks, counting each reachable descriptor once; neither stores cover bytes in LMDB. `diskBytes` measures allocated volume bytes of database-owned files, `mapBytes` is maximum environment map capacity, and `highWaterBytes` is peak environment usage (unchanged when deleted rows return pages to the free list).

### Plain scan/status text

`init` prints `Library initialized.` on creation. A preview that would create a library prints `Would initialize library.` On success, both modes print `Library already initialized.` for an existing library.

`scan` emits the summary line:

```text
new N  changed C  moved R  missing M  unchanged U  errors E  missing-segments S  warnings W  spelling-changed P
```

- Plain `scan --dry-run` prints one line per non-unchanged item (and any `unchanged` item carrying a diagnostic), formatting relinks as `moved {oldUri} -> {uri}` or `spelling-changed {oldUri} -> {uri}` followed by any diagnostic message. Structured dry-run items populate `oldUri` only when `type` is `moved` or `spelling-changed`. See [scan and identity](../../system/library/scan-and-identity.md) for filename and directory spelling classification.
- Non-dry-run `scan` writes `warning: {uri}: {message}` to stderr for each notice in both plain and structured modes; warnings alone keep exit status `0`. Plain mode appends post-apply counts (`Skipped ...`, `Relinked N files` combining moves and spelling updates, `N missing files need review`, `N items failed to apply`, and the deferred-fingerprinting reminder when `--defer-fingerprint` is set), while structured output emits only the plan document before apply. Any apply failure writes `scan apply failed: ...` to stderr and normally exits `1` (see [output failures](#streams-and-exit-codes)).
- `lib fingerprint --pending` prints `fingerprinted N  skipped N  failed N`. `--verify` prints status and URI, stored identity (when present), observed identity, and either `confirmation: <token>` on an actionable preview or ` (updated)` on the status line after a confirmed write.
- `tag list` sorts by descending frequency then ascending name; `tag show` returns the tag intersection across selected tracks. Both include the empty-name tag when present. Plain `tag list`, `tag show`, non-raw `track dump`, and tag-edit receipts from `tag add`, `tag remove`, and `track update` render tag names with the [shared tag display format](../../system/presentation/authoring.md) (`#""` for the empty tag).
- Plain `lib import` states whether the run is a preview and prints payload version, payload mode, target scope, track/list create-update-delete counts, ignored dangling references, and kept invalid filters (including zero counts).

### Streams and exit codes

| Channel / status | Contract                                                                     |
| ---------------- | ---------------------------------------------------------------------------- |
| `stdout`         | Command payload                                                              |
| `stderr`         | Errors, warnings, `--verbose`                                                |
| Exit `0`         | Success, including empty/no-op results                                       |
| Exit `1`         | Command failure, or failed stdout with no new library revision               |
| Exit `2`         | Failed stdout and at least one library revision committed by this invocation |
| Other nonzero    | CLI11 usage/parse failure (`114`, etc)                                       |

Command-specific exit codes assume the CLI can encode the result, write it to stdout and flush the stream. On POSIX, a closed pipe or a file size limit on redirected stdout counts as a write failure. A failed write does not cancel an operation. If the invocation committed a library revision, the CLI exits `2` and reports the last committed revision on stderr alongside any command error. For example, a scan that commits some tracks and rejects others exits `1` with working stdout and `2` if output also fails.

JSON and YAML require UTF-8. The CLI rejects an unencodable document rather than substituting bytes in a path. The diagnostic gives the byte offset and a short escaped excerpt, not a literal filename. For JSON Lines, the CLI stops at the first unencodable record and flushes any earlier records before reporting the error. Check the exit code before using the result.

Exit `1` does not guarantee rollback. Before stdout fails, `init` may already have created the library or an export may already have replaced its destination. Neither operation advances the library revision.

## Validation rules

- Explicit missing Track, List, or Resource ids fail before mutation. Create dry-runs omit transaction-allocated ids (`trackId`/`listId` omitted; `track create` commits of CUE images populate `trackIds` with all segment ids and `trackId` with the first, while dry-runs emit `trackIds: []`).
- List parent existence, self-parenting, and cycles are rejected. Ordinary `list delete` rejects a List that has children unless `--descendants` is supplied.
- `list add` and `list remove` require a List whose complete local filter is one positive tag predicate; compound, negated, or non-tag filters fail. `list remove` removes the global tag from target tracks and forgets their saved positions in that List.
- `list order` subcommands (`move`, `reset`, `forget-hidden`) reject `--dry-run` as a parse error, fail with `InvalidState` (exit `1`) while the List's own or any ancestor's stored filter is invalid, and map runtime `Stale` to `Conflict` and `Unavailable`/`Busy` to `InvalidState` without emitting a success document or advancing library revision. `move` preserves selected relative order before `--before` (or moves to the bottom when omitted); `reset` forgets all saved positions in the List (`selectedTrackIds: []`); `forget-hidden` forgets only positions outside current effective membership (`selectedTrackIds: []`). `status` is `applied` or `no-op`.
- `lib verify` lists `Changed`, `MissingSegments`, `Moved`, `SpellingChanged`, `Missing`, `Error`, `Notice`, and any item with a diagnostic, but exits `1` only for `Missing` or `Error`.
- `lib fingerprint --verify` previews exit `0` even on `mismatch` or `pending`; stale or inapplicable confirmations (including confirming an already matching file) exit `1` without a success document. See [scan and identity](../../system/library/scan-and-identity.md) for adoption rules.
- `lib relink` lists only unresolved missing/new audio-identity candidates (excluding `spelling-changed` and already matched `moved` items, which `scan` applies). Committed `lib relink` writes item warnings to stderr and exits `0`. If a scan already imported the destination as a separate Track, `lib relink` cannot merge the two records. Without a stored signature, identify the audio independently before restoring the old path. A scan covers the whole root and may import other moved files as new Tracks. Follow the [recovery steps](../../user/manage-library.md#recover-a-move-without-a-stored-fingerprint) before scanning or recording fingerprints.
- `lib export` and `lib resource export` require an existing parent directory and replace the destination atomically. Both refuse directories and the open library's database and lock files, even through links. Neither accepts a [supported audio extension](../media/audio-file.md#supported-extensions-and-codecs), even for a new file. A [rejected destination](../../system/library/yaml-transfer.md#export-destinations) gives exit `1` with no success output. Check the path before exporting: other libraries and recordings with unrecognized extensions are not protected.
- `lib resource export` checks the destination before looking up the resource, then resolves cover bytes without the interactive size ceiling. A missing or unavailable resource or a pre-replacement I/O error leaves the destination unchanged.
- Committing `lib import --mode restore` requires `--confirm-destructive-restore` (`--dry-run` and `merge` do not). A committed import prepares its own plan and rejects changes to the YAML file or the target library identity or revision between preparation and application within that invocation. Preview and apply warn on stderr about [legacy non-UTF-8 Track paths](../library/format/yaml.md#library-uri) in imported Tracks or resolved `list-only` order entries. Ignored dangling references do not trigger this warning.

## Compatibility and versioning

The CLI syntax and structured output DTOs carry no version field and are independent of library database and YAML schema versions.
Subtree deletion entries emit `forgottenPositionCount` and `tagImpact` (never `orderTrackIdCount` or `optTagImpact`).

## Examples

```bash
aobus -C /music track show --filter '$artist = "Miles Davis"' -O json
aobus track update 42 --recording-date 1981-05-12 --credit soloist 'Glenn Gould' Piano --credit conductor 'Leonard Bernstein' ''
aobus track update 42 --credit-scope performer --clear-credits
aobus track update 42 --dry-run --credit performer 'Preview only' ''
aobus track update 42 --dry-run --composer "J. S. Bach" --set source=manual
aobus track update 12 --genre Jazz --add-tag favourite --remove-tag inbox
aobus lib export backup.yaml --mode full
aobus lib resource export 3 --output-file cover.jpg
aobus -O json lib import --dry-run backup.yaml --mode restore
aobus lib import backup.yaml --mode restore --confirm-destructive-restore
```

Pass a roleless credit in Windows Command Prompt with `""`:

```bat
aobus.exe -C "C:\Music" track update 42 --credit conductor "Leonard Bernstein" ""
```

Windows PowerShell 5.1 drops empty string arguments in native invocations unless `--%` stops parsing (arguments after `--%` are literal, not PowerShell variables):

```powershell
aobus.exe --% -C "C:\Music" track update 42 --credit conductor "Leonard Bernstein" ""
```

## Related documents

- [CLI frontend specification](../../system/frontend/cli.md)
- [Predicate expression language](../query/predicate-language.md)
- [Format expression language](../query/format-language.md)
- [Library YAML format](../library/format/yaml.md)
