# Audio execution and concurrency

`ao::audio::Engine`, `Player`, `StreamingSource`, `Backend`, and `BackendProvider`
(`core/audio/include/ao/audio/` and `core/audio/src/`) execute decoding, lock-free PCM
rendering, gapless splicing, route observation, and native device control beneath the
callback-executor-affine application runtime.

## Engine control serialization and queries

`Engine` serializes concurrent control calls (`play`, `stagePlayback`, `commitPlayback`,
`setNext`, `clearNext`, `pause`, `resume`, `stop`, `tryStopWithBarrier`, `seek`, `trySeek`,
`setBackend`, `updateDevice`, `setVolume`, `setMuted`) in one internal order without a
dedicated control thread. This serialization guarantees safety and a coherent final state
rather than user-intent priority between racing callers.

| Surface                                                                                            | Synchronization and reentrancy rule                                                                                                                                                                       |
| -------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Control methods                                                                                    | Serialized under `controlMutex`; settle pending realtime `Spliced` signals at entry and forward resulting callbacks to the event worker.                                                                  |
| `status()`                                                                                         | Enters control serialization to observe the active source's `PcmFrameRing` occupancy without settling pending `Spliced` signals.                                                                          |
| Scalar queries (`transport`, `backendId`, `routeStatus`, `volume`, `isMuted`, `isVolumeAvailable`) | Concurrent atomic or narrow-mutex reads; not linearized with in-flight control commands.                                                                                                                  |
| Synchronous provider/backend graph subscribers                                                     | May call scalar queries (which can reflect prior intent before scalar commit); must never call `status()`, `takeRetiredTerminalReceipt()`, control methods, or `shutdown()`, or destroy/wait on `Engine`. |

- **Transition-state locking:** `Engine` holds its narrow transition lock only while copying
  or comparing format evidence, never across lookahead arm/disarm or splice settlement.
  Pending `Drained` signals are never materialized at control entry; they flow through the
  event worker and validate render generation and drain epoch before firing `onTrackEnded`.
- **Seek admission and `Error` latch:** When `Engine` observes `Transport::Error` at entry,
  `seek()` and `trySeek()` reject (`trySeek` returns `false`) without disarming lookahead or
  touching the source or backend, preserving error text and position. A failed admitted
  source seek latches `Error` synchronously and queues its typed source-error event so an
  intervening seek cannot overwrite `Error` with `Buffering`, including from `Paused`;
  recovery requires a fresh `play()` or `commitPlayback()`.
- **Guarded stop barrier:** `tryStopWithBarrier(expectedItemId)` rejects `Error` and
  zero/mismatched items, disarms lookahead, settles any render-consumed splice, and rechecks
  `expectedItemId` before stopping so an obsolete end request never stops an already-spliced
  successor.

## Event worker, Player marshalling, and generation fences

Backend events, decoder errors, and realtime render signals enqueue and return without
running `Engine` lifecycle or user callbacks inline. `Engine`'s single non-realtime event
worker applies queued events, refreshes state, and originates all `Engine` callbacks. Those
callbacks may re-enter `Engine` control methods, must return promptly, and must defer
`Engine::shutdown()` and `Engine` destruction until return.

`Player` bridges thread-tolerant `Engine` and provider threads onto one owner
`async::Executor`:

- All `Player` public methods, destruction, device/route caches, merged graphs, and derived
  `QualityResult` state are executor-affine. Value copies protect reentrant `Engine`,
  provider, and outward callbacks, and foreign callbacks hop through `Player`'s shared
  teardown gate before touching owner state.
- **Graph coalescing:** Each active provider graph subscription retains at most one pending
  `flow::Graph` and one delivery chain across executor and event-worker hops. Producers
  replace the pending snapshot under a short mutex; bursts coalesce without unbounded
  queueing while guaranteeing eventual delivery of the latest graph when producers and
  consumers make progress. Retiring a subscription closes admission and clears its pending
  payload before unsubscribing so queued work cannot affect a replacement subscription.
  Ordered `TrackEnded`, `TrackAdvanced`, `PlaybackFailure`, and cancellation events never
  use this coalescing path.
