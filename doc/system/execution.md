# Runtime execution and signals

For each live library session, the interactive or CLI composition root supplies an `ao::async::Executor` to `CoreRuntime`, which constructs an `ao::async::Runtime` over that callback executor and a Boost.Asio worker pool (`core/async/include/ao/async/`). Mutable service state, observer registration, and delivery stay on the callback executor unless a subsystem contract names a dedicated synchronized domain.

```text
frontend event-loop thread (callback executor + mutable runtime state)
             ^                         |
             | callback hop            v
             +------------------ worker pool (blocking/Core work)

audio/device threads -> subsystem queues + Player callback gate -> callback executor
```

## Execution domains

### Callback executor

Every executor-affine service confines construction, state mutation, inspection, signal connection, emission, and teardown to its callback executor. Adding a mutex or calling `Signal::post()` never waives that affinity.

GTK, TUI, WinUI, AppKit, and the CLI loop derive from `QueuedExecutorBase`:

- Foreign threads append tasks to one mutex-protected FIFO; only the constructing thread drains it.
- Each drain snapshots queued tasks, releases the mutex, and executes that snapshot non-reentrantly. Tasks posted via `defer()` (or foreign-thread `dispatch()`) during a drain wait for a later turn, whereas `dispatch()` called on the owner thread executes inline.
- Wake notifications coalesce, while any task admitted during an active drain schedules a subsequent wake.
- Normal return from a non-empty `defer` or foreign `dispatch` establishes admission; a throw before admission retains nothing. Once a task is admitted, wake failure or an escaping callback exception restores queue bookkeeping and aborts through the [fatal facility](failure-and-reporting.md#fatal-contracts-and-sink-lifetime).

CLI runs an owner-driven `LoopExecutor` on the invocation thread until a command's terminal marker settles. CLI never stops the runtime from inside an admitted command, and worker continuations never own CLI or interactive state.

### Worker pool and request coalescing

Worker tasks operate only on isolated values, stop tokens, and thread-safe Core facilities; they must never touch widgets, frontend state, or executor-affine services. Cross-domain work validates and captures inputs on the callback executor, performs blocking Core work on the pool, hops back to the callback executor, and revalidates both owner lifetime and request identity (revision, route, resource ID, generation, or token) before committing state.

`Runtime::whenAllAsync()` runs child tasks concurrently on the worker pool while suspending the awaiting coroutine without holding a worker thread. The active group forwards only the first parent cancellation request it receives, preserving the types admitted by the caller's filter. Later requests cannot escalate cancellation even if a child's policy ignores the first request. After all children finish, `whenAllAsync()` rethrows the first exception in task order.

`ChunkRunner::runChunks()` (`Runtime::chunkRunner()` or `Runtime::chunkRunnerWithThreadBudget()`; a default-constructed `ChunkRunner` runs serially, and a runtime-backed runner must not outlive its `Runtime`) is the pool's sole blocking fork-join:

- The calling thread (normally the callback executor; workers of the same pool must never call `runChunks()`) claims chunks alongside posted pool helpers — running all chunks inline without posting once the pool is stopped or joined — destroys chunk objects on the calling thread after every chunk finishes, and rethrows the lowest-index failing chunk's exception. Because any or all chunks may execute serially on the caller, chunks must never wait on another chunk, the calling thread, or its executor.
- `Runtime::chunkRunner()` bounds thread budget by pool workers plus caller and process CPU affinity, and `ChunkRunner::planChunks()` combines that budget with the caller's minimum chunk size and maximum chunk count (`1` chunk on a serial runner).
- Partitioned read workloads (`TrackListProjection` full rebuilds and `SmartListEvaluator` membership scans) open one read transaction per chunk, write only chunk-private state, and combine results in input order to match serial execution on an unchanged snapshot. Because chunk transactions begin independently, a commit landing mid-split can leave chunks on adjacent snapshots: in-process mutations serialize behind prior `LibraryChanges` delivery (so only a rebuild running between a commit and its own delivery can straddle two snapshots), and the subsequent `LibraryChanges` delivery on the callback executor reconciles the view (likewise once an external process bypassing the writer lease is observed on reload).

`RequestCoalescer` shares equal-key in-flight work across independently cancellable callback interests. It owns flight bookkeeping only: the service owner must cancel its `LifetimeScope` before clearing the coalescer, and exact-flight completion tokens prevent a late completion from matching a replacement flight with the same key.

### Dedicated subsystem threads

Audio engines, backend/device monitors, and stream decoders run on subsystem-owned threads whose realtime or blocking constraints do not fit the shared worker pool. They publish through synchronized queues, immutable snapshots, and the `Player` callback gate before mutating runtime state on the callback executor, and their owners must close admission and quiesce callbacks before destroying targets; see [audio execution](playback/audio-execution.md).

## Cooperative cancellation and task ownership

`Runtime::spawnCancellable()` owns a per-task stop source through its returned `TaskHandle`. `LifetimeScope` groups tasks owned by an object: `LifetimeScope::cancelAll()` (also run by `~LifetimeScope()`) permanently closes admission, detaches registered tasks, and requests cooperative stop without joining. Calling `Runtime::spawnWithLifetime()` on a closed scope returns immediately without invoking the task factory or queuing work.

Cancellation is cooperative across executor hops, `sleepForAsync()`, and subsystem checkpoints; blocking codec or foreign calls need not return immediately, so superseded or cancelled work must still be rejected at publication.

`Runtime::resumeOnCallbackExecutorAsync()` checks its stop token before dispatch and after resumption:

- If submitting the callback hop throws, `Runtime` diagnoses the exception at the dispatch boundary and aborts.
- During runtime shutdown, callback resumption closes before the pool stops. A queued hop that observes closed admission drops its Asio handler without resuming the coroutine body; because handler destruction can post frame cleanup back to the pool, an undelivered hop keeps the pool alive and may destroy coroutine frame locals after `Runtime` teardown.

| Launch primitive                                             | Terminal exception and cancellation contract                                                                                                                                                                                                                                                                                                                         |
| ------------------------------------------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Runtime::spawn<T>()`                                        | Returns a caller-owned `TaskFuture<T>` (without requiring default-constructible `T`). `requestStop()` settles unresolved futures with `OperationCancelled` before returning without waiting for task exit or frame destruction; an already published value or exception wins. Spawns after `requestStop()` or natural `join()` return cancelled futures immediately. |
| `spawnLogged()`, `spawnCancellable()`, `spawnWithLifetime()` | Consume expected `OperationCancelled`, retire owned completion bookkeeping (removing any `LifetimeScope` registration first), and pass any other escaping exception to `AO_FATAL_EXCEPTION()`.                                                                                                                                                                       |

## `Signal` and `Subscription`

`ao::async::Signal<Args...>` (`core/async/include/ao/async/Signal.h`) is an unsynchronized multicast notification primitive; `ao::async::Subscription` (`Subscription.h`) is its RAII connection handle over `utility::ScopedRegistration`.

- **Owner-thread confinement:** `connect()`, `emit()`, `emitAndDisconnect()`, `disconnectAll()`, `hasConnectedHandlers()`, subscription disconnection, and signal destruction must run on the thread that constructed the `Signal` (`AO_EXPECTS_AT` before touching slot state).
- **Connection order and snapshot boundary:** `connect()` appends a slot and returns an owning `Subscription` (move-assignment disconnects the destination's prior slot first). Each `emit()` snapshots the current slot count at entry and visits connected slots in connection order; handlers connected during an emission become eligible only on subsequent emissions.
- **Reentrant disconnection and nesting:** Disconnecting an unvisited slot prevents it from running; disconnecting the active slot keeps its callable alive until the outermost `emit()` returns; `disconnectAll()` tombstones all current slots immediately. Nested `emit()` calls are supported. Tombstoned slots are spliced out and destroyed only after the outermost emission finishes, outside the live handler list so capture destructors may safely disconnect, emit, or destroy the signal.
- **Terminal emission and deferred post:** `emitAndDisconnect()` delivers synchronously and then disconnects all slots (including slots added during delivery), tolerating signal destruction by a handler. `post(executor, args...)` decays and owns its arguments, defers a weak-state callback onto `executor` (which must run on the owner thread), and becomes a no-op if the signal was destroyed first.
- **Handler failure boundary:** Signals notify observers after a state transition is already committed. `emit()`, `emitAndDisconnect()`, and `post()`'s queued callback catch any escaping exception — including exceptions thrown while copying by-value arguments during delivery — and abort via `AO_FATAL_EXCEPTION()`. Allocation or queue-rejection exceptions thrown before `post()` is admitted follow `Executor::defer()`. Mandatory single-consumer state replication uses an explicit callable boundary rather than `Signal`; see [library mutation and publication](library/mutation-and-publication.md).

## Observer reentrancy and teardown direction

Synchronous observers run on the publisher's call stack. An observer may invoke only operations the publishing service documents as reentrant, must never invoke composition-root shutdown synchronously, and must defer owner destruction to a later executor turn unless the owner explicitly permits callback self-destruction (such as `TrackDetailProjection`).

Teardown retires consumers before stopping producers: frontend callback admission and subscriptions close first, audio/device producers quiesce, library write/publication admission seals while callbacks still run, `Runtime::requestStop()` and `join()` complete while runtime services remain alive, permitted final executor turns drain, collaborators and the callback executor are destroyed, and the fatal sink unregisters last. Complete placement and per-frontend proofs live in [session lifecycle](session-lifecycle.md).

## Related documents

- [System overview](overview.md)
- [Interactive session lifecycle](session-lifecycle.md)
- [Failure and reporting](failure-and-reporting.md)
- [Library mutation and publication](library/mutation-and-publication.md)
- [Audio execution](playback/audio-execution.md)
