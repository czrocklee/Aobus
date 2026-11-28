---
id: resource.cover-art-delivery
---

# Cover-art resource delivery

## Scope

This specification defines current behavior for describing cover content by digest, attaching ordered cover references, selecting a primary cover, reading verified bytes through runtime from a derived cache or a carrier media file, and delivering cover art through GTK, WinUI, AppKit, TUI, MPRIS, and CLI.
The [resource descriptor reference](../../reference/resource/blob.md) owns exact ids, descriptor fields, and store operations, while the [track model](../../reference/library/model/track.md) owns the exact cover and picture-type surface.

## Code boundary

This contract spans the **Core libraries**, **application runtime**, **UIModel**, and **frontend** layers from the [system architecture](../overview.md), under the [resource delivery architecture](README.md).
Core owns descriptors and track references, runtime owns the source walk, encoded-byte delivery, and identity propagation, UIModel owns placeholder and stale-selection policy, and each frontend owns its transform and presentation resources.

## Terminology

- **Resource**: cover content identified by its SHA-256 digest, named inside one library by a nonzero `ResourceId` derived from that digest.
- **Descriptor**: the persisted row for a resource: its 32-byte digest and the 32-bit byte length of the content it names. The library stores no cover bytes.
- **Carrier**: an audio file a track references, whose embedded pictures may hold a resource's content.
- **Derived cover cache**: a digest-keyed directory of verified cover payloads outside the library, shared by every library on the machine.
- **Cover entry**: one ordered `(ResourceId, PictureType)` track value.
- **Primary cover**: the first front cover, otherwise the first entry.
- **Full-size GTK image**: a pixbuf decoded without thumbnail-size downscaling before `ImageWidget` rendering.
- **Thumbnail key**: a resource id plus requested physical pixel size.
- **Shared no-cover placeholder**: a UIModel-style presentation shown by a visible GTK or WinUI cover slot whose resource id is invalid. AppKit's native system-note fallback and the TUI's compact absence line are separate frontend degradation presentations.
- **Derived external artifact**: a cover cache entry, a pixbuf, or a transformed PNG that is not library truth.

## Invariants

- Content is accepted as a resource if and only if it hashes to that resource's digest, whatever source produced it.
- Equal content described in one library returns the same existing id, because the id is derived from the digest.
- A descriptor's digest never changes once written, and no single descriptor row is ever deleted.
- A stored `byteLength` is a fact about content, never an admission rule: it never decides whether content is read.
- Cover entries preserve insertion order and contain no invalid id.
- A track's cover references are a scan fact: the file the track names is the authority on which covers it has.
- No read transaction is held across a cover-cache lookup or a carrier-file open.
- Runtime byte results own their storage after the scoped read transaction ends.
- A projection or playback update changes the exposed resource id before its observers render the new image.
- A delivery cache result is valid only for the resource id and transform dimensions represented by its key.
- Missing, undecodable, stale, or cancelled valid-resource delivery produces no decoded cover image/URL rather than displaying bytes for another id.
- A shared no-cover placeholder never acts as a stored resource, decoded cover result, MPRIS URL, SMTC artwork payload, or MediaPlayer artwork payload.
- In GTK and WinUI cover slots, a valid resource id takes precedence over the shared no-cover placeholder, including while its bytes are pending or after delivery or decode failure. AppKit may draw its independent native fallback and the TUI may render its compact absence line while no decoded or transformed artwork is available.

## State model

The Core store maps nonzero resource ids to 36-byte descriptors.
A track stores zero or more ordered references.
Runtime rows, detail snapshots, and now-playing state hold one primary id or the invalid sentinel.

Runtime holds one immutable `ResourceId`-to-carrier-URI snapshot per library revision, built lazily on the first cover request and republished when the revision moves.
A read already holding a snapshot finishes against it.
The derived cover cache lives under the composition root's application cache directory, in a `cover` subdirectory whose entries are named by digest; it is shared across libraries, converged toward a 256 MiB budget, and evicted least-recently-used.
A composition root that supplies no cache directory leaves the cache inert, and every cover is then re-extracted on each in-process byte-cache miss; content whose carrier files have all gone is then not deliverable at all, because the cache is the only tier that could still hold it.

