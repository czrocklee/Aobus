# Cover-art delivery

Cover-art delivery connects content-addressed library resource descriptors to verified encoded-byte reads, shared in-memory coalescing, and frontend image or system-media transforms without storing image payloads in LMDB or holding database transactions across filesystem I/O.
Persisted 36-byte `ResourceDescriptor` layout and `ResourceId` key probing belong to the [library database reference](../reference/library/storage/database.md); track cover lists and picture types belong to the [track model](../reference/library/model/track.md), and imported container pictures belong to the [audio file reference](../reference/media/audio-file.md).

## End-to-end pipeline and layer ownership

```text
embedded picture bytes or YAML descriptor
  -> Core ResourceStore: SHA-256 digest + byteLength -> library-local ResourceId
  -> Track cover entries: ordered (ResourceId, PictureType) -> primary ResourceId
  -> CoreRuntime ResourceByteReader (short ReadTransaction -> worker I/O)
       |-- Tier 1: digest-keyed disk cache (<cache>/cover)
       `-- Tier 2: carrier audio files from ResourceCarrierIndex
  -> AppRuntimeOwner ResourceByteMemoryCache (coalesced owned ResourceBytes)
       |-- GTK / WinUI / AppKit native image decoding
       |-- TUI block or Kitty PNG transform
       `-- MPRIS / SMTC / MediaPlayer system-media artwork

CLI resource export -> ResourceByteReader without the interactive byte ceiling
```

- **Core (`//core/library`):** `ResourceStore` (`core/library/include/ao/library/ResourceStore.h`) maps nonzero 32-bit `ResourceId` handles to `(Sha256Digest, byteLength)` descriptors. Rows are append-only so probe chains never break; the database stores no cover bytes, MIME type, or dimensions, and Aobus never modifies audio files ([Decision 0010](../decision/0010-never-write-to-audio-files.md)).
- **Runtime (`//app/runtime`):** `CoreRuntime` owns the verified two-tier `ResourceByteReader` (`app/runtime/src/resource/`), and `AppRuntimeOwner` exposes one callback-executor-confined `ResourceByteMemoryCache` (`app/runtime/include/ao/rt/resource/`) shared by all interactive consumers in that session. Composition roots supply the platform cache directory.
- **UIModel and frontends:** UIModel (`CoverArtPlaceholder.h`) owns placeholder style IDs, defaults, monogram normalization, and deterministic colors. Frontends and `ao::systemmedia` own image decoding, scaling, native caches, placeholder rendering, and generation fencing; derived disk files, pixbufs, native images, and terminal escapes are disposable caches, never library truth.

## Digest identity, byte length, and primary selection

- **Content identity:** A candidate payload satisfies a `ResourceDescriptor` if and only if its bytes hash to `descriptor.digest` under SHA-256. Equal content within one library resolves to the same `ResourceId`; `ResourceId` handles are local to one database, whereas SHA-256 digests are portable across libraries and YAML transfers.
- **Counted vs declared length:** Payloads exceeding `UINT32_MAX` fail creation or scan preparation with `ValueTooLarge` rather than truncating. A stored `byteLength` is descriptive metadata, never an admission gate: byte ceilings apply only to bytes actually read. A writer that hashed the payload (`ObservedResourceDescriptor`, including scan preparation before opening a write transaction) updates a disagreeing stored `byteLength`; an unverified YAML declaration only populates a missing row and never overwrites an existing descriptor.
- **Track references and primary cover:** Tracks store insertion-ordered, valid `(ResourceId, PictureType)` entries. Cover references are scan facts owned by the carrier file rather than curated metadata. `TrackView::covers().primary()` selects the first `FrontCover` entry, otherwise the first entry, otherwise `kInvalidResourceId`. Runtime track rows, detail snapshots, and playback snapshots carry only that primary `ResourceId`.

## Verified read-through cache and carrier extraction

`ResourceByteReader` serves both interactive delivery (`readInteractiveAsync`) and CLI export (`readForExportAsync`):