- **Generation fences:** `Engine` treats `PlaybackItemId` as opaque and tags
  `TrackAdvanced`, `PlaybackFailure`, `RouteStatus`, and `TrackEnded` with the originating
  playback generation. Accepted starts, post-acceptance failed destructive commits, and
  completed stops return a `PreparedCancellationBarrier` that raises the callback-generation
  floor so older generations cannot begin callbacks afterward. `Player` rechecks generation
  on its executor turn and binds route updates to the current `Player` graph epoch.
  `setBackend` and any change to backend or device ID advance the route revision,
  invalidating pending preparations; `updateDevice` with unchanged IDs updates
  display/default metadata while preserving staged and armed playback.
- **Runtime transport observation:** `PlaybackTransport` enforces callback-executor affinity
  with an always-on fatal check (`ensureOnExecutor`). During an ordinary start, scalar
  `Engine::transport()` may show `Opening`, whereas serialized `status()` snapshots do not
  expose that intermediate state; runtime snapshots expose `Buffering` while unpaused
  playback waits for seek positioning or preroll, and neither `Engine` nor runtime emits
  `Seeking` or `Stopping`.

## Realtime rendering and natural splice

`RenderTarget::renderPcm` and `handlePositionAdvanced` are lock-free and allocation-free in
steady state, reading the active `StreamingSource` through atomic timeline cursors and
updating position and underrun atomics. Timeline-node destruction and decode-worker joins
happen off the render thread exactly once.

At end of stream, `renderPcm` can atomically exchange the sole armed lookahead pointer,
publish that node active, push a non-owning `Spliced` signal into the two-entry SPSC
render-to-event ring, and wake the event worker via a counting semaphore:

1. `RenderTimeline` holds at most one lookahead node (empty, armed, or consumed awaiting
   control promotion), checking cursor and owning slot together under the timeline mutex.
2. Control-side lookahead replacement holds `controlMutex`, disarms the old cursor, settles
   visible ring signals, revalidates the transition, and arms the replacement. A late
   `Drained` signal with no unpromoted lookahead requires no empty-ring precondition because
   a drained backend admits no new render cycle before control restart.
3. After `renderPcm` returns `drained = true`, the backend closes render admission for that
   run and emits at most one ordered `handleDrainComplete()`.

Consequently, `[Spliced, Drained]` is the only legal full ring state
(`kMaxSplicesPerRender == 8` bounds sequential splices within one call only if control
promotes and rearms in between). A third push is a producer or drain-admission defect and
aborts via `AO_RT_INVARIANT`. One serialized producer domain owns all pushes per target:
ALSA and WASAPI run render and drain on one loop, while PipeWire closes render admission in
its realtime process callback and posts the main-loop drained callback onto the stream data
loop (with `stop()` executing data-loop barrier → clear pending drain → main-loop drain →
second data-loop barrier). `controlMutex` serializes all consumer pops.

One render buffer can span retired-track tail and successor head; backends advance position
using `RenderPcmResult::positionFrameOffset` and `positionFrames`, never
`bytesWritten / frameSize`. When a committed, resumed, or sought source is already drained
with zero buffered PCM, control completes naturally without starting the backend, closing
the stream and queuing one `onTrackEnded`.

## Streaming decode and PCM ring quiescence

`StreamingSource` converts buffered-duration targets into rounded-up byte counts capped at
the fixed `PcmFrameRing` capacity, applying one policy across initial preroll, post-seek
preroll, and background decoding.

- **Whole-frame invariant:** `PcmFrameRing` transfers whole interleaved PCM frames only, and
  track preparation rejects zero-frame formats with `FormatRejected`. A decoded block larger
  than the entire ring or not a whole multiple of frame size fails with `DecodeFailed`.
- **Single producer and predictive headroom:** The sole producer reads another
  `DecoderSession` block only while buffered bytes are below target and writable ring space
  covers the previous nonempty block size. If a block grows during synchronous preroll, the
  source writes available whole-frame space without blocking and parks the borrowed
  `PcmBlock` remainder for the background worker to finish before reading again. EOF is
  published only after every byte of the final block enters the ring.
- **Quiescent ring reset and extended seeks:** `PcmFrameRing` reset is constant-time and
  requires producer, render consumer, and `status()` occupancy observers to be quiescent. An
  active `Engine` seek calls `Backend::stop()` under `controlMutex`, then
  `StreamingSource::seek()` stops and joins its decode worker and releases any parked block
  borrow before resetting the ring. When `DecoderSession::needsSeekWorker(offset)` is `true`
  (such as an AAC history scan), the worker executes interruptible `seekAfterDiscard` and
  preroll while `Engine` keeps the backend stopped in `Buffering` (or `Paused`); superseded
  attempts cannot fail or start their replacement.

