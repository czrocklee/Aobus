---
id: cli.execution
---

# CLI execution specification

## Scope

This specification owns behavior shared across the Aobus CLI command tree: runtime construction, target selection, output encoding, stream discipline, dry-run guarantees, command failure, and exit status.
Exact command and DTO fields belong to the [CLI command reference](../../reference/cli/command.md).

## Code boundary

The CLI is a non-interactive application adapter.
`CliRuntime` composes `CoreRuntime` and exposes runtime `LibrarySnapshot`/`LibraryCommands`, scan, transfer, and low-level administrative surfaces needed by commands.
It owns no interactive UIModel state. Plain output may reuse stateless presentation helpers such as the [shared tag label](../presentation/metadata-editing.md#tag-display).
It also owns the synchronous boundary for asynchronous runtime tasks: `LoopExecutor` keeps callback delivery on the invocation thread, and `runTask()` drives that loop to terminal completion.

Command files under `app/cli/` parse CLI11 values, invoke runtime/core owners, and encode output.
They do not reimplement list membership, scan planning, query evaluation, mutation atomicity, or YAML transfer.

## Terminology

- **Payload output** is command data written to stdout.
- **Diagnostic output** is error or verbose progress written to stderr.
- A **domain failure** is a parsed command that runtime/core cannot satisfy.
- A **preview mutation** executes the normal writer operation in an uncommitted transaction and returns its change report.
- An **explicit target** is an id supplied on the command line rather than selected by an expression.

## Invariants

- stdout contains payload only; domain errors and verbose progress use stderr.
- Exit `0` includes legitimate empty results and no-op mutations.
- Domain/internal failures exit `1`; CLI11 parse failures retain CLI11's nonzero status.
- YAML and JSON are emitted from the same aggregate DTO and therefore expose the same semantic fields.
- Empty optionals are omitted; empty vectors/maps remain `[]`/`{}`.
- Explicit ids are resolved by direct current-library lookup and missing ids fail before a batch mutation starts.
- A command accepting ids or `--filter` rejects supplying both and rejects supplying neither when a target is required.
- Dry-run and committed mutation reports use the same classification and field-diff logic.
- A dry-run does not commit library content or publish library changes.

## State model

Global CLI options select one normalized music root and one output format for the command invocation.
`CliRuntime` owns one `CoreRuntime`/library environment for that invocation.
Its cpp-local Storage represents lazy presence as `optional<CoreRuntime>` so the public header keeps the incomplete-type firewall; it emplaces the factory value once, then explicitly shuts down, drains ready `LoopExecutor` turns, and resets that value.
It constructs that graph lazily through `CoreRuntime::create()`.
The factory validates the persisted library and completes initial All Tracks materialization before the command receives the runtime; an Error becomes `CommandError` before command payload is emitted.
The invocation thread owns its callback executor and remains the only CLI application-control thread.
There is no workspace, interactive playback session, or persistent frontend state.

Mutation reports carry `dryRun`, affected identities when committed/known, and operation-specific diffs.
Create previews omit ids allocated only by the aborted transaction.

## Commands and transitions

### Selection and query

Track show/update and tag show/add/remove may select explicit ids or a predicate expression.
An explicitly empty `--filter` expression is rejected instead of silently selecting every track.
A filter that matches no tracks is a successful no-op for the mutating commands, which report zero counts and exit 0.
Predicate selection uses the shared query compiler/evaluator; formatted track output uses the scalar format-expression compiler.
Format expressions are plain-output only and cannot be combined with YAML/JSON output.

List detail uses the runtime source path, so parent composition, local filtering, and the saved rank overlay match interactive frontends.
The returned `tracks` sequence is effective membership in effective order; the separate `order` field is raw saved rank and may contain currently hidden tracks.

### Preview and commit

Writer-backed dry-run commands invoke the corresponding `preview*` runtime method.
The writer performs normal validation and mutation logic inside the write transaction, constructs the ordinary reply, suppresses change publication, and aborts instead of committing.

`track update` with tag options routes the whole edit through the shared properties mutation as one commit.
The runtime exposes no preview form for that combined mutation, so the CLI rejects `--dry-run` in that combination with an InvalidInput command error instead of previewing a partial edit.

`list add` and `list remove` delegate to the shared writable-tag List operation.
Add mutates the List's positive tag on the selected tracks; Remove mutates that tag and atomically forgets their saved List positions.
Saved-order moves bind the current effective sequence and committed revision before asking the writer to apply stable-ID movement, so an intervening mutation is reported instead of applying stale row coordinates.
Ordinary List delete rejects descendants, while `list delete --descendants` selects one atomic complete-subtree operation and its dry-run exposes the same affected rows.

Scan dry-run uses the scan plan without apply.
Library import dry-run decodes and applies through the import transaction, then aborts.
`lib fingerprint --pending` is bounded maintenance with no dry-run mode because completed identity batches are its unit of progress.
It runs worker work through `CliRuntime::runTask()` so callback-executor continuations and terminal completion return through the invocation-thread executor without deadlocking a future wait.
Its current progress and item-failure callbacks remain worker-produced and are serialized by the indexer.
Per-item fingerprint failures are diagnostic rows in a report-and-continue run, so the command still exits `0` when some items fail, unlike scan and init apply.
Successful structured output contains completed, skipped, and per-item-failure counts only.
Cancellation propagates through the task cancellation channel and emits no successful partial-count document; already published batches remain durable and a later invocation resumes pending rows.

For both preview and confirmation, `lib fingerprint --verify <uri>` uses the [existing-schema storage policy](../../reference/library/storage/database.md#environment) rather than initializing a missing library.
A preview reports whether the encoded audio matches the stored fingerprint for one manifest URI, not a scan-plan classification, and does not change library content. A mismatch or pending identity is a successful preview, not a domain error.
The CLI passes `--confirm <token>` to the runtime to adopt the observed identity. It never adopts automatically. A stale or inapplicable token is a domain failure with no success payload.
The [targeted audio verification contract](../library/scan-and-identity.md#targeted-audio-verification) defines token validity and write scope.

### Scan and verify

Scan builds a runtime `ScanPlan`, emits the summary and any dry-run items, then applies unless dry-run.
Dry-run output names the source and destination of both `moved` and `spelling-changed` items; the [command reference](../../reference/cli/command.md#plain-scanstatus-text) defines the fields and text. `spelling-changed` can cover a filename or a directory component. An eligible filename or directory spelling pair matched by the constrained audio-identity fallback is `moved`.
`--defer-fingerprint` imports new metadata and leaves new manifest identity pending for later fingerprinting.
Per-item apply failures are diagnostic rows and fail the command with exit `1`, because a partial apply is not a successful scan; plain output also counts them in the apply summary. A transaction-level failure rejects the command.
Ordinary stale items are skipped, not failed. A later scan reclassifies a skipped new-file item and need not import it.
A notice, such as a CUE sheet beside a whole-file import, is not a failure: scan writes it to stderr as a `warning:` line, counts it under `warnings`, and still exits `0`.

`lib verify` builds but does not apply a scan plan. It is not a full encoded-audio check.
Changed, missing-segment, moved, spelling-change, and notice rows are reported; missing or error rows make verification fail.
Explicit relink selects unresolved audio-identity pairs, not spelling changes recognized by the scan.

### Structured output

Summary, mutation, detail, scan, verify, dump, and transfer commands emit one complete document.
Commands whose contract is an independent record stream may emit record-shaped plain output; structured commands use the aggregate shapes in the reference.
Callers parse JSON rather than relying on byte-exact whitespace from the ryml emitter.

## Failure and cancellation

Query/format compilation, unknown ids, invalid list ancestry, unsupported operation, storage, import/export, resource IO, scan, and verification failures become `CommandError`, print one diagnostic, and exit `1`.
Safely detected malformed dictionary, Track, List, or manifest state present during runtime construction rejects it as `CorruptData`.
A later validated-store integrity breach aborts through the AO fatal boundary rather than becoming a command error; neither case is skipped by stats, dump, scan, export, or identity commands.
An unexpected exception that escapes ordinary command execution reaches the CLI process root and aborts with AO diagnostics rather than being relabeled as a recoverable command failure.

The CLI command invocation is synchronous at its adapter boundary.
Runtime operations that internally use bounded workers follow their own cancellation/lifetime contracts; the CLI does not invent a second partial-commit policy.
An asynchronous command is not complete until its terminal marker has run on the callback executor.
Its result or escaping exception is then returned or rethrown on the invocation thread.
An escaping executor callback completes mandatory queue bookkeeping and enters AO fatal handling at the executor boundary.
The command task remains caller-owned: `runTask()` pumps until the terminal marker, consumes the spawned future, and rethrows that task exception on the invocation thread.

During teardown, CLI stops and joins runtime workers before draining already-ready callback turns while their `CoreRuntime` targets remain alive.

## Persistence and versioning

CLI output is a source-level automation contract but currently has no explicit schema version.
Changing a structured field requires updating the [CLI command reference](../../reference/cli/command.md) and smoke tests.
Library and transfer formats retain their own independent versioning.
No negotiated protocol envelope or compatibility layer is planned for the current CLI surface.

## Frontend observations

Plain output is optimized for humans and shell inspection.
YAML/JSON are intended for parsed automation.
`--help-all` emits the recursive command tree including command teaching footers; `--version` exits successfully without constructing command work.

## Implementation map

- [`Run.cpp`](../../../app/cli/Run.cpp) owns global parsing, help, exception leaves, and exit status.
- [`CliRuntime.cpp`](../../../app/cli/CliRuntime.cpp) owns non-interactive composition, loop driving, terminal task handoff, and producer-first teardown.
- [`LoopExecutor`](../../../include/ao/async/LoopExecutor.h) supplies the owner-thread queue wake and turn operations.
- [`Output.h`](../../../app/cli/Output.h) owns reflected YAML/JSON emission.
- Command implementations under [`app/cli/`](../../../app/cli) own adapter-specific parsing and DTOs.

## Test map

- [`CliSmokeTest.cpp`](../../../test/cli/CliSmokeTest.cpp) protects end-to-end parsing, commands, output, dry-run, and failures.
- [`CliRuntimeTest.cpp`](../../../test/cli/CliRuntimeTest.cpp) protects worker-to-owner completion, callback-failure task completion, exception propagation, and teardown draining.
- [`OutputTest.cpp`](../../../test/cli/OutputTest.cpp) protects structured scalar/container/optional encoding.
- [`CommandErrorTest.cpp`](../../../test/cli/CommandErrorTest.cpp) protects domain error adaptation.

## Related documents

- [System architecture](../overview.md)
- [Presentation architecture](../presentation/README.md)
- [Library architecture](../library/structure.md)
- [Track expression architecture](../query/README.md)
- [CLI command reference](../../reference/cli/command.md)
- [Library YAML transfer](../library/yaml-transfer.md)