GTK maintains an LRU pixbuf cache with distinct full-size and physical-thumbnail keys plus one coalesced flight per key.
A `ResourceImageController` maintains one optional active image interest, while `CoverArtView` distinguishes empty, no-cover placeholder, and decoded-image presentation and delegates decoded-image rendering to `ImageWidget`.

Within one library runtime, interactive frontends and system-media adapters share a read-through memory cache bounded to 128 entries and 128 MiB of aggregate encoded bytes.
Each delivered `ResourceBytes` value owns immutable shared storage and remains valid after cache eviction or destruction.

TUI retains one cancellable selection-settle task, one selected-resource byte interest and transform task, transformed cover data for that id, and separate Kitty paint state for image id `1` and the last terminal box.
MPRIS retains process-local id-to-file/URL/byte-size entries and one current-resource request in each frontend bridge.

## Commands and transitions

### Create and select

Resource creation hashes content with SHA-256, derives the initial key from the first four digest bytes read big-endian, normalizes an initial zero key to `1`, and probes the complete nonzero 32-bit key space.
An empty slot creates the row; an equal digest reuses the row; a different digest advances the key with wrap from maximum to `1`.
A writer that hashed the content corrects a stored `byteLength` that disagrees with what it counted; a length merely declared by a document only fills a row that does not exist yet.

Track preparation creates or reuses every cover resource in the same library mutation that writes the track reference, from bytes it hashes, an observed descriptor whose bytes were already hashed and counted, or a descriptor a document declared.
Scan preparation converts embedded picture bytes into observed descriptors before opening its write transaction, so neither the payload nor its SHA-256 work extends writer ownership.
`primary()` returns the first entry whose type is `FrontCover`, otherwise the first entry, otherwise absence.

### Runtime read and propagation

The source-private `ResourceByteReader` owned by `CoreRuntime` is the only runtime whole-payload reader, for interactive consumers and export alike.
Its entry may begin on any executor; a valid request goes directly to a worker, resolves the descriptor and the carrier snapshot under a short read transaction, closes that transaction, and then walks two tiers: the derived cover cache first, then each carrier URI the snapshot names, in a stable order.
A cache entry is served only when its content hashes to the digest; an entry that fails verification is discarded rather than served.
A carrier is opened, its embedded pictures are hashed, and the first picture matching the digest answers; a carrier that cannot be read or carries no match advances to the next candidate.
Content read from a carrier is installed through visibility-only atomic publication when the cache is enabled and the content is within the cache's per-entry maximum; the derived entry is owner-only and pays no durability barrier.
The result is returned as owned bytes on the callback executor, and the read publishes no library task progress or maintenance state.

Its interactive entry applies the 32 MiB encoded-byte limit below; its export entry applies none.
An invalid id, an absent descriptor, or a walk that no source could satisfy returns an engaged result containing `nullopt`; bytes above the caller's ceiling return `ValueTooLarge`; cancellation throws `OperationCancelled` and stops the walk between candidates.
A stale reference that no source can satisfy is never rewritten by a read.

`ResourceByteMemoryCache` is constructed with one asynchronous reader and one callback runtime for its whole life.
`AppRuntimeOwner` owns one cache value and binds its miss path to the private interactive reader in the owned `CoreRuntime`; the same `(async::Runtime&, ReadBytes)` constructor accepts a controlled reader in focused tests.
Interactive consumers borrow that value through `AppRuntime::resourceBytes()`.
An invalid id rejects a request without invoking its callback.
On a cache miss, equal ids share one source read and each active interest receives completion on the constructor-selected callback executor.
On a cache hit, `request()` invokes the callback synchronously before returning and returns an empty request registration.
A successful read inserts its immutable bytes into the cache after evicting least-recently-used entries until both limits hold.
An individual value larger than the configured aggregate budget is delivered but not cached.
A consumer must therefore establish replacement or generation state before calling `request()`.

Track rows, list projections, detail projections, and playback state publish the selected primary id.
They do not decode or cache bytes.

### Placeholder presentation

