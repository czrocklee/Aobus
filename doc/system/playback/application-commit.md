# Playback application commits

`PlaybackService` (`app/runtime/include/ao/rt/playback/`) is the callback-executor-affine commit
boundary over `PlaybackTransport` and `PlaybackSuccession`. It serializes public commands,
coalesces lower-layer audio and library observations, and publishes coherent
`PlaybackSnapshot` transitions without exposing internal transport or succession owners.

## Commit invariants and snapshot borrowing

- Every `PlaybackService`, `PlaybackCommands`, and `PlaybackEvents` call, subscription, and
  teardown must run on the runtime callback executor; off-executor entry aborts through
  fatal handling before state is read or mutated.
- A logical commit assembles a snapshot only after matching transport and succession
  mutations settle, publishing once when semantic content changes and nothing on a no-op.
  While succession is active, both halves of `PlaybackSnapshot` name the same current track
  and source.
- `snapshot()` borrows the last committed value until the next publication or service
  destruction; callers must copy it before issuing commands or returning across callbacks
  that may publish.
- `PlaybackTransportSnapshot` equality excludes `elapsed`: clock drift alone never triggers
  publication, and the clock anchor is `(transport, positionRevision, duration)`.
- `elapsed()` samples nonnegative live position without publishing, clamped to positive
  committed `duration`. Runtime and audio identity checks bracket the sample; if audio has
  already advanced past the committed occurrence, `elapsed()` returns the committed anchor
  instead.
- Runtime projects backend volume into a finite `[0, 1]` level (`1` for non-finite values),
  including while muted, without altering raw `Engine` or device gain.
- Every installed explicit start, replay, natural advance, deferred restore, and committed
  deferred resume receives a new nonzero `PlaybackOccurrenceId`. Metadata refresh, pausing
  and resuming an open item, and in-track seeks preserve that occurrence. `stop()`,
  positive-duration end-of-track completion, natural terminal `Idle` without
  `hasDeferredResume`, and current-item failure invalidate it; a failed lookahead never
  retires the active occurrence.

## Command serialization and supersession

The playback command boundary spans active commits, `PlaybackEvents` delivery, seek
settlement callbacks, and automatic succession (failure recovery walks or natural-Idle
resolution). `NotificationService` delivery does not itself enter this boundary, so
`startFromView` can admit a preparation task before a notification observer returns.

- An ordinary public command runs synchronously only when admitted outside the boundary
  with an empty FIFO. Otherwise it joins the tail of a single executor-confined FIFO.
  Later commands never overtake a non-empty queue. One deferred executor task drains one
  command and schedules the next drain after settlement.
- `stop`, replacement `startFromView`, admitted `next` or `previous`,
  `restorePlaybackSession`, `setOutputDevice`, `clearSequence`, and `shutdown` advance the
  invalidating command generation. Queued generation-fenced start and navigation commands
  from older generations are discarded at the queue head before touching transport or
  succession. When output is unready, `next` and `previous` are rejected before advancing
  that generation, and queued navigation rechecks readiness at execution.
- Orthogonal `setVolume`, `setMuted`, `pause`, `resume`, `seek`, `seekPointer`, `seekBy`,
  `setShuffleMode`, `setRepeatMode`, and `setPlaybackMode` remain FIFO; guarded seeks
  validate their captured occurrence when executed.
- `tryNext(expectedOccurrenceId)` and `trySeek(expectedOccurrenceId, elapsed)` are
  synchronous-only: they return `false` without queuing when admission is closed, the
  command boundary is active, or the FIFO has a backlog. `tryNext` requires a ready output,
  matching nonzero occurrence and subject, and — for active audio —
  `Engine::isCurrentPlaybackItem` confirmation on the settled timeline (an exact deferred
  `Idle` or held `Paused` occurrence is the no-active-audio exception) before advancing the
  command generation. `trySeek` runs through normal commit settlement without changing the
  command generation.
