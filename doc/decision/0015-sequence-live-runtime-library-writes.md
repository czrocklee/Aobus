# Decision 0015: sequence live-runtime library writes

Each live `ao::rt::Library` serializes mutations, exact previews, `Maintenance` transitions, and `Closing` quiescence through one coroutine-sequenced `LibraryWriteLane`.

## Context

Live library writes were already logically serialized across LMDB commit, replica update, observer notifications, and availability delivery, but that lane was pieced together from a physical writer mutex, condition variables, background-writer reservations, and separate publication barriers.
A UI callback caller could pass its admission check just before a background scan acquired the mutex and block the UI loop behind an unbounded commit, waiting workers tied up pool threads, and `Closing` had to coordinate multiple independent gates.

## Decision

`LibraryWriteLane` uniquely owns the live runtime's `WritableMusicLibrary` and is the sole live-runtime opener of `WriteTransaction` (enforced by a build guard, leaving offline composition and Core fixtures outside the lane).
Interactive mutations, exact aborted-write previews, scan and identity commits, YAML import preview/apply, and `Maintenance` entry/exit enqueue onto one FIFO coroutine lane where waits suspend without occupying threads.

Active turns resume on a worker thread to run a synchronous non-coroutine transaction kernel — never holding an LMDB transaction across a suspension point — and retain the lane through durable commit and revision/observer settlement before completing the caller's `async::Task<Result<T>>`.
Command inputs are copied or moved into owned task storage; at most one interactive command and one background mutation may be in flight at once (mapping transient contention to `Busy` or `ResourceBusy`), and `Closing` seals admission and awaits a single lane-idle boundary before stopping executors.

## Alternatives considered

- **Callback-side `try_lock` (with or without coroutine `Maintenance`):** avoids the immediate UI-thread mutex stall cheaply, but leaves transaction opening, worker blocking, publication barriers, and `Closing` split across separate mechanisms.
- **Coexisting legacy direct writers and sequencer:** preserves mutex race windows and maintains two scheduling protocols without any external API compatibility requirement.
- **Async mutex around `WriteTransaction`:** serializes only native LMDB commits, leaving post-commit replica publication, `Maintenance`, and `Closing` uncoordinated.
- **Dedicated writer thread or callback-executor writes:** parks an idle OS thread permanently or freezes UI control loops during large scan and import commits.
- **Advisory read-only previews:** duplicates mutation validation rules and can diverge from real write-transaction checks.

## Consequences

- Callback executors never block on a library writer lock, waiting commands occupy zero worker threads, reentrant publication writes fail immediately, and `Closing` drains one unified state machine.
- Small uncontended edits and exact previews pay async coroutine state, owned-input copies, and worker/callback hops.
- Large atomic scan or import commits still hold the single lane and surface transient `Busy` contention rather than increasing write concurrency.

## Related documents

- [Library mutation and publication](../system/library/mutation-and-publication.md)
- [Library structure](../system/library/structure.md)
- [Execution](../system/execution.md)
- [Decision 0003: terminate on live library publication fault](0003-terminate-on-library-publication-fault.md)
- [Decision 0014: admit scan plans by item evidence](0014-admit-scan-plans-by-item-evidence.md)
