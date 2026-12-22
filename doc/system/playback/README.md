# Playback

Interactive playback spans application runtime, Core audio, UIModel, and frontends.
`AppRuntimeOwner` composes the interactive playback graph over `CoreRuntime`; a standalone
`CoreRuntime` used by the batch CLI creates no playback stack. Application runtime owns
listening semantics and sequence state, while Core audio owns decoding, buffering, routing,
and native output execution.

- [Application commits](application-commit.md) — `PlaybackService` command serialization,
  supersession, coherent snapshots, Primary Play, and seek correlation.
- [Succession cursor](cursor.md) — `PlaybackSuccession` and `PlaybackCursorSession` launch
  capture, repeat/shuffle, gap anchors, `PreparedNextToken` correlation, and recovery
  walking.
- [Audio execution](audio-execution.md) — `Engine` control serialization, lock-free
  rendering, `StreamingSource` buffering, `Player` marshalling, and platform backend
  contracts.
- [Decoding and PCM](decoding-and-pcm.md) — `DecoderSession` inspection and open, segment
  playback, `SampleEncoding` representation, per-codec channel identity, and decoder errors.
- [Quality and Soul](quality.md) — route graph composition, pure `analyzeAudioQuality`
  traversal, UIModel headline/channel-note precedence, and `AobusSoulViewModel` state.
- [Session persistence](session-persistence.md) — composite capture, candidate validation,
  deferred restore, checkpoint triggers, and library-switch retirement
  ([format reference](../../reference/playback/session-state.md)).

## Ownership graph and state authorities

```text
frontend widgets and platform adapters
                 |
                 v
       UIModel playback models
                 |
                 v
       AppRuntime (service borrow) -----> PlaybackService

AppRuntimeOwner owns the graph:
                 |
                 +-- PlaybackService       public command, snapshot, and event boundary
                 |      |
                 |      +-- PlaybackSuccession
                 |      |      `-- PlaybackCursorSession
                 |      |
                 |      `-- PlaybackTransport
                 |             `-- ao::audio::Player
                 |                    `-- ao::audio::Engine
                 |
                 +-- PlaybackSessionPersistence
                 |
                 `-- ViewService + TrackSourceCache

Player / Engine
  +-- BackendProvider -> Backend -> native output
  `-- DecoderSession -> StreamingSource -> PcmFrameRing -> RenderTarget
```

| Responsibility                                     | Layer               | Owning boundary                                                                                                         |
| -------------------------------------------------- | ------------------- | ----------------------------------------------------------------------------------------------------------------------- |
| Coherent snapshots, succession, transport, restore | Application runtime | [`app/runtime/include/ao/rt/`](../../../app/runtime/include/ao/rt/) and [`app/runtime/src/`](../../../app/runtime/src/) |
| Command availability, formatting, and Soul state   | UIModel             | [`app/uimodel/include/ao/uimodel/playback/`](../../../app/uimodel/include/ao/uimodel/playback/)                         |
| Public Player, Engine, decoder, PCM, and backends  | Core libraries      | [`core/audio/include/ao/audio/`](../../../core/audio/include/ao/audio/)                                                 |
| Concrete decoding, buffering, routing, and output  | Core libraries      | [`core/audio/src/`](../../../core/audio/src/)                                                                           |
| Native widgets, system media, and host lifecycle   | Frontends           | [GTK, TUI, WinUI, and AppKit frontends](../frontend/README.md)                                                          |

- **`PlaybackService`** is the sole public playback boundary exposed by `AppRuntime`.
  Consumers cannot borrow `PlaybackTransport` or `PlaybackSuccession` directly, and public
  starts enter through view-based commands so transport subjects always carry matching
  succession context. `PlaybackService` serializes observer-issued commands, coordinates
  both internal owners, and publishes at most one coherent `PlaybackSnapshot` per logical
  mutation.