1. **Transaction-free I/O handoff:** Calls may start on any executor; valid IDs hop directly to a worker, open a brief `ReadTransaction` to copy the `ResourceDescriptor` and acquire the current revision's immutable `ResourceCarrierIndex` (`ResourceId -> sorted carrier URIs`, built lazily once per stale library revision), and close the transaction before touching the disk cache or media files.
2. **Tier 1 — Derived disk cache:** When the composition root supplies a non-empty cache root, `ResourceByteDiskCache` stores verified payloads under `<cache>/cover/` keyed by digest, shared across libraries on the host. Hits must hash to `descriptor.digest` (corrupt entries are unlinked and treated as misses) and throttle mtime LRU updates to once per 24 hours. Writes use owner-only visibility-only atomic replacement for payloads within `maximumEntryBytes` (32 MiB) and converge toward a 256 MiB budget once every 1/16th of the budget written. All cache I/O and pruning failures are silent; an empty cache root disables Tier 1, requiring carrier re-extraction on every memory-cache miss.
3. **Tier 2 — Carrier extraction:** On a disk-cache miss, the reader resolves each candidate `LibraryUri` under the music root, opens `media::file::File`, and hashes embedded pictures until one matches `descriptor.digest`. Missing, unreadable, or non-matching carriers advance to the next URI; `stopToken` is checked between candidates (`OperationCancelled`).
4. **Completion:** Verified bytes return as owned storage on the callback executor without emitting `LibraryJobs` task progress. Invalid IDs, absent descriptors, and exhausted walks return engaged `std::nullopt` without rewriting stored track references. CLI export distinguishes an absent descriptor row from unsatisfied carriers in a separate post-walk read transaction.

## Shared memory cache, coalescing, and limits

`ResourceByteMemoryCache` (`AppRuntime::resourceBytes()`) is confined to the bound runtime's callback executor and retains up to 128 entries and 128 MiB of aggregate `ResourceBytes` (evicting LRU until both bounds hold; single payloads larger than the aggregate budget are delivered without caching). `ResourceBytes` shares immutable backing storage that remains valid after cache eviction or destruction.

- **Synchronous hit contract:** Invalid IDs return an empty `Request` without invoking `onReady`. Cache hits invoke `onReady` synchronously before `request()` returns; callers must update their active identity or generation state before calling `request()`.
- **Coalesced misses and cancellation:** Concurrent misses for the same `ResourceId` share one upstream read through `ao::async::RequestCoalescer` (`core/async/include/ao/async/RequestCoalescer.h`). Resetting a returned `Request` cancels only that waiter's callback interest without aborting shared work or cache population. Completion tokens bind to the exact flight instance, so late completions after `clear()` or teardown cannot retire a replacement flight for the same key.
- **Error and teardown discipline:** Reader `nullopt` or `Error` completes the flight with uncached empty bytes so later requests can retry; unexpected reader exceptions log one warning per flight and likewise deliver uncached empty bytes. Stopped-token cancellation (`OperationCancelled` or `boost::asio::error::operation_aborted`) leaves the flight silent for teardown; `std::bad_alloc` is fatal. If a waiter callback throws on an async miss, remaining active waiters still run before the first exception rethrows to the runtime fatal boundary. Destruction cancels the cache's `LifetimeScope` and clears retained bytes before releasing the reader callable.

| Boundary                                                   | Limit                            | Outcome when exceeded                                                     |
| ---------------------------------------------------------- | -------------------------------- | ------------------------------------------------------------------------- |
| Interactive resource read (GTK, WinUI, AppKit, TUI, MPRIS) | 32 MiB                           | `Error::Code::ValueTooLarge` → empty image/URL/artwork; never disk-cached |
| CLI resource export (`lib resource export`)                | Unbounded                        | Exported verbatim                                                         |
| `ResourceByteMemoryCache` retention                        | 128 entries and 128 MiB          | LRU eviction (oversized single item delivered uncached)                   |
| GTK or TUI source width / height / pixel count             | 8,192 px per axis; 32,000,000 px | Decode rejected → no image                                                |
| TUI Kitty encoded PNG                                      | 8 MiB                            | Transform rejected → no image                                             |

## Placeholders and frontend transform generations

UIModel defines five placeholder styles (`monogram`, `note`, `vinyl`, `equalizer`, `soul` using shared SVGs under `asset/ui/no-cover/` and `asset/brand/SoulMark.svg`) with slot defaults `monogram` (group headings), `vinyl` (inspector/detail), and `equalizer` (Now Playing). Monogram normalization extracts one uppercase scalar from primary text (two from explicit overrides, final two digits for numeric group headings, `?` on empty/missing text) while deriving the deterministic foreground color from the full heading/identity string.