## Staged starts and gapless lookahead

Synchronous `Engine::stagePlayback` and `setNext` hold `controlMutex` across decoder
preparation, whereas `Player::stagePlaybackAsync` and `prepareNextAsync` release
serialization during worker phases and revalidate captured evidence on adoption. Track
preparation translates only explicitly typed decoder errors: unexpected allocation or logic
exceptions unwind synchronous calls and enter the runtime diagnostic boundary on async
workers without invoking acceptance or completion.

### Explicit staged start

`Player::stagePlaybackAsync` captures an isolated move-only preparation value holding no
`Player`, `Engine`, runtime, or `Backend` pointer:

1. An async worker opens an inspection `DecoderSession` to establish `SignalFormat`
   ([decoding and PCM](decoding-and-pcm.md)).
2. After a stop-token-checked hop to `Player`'s executor, `Engine` revalidates the route and
   queries non-blocking `Backend::prewarmFormatHint(SignalFormat)` (which performs no native
   I/O and withholds hints for known local refusals).
3. If a valid hint is returned, a worker opens a lossless decoder in that `SampleEncoding`
   and prerolls a `StreamingSource` (or records a pending extended seek without prerolling
   from zero); prewarm failure is discarded as a cache miss.
4. On the final stop-token-checked executor hop, `Player` retires the task handle, runs the
   runtime acceptance predicate (`Conflict` on veto), and adopts/commits in `Engine`
   (`Conflict` on generation or route-revision mismatch; task cancellation, replacement, or
   teardown suppresses completion).

`Engine::commitPlayback` is the destructive boundary: it advances the playback generation,
retires the old render target, and calls `Backend::open`. Exact match with
`OpenedPcmMode::clientFormat` activates the prewarmed source; otherwise `Engine`
synchronously opens and prepares a fresh source in the returned encoding. If `Backend::open`
or synchronous post-open decoder setup fails, `Engine` closes any newly opened backend,
enters `Error`, raises the callback-generation floor, and returns an accepted receipt with
`playbackStarted == false`: explicit `TrackRouteIncompatible` open refusals and post-open
decoder failures report recoverable `TrackOpen`, while `OutputFailure` and malformed opened
modes report non-recoverable `RouteActivation`. Clean zero-offset EOF during initial preroll
returns `playbackStarted == false` while leaving `Engine` idle and queuing `TrackEnded` with
`endedWithoutPcm = true`.

### Gapless lookahead

`Player::prepareNextAsync` inspects and prerolls a successor on workers only when the
current session is lossless gapless-capable (FLAC, ALAC, or WAV). Lossy or unknown codecs
settle `DrainFallback` immediately on the callback executor without opening the successor
decoder, and clean zero-PCM preroll also falls back to drain. Consecutive CUE segments use
the same single-lookahead gate and splice when armed before the current segment drains.

Arming a splice requires `Backend::canReuseFormat(currentFormat, nextFormat)` to succeed
both before final decoder preparation and at adoption, alongside lossless precision
compatibility against `clientFormat` and any retained `ConfirmedEndpoint` (widening a 16-bit
successor into a 24-bit mode splices; a 24-bit successor after an S16 mode drains and
reopens):

- Default `canReuseFormat` requires exact `PcmFormat` equality, including `speakerMask`
  (layout `origin` is ignored, so matching `Identified` FLAC and `Inferred` WAV masks reuse
  cleanly, as do equal `0`/`0` masks without claiming speaker safety). Mismatching `0` vs
  nonzero masks in mono or 3–8 channels (such as untagged 5/6-channel FLAC vs inferred WAV)
  and distinct nonzero masks always drain and reopen.
- PipeWire, WASAPI, and ALSA (only when ALSA's installed current map is healthy unflagged
  `FL,FR` in order) additionally authorize stereo `0` ↔ `0x3` reuse at identical rate and
  encoding without rewriting either track's mask. Core Audio keeps strict mask equality.

## Backend lifetime and properties

Backends synchronize native handles against concurrent public calls and native callbacks,
never hold native-handle locks needed by public methods across `RenderTarget` callbacks, and
never invoke backend controls from render-domain callbacks.