- `AppRuntime::restorePlaybackSession()` requires an inactive command boundary and empty
  FIFO, returning `InvalidState` otherwise. Restore applies volume and mute, installs the
  deferred `Idle` transport subject and offset without lower publication, installs the
  prepared `PlaybackCursorSession`, and publishes one combined snapshot with a new
  `PlaybackPositionRevision` and `PlaybackOccurrenceId` while leaving
  `PlaybackFinalSeekRevision` unchanged.

## Primary Play

`PlaybackActions` (`app/uimodel/include/ao/uimodel/playback/command/PlaybackActions.h`) applies one
target policy across local UI controls and system-media endpoints
([MPRIS](../../reference/linux/mpris.md) `PlayPause` selects `Play` or `Pause` from the
advertised status before dispatch):

1. **Active playback (`Opening`, `Buffering`, `Playing`, `Seeking`):** `PlayPause` pauses.
   Repeated `Play` does not restart the track; `isCapable(Play)` remains `true`, while
   `tryExecute(Play)` returns `false` without mutating transport.
2. **Held subject (`Paused`, or `Idle` with `hasDeferredResume`):** `Play` and `PlayPause`
   resume the held subject first. `clearSequence` preserves a deferred subject and its held
   offset. A pending output selection (`optPendingOutputSelection`) blocks both resume and
   new starts without falling back to another track.
3. **Fresh selection start (`Idle` without `hasDeferredResume`, or `Error`):** Requires
   `transport.ready`. GTK, WinUI, and AppKit start `ViewService::firstVisibleSelectedTrack`
   in the focused view's live projection; TUI starts the row under its cursor rather than
   marked rows. Missing or filtered-out targets never fall back to row zero.

Selection changes alone update `Play` and `PlayPause` availability without a
`PlaybackSnapshot` publication. Delayed frontend-executor delivery re-evaluates live
transport and selection at execution time, and `tryExecute` reports synchronous start
admission rather than completed decoder preparation. Explicit row activation always invokes
`startFromView` for that row instead of resuming a held subject.

## Output intent and pending routes

`PlaybackSnapshot` publishes the provider catalog, engine-confirmed `output.selectedDevice`,
and any unconfigured `output.optPendingOutputSelection`
([application config](../../reference/persistence/application-config.md)). Neither proves an
open native stream. Initial discovery may select an available device and compatible profile
only when no route is configured or pending.

- When `Player` cannot configure a requested route, `optPendingOutputSelection` records the
  request; `selectedDevice` may still name the previous route, but playback never falls back
  to it.
- Entering a pending route stops audio on the old route and disarms lookahead. If the switch
  interrupted an active track, `PlaybackTransport` holds that track and its elapsed offset
  as `Paused` with `hasDeferredResume = true` while `Engine` is idle. In-track seeks update
  that held offset; `next`, `previous`, and past-end `seekBy` cannot advance or discard it;
  a rejected replacement leaves it intact; `stop` discards the held track while retaining
  `optPendingOutputSelection`. Reselecting the previous fixed device requires fresh
  discovery, and discovery configures the route without auto-resuming.
- If the active item finishes or fails before a route change settles, `Engine` retains its
  `TerminalReceipt`, item id, and playback generation (shared across a gapless splice).
  `PlaybackTransport` announces any spliced prepared successor before settling its outcome:
  natural completion advances or records the last-played subject, while media/route failure
  is reported once without turning the failed track into a resumable `Paused` subject.
  Failed future lookahead never terminates the current track.
- An empty `deviceId` follows the provider default. For a named PipeWire sink
  (`node:<node.name>`), `OutputRoutingPolicy::Fixed` resolves the unique sink's current
  serial on the stream connection within open's shared negotiation deadline, rejecting
  missing or ambiguous names and treating live unplug as an output failure rather than
  rerouting. `AllowSystemReroute` permits `Player` to configure the named PipeWire route
  before enumeration and allows the session manager to move the stream across PipeWire sinks
  (never across backends, while keeping exclusive requests exclusive).

## Explicit start, navigation, and quick mutations

When `startFromView` runs inline, success means the view, membership, request, and readiness
checks passed and `Player` accepted the preparation task. For a queued call, success means
only that the command entered the FIFO.
While `Player` inspects the file, queries `Backend::prewarmFormatHint` on the callback
executor, and prewarms an optimistic `StreamingSource` on a worker, the existing session,
transport subject, snapshot, and audio generation remain authoritative; lower preparing
states never publish a `Preparing` snapshot ([audio execution](audio-execution.md)).