UIModel defines five stable placeholder style ids: `monogram`, `note`, `vinyl`, `equalizer`, and `soul`.
It owns style parsing, slot defaults, identity selection, normalized monogram text and size class, and a deterministic low-saturation monogram foreground color derived from the selected identity.
Primary-text fallback retains at most one valid UTF-8 scalar, while an explicit semantic override retains at most two.
Normalization skips leading ASCII whitespace, stops at later ASCII whitespace, uppercases ASCII letters, truncates excess scalars, and produces `?` for empty or malformed input.
A one-scalar result uses the regular size class and a two-scalar result uses the compact size class.
A group heading uses its required nonempty presented primary slot as identity, uses the final two digits of a numeric primary heading as its monogram, and uses `?` for a typed missing primary value.
Its color remains derived from the complete selected heading text rather than the shortened monogram.
Toolkit renderers map the shared size class through their own font metrics and own text, SVG loading, sizing, clipping, opacity, and theme-color adaptation.
Every placeholder renders foreground-only content over a transparent surface; it does not paint a tile or rounded background.
The vinyl disc is an opaque flat-color surface with transparent space outside its circumference and in its small spindle aperture.
Its diameter occupies approximately 90% of the cover surface.
A clipped diagonal sheen affects the disc outside the center label.
One outer ring uses the current frontend theme accent at low opacity rather than the identity-derived monogram color; no concentric groove pattern is rendered.
Each toolkit draws a low-saturation center label by mixing that theme accent with a dark neutral and preserves the transparent spindle aperture.
The center label remains unprinted and its diameter is one third of the cover surface.
The equalizer uses five solid rounded bars over approximately 72 percent of the cover width and 75 percent of its height, with a shared low-saturation cyan-to-indigo gradient and no additional toolkit margin.

The slot defaults are:

| Slot                      | Default     |
| ------------------------- | ----------- |
| Group heading             | `monogram`  |
| Inspector or track detail | `vinyl`     |
| Now Playing               | `equalizer` |

GTK exposes those choices through `track.table.groupCoverPlaceholderStyle`, `track.coverArt.placeholderStyle`, and `playback.image.placeholderStyle`.
Unknown values fall back to the slot default and produce a diagnostic.
WinUI shell presets can set the Inspector's `track.coverArt.placeholderStyle`. Group headings and Now Playing use their slot defaults. WinUI neither offers nor saves a user preference for these styles.

The shared SVG assets for `note`, `vinyl`, and `equalizer` live under `asset/ui/no-cover/`; `soul` reuses the authoritative brand mark under `asset/brand/`.
GTK packages them as GResources and WinUI packages them as application content; both packages include the brand license alongside the Soul mark.
`monogram`, the theme-colored vinyl outer ring, and the center label are generated by each toolkit and have no image asset.

### Current playback artwork

The playback snapshot publishes the current track's live primary cover alongside its title, artist, and album. Now Playing in GTK, WinUI, AppKit, and system-media adapters receives committed cover changes and track deletion through the playback subscription. TUI Detail follows the focused row instead. [Playback application commits](../playback/application-commit.md#live-now-playing-metadata) owns metadata refresh and missing-track fallback.

### GTK full-size image

GTK Now Playing takes the track and primary cover from the playback snapshot and derives its placeholder identity from that metadata, without a separate library subscription or track read. During Idle it shows a track only when held for deferred resume, even if succession has been cleared. Stop clears the track, cover, and placeholder identity.

The cover slot's configured **Jump to Album** (`jumpToAlbum`) action reveals the playback track in the All Tracks album presentation, not the row being browsed. The button's accessible name is “Show current album”. The action works without a decoded cover and does not start playback. With no playback track, it does nothing.