- **`PlaybackSuccession`** owns sequence provenance and next/previous resolution. Each
  active `PlaybackCursorSession` pins a `TrackSourceLease` and owns a detached live
  `TrackListProjection`, cursor anchor, shuffle history, and prepared-next registry.
  Originating views are launch input only, frontends never supply materialized queues, and
  live library edits govern future transitions without interrupting current audio.
- **`PlaybackTransport`** owns the current application subject, launch-time metadata, and
  runtime `PlaybackOccurrenceId`. It translates pause, resume, stop, seek, volume, and
  output commands into `Player` calls while passing Core audio only a filesystem
  `PlaybackInput` and opaque `Engine::PlaybackItemId`.
- **`PlaybackSessionPersistence`** coordinates composite restorable listening intent across
  succession and transport without becoming a third live-state authority. It excludes
  materialized projection rows, prepared tokens, output routes, decoder state, and audio
  generations.
- **`Player`, `Engine`, `StreamingSource`, and `BackendProvider`** execute audio delivery.
  `Player` owns `BackendProvider` facades and one `Engine`, selects output routes, merges
  Core and provider `flow::Graph` snapshots, runs `analyzeAudioQuality`, and marshals lower
  callbacks onto the runtime callback executor. `Engine` owns the synchronized timeline,
  current and lookahead nodes, backend attachment, playback and route generations, and the
  single event worker. `StreamingSource` owns one `DecoderSession`, its decode worker, and a
  bounded `PcmFrameRing`. `Backend` owns native output resources and drives `RenderTarget`.
- **UIModel and frontends** adapt runtime snapshots and commands into reusable presentation
  and platform controls. Composition roots obtain platform providers from
  `createPlatformBackendProviders()` (PipeWire then ALSA on Linux, WASAPI on Windows, Core
  Audio on macOS) and register them through `AppRuntime::addAudioProvider`. Neither UIModel
  nor frontends calculate succession or quality severity.

## Cross-boundary protocols

### Explicit start

A view start synchronously captures a `PlaybackLaunchSpec` and constructs a candidate
`PlaybackCursorSession` before mutating active state. `Player` runs decoder inspection and
optional prewarm preparation on async workers while the previous session, transport subject,
snapshot, and audio generation remain authoritative. Completion hops back to the callback
executor and revalidates the candidate, live source, `PlaybackInput`, playback generation,
and output route identity and revision before `Engine::commitPlayback` retires the old
render target, opens the `Backend`, validates `OpenedPcmMode`, and activates either the
matching prewarmed source or a freshly opened decoder
([application commits](application-commit.md), [audio execution](audio-execution.md),
[decoding and PCM](decoding-and-pcm.md)).

### Prepared transition

Gapless lookahead and drain fallback correlate separate identity domains without inferring
one from another:

```text
TrackId + maintained ProjectionAnchor
  -> application PreparedNextToken
  -> opaque Engine::PlaybackItemId + playback generation
  -> accepted TrackAdvanced observation
  -> PreparedNextToken correlation in PlaybackSuccession
```

`PlaybackSuccession` decides which successor `TrackId` may be prepared; `Engine` decides
whether the open `Backend` can splice into the successor's canonical PCM mode or must drain
and reopen ([cursor](cursor.md), [audio execution](audio-execution.md)).

### Observation

```text
Backend / DecoderSession / RenderTarget signal
  -> Engine event worker + generation checks
  -> Player callback gate
  -> runtime callback executor
  -> PlaybackTransport + PlaybackSuccession
  -> PlaybackService coherent PlaybackSnapshot
  -> UIModel + frontend observers
```