- **`stop()` vs `close()`:** `Backend::stop()` runs from the non-render control domain,
  closes render admission, and waits for all in-flight render cycles and associated render
  notifications to return without revoking the open target (allowing `stop()` → `flush()` →
  `start()` seeks). `Backend::close()` is the lifetime revocation boundary: after `close()`
  returns, no `RenderTarget` callback can begin or remain in flight. Target callbacks (and
  graph callbacks nested beneath them) must defer `close()`, `open()`, and target
  replacement on their invoking backend until return. Idle selected outputs hold no native
  playback handle; `EBUSY` reports transient `ResourceBusy` without spinning or skipping
  tracks.
- **`open()` precision and error classification:**
  `Backend::open(SignalFormat, RenderTarget&)` configures the native handle and returns
  `OpenedPcmMode` (`clientFormat`, optional `ConfirmedEndpoint`, initial
  `ChannelDeliveryEvidence`) or `BackendOpenFailure` (`TrackRouteIncompatible` for
  source/selected-route constraints another track can satisfy vs conservative
  `OutputFailure` for device faults, busy/lost endpoints, failed readback, or post-admission
  drift — never inferred from `Error::Code` alone and never falling back to 16-bit). Both
  `clientFormat` and any `ConfirmedEndpoint` must preserve source rate, channel count,
  domain, and precision ([decoding and PCM](decoding-and-pcm.md)).
- **Volume and mute intent:** `Engine` retains requested volume and application-mute intent
  across failed backend writes and explicit `stop()`, rejects `NaN` volume with
  `InvalidInput` before touching backend or mixer state, refreshes Volume capability
  metadata outside its state mutex after valid writes without reading software-unity
  fallback over requested volume, and never imports external hardware switch mute into
  application or persisted mute. PipeWire, WASAPI, and Core Audio cache pre-open controls
  and apply them on stream activation (Core Audio uses per-instance AUHAL software linear
  gain).
- **`BackendProvider` independence and dispatch:** Provider facades initiate discovery and
  shutdown, while worker threads, `ScopedRegistration` handles, callbacks, and returned
  `Backend` instances retain only narrow shared control/registry state so they safely
  outlive facade destruction (including when a callback destroys its provider during initial
  synchronous delivery).
  - Each provider owns one `BackendObserverDispatcher` whose exclusive per-provider turn
    serializes device and graph callbacks on caller threads (preventing cross-thread reset
    deadlocks; observers must never wait on another caller acquiring that turn), plus
    per-registration `BackendObserverSlot`s whose external `reset()` waits only for that
    slot's in-flight calls on other threads. No dispatcher, registry, or slot mutex is held
    across observer execution or capture destruction.
  - **Registry-backed providers (ALSA, Core Audio, WASAPI):** Device registries replace
    complete immutable snapshots and abort outer loops if reentrant callbacks publish newer
    snapshots. Shared graph registries deduplicate equal graphs, drain reentrant
    publish/clear/subscribe work non-nestedly after the active callback returns, use weak
    one-shot stop-aware tickets, and deliver explicit terminal empty graphs on external
    retirement (retiring silently when initiated from the monitor thread or dispatch turn).
  - **`PipeWireMonitor`:** Owns the native thread loop and coalescing refresh worker so
    observers never run on native PipeWire stacks. Device subscriptions deliver current
    sinks (plus the virtual default route) synchronously, while graph subscriptions trigger
    an anchor refresh batch delivering graph callbacks before device callbacks without
    equality suppression and closing without terminal graphs on shutdown.
  - **Provider quiescence (`BackendProvider::shutdown()`):** `noexcept` and idempotent;
    closes subscription and callback admission immediately. External callers share and wait
    on one completion boundary (monitor exit, registry retirement, and all admitted
    callbacks returned), whereas an initiator on the monitor/worker thread or holding the
    dispatch turn starts retirement and returns without deadlocking on its own stack.

## Platform backend contracts

### ALSA endpoint identity and channel admission

ALSA exposes only direct `hw:C,D` endpoints (rejecting resampling/converting plugins such as
`plughw`), maps `Signed24PackedLe` (`S24_3LE`), `Signed24In32Le` (`S24_LE`), and
`Signed32Le` (`S32_LE`) distinctly, and derives persistent topology IDs rather than trusting
display names or mutable card numbers:

- **PCI / PCIe and USB:** Derives `pci-<slot>` from live sysfs PCI hierarchy (rejecting
  conflicting `ID_PATH` or nested non-PCI roots). USB IDs verify the live port chain,
  root-hub host controller path, bound USB interface (when interface-bound), and any serial.