Loading an invalid id cancels the active interest and displays the configured no-cover placeholder.
A full-size cache hit is applied directly.
On a miss, the controller clears stale imagery and requests the shared loader.
The loader requests shared `ResourceBytes`, checks source dimensions, decodes through Gdk on a worker, inserts a successful current result under the full-size key, and completes on the GTK callback executor.
Absence, an over-budget source, or decode failure leaves the widget empty.
The controller reports decoded-image availability after cache lookup and every current asynchronous completion.
The persistent Now Playing slot remains visible unless hidden by the layout: an invalid cover id shows its placeholder, while a valid id whose image is pending or unavailable leaves the slot empty. The tooltip-surface `playback.image` stays hidden in either case.
Only a decoded image for the current cover makes the tooltip eligible for the [shell's delayed reveal](../shell/layout-lifecycle.md#expand-and-build). If the decoded image disappears, the shell cancels a pending reveal or closes the tooltip. If an image arrives beneath a stationary pointer, the tooltip stays closed until the pointer leaves and re-enters.

`ImageWidget` fits and rerenders the source for logical allocation and display scale.
During allocation churn it may show a cheaper interim resample and schedules a high-quality render after the settle interval.

### GTK thumbnail

The requested physical size is at least `1` and is derived from logical size times current display scale.
Cache lookup rejects a pixbuf whose largest decoded dimension is below that size.

On a miss, an equal in-flight `(id, physical size)` request is shared.
The shared image loader requests bytes through `ResourceByteMemoryCache` and asks Gdk to decode at scale on a worker; callback-executor completion inserts a valid pixbuf into the image cache before notifying active interests.
Resetting one request deactivates only its callback interest.
Completion erases the flight before ordered callback fanout, so a callback may request the same key as new work.
The same platform-neutral coalescer contract is used by the runtime memory cache and MPRIS file-URL export.
Each transform flight retains its exact upstream byte-request registration until completion or clear; a stale token rejects and releases a dependency instead of attaching it to a replacement flight.

The widget controller cancels its old interest on every full-size or thumbnail load and clear, clears a recycled image on miss, and accepts completion only through its current interest.

### WinUI

WinUI hides artwork and its placeholder when a group or Inspector slot has no entity. Now Playing follows the playback snapshot, including a track held after restore; with no track, it shows `equalizer`. An invalid resource id shows the slot's [no-cover placeholder](#placeholder-presentation). A valid id hides the placeholder before the cache lookup or asynchronous read.
The session's `ResourceByteMemoryCache` coalesces equal resource requests and shares retained encoded bytes among group-heading, Inspector, Now Playing, and SMTC presenters; the window destroys every presenter before releasing the session runtime that owns the cache.
A current cached or loaded payload is copied into owning native memory on a worker; the callback executor wraps that memory as a random-access stream and replaces the image through the native XAML decoder without another application payload copy.
Absent, over-budget, or undecodable valid resources leave both the decoded image and placeholder hidden.
Selection replacement, reset, and teardown reject stale completion through generation and task lifetime.
SMTC keeps its own active request interest and current resource id while consuming the same runtime-cached bytes; it does not introduce another byte cache or read workflow.

### AppKit and MediaPlayer

`LibrarySession` keeps separate request interests and identities for the selected-track and playing-track covers.
Replacing either identity cancels its prior interest and clears the corresponding `ResourceBytes` before requesting the new id from the session's shared runtime cache.
Current completion publishes owned encoded bytes in the native presentation snapshot; `AobusTrackInspector` and `AobusPlaybackBar` decode them into `NSImage` on the main thread.
Their `AobusArtworkView` draws its independent system-note fallback whenever no native image is available, including pending or failed valid-resource delivery; this is not one of the UIModel placeholder styles.

The session-owned `MediaPlayerAdapter` has an independent artwork interest over the same encoded-byte cache.
It records the replacement id and clears old artwork before requesting, then accepts completion only while it is not retired and the id is still current.
A synchronous cache hit publishes the updated Now Playing metadata and artwork inside the callback, so the outer snapshot path does not publish a duplicate update.
`MPMediaItemArtwork` retains an image copy in its request handler rather than borrowing the adapter or session.
Artwork completion preserves the existing transport clock anchor.

### TUI

When the selected primary id changes and cover display is active, TUI clears its prior transform and opens a cancellable 100-millisecond selection-settle window; the shared byte request starts only when that window elapses while the same id is still selected.
A frame that will not show artwork starts no window at all, so a detail pane whose terminal is too short for both artwork and metadata costs no read or transform.
Block mode decodes `ResourceBytes::view()` on a worker, center-crops to a square, scales to two samples per terminal row, composites alpha over the fixed background, and renders upper-half blocks after a cancellation-checked callback-executor hop.

Kitty mode decodes the same supported raster set on a worker, center-crops and scales it, encodes bounded square PNG output, base64-chunks it into Kitty transmission escapes, and paints fixed image id `1` into the current cover box after the same current-task hop.
Both modes claim the same terminal cells and render the artwork alone, without a title, separator, or border of its own inside the detail frame.
The slot is twelve rows tall, and its column count is the width that makes those rows square on the terminal the session started on: the cell aspect ratio is measured once at startup, ratios outside `0.20` to `2.00` are rejected in favor of `0.60`, and the resulting column count is clamped to `12` through `32`, giving `20` columns on a terminal that reports nothing.
That one column count is what the block transform decodes against, what the Kitty reservation holds open, and what the detail pane reserves its width for, so the three cannot disagree; it is fixed for the session, so a font-size change does not resize an already-decoded transform.
The detail frame clears its reflected cover box before every conditional artwork slot, so a frame reserving no cells leaves an invalid box; moving, hiding, replacing, or exiting deletes the previously visible Kitty image as required by paint state.
Kitty geometry comes from the reflected box rather than the requested slot, so a pane that clamped the reservation still paints the image into the cells it actually holds.
An image whose resource id and box both match what paint state already placed emits nothing, so a redrawn frame does not retransmit it.
A replacement writes its delete and its draw together, bracketed by synchronized update mode `2026`, so a terminal honoring that mode renders the pair as one frame rather than the moment that holds neither; a terminal ignoring the mode receives the same two escapes back to back.

A burst of selection changes replaces the settle window each time, so the burst costs one read and one transform for the resource still selected, not one per step.
The settle window decides only whether a read is worth starting; the current-resource fence, not the delay, is what prevents a stale transform from publishing.

### MPRIS and CLI

MPRIS invalid or absent resources produce no art URL.
The shared Linux cache writes under `aobus/mpris-art-v2`, asynchronously reading the resource and publishing original bytes through owner-only, same-directory atomic replacement.
It sniffs PNG, JPEG, GIF, and WebP signatures, otherwise uses `.img`, and names each file `<full-sha256><extension>` without durability barriers. The name is independent of `ResourceId`: equal bytes converge and different bytes remain separate, with no ResourceId sibling purge.
A process-memoized path is reused after worker validation confirms only that it remains a regular file with the recorded byte size. It is not read back for another hash; failed validation causes re-export from runtime bytes.
The URL returns on the owning frontend callback executor. Metadata for a new now-playing resource is first published without `mpris:artUrl`; URL completion causes replacement metadata only if that resource is still current.
The runtime cover cache's 256 MiB budget does not bound these separate delivery files; [MPRIS artwork retention](../frontend/mpris.md#artwork-delivery) owns their cleanup behavior.

CLI list reports each descriptor's id and described length, and export reads through the same verified path with no ceiling, writing the content or reporting absence and exiting nonzero.
Absence is reported as a row that does not exist or as a row no source could reproduce; the distinction is read after the walk, in its own transaction.

## Failure and cancellation

Resource create returns storage errors or `ResourceExhausted` after a complete probe without a free slot or an equal digest, and `ValueTooLarge` for content longer than `UINT32_MAX`.
The scan checks that limit while producing observed descriptors; an oversized embedded picture fails complete scan preparation before a writer is acquired.
Core read absence is not an error; operational storage faults follow the LMDB contract.

A cover cache that cannot be created, written, enumerated, or pruned fails no request: the caller already holds verified content, so the only consequence is a later cold miss and a budget that may stay exceeded until a pass succeeds.
Deleting the cache directory changes no library fact, and can change only what is displayed when every carrier for a digest is already gone.

GTK decode catches `Glib::Error` and publishes an empty result.
WinUI native decode catches `hresult_error`, logs the adapter diagnostic, and retains the empty valid-resource state.
The GTK and MPRIS shared-loading contract calls for reporting unexpected non-cancellation failures once, completing the flight with the owner's empty result, and allowing retry.
**Known limitation:** GTK decode and MPRIS URL creation recover only from `Glib::Error`; other unexpected exceptions from those workflows reach the runtime's fatal boundary instead of permitting retry.

GTK image-loader, MPRIS cache, and runtime byte-cache destruction cancel their lifetime scopes before clearing shared request flights.
The runtime byte cache also clears retained bytes before releasing its share of the reader callable; it borrows the callback runtime.
TUI destruction cancels its settle and transform tasks and its byte interest.
Every owner access follows a cancellation-checked callback-executor transition.
Individual GTK, runtime resource-byte, and MPRIS interests may be cancelled without discarding successful shared cache work.
Lifetime cancellation may skip flight completion because the owner clears the coalescer during teardown.
A completion token names the exact flight that started the work, so a late completion after clear cannot retire or notify a same-key replacement flight.
Resource or now-playing replacement rejects stale completion through the current request interest, task, or callback-scope identity.

The runtime byte cache completes the flight with uncached empty bytes on reader absence or a returned error, so the same key can be retried.
It does the same after issuing one warning per flight for an exception from invoking or awaiting the reader, regardless of the number of waiters.
The [byte reader](../../../app/include/ao/rt/resource/ResourceByteMemoryCache.h) reserves cancellation for a stopped token: the cache leaves a cancelled flight for teardown without notifying waiters or issuing that warning. This also applies to Boost.Asio `operation_aborted`.
`std::bad_alloc` reaches the runtime's fatal boundary without issuing the warning or notifying waiters.
The reader's recovery does not cover the callback-executor hop, cache mutation, or waiter callbacks. On an asynchronous miss, if a waiter throws, the coalescer continues notifying the other active waiters and then rethrows the first exception. The runtime task boundary consumes cancellation and treats any other escape as fatal. On a cache hit, the callback runs synchronously and any exception it throws propagates to the requesting caller.
Decode or file-export failure degrades to no image/URL and logs where the adapter owns diagnostics.

### Interactive limits

| Boundary                                                  |                             Limit | Result when exceeded                                     |
| --------------------------------------------------------- | --------------------------------: | -------------------------------------------------------- |
| Resource bytes read for GTK, WinUI, AppKit, TUI, or MPRIS |                            32 MiB | `ValueTooLarge`, adapted to no decoded image/URL/artwork |
| Runtime encoded-byte memory cache                         | 128 entries and 128 MiB aggregate | least-recently-used entries are evicted                  |
| GTK or TUI source width or height                         |                       8192 pixels | no image                                                 |
| GTK or TUI decoded source pixels                          |                        32,000,000 | no image                                                 |
| TUI generated Kitty PNG retained bytes                    |                             8 MiB | no image                                                 |

Limits are inclusive, and a ceiling applies to bytes actually read rather than to a descriptor's declared length.
CLI raw resource export is not constrained by these interactive limits.
Content above the interactive ceiling is never installed in the cover cache, whichever caller read it.

## Persistence and versioning

Resource descriptors are durable library records with no header, MIME field, or payload.
Track cover entries persist the id and numeric picture type.
Cover cache entries, GTK pixbufs, runtime encoded-byte entries, TUI transforms, and MPRIS files are derived process/cache artifacts and can be discarded.
Placeholder SVGs and generated presentations are application UI and are never persisted in a music library.

Aobus never writes to an audio file, which is what makes a carrier a stable source; see [decision 0010](../../decision/0010-never-write-to-audio-files.md).

Changing `ResourceId` width, invalid sentinel, digest algorithm, id derivation, probe meaning, track reference layout, or picture-type values requires a library format compatibility change.
Frontend cache-key and transform changes require no library migration because derived artifacts are regenerable.

## Frontend observations

GTK and WinUI display a cover slot for every grouped track section.
Album groups may display their valid primary cover; other group types carry no representative resource and therefore display the group-heading placeholder.
AppKit publishes selected and playing encoded bytes only for the current identities; its native views and MediaPlayer adapter decode independently. Absent or stale results publish no decoded cover or MediaPlayer artwork, while an image-less native `AobusArtworkView` draws its own system-note fallback.
TUI shows its compact absence line while delivery is pending and when the resource is absent, over-budget, or undecodable; this line is not a shared graphical no-cover placeholder and does not reserve an artwork panel.
MPRIS omits `mpris:artUrl` while file export is pending and when no valid file URL can be produced.

These degradation states do not remove or rewrite a track's cover reference.

## Implementation map

- [`Sha256.cpp`](../../../lib/utility/Sha256.cpp) implements hashing. [`ResourceLayout.h`](../../../include/ao/library/ResourceLayout.h) defines the descriptor layout and initial id derivation; [`ResourceLayout.cpp`](../../../lib/library/ResourceLayout.cpp) parses stored descriptor bytes.
- [`ResourceStore.cpp`](../../../lib/library/ResourceStore.cpp) hashes bytes on direct creation and probes for an id to create or reuse a descriptor row.
- [`TrackPreparation.cpp`](../../../lib/library/TrackPreparation.cpp) hashes raw track cover bytes during capture and resolves cover descriptors to Resource ids during ordered preparation. [`TrackBuilder.cpp`](../../../lib/library/TrackBuilder.cpp) collects cover entries and serializes their resolved references; [`TrackView.cpp`](../../../lib/library/TrackView.cpp) selects the primary cover.
- [`LibrarySnapshot.cpp`](../../../app/runtime/library/LibrarySnapshot.cpp) owns synchronous cover identity reads; [`ResourceByteReader.cpp`](../../../app/runtime/resource/ResourceByteReader.cpp) owns the asynchronous entry points, verified two-tier read, and carrier-index slot.
- [`ResourceCarrierIndex.cpp`](../../../app/runtime/resource/ResourceCarrierIndex.cpp) owns the reverse index, and [`ResourceByteDiskCache.cpp`](../../../app/runtime/resource/ResourceByteDiskCache.cpp) owns the derived cover cache.
- [`ResourceByteMemoryCache`](../../../app/include/ao/rt/resource/ResourceByteMemoryCache.h) and [`ResourceBytes`](../../../app/include/ao/rt/resource/ResourceBytes.h) own `AppRuntime`-scoped encoded-byte coalescing, retention, and shared ownership.
- [`RequestCoalescer`](../../../include/ao/async/RequestCoalescer.h) owns equal-key flight sharing, independently cancellable interests, retained upstream dependencies, and exact-flight completion fencing.
- [`CoverArtPlaceholder.h`](../../../app/include/ao/uimodel/presentation/CoverArtPlaceholder.h) owns platform-neutral placeholder policy.
- GTK image delivery lives under [`app/linux-gtk/image/`](../../../app/linux-gtk/image), including [`CoverArtView`](../../../app/linux-gtk/image/CoverArtView.h).
- Shared graphical assets live under [`asset/ui/no-cover/`](../../../asset/ui/no-cover); [`SoulMark.svg`](../../../asset/brand/SoulMark.svg) remains the brand authority.
- [`CoverArtPresenter`](../../../app/windows-winui/image/CoverArtPresenter.h) owns WinUI worker byte preparation and presentation; the shared [`MemoryRandomAccessStream`](../../../app/windows/include/ao/winui/MemoryRandomAccessStream.h) adapter owns native stream wrapping.
- [`LibrarySession.cpp`](../../../app/macos-appkit/LibrarySession.cpp) owns AppKit selected/playing byte interests; [`ArtworkView.mm`](../../../app/macos-appkit/ArtworkView.mm), [`PlaybackBar.mm`](../../../app/macos-appkit/PlaybackBar.mm), and [`TrackInspector.mm`](../../../app/macos-appkit/TrackInspector.mm) own native fallback and view decoding, while [`MediaPlayerAdapter.mm`](../../../app/macos-appkit/MediaPlayerAdapter.mm) owns system Now Playing artwork.
- [`CoverArtLoader.cpp`](../../../app/tui/CoverArtLoader.cpp), [`CoverArt.cpp`](../../../app/tui/CoverArt.cpp), and [`app/tui/App.cpp`](../../../app/tui/App.cpp) own TUI delivery, transform, and paint state.
- [`MprisArtUrlCache.cpp`](../../../app/systemmedia/linux/MprisArtUrlCache.cpp) owns shared Linux file-URL artifacts.
- [`LibCommand.cpp`](../../../app/cli/LibCommand.cpp) owns CLI export.

## Test map

- [`Sha256Test.cpp`](../../../test/utility/Sha256Test.cpp) and [`ResourceLayoutTest.cpp`](../../../test/library/ResourceLayoutTest.cpp) protect published digest vectors, descriptor bytes, and id derivation.
- [`ResourceStoreTest.cpp`](../../../test/library/ResourceStoreTest.cpp) covers counted and declared descriptors, a fixed colliding pair, and wraparound past the reserved zero id. [`TrackBuilderCoverArtTest.cpp`](../../../test/library/TrackBuilderCoverArtTest.cpp) covers cover references in Track preparation.
- [`TrackBuilderSnapshotTest.cpp`](../../../test/runtime/library/TrackBuilderSnapshotTest.cpp) protects scan-time conversion from borrowed picture bytes to observed descriptors.
- [`ResourceByteReadTest.cpp`](../../../test/runtime/resource/ResourceByteReadTest.cpp) protects the walk, carrier fallback, cancellation, and a restored library serving a cover with no rescan; [`ResourceByteReaderTest.cpp`](../../../test/runtime/resource/ResourceByteReaderTest.cpp) protects callback affinity, absence, both limits, cancellation, lazy index construction, and one rebuild per stale revision across several workers; [`ResourceByteDiskCacheTest.cpp`](../../../test/runtime/resource/ResourceByteDiskCacheTest.cpp) protects verification, eviction, touch throttling, and unwritable-directory tolerance.
- [`RequestCoalescerTest.cpp`](../../../test/async/RequestCoalescerTest.cpp) protects shared flight, cancellation, fanout, retry, and clear-generation behavior across frontend adapters.
- [`ResourceByteMemoryCacheTest.cpp`](../../../test/runtime/resource/ResourceByteMemoryCacheTest.cpp) protects entry-count and aggregate-byte retention limits, least-recently-used eviction, shared storage beyond cache destruction, application-runtime and controlled-reader paths, synchronous cache hits, failure retry, callback affinity, cancellation, fanout teardown, and destruction fencing against a replacement cache.
- [`ResourceImageLoaderTest.cpp`](../../../test/linux-gtk/image/ResourceImageLoaderTest.cpp), [`ImageCacheTest.cpp`](../../../test/linux-gtk/image/ImageCacheTest.cpp), and [`ImageWidgetTest.cpp`](../../../test/linux-gtk/image/ImageWidgetTest.cpp) protect GTK delivery, including responsive vinyl-accent geometry.
- [`TrackViewPageTest.cpp`](../../../test/linux-gtk/track/TrackViewPageTest.cpp) protects the grouped-section cover slot across album and non-album presentations.
- [`PlaybackImageTest.cpp`](../../../test/linux-gtk/layout/components/PlaybackImageTest.cpp) covers live cover updates, authored visibility, decoded-image tooltip gating and hover timing, and album reveal without starting a restored track, including when artwork is absent or undecodable.
- [`CoverArtPlaceholderTest.cpp`](../../../test/uimodel/presentation/CoverArtPlaceholderTest.cpp) protects style ids, slot defaults, candidate priority, semantic group monograms, and deterministic foreground colors.
- [`MemoryRandomAccessStreamTest.cpp`](../../../test/windows/platform/MemoryRandomAccessStreamTest.cpp) protects exact prepared-memory stream wrapping; native Debug and Release WinUI builds protect XAML SVG loading and presenter integration.
- [`AppKitArtworkScenario.mm`](../../../test/macos-appkit/AppKitArtworkScenario.mm) and [`AppKitMediaScenario.mm`](../../../test/macos-appkit/AppKitMediaScenario.mm) protect current-cover replacement, native and MediaPlayer artwork publication, clock-anchor retention, and synchronous-cache-hit publication.
- [`CoverArtLoaderTest.cpp`](../../../test/tui/CoverArtLoaderTest.cpp) and [`CoverArtTest.cpp`](../../../test/tui/CoverArtTest.cpp) protect TUI lifetime, the selection-settle window and navigation-burst cost, supported decode, limits, block preview, PNG, and Kitty escapes.
- [`MprisBridgeTest.cpp`](../../../test/systemmedia/linux/MprisBridgeTest.cpp) covers detected extensions, full-digest naming, independent handle/content behavior, size-only revalidation, missing ids, and URL metadata.
- [`LibCommandTest.cpp`](../../../test/cli/LibCommandTest.cpp) covers descriptor listing, verified byte export, and both absence reports.

## Related documents

- [Resource delivery architecture](README.md)
- [Resource descriptor reference](../../reference/resource/blob.md)
- [Track model](../../reference/library/model/track.md)
- [Library database](../../reference/library/storage/database.md)
- [Media file reading](../media/file-reading.md)
- [Scan and identity](../library/scan-and-identity.md)
- [Library mutation](../library/mutation.md)
- [Decision 0010: never write to an audio file](../../decision/0010-never-write-to-audio-files.md)
- [Managed state location](../../reference/persistence/location.md)
- [Linux MPRIS specification](../frontend/mpris.md) and [surface reference](../../reference/linux/mpris.md)
- [Shell layout lifecycle](../shell/layout-lifecycle.md)
