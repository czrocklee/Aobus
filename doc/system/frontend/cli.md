# CLI execution

The Aobus CLI (`frontend/cli/src/`) is a non-interactive adapter over `CoreRuntime`. It parses CLI11 arguments, resolves targets, runs synchronous or `LoopExecutor`-driven runtime commands on the invocation thread, and emits structured or plain output without constructing interactive UIModel state or `MessageCatalog`. Exact subcommands, flags, and DTO schemas belong to the [CLI command reference](../../reference/cli/command.md).

## Runtime lifecycle and stream discipline

The root parse-complete callback validates the [command path](../../reference/cli/command.md#global-options) after CLI11 handles help, required arguments, and extras. An invalid selection fails before any command can open the library. CLI11 runs the selected command's final callback exactly once, even when several dotted options refer to it.

`CliRuntime` lazily constructs one `CoreRuntime` (`CoreRuntime::create()`) per invocation for the selected music root (`-C`/`--root` or `AOBUS_ROOT`), validating persisted stores and materializing initial `All Tracks` state before any command payload is written. `LoopExecutor` confines all asynchronous task callbacks to the invocation thread, and `CliRuntime::runTask()` pumps that loop until the task's terminal marker completes, returning the value or rethrowing any task exception on the invocation thread. During teardown, `CliRuntime` stops and joins runtime workers before draining already-queued `LoopExecutor` callbacks while `CoreRuntime` targets remain alive.

| Channel / status | Contract                                                                                                                                                                                                        |
| ---------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `stdout`         | Command payload only (`plain`, `yaml`, or `json`; `--help-all` recursive help and `--version` also write to `stdout` and exit `0` without opening a library).                                                   |
| `stderr`         | Domain errors (flushed after `stdout`) and verbose progress or scan `warning:` notices.                                                                                                                         |
| Exit `0`         | Successful queries (including empty results), no-op mutations, clean scans (including scans with CUE/file notices), and `lib fingerprint --pending` runs even when individual items report diagnostic failures. |
| Exit `1`         | `CommandError` domain/storage/query/transfer failures, `scan` runs with per-item apply failures, and `lib verify` runs with missing or error rows.                                                              |
| Parse nonzero    | CLI11 parse errors return CLI11's nonzero exit code.                                                                                                                                                            |
| Process abort    | Post-open validated-store integrity breaches and uncaught non-`CommandError` exceptions (including callbacks escaping `LoopExecutor`) abort through the AO fatal boundary rather than returning exit `1`.       |

YAML and JSON serialize the same reflected aggregate DTOs: disengaged optionals are omitted, empty sequences/maps serialize as `[]` / `{}`, and automation consumers must parse JSON/YAML rather than matching emitter whitespace. Plain track output may use scalar format expressions (disallowed with `yaml`/`json`) and stateless helpers such as [tag display labels](../presentation/authoring.md#tag-display).

## Target selection, dry-run, and library operations

- **Explicit IDs versus `--filter`:** mutating and inspection commands that accept track IDs or `--filter` reject supplying both, reject supplying neither when targets are required, and reject an empty `--filter` string rather than matching every track. Explicit missing IDs fail before any batch mutation begins; a valid `--filter` matching zero tracks is a clean no-op (`0` counts, exit `0`).
- **Writer dry-runs:** `--dry-run` invokes `preview*` writer methods, running full validation and diff construction inside a write transaction that suppresses change publication and aborts instead of committing (omitting uncommitted allocated IDs on create previews). Because `track update` combined with tag flags executes as one `TrackPropertiesPatch` without a preview entry point, combining `--dry-run` with tag flags on `track update` is rejected with `InvalidInput` rather than previewing half the edit.
- **Lists and manual order:** `list` detail reads effective membership and order through the runtime track source while exposing raw saved rank separately in `order`. `list add` / `list remove` mutate the List's writable tag (and forget saved positions on remove); order moves bind the current revision and effective `TrackId` sequence so concurrent mutations reject stale moves; `list delete` rejects children unless `--descendants` requests atomic subtree deletion.
- **Scan, verify, and audio identity:** `scan` builds a `ScanPlan` (reporting `moved` and filename/directory `spelling-changed` source/destination pairs; `--defer-fingerprint` leaves new audio identities pending) and applies it unless `--dry-run`; stale items are skipped for a later scan, notices log to `stderr` as warnings with exit `0`, and any per-item apply failure exits `1`. `lib verify` builds a scan plan without applying it and exits `1` on missing or error items. `lib fingerprint --pending` has no `--dry-run` (committed batches are its unit of progress; cancellation preserves already-committed batches without emitting a partial summary). `lib fingerprint --verify <uri>` opens existing storage ([database environment](../../reference/library/storage/database.md)) without initializing a missing library, previews encoded-audio match status without mutating state, and adopts observed identity only when `--confirm <token>` supplies a valid verification token ([scan and identity](../library/scan-and-identity.md)).

## Related documents

- [Frontend composition](README.md)
- [CLI command reference](../../reference/cli/command.md)
- [Scan and identity](../library/scan-and-identity.md)
- [Library YAML transfer](../library/yaml-transfer.md)
