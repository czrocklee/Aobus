---
id: architecture.runtime-execution
---

# Runtime execution architecture

This page explains the execution domains shared by Aobus frontends and the
rules for crossing between them. Follow the owning subsystem for operation-specific
ordering:

- [Signal ordering and reentrancy](signal.md)
- [Library task scheduling and cancellation](../library/task-execution.md)
- [Realtime audio and generation fences](../playback/audio-execution.md)
- [Runtime placement and teardown](../session-lifecycle.md)
- [Asynchronous outcome ownership](../failure/outcome-channel.md)

## Execution domains

Each `CoreRuntime` takes ownership of a frontend-supplied `ao::async::Executor`
and constructs an `ao::async::Runtime` borrowing that callback executor, with a
Boost.Asio worker pool. The callback executor is the serialized application-control domain.
Runtime services keep mutable state there unless their own contract names a
different synchronized domain.

```text
frontend event-loop thread
  owns callback executor and runtime state
             ^        |
             |        v
       callback hop   worker pool
                         |
                         v
                  blocking/core work

audio/device callbacks
  -> subsystem-owned queues and threads
  -> Player callback gate
  -> callback executor before application-state mutation
```

GTK, TUI, WinUI, and AppKit adapt their native event loops. CLI uses an
owner-driven loop on the invocation thread and pumps it until a command's
terminal marker returns. The CLI serializes command execution and runtime
shutdown: it does not stop the runtime from within an admitted command. A
worker continuation never becomes a second owner of CLI or interactive state.

### Callback executor

Registration, delivery, inspection, and teardown of an executor-affine service
all occur on its callback executor. `async::Signal` is unsynchronized and does
not choose an executor; its owner defines the domain. `Signal::post()` supplies
a weak-lifetime deferred hop, not permission to use its other operations from a
foreign thread. See the [signal contract](signal.md).

The GTK, TUI, CLI loop, WinUI, and AppKit adapters derive from `QueuedExecutorBase`.
Foreign producers append to one mutex-protected FIFO; only the constructing
thread drains it. A drain takes a snapshot, releases the mutex, and executes
that snapshot non-reentrantly. Tasks admitted by those callbacks remain for a
later turn. Wake requests are coalesced, but a task accepted during a drain
still causes a later wake when needed.

For a non-empty deferred task, normal return means admission succeeded. A throw
means the executor retained nothing. Once admitted, wake failure is fatal: the
queue cannot safely roll back a task while concurrent producers may already
have observed the admitted state. An escaping queued callback is likewise fatal
after the executor restores its queue bookkeeping.

### Worker pool

Worker tasks operate on isolated values or thread-safe Core facilities. They do
not access widgets, executor-affine services, or frontend state. A typical
operation explicitly crosses both boundaries:

```text
callback executor: validate, capture values, start cancellable task
  -> worker: blocking/core work
  -> cancellation checkpoint
  -> callback executor: revalidate identity and owner lifetime
  -> commit state and notify observers
```

The callback return is not by itself sufficient to accept stale work. The owner
also checks the subsystem evidence that identifies the request: for example a
revision, route, resource identity, generation, or token. Playback preparation,
library writes, and resource delivery define those checks in their own
specifications.

`ChunkRunner::runChunks` is the pool's only blocking fork-join, obtained via
`Runtime::chunkRunner()` (or `Runtime::chunkRunnerWithThreadBudget()` for
explicit budget overrides; a default-constructed `ChunkRunner` runs serially on
the calling thread). A runtime-backed `ChunkRunner` borrows its `Runtime` and
must not outlive it. The calling thread, normally the callback executor, claims
chunks beside posted pool helpers (running all chunks inline, without posting
helpers, once the pool is stopped or joined) and returns only after every chunk
has finished; it then rethrows the exception of the lowest-index chunk that
failed. Concurrency is never guaranteed: any or all chunks may run serially on
the calling thread in index order, so each chunk must complete on its own and
never wait on another chunk, the calling thread, or its executor. A worker of
the same pool must not call `runChunks`. Chunk objects are destroyed on the
calling thread.
`Runtime::chunkRunner()` bounds its runner's thread budget by the pool's threads
plus the caller and by the CPUs the process may run on; `ChunkRunner::planChunks`
applies that budget together with the caller's minimum chunk size and maximum
chunk count (a default serial runner always returns one chunk). Full projection
rebuilds (and parallel sort/merge passes) and smart-list membership rebuilds use
it for large inputs; each read chunk opens its own
read transaction and writes only chunk-private state, and the caller combines
chunk results in input order, so partitioned results match the serial path
against an unchanged committed snapshot. Because the chunks' transactions begin
independently, a commit that lands during the split can leave chunks on
different snapshots. In-process writes cannot land mid-delivery: the write lane
admits the next mutation revision only after the previous revision's
`LibraryChanges` delivery has completed, so within this process only a rebuild
running between a commit and its own delivery can straddle the two snapshots.
The subsequent `LibraryChanges` delivery on the callback executor reconciles
the divergence. A writer in another process must bypass the exclusive writer
session lease this process holds; its commits can span snapshots until the
next reload, and the same delivery-driven reconciliation absorbs them once
observed.

`RequestCoalescer` shares equal-key work among separately cancellable callback
interests. It owns flight bookkeeping, not the external work or its lifetime.
An owner cancels its external lifetime scope before clearing the coalescer;
exact-flight completion tokens prevent an old completion from matching a
replacement flight with the same key.

### Dedicated subsystem threads

