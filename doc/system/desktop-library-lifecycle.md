# Desktop library lifecycle

GTK, WinUI, and AppKit share pure root-selection, startup-planning, successor-protocol, and detached-launch rules through `ao::desktop` (`//app/desktop:desktop_launch`, under `app/desktop/include/ao/desktop/` and `app/desktop/src/`). Each desktop process hosts at most one library-bound runtime graph and switches libraries by retiring the parent graph and launching a successor process; TUI and CLI do not consume this lifecycle.

## Invariants

- **Single library per process:** Desktop frontends never retarget a live `MusicLibrary` in place.
- **Root normalization and identity:** Startup and switch roots must resolve to accessible directories and are stored and passed as lexically normalized absolute paths (`normalizeLibraryRoot`, `normalizeExistingLibraryRoot`). `isSameLibraryRoot()` compares filesystem identity first (reusing the active graph across symlinks) and falls back to normalized lexical equality when filesystem inspection fails; a vanished active root never blocks switching to an accessible target directory.
- **Database marker:** A nonzero-size `<root>/.aobus/library/data.mdb` (`LibraryPaths::hasExistingDatabase()`) suppresses automatic initial scanning when opening, restoring, or reselecting a root. The marker does not prove database validity or completed indexing: `MusicLibrary::open()` validates the schema and rows, row count never triggers an automatic rescan, and interrupted scans or empty TUI-created databases require explicit **Rescan Library**. Explicit `scanAfterOpen` intent in a successor request remains independent.
- **Stateless planning, platform-owned release:** `ao::desktop` exposes pure values (`LibrarySwitchRequest`, `LibrarySwitchPlan`, `LibraryStartupPlan`, `DetachedProcessLaunch`) rather than a stateful cross-platform switch service or teardown token. `PlaybackSessionPersistence` inside `AppRuntimeOwner` owns the authoritative `Dormant`, `Observing`, `WriteSealed`, `Retired`, and `Shutdown` persistence states ([playback session persistence](playback/session-persistence.md)).

## Startup and switch transitions

### Plan startup and Open Library requests

`planLibraryStartup()` is side-effect free and evaluates sources in strict priority order:

1. **`ExplicitSuccessor` (`AwaitDurableRoot`):** Requires an accessible directory from the parsed private successor request ([desktop successor protocol](../reference/application/desktop-successor-protocol.md)); never falls back to persisted or empty roots, preserves `scanAfterOpen`, and sets `optSelectedRootCommit`.
2. **`Persisted` (`Restore`):** Uses the existing persisted root directory when accessible.
3. **`EmptyLibraryFallback` (`Restore`):** Uses the normalized frontend-supplied fallback path; the composition root creates that directory after planning.

`planLibrarySwitch(activeRoot, requestedRoot, scanAfterOpen)` normalizes `activeRoot` and `requestedRoot` (resolving relative paths via `std::filesystem::absolute`), requires `requestedRoot` to be an accessible directory, and returns either `ReuseActive` (retaining the active window and forwarding `scanAfterOpen`) or `Restart`. Empty, missing, or non-directory inputs fail with typed `Result` errors before any destructive step (the private successor CLI parser additionally rejects relative `--library-root` arguments).

### Prepare and release the parent

Frontends admit a `Restart` request once and defer destructive work until the native picker callback or coroutine returns:

1. Checkpoint eligible window and workspace state while the graph is still live.
2. Call `AppRuntime::retirePlaybackSessionForLibrarySwitch()`, which physically removes persisted playback intent and transitions runtime playback persistence to `Retired` (disconnecting observers and pending saves so no later checkpoint can recreate removed intent).
3. Treat terminal playback retirement as the last recoverable gate: if it fails, report the error in the active window, preserve existing persistence state, and abort the switch so the user can retry.
4. Once retirement succeeds, close callback admission and destroy all observers, `AppRuntimeOwner`, stores, and writers in the platform's teardown order ([session lifecycle](session-lifecycle.md#frontend-placement-and-teardown-proofs)) before spawning the successor. Cancellation alone is never proof of release, and post-retirement release or launch failures never reconstruct the retired graph.

### Launch and activate the successor

After graph release, the parent encodes the request (`--aobus-successor`, `--library-root`, optional `--scan-after-open`), calls `launchDetachedProcess()` on the current executable via Boost.Process V2, and exits regardless of launch outcome (`InitFailed` on process-creation failure, surfaced by the retiring parent if native diagnostics remain available):

- `DetachedProcessStandardStreams::NativeDefault` disables handle inheritance; GTK explicitly selects `InheritParent`.
- On Windows, the launcher escapes `arguments` so empty, quoted, whitespace-containing, Unicode, and trailing-backslash UTF-8 arguments round-trip intact.

The successor parses the private arguments before constructing its toolkit application, opens only the requested root with idle playback and `Dormant` playback persistence, activates a usable window, and then commits a settings candidate holding the selected root:

- **Durable-root commit:** GTK saves through its global session `ConfigStore`; WinUI saves a copied desktop-settings candidate before updating its live snapshot; AppKit writes `desktop.plist` and rolls back in-memory root/recent-library state (refreshing the menu) on failure. (GTK and WinUI pass a global borrowed playback `ConfigStore` override to `AppRuntimeOwner::open()`, whereas AppKit uses its per-library workspace store.)
- **Commit outcome:** Success calls `startPlaybackSessionPersistence()`. Failure preserves the prior durable root on disk, calls `sealPlaybackSessionPersistenceWrites()` so target-library tracks can never bind to the old root, leaves workspace and unrelated settings writable, and posts the retained warning `librarySwitchNotSavedNotification` to `NotificationService` ([failure and reporting](failure-and-reporting.md)) — except on WinUI when a newer-version desktop-settings warning supersedes it (WinUI also mirrors the warning onto its status line for the Classic layout; see [Windows frontend](frontend/windows.md)).
- **Post-open scan:** WinUI and AppKit successors start an initial scan when `scanAfterOpen` is set or the database marker is absent; GTK successors honor `scanAfterOpen`, which GTK's picker sets from marker absence ([GTK frontend](frontend/gtk.md), [AppKit frontend](frontend/appkit.md)).

## Related documents

- [System overview](overview.md)
- [Interactive session lifecycle](session-lifecycle.md)
- [Desktop successor protocol](../reference/application/desktop-successor-protocol.md)
- [Playback session persistence](playback/session-persistence.md)
- [GTK frontend](frontend/gtk.md)
- [Windows frontend](frontend/windows.md)
- [AppKit frontend](frontend/appkit.md)
