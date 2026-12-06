# Decision 0003: terminate on live library publication fault

Aobus treats post-commit in-process replica or publication failure on a live runtime as a fatal infrastructure fault rather than exposing a degraded `Faulted` library state.

## Context

A native LMDB commit and mandatory in-memory replica publication cannot share one atomic rollback boundary.
Early recovery designs added a public `Faulted` library state, reopen commands, composite commit-and-publication receipts, acknowledgement waiters, and frontend recovery branches so the process could survive a failed post-commit publication, forcing every writer, background task, projection, and frontend to reason about durable database revisions that the live runtime graph had not observed.

Aobus is a single-user desktop player that rebuilds its in-memory replica from the validated database on startup.
Callers require an ordinary mutation completion to guarantee that committed state has reached the mandatory runtime replica; they gain no practical capability from continuing inside a stale process graph.

## Decision

Pre-commit validation, storage, conflict, and cancellation failures return through typed error channels.
Once the native LMDB transaction commits on a live runtime, mandatory replica update and observer publication must complete before the mutation settles; any invariant, admission, or delivery failure across that window records best-effort diagnostics and terminates the process.

Coordinated runtime `Closing` is the sole exception.
Shutdown seals writer and task admission before closing callback admission, retiring unstarted publication or finalization callbacks without task completion while letting any already-running `noexcept` publication finish.

## Alternatives considered

- **Expose a terminal `Faulted` state and reopen only the library:** requires every bound source, view, selection model, playback owner, and frontend to support a degraded stale-graph session that is operationally equivalent to restarting the app.
- **Return composite commit/publication receipts:** pushes unrecoverable split-brain states between durable storage and live memory onto every caller.
- **Treat publication as optional or swallow callback failures:** the in-memory library replica is mandatory runtime truth rather than optional UI polish.
- **Block writers on separate acknowledgement objects:** adds synchronization primitives for ordering that sequenced write settlement and FIFO callback execution already guarantee.

## Consequences

- Normal mutation completion serves as a replica-materialization barrier without extra public receipt or health types.
- Post-commit infrastructure faults terminate the entire process, interrupting active playback and losing unsaved transient UI state while preserving durable LMDB commits for the next startup.
- Shutdown must strictly seal library writes and wait for active settlement before stopping callback and worker executors.

## Related documents

- [Library structure](../system/library/structure.md)
- [Library mutation and publication](../system/library/mutation-and-publication.md)
- [Execution](../system/execution.md)
- [Failure and reporting](../system/failure-and-reporting.md)