Audio engines, backend/device monitors, and stream decoders own threads whose
requirements do not fit the worker pool. They communicate through synchronized
queues, snapshots, and callback gates. They never become general application
workers and cannot mutate runtime or frontend state directly. Their owners stop
admission and quiesce admitted callbacks before destroying callback targets.
The detailed queue, generation, and realtime rules belong to
[audio execution](../playback/audio-execution.md).

## Cancellation and terminal failures

`Runtime::spawnCancellable` owns a stop source through its returned registration;
`LifetimeScope` extends that ownership to all work belonging to an object.
`LifetimeScope::cancelAll()` permanently closes admission and requests stop for
admitted tasks without waiting for them to finish. `Runtime::spawnWithLifetime()`
does not submit work or invoke the task factory if the scope is already closed.
Cancellation is cooperative. Executor switches, timers, and subsystem work
provide checkpoints, but a blocking third-party or codec call need not return
immediately. A cancelled or superseded operation must still be rejected before
it can publish.

A callback-executor hop checks cancellation before dispatch and after resume.
If submitting the hop throws, the Runtime reports the original exception at
that dispatch boundary and aborts. This is not a task result or cancellation.
During runtime shutdown, callback admission closes first. A queued hop that
observes the closure drops its Asio handler without resuming the coroutine.
Dropping the handler can post frame cleanup back to its executor. The queued
hop keeps the pool alive for that handoff; an undelivered hop can therefore
outlive `Runtime` and delay even the cleanup of other frames in that pool.

Task ownership determines exception handling:

- `Runtime::spawn()` returns a caller-owned `TaskFuture<T>`. Explicit
  `requestStop()` settles unresolved futures with `OperationCancelled` before
  returning. A value or exception already published wins, even if unread.
  A natural `join()` lets work finish first. Submissions after either boundary
  return cancelled futures without starting the task. A ready future does not
  mean a running task has exited or a suspended frame has been destroyed.
- Fire-and-forget, cancellable, and lifetime-bound roots consume expected
  cancellation. They finish their owned bookkeeping, then send every other
  escaping exception to the exception-aware AO fatal entry.
- Synchronous signal and queued-executor boundaries also convert an escaping
  callback exception into AO fatal handling. They never log and continue over
  a partially delivered state change.

See [outcome channels](../failure/outcome-channel.md) and the
[fatal facility](../failure/fatal.md) for the terminal ordering.

## Reentrancy and teardown

Synchronous observers run on the owner's stack. An observer may issue only the
reentrant operations its service documents. Defer owner destruction to a later
executor turn unless the owner explicitly supports destruction from its callback.
For example, a [track-detail observer](../library/track-detail-projection.md#refresh-and-publication)
may release the projection, not its borrowed services. Never invoke composition-root shutdown on that stack.

The service also defines what later observers see after a reentrant mutation:
the notification feed queues every immutable update in order, while a track-detail
projection skips a superseded snapshot.

Shutdown retires frontend admission and observers before stopping the runtime
producers they observe; the runtime graph remains alive until those producers
have joined:

1. Interactive owners stop accepting new lifecycle and frontend work, then
   retire frontend adapters, subscriptions, callback generations, and native
   targets.
2. `AppRuntimeOwner` stops playback-session scheduling and quiesces audio and device
   callback producers before shutting down its core.
3. `CoreRuntime` seals library command and publication admission while callback
   delivery is still available.
4. `Runtime::requestStop()` closes callback resumption and stops the pool;
   `join()` waits for worker threads while storage-backed and notification
   collaborators remain alive. It does not destroy all handlers or frames.
5. The frontend performs only its explicitly permitted final executor drain,
   destroys runtime collaborators, and releases the callback executor last.
6. The registered fatal sink is removed only after worker, audio, device, and
   frontend callback producers have quiesced and before logger destruction.

`AppRuntimeOwner::shutdown()` and `CoreRuntime::shutdown()` are idempotent. A
non-returning blocking operation can extend the join even after cancellation
has made its result inadmissible. The [session lifecycle](../session-lifecycle.md)
owns final object placement and frontend-specific teardown.

## Structural rules

- One executor-affine service has one serialized mutable-state domain; adding a
  mutex does not waive that affinity.
- Values, stop tokens, and narrow thread-safe collaborators cross a worker
  boundary; references to executor-affine or frontend state do not.
- A lower-subsystem callback is observational until its runtime owner accepts it
  on the callback executor.
- Callback gates and weak control blocks prevent new entry; they do not replace
  producer quiescence or owner-last destruction.
- Cancellation is not proof of lifetime safety. Teardown closes admission,
  requests stop, joins producers, drains the permitted final turns, and only
  then releases targets.
- Tests use controlled executors, sleepers, barriers, and captured callbacks;
  elapsed time alone is not concurrency evidence.

## Source and test anchors

The shared mechanisms are declared by
[`ChunkRunner`](../../../include/ao/async/ChunkRunner.h),
[`Executor`](../../../include/ao/async/Executor.h),
[`QueuedExecutorBase`](../../../include/ao/async/QueuedExecutorBase.h),
[`Runtime`](../../../include/ao/async/Runtime.h),
[`LifetimeScope`](../../../include/ao/async/LifetimeScope.h), and
[`TaskFuture`](../../../include/ao/async/TaskFuture.h).
`CoreRuntime.cpp` and `AppRuntime.cpp` own the runtime shutdown boundaries.

Focused regression coverage includes `AsyncRuntimeTest.cpp`,
`LifetimeScopeTest.cpp`, `LoopExecutorTest.cpp`, `SignalTest.cpp`, and
`AppRuntimeTest.cpp` under `test/`. Subsystem specifications identify their
own concurrency tests.