In GTK and WinUI cover slots, an invalid `ResourceId` renders the slot's no-cover placeholder without starting a byte read, whereas a valid `ResourceId` suppresses that placeholder immediately — including while delivery is pending or after missing/corrupt decode — so a stored cover reference never masquerades as "no cover." Album group headings may carry a valid primary `ResourceId`; non-album group types carry `kInvalidResourceId` and render the group placeholder. Live Now Playing cover updates arrive through [playback application commits](playback/application-commit.md).

- **GTK:** `ResourceImageLoader` and `ImageCache` maintain separate LRU entries and coalesced flights for full-size `ResourceId` decodes and `(ResourceId, physicalSize)` thumbnails (`physicalSize = max(1, logicalSize * scale)`, rejecting cached pixbufs whose largest dimension is smaller). `ResourceImageController` cancels its prior interest on every load or clear. Now Playing holds a restored track only while deferred-resume Idle retains it (`Stop` clears it), exposes `jumpToAlbum` regardless of image decode state, and gates `playback.image` tooltip reveal on current decoded-image availability ([shell](shell.md)).
  **Known limitation:** GTK worker decode and MPRIS URL export catch `Glib::Error` to degrade to empty output, whereas other unexpected exceptions reach the runtime fatal boundary instead of allowing flight retry.
- **WinUI:** Group headings, Inspector, Now Playing, and SMTC share the session's `ResourceByteMemoryCache`, and `MainWindow` destroys all presenters before releasing the session runtime. `CoverArtPresenter` copies verified bytes into native memory on a worker, wraps them via [`MemoryRandomAccessStream`](../../frontend/windows-winui/src/MemoryRandomAccessStream.cpp) on the callback executor, decodes through XAML (`hresult_error` logs and keeps both image and placeholder hidden), and fences stale results via generation and task lifetime.
- **AppKit and MediaPlayer:** `LibrarySession` holds independent selected-track and playing-track interests, clearing prior `ResourceBytes` before requesting a replacement ID for main-thread `NSImage` decode (`AobusArtworkView` draws its own native system-note fallback whenever image-less). `MediaPlayerAdapter` holds a separate cache interest, publishes Now Playing metadata and copied `MPMediaItemArtwork` inside synchronous cache-hit callbacks without outer duplicate publication, and preserves the transport clock anchor.
- **TUI:** Active artwork display waits through a 100 ms cancellable selection-settle window (skipped entirely when terminal height omits the artwork pane) so rapid cursor movement costs at most one read and transform. Startup cell aspect ratio (`0.20..2.00`, fallback `0.60`) fixes a session-constant 12-row square slot width clamped to `12..32` columns (`20` fallback). Block previews use upper and lower color samples per cell. In [monochrome mode](frontend/tui.md#shell-state-live-preferences-and-terminal-title), half blocks preserve sharp differences between those samples. Otherwise, character density follows average brightness. A cell stays blank only if neither sample is brighter than the background used to composite transparent pixels. Kitty uses PNG (grayscale with alpha in monochrome mode) and paints image ID `1` into the reflected layout box, bracketing delete+draw replacements in mode `2026` synchronized updates. A matching `(resourceId, box)` suppresses retransmission only within the same alternate screen. After `Ctrl+Z` and `fg`, the TUI repaints from the cached PNG without decoding it again. Pending or unavailable covers render TUI's compact absence line.
- **Linux MPRIS:** `MprisArtUrlCache` (`app/systemmedia/src/linux/`) exports verified bytes off the owner executor to local `file://` URIs and publishes `mpris:artUrl` only if the completed `ResourceId` is still current ([Linux MPRIS](frontend/mpris.md), [MPRIS reference](../reference/linux/mpris.md#metadata-and-cover-art-export)).

## Related documents

- [System overview](overview.md)
- [Library database](../reference/library/storage/database.md)
- [Track model](../reference/library/model/track.md)
- [Supported audio files](../reference/media/audio-file.md)
- [Media reading](media-reading.md)
- [Library scan and identity](library/scan-and-identity.md)
- [Shell](shell.md)
- [Linux MPRIS](frontend/mpris.md)
- [Decision 0010: never write to audio files](../decision/0010-never-write-to-audio-files.md)