Lower callbacks remain observational until their generation passes `Engine` and `Player`
fences on the callback executor. Realtime render callbacks never invoke runtime, UIModel,
frontend, storage, notification, or list-policy code. Primary Play target selection and
occurrence-guarded seek correlation are defined in
[application commits](application-commit.md#primary-play).

### Persistence

`PlaybackSessionPersistence` captures matching succession and transport state from a single
callback-executor boundary; a subject mismatch fails save rather than combining different
playback generations. Restore validates schema and library identity, prepares a detached
cursor candidate, applies volume and mute, installs deferred idle transport and succession
without intermediate publication, and emits one combined `PlaybackSnapshot`
([session persistence](session-persistence.md)).

## Execution domains and safety invariants

| Domain                         | Owned state and work                                                          | Concurrency rule                                                                                                                                |
| ------------------------------ | ----------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| Runtime callback executor      | `PlaybackService`, succession, transport, persistence, `Player` public state  | Every runtime-visible mutation, public read, subscription, and `Player` public method is executor-affine.                                       |
| Async runtime workers / timers | Decoder inspection/prewarm, lookahead preparation, restart/persistence delays | Workers operate on isolated move-only values and return via stop-token-checked executor hops; foreign decoder calls are not forcibly preempted. |
| `Engine` control serialization | Timeline, `Backend` attachment, playback/route generations, `status()`        | Public control calls run on caller threads under internal serialization rather than a dedicated control thread.                                 |
| `Engine` event worker          | Backend/source events and realtime transition signals                         | Single worker applies accepted events and originates all `Engine` outward callbacks off producer stacks.                                        |
| `StreamingSource` decode       | Per-source `DecoderSession` reads and `PcmFrameRing` writes                   | At most one producer writes a source's ring; seek stops and joins the worker before resetting the ring.                                         |
| Backend render / device domain | Native audio I/O and realtime `RenderTarget` consumption                      | Steady-state rendering is lock-free and allocation-free and must never acquire `Engine` control or application locks.                           |

Cancellation tokens stay local to their owner: `PlaybackService` command generations,
`Player` task handles, `Engine` playback and route generations, `PreparedNextToken`
commitments, and persistence task handles are never interchangeable.

- Dependencies flow strictly from frontends and UIModel into runtime, and from runtime into
  Core audio and library services.
- `PlaybackTransport` exclusively owns `Player`; `Player` exclusively owns `BackendProvider`
  facades and `Engine`.
- `BackendProvider` subscriptions, callbacks, discovery monitors, and returned `Backend`
  instances retain only narrow shared control/registry state so they remain safe after
  provider-facade destruction.
- `Backend::stop()` establishes render quiescence without revoking the target;
  `Backend::close()` revokes the `RenderTarget` and fences all target callbacks.
- Producer, render consumer, and queue-occupancy observers must be quiescent before
  `PcmFrameRing` reset.

## Ordered shutdown

`AppRuntimeOwner::shutdown()` removes callback producers before destroying the state they
address:

1. `PlaybackSessionPersistence` cancels scheduled debounce work, disconnects subscriptions,
   and writes a final checkpoint only when leaving `Observing`.
2. `PlaybackService` closes command admission, drops queued commands and callbacks,
   disconnects lower observations, and revokes deferred tasks.
3. `PlaybackBootstrap` shuts down `PlaybackTransport` and `Player` while
   `PlaybackSuccession` and runtime collaborators remain alive.
4. `Player` closes its shared callback gate, cancels pending preparation tasks, releases
   provider subscriptions, completes `BackendProvider::shutdown()` quiescence, and calls
   `Engine::shutdown()`.
5. `Engine` stops and joins its event worker, calls `Backend::stop()` and `Backend::close()`
   to quiesce render, and releases timeline nodes (stopping and joining `StreamingSource`
   decode workers).
6. Runtime playback owners are destroyed before `CoreRuntime` stops the shared worker pool
   and releases the callback executor, library, and notification services.

An uninterruptible decoder or filesystem read already running on a worker may extend final
worker-pool join in step 6, but task cancellation prevents its result from reaching `Player`
or runtime state.

## Related documents

- [System overview](../overview.md)
- [Runtime execution](../execution.md)
- [Failure and reporting](../failure-and-reporting.md)
- [Media reading](../media-reading.md)
- [Library structure](../library/structure.md)
- [Persistence](../persistence/README.md)
- [Presentation](../presentation/README.md)
- [Interactive session lifecycle](../session-lifecycle.md)