- **Platform audio:** Requires a direct `of:` or `acpi:` platform parent matching
  `platform-<parent sysname>` (bare `platform:` modaliases never inherit a PCI ancestor).
  Endpoints with missing, conflicting, unsupported, or duplicate scan IDs are omitted from
  discovery rather than given numeric fallbacks.
- **Monitor and handle verification:** Rescans once after arming the udev sound monitor
  (Asio readable wait; overflow triggers rescan; permanent monitor failure switches to an
  interruptible 2-second metadata-only poll). Each `open()` resolves the persistent ID to
  `hw:C,D` and re-verifies live resolution and handle identity before `snd_pcm_hw_params()`
  and again after mixer setup; mismatches report `OutputFailure`.
- **Mode and channel-map admission:** Fixes exact rate and channel count, evaluates ordered
  lossless encodings with confirmed significant bits `>= sourceFormat.precisionBits`
  (missing bit evidence keeps refusal `OutputFailure`; all confirmed insufficient yields
  `TrackRouteIncompatible`), applies one `snd_pcm_hw_params()`, and verifies readback.
  Offered and current channel maps are queried afterward without ever calling set-chmap:
  malformed current maps fail as `OutputFailure`, bare duplicate `SL,SR` matching the legacy
  Linux UAC1 15-slot kernel table are masked to `UNKNOWN` on ambiguous early surround slots,
  complete matching WAVE maps install a private MMAP frame permutation, partial maps require
  known roles to sit in unchanged canonical slots (`TrackRouteIncompatible` on
  contradiction), and zero-mask sources use unpermuted transport.
- **MMAP render recovery:** Recovers `-EPIPE` / `XRUN` via checked `snd_pcm_prepare` and
  `-ESTRPIPE` / `SUSPENDED` via resume-then-prepare; treats `DISCONNECTED` and post-render
  MMAP commit `-EAGAIN` / `-EINTR` as terminal `OutputFailure` without replaying or
  double-crediting consumed frames.

### ALSA mixer and software-volume fallback

ALSA verifies hardware control attachment on the open PCM's card and never writes shared
mixer volume or hardware mute switches during open, candidate rejection, mute, or close.

- Open reads existing hardware volume when a readable playback-volume element exists, or
  applies cached software gain when none exists (successful hardware writes never populate
  the software cache, preventing double attenuation on later reopen).
- Application mute always silences PCM via a single atomically published render-gain float
  updated before any hardware refresh; read-only hardware switches contribute only to graph
  effective mute, and `Muted` queries perform no native refresh.
- Refresh and explicit volume writes re-resolve the element by `(name, index)`. Refresh/read
  failure switches to unity software gain (reporting no write attempted on `setVolume`)
  without excluding the element across reopen. Immediately before a hardware setter, ALSA
  pre-records `(name, index)` under the mixer mutex: a failed setter permanently excludes
  that element for the `Backend` instance's lifetime, switches to unity software gain
  without rollback or re-attenuation, and leaves later `setVolume` calls controlling cached
  software gain.
- Normalized volume maps exact `0` and `1` endpoints, using dB scale unless the minimum is
  `SND_CTL_TLV_DB_GAIN_MUTE`, which falls back to raw integer scale.

### PipeWire

PipeWire shared mode offers the first lossless client encoding and exclusive mode offers the
full lossless set (`ConfirmedEndpoint` absent). Channel admission validates the negotiated
stream's readback `Format` param rather than the offer:

- **Two-channel exact set:** Offers the declared WAVE pair (or `FL/FR` for a zero source
  mask without mutating `clientFormat.speakerMask`). Any successful readback whose role set
  differs from that exact two-role offer (including `NA` or incomplete roles) is terminal
  `OutputFailure`; reversed pairs (such as `FR,FL`) install a private permutation.
- **Mono and multichannel:** Offers are unpositioned. `UNKNOWN`, `MONO`, and AUX leave WAVE
  identity unknown; SPA `NA` (silent) and CUSTOM roles are unsupported constraints.
  Identified sources require complete WAVE masks before open, observed WAVE roles to form a
  subset with no `NA`/CUSTOM (`TrackRouteIncompatible` on first-admission contradiction),
  and complete any partial subset via a deterministic lossless bijection without setting
  `isMapped`. Zero-mask non-stereo sources use identity transport and treat unsupported
  roles as uncertainty.