On callback-executor completion, cancellation and stop-token checks run first; succession
revalidates its pending candidate, live source, and membership (reapplying current `shuffle`
and `repeat` modes); transport re-resolves the track and compares `PlaybackInput`; and
`Engine` revalidates playback generation and route identity/revision (`Conflict` on
mismatch, discarded silently as supersession). Inspection failure publishes a track-open
notification and leaves active state untouched; prewarm failure is an internal cache miss
retried against the backend's opened PCM mode at commit.

Destructive commit (`Engine::commitPlayback`) retires the old stream and produces one of
three accepted receipts:

| Receipt outcome                                    | Runtime settlement                                                                                                                                                      |
| -------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `playbackStarted == true`                          | Installs candidate cursor and transport provenance, emits `Started` and now-playing, and requests best-effort lookahead.                                                |
| `playbackStarted == false` (clean zero-offset EOF) | Installs candidate provenance without `Started`, now-playing, or error; queued `TrackEnded` drives [cursor empty-track succession](cursor.md#recovery-walking).         |
| `playbackStarted == false` (post-acceptance fault) | Installs candidate provenance and cancellation barrier without `Started`; queued typed failure drives route reporting or [cursor recovery](cursor.md#recovery-walking). |

Unprepared `next` and `previous` use synchronous staging. When automatic advance or decode
recovery reaches synchronous staging — or stops after exhausting candidates or hitting the
failure limit — `Player` cancels any pending explicit start and succession drops its
candidate cursor without waiting for the worker.

Pause, resume, seeks, volume, mute, mode changes (`setPlaybackMode` settles shuffle and
repeat as one update), `stop`, `clearSequence`, and `setOutputDevice` execute inside a
service commit and compose at most one snapshot on return. `pause` emits `Paused` only when
entering `Paused`; `resume` from `Paused` emits `Started` once whether entering `Playing` or
`Buffering`, with no duplicate `Started` when buffered PCM becomes ready. External lower
observations outside a command coalesce into a single deferred executor task; if the
executor rejects scheduling before admission, the service clears its scheduling marker so
the next observation retries from live state.

## Live Now Playing metadata

When the transport subject changes, `PlaybackService` resolves title, artist, album, and
primary cover in one library read transaction after refreshing the append-only dictionary
through that transaction's visible tail. Only library commits intersecting that `TrackId` or
a library reset invalidate the cache, scheduling a deferred coherent snapshot refresh across
all four fields (including while `Paused`) without emitting a clock-resetting
`NowPlayingChanged` event. Volume, quality, and position updates reuse cached metadata.

A prepared successor resolves live metadata on promotion even if edited after preparation.
If a playing track is deleted from the library, open audio continues with its launch text
and no cover; non-library requests keep their supplied metadata, and an empty title keeps a
library track active.

## Seek correlation and preview

Runtime and UIModel (`SeekInteraction` and `PlaybackPositionViewModel` in
`app/uimodel/include/ao/uimodel/playback/seek/`) bind every interactive gesture and relative step to
a `PlaybackOccurrenceId`:

- **Pointer drag ownership:** `beginPointerSeek(occurrenceId)` allocates a gesture identity
  (`PlaybackPointerSeek`). If another occurrence is installed (including same-track replay)
  or `hasSeekableSubject()` becomes `false` during a drag, `SeekInteraction` retires the
  gesture's position ownership: controls follow live `elapsed` and `duration`, and remaining
  motion or release events from that input sequence emit no further previews or seeks.
- **Transient previews:** `Preview` requires a matching nonzero occurrence, valid subject,
  positive duration, and target in `[0, duration]`. It emits `onSeekPreview(elapsed)`
  without mutating audio, disarming lookahead, ending the track, or advancing either seek
  revision. `cancelPointerSeek` or a rejected pointer `Final` emits
  `onSeekPreviewEnded(occurrenceId)` only if that gesture still owns the preview on the
  current occurrence, allowing clocks and sliders to resample `elapsed()` without clearing a
  newer preview.
- **Guarded `Final` and discrete holds:** An unguarded `seek(elapsed, Final)` clamps to
  `[0, duration]`. A guarded `seek(occurrenceId, elapsed, Final, onSettled)` rejects stale
  occurrences, nonpositive durations, out-of-range targets, and (during active audio)
  `Engine` item mismatches across lookahead disarm and realtime splice settlement. Accepted
  `Final` seeks advance both `PlaybackPositionRevision` and `PlaybackFinalSeekRevision`;
  rejected seeks publish nothing and advance neither revision, though acquiring `Engine`
  control may settle an already-consumed splice before rejecting the retired item.
  `PlaybackPositionViewModel::commitSliderUpdate` holds discrete step targets via a weak
  token until `onSettled` runs after snapshot settlement (even on rejection, or immediately
  if submitted after shutdown closes admission; shutdown abandons already-queued callbacks).
- **Relative `seekBy`:** Queues in FIFO, checks the captured occurrence and positive
  duration at execution, samples live `elapsed()`, and clamps without overflow. `Clamp`
  issues a guarded `Final` at the clamped target; `ClampIfChanged` omits the `Final` when a
  step cannot move live position; `Next` advances only for a positive delta strictly past
  live `duration` when a successor exists and runtime/audio identities match.
- **Positive-duration endpoint seek:** A `Final` seek to `duration > 0` is a transport end
  request rather than a decoder seek. While `Playing`, it invokes
  `Engine::tryStopWithBarrier` and completes through natural `Idle` succession without
  emitting `Stopped` or replaying an already-spliced successor. While `Paused` or deferred
  `Idle`, it holds `duration` until `resume` completes the track (an interior seek clears
  that end intent). Resuming any held or restored deferred subject re-reads its library
  record so relinked files open their updated path. Nonpositive durations have no
  end-request semantics.

## Observation, reveal, failure containment, and shutdown

Snapshot and transient-event observers run synchronously in connection order on the callback
executor ([runtime execution](../execution.md)); events generated inside a command fire
after snapshot settlement, and an escaping observer exception aborts at the signal boundary
([failure and reporting](../failure-and-reporting.md)).

`revealPlayingTrack()` emits `PlaybackRevealTrackRequest` with `fromPlaybackSource = true`
so GTK, TUI, and WinUI navigate to the playback source list before revealing the row
([workspace](../workspace.md)); AppKit does not consume playback reveal events.
`revealPublishedTrack()` captures the published occurrence, track and source list when
called. It emits the same request only if all three still match the live transport when
the command executes. This guards against unpublished track changes and queued commands,
even when a retained track has no active occurrence. Explicit
`revealTrack(trackId, preferredViewId, preferredListId)` prefers `preferredViewId`, falls
back to `preferredListId`, and never weakens an active filter to expose a hidden row.
**Known limitation:** GTK uses `preferredListId` only when `preferredViewId` is invalid; if
a supplied view has already closed, GTK does not fall back to `preferredListId`, whereas
WinUI reuses or opens a view for that list.

Result-bearing commands submitted after shutdown return `InvalidState` and void commands are
ignored. If an unexpected exception escapes a command or lower settlement, `PlaybackService`
terminally closes admission, drops the FIFO and pending transient events, disconnects lower
subscriptions, revokes deferred callbacks, unwinds commit bookkeeping, retains the last
committed snapshot, and rethrows. A pre-admission executor rejection while scheduling FIFO
drain rolls back only the drain marker so a subsequent command retries without reordering.

Teardown must run on the callback executor outside any active commit, publication, or
automatic succession turn: `AppRuntimeOwner::shutdown()` stops `PlaybackSessionPersistence`,
closes `PlaybackService`, quiesces `PlaybackTransport` and `Player` through
`PlaybackBootstrap`, and finally shuts down `CoreRuntime`.

## Related documents

- [Playback](README.md)
- [Succession cursor](cursor.md)
- [Audio execution](audio-execution.md)
- [Session persistence](session-persistence.md)
- [Playback session state reference](../../reference/playback/session-state.md)