- **Mapping and post-admission stability:** `isMapped` is `true` only for complete,
  unambiguous WAVE observations (recomputed live from `PipeWireMonitor`'s Format cache).
  Render permutation is fixed at first admission; any post-admission Format change other
  than a same-geometry zero-mask non-stereo refresh — or any stream fault — revokes render
  admission and reports `OutputFailure` until a fresh `open()`.

### WASAPI

WASAPI shared mode offers the first lossless encoding (`ConfirmedEndpoint` absent; shared
engine mix format is observed separately for graph conversion analysis, with only
`IAudioClient::Initialize` `AUDCLNT_E_UNSUPPORTED_FORMAT` classified as
`TrackRouteIncompatible`). Local admission accepts zero or complete supported WAVE masks
(`TrackRouteIncompatible` otherwise): nonzero WAVE descriptors configure ascending speaker
bits directly (`isMapped = true` at the client software boundary), while zero-mask sources
keep legacy `FC` / `FL-FR` (1–2 ch) or direct-out zero masks (`> 2` ch) without claiming
mapping. `IMMNotificationClient` only signals the off-callback discovery monitor, which
wakes on a stop event during shutdown.

### Core Audio

Core Audio resolves persistent device UIDs on every open, probes the ordered lossless
encoding set on a playback-only AUHAL unit with exact input ASBD readback
(`ConfirmedEndpoint` absent; downstream AUHAL signal numerics and software linear gain
populate the graph), and provisions immutable pull buffers before render admission:

- **Bounded channel bridge:** Reads actual AU output layouts and channel maps (device
  preferred layout is an applicable-count fallback only; `Mono` never implies `FC`; all
  paths keep `isMapped = false`, attributing client-to-output conversion solely to the
  Sink). On equal-set role mismatch, Core Audio attempts one local AU map `SET` with
  mandatory matching readback (`TrackRouteIncompatible` on explicit capability refusal).
  Start/resume verify unchanged client storage and provisioned slots under target
  serialization then `CoreAudioRunControl`, queuing background downstream refreshes
  arbitrated by `CoreAudioControlMailbox`.
- **Silent tail drain and run-generation fence:** On `drained`, the render callback fills
  silence and schedules a control-worker stop after the presentation tail (device buffer +
  safety offset + device/stream/AU latency) before emitting one `handleDrainComplete()`.
  `CallbackFence` binds each admitted render cycle via lock-free compare-and-swap to an
  immutable run generation (`pause` preserves the generation; `stop` advances it). If native
  `AudioOutputUnitStop` fails, render admission stays closed and start/resume/flush are
  withheld until a distinct explicit stop request succeeds, emitting at most one error per
  run generation.
- **Target-callback ordering and teardown:** Non-render route/format callbacks share
  serialization with run controls and `close()`, must defer operations that wait on the
  provider's dispatch turn without waiting for them, and are guarded by runtime fatal
  diagnostics (`CallbackStackScope` on same-backend `open()`/`close()`, plus a render-domain
  marker rejecting `start`/`pause`/`resume`/`flush`/`stop` from PCM, underrun, position, or
  drain callbacks). Property writes coalesce into one pending control-worker graph
  publication; destruction closes the AU and listeners, revokes the target, cancels dispatch
  waits, and joins the control `std::jthread` (detaching only if destroyed on that worker
  itself).

## Shutdown

`Engine::shutdown()` transitions lifecycle under `controlMutex`, stops and joins the event
worker, calls `Backend::stop()` and `Backend::close()` to quiesce render before releasing
timeline nodes and `StreamingSource` decode workers, and enforces non-joinable worker and
empty event/realtime queues at destruction. `Player::shutdown()` (and destruction on its
executor) closes its shared callback gate, cancels preparation task handles, resets
subscriptions, completes `BackendProvider::shutdown()`, and shuts down `Engine`. WASAPI and
PipeWire pass stop tokens through monitor/refresh dispatch waits to cancel waiting
publishers without interrupting already-admitted observer callbacks; ALSA stops Asio and
wakes retry/poll waits, and Core Audio closes listener admission and wakes its discovery
monitor.

## Related documents

- [Playback](README.md)
- [Application commits](application-commit.md)
- [Succession cursor](cursor.md)
- [Decoding and PCM](decoding-and-pcm.md)
- [Quality and Soul](quality.md)
- [Runtime execution](../execution.md)
- [Failure and reporting](../failure-and-reporting.md)
