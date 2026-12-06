# Windows desktop

The WinUI 3 frontend (`app/windows-winui/`) composes one `LibraryWindowSession` pairing a `MainWindow` with a single `LibrarySession` and `AppRuntime`. All runtime and UIModel callbacks touching XAML state execute on the window dispatcher, and `MainWindow` detaches all observers, modals, and secondary surfaces (including any open fullscreen Soul window) before `LibrarySession` destroys the runtime. Persisted schema fields belong to the [Windows desktop state reference](../../reference/windows/desktop-state.md).

## Shell generations, layout modes, and track table

`MainWindow` switches live between two preset shells without scanning the library or interrupting playback or background tasks:

- **Modern (first-run default):** integrated title bar, `NavigationView`, track table, optional inspector, activity strip, and persistent Now Playing bar.
- **Classic:** system title bar, menu bar (`File`, `View`, `Playback`), toolbar, `TreeView`, property/artwork panel, GTK-ordered playback strip (`Soul`, `Play/Pause`, `Stop`, `Seek`, `Time`, `Volume`), and status bar.

Client width drives responsive tiers: `< 720` effective pixels uses minimal overlay navigation and overlay inspector; `720..1119` uses compact navigation and overlay inspector; `>= 1120` uses expanded navigation and inline inspector. **Track Details** (Modern summary bar or Classic `View → Track Details`) overrides default inspector visibility for the window's lifetime without persisting.

Replacing track-table items (`TrackListController`, `TrackDisplayIndex`, `IndexedTrackRowCache` with a 2048-row cap) suppresses native selection publication, restores Runtime-owned selection as display-index ranges without materializing every selected row, and anchors scroll position to the surviving realized top track (unless at the top with no selection or handling an explicit reveal). Retired row sources serve only already-cached rows and ignore gestures until binding completes. Group headers are non-selectable and non-playable; UI Automation `Selection` queries return virtualized track providers and raise `Selection Invalidated` on bulk/source replacement. If all columns in a non-empty presentation are hidden, the table shows **No track columns are visible in this presentation.** with a **Columns…** recovery action.

## Session startup, successor restart, output, and SMTC

- **Startup and library switching:** ordinary startup restores `winui_layout.yaml` and per-library workspace (attaching the restored active view, or opening `All Tracks` via `NewViewDefault`), registers audio providers, submits any complete saved WASAPI `(backend, endpoint, profile)` route (incomplete WASAPI preferences leave discovery active without erasing the setting), restores playback intent, and binds UI controls. `Open Library…` posts a different-root switch to the dispatcher after the folder picker returns, runs the [desktop library lifecycle](../desktop-library-lifecycle.md) retirement gate, unwinds `MainWindow` and `LibrarySession`, and spawns the current executable ([desktop successor protocol](../../reference/application/desktop-successor-protocol.md)).
- **Successor root commit and startup warnings:** a successor begins in `AwaitingRootCommit` before committing the desktop-settings candidate. Commit failure preserves the prior settings snapshot, permanently seals playback writes, and posts the unsaved-library-switch warning (unless desktop settings were already rejected as written by a newer Aobus version). On Classic's status line, startup warnings (failed root commit, newer-version settings/shortcuts, rejected theme) reclaim the status line after a non-error initial scan settles.
- **SMTC and Soul:** `SmtcBridge` updates button states and Now Playing metadata/artwork behind independent optional-WinRT boundaries before enabling the native session, advertising `Play` via [primary Play](../playback/application-commit.md), `Pause` when a current track exists, and `Stop`/`Next`/`Previous` from `PlaybackActions::isEnabled()`, dispatching presses on the UI thread. Soul animation ticks only while loaded, visible, not minimized, and required by playback state.

## Modal admission and library workflows

`MainWindow` enforces a single active `ContentDialog` per `XamlRoot` by cross-querying its Track Properties, List authoring, and library-transfer coordinators before opening any modal. While a modal workflow is active, `MainWindow` blocks other modals and absorbs `Alt+Left`, `Alt+Right`, and mouse back/forward so workspace history cannot navigate beneath captured modal targets. Each workflow uses a `CallbackAdmissionGate` generation token that reports admission without retaining owner memory; teardown retires the gate before requesting task/picker cancellation.

- **Library scan:** when a successor root lacks the database marker (or the launch request carries scan intent), WinUI activates the window, settles root commit, and starts an initial scan. Manual scans run from `More → Scan Library` in Modern and `File → Scan` in Classic; scan controls disable across active and rebuilt shells until settlement, while direct command invocations report the active scan without queueing a retry. Scan outcomes post to `NotificationService` and update Classic's status line on warnings/errors.
- **YAML import and export:** `Import Library Data…` (`merge` default, or `restore` with a scope-specific preview confirmation showing version, mode, create/update/delete counts, dangling references, and invalid List filters) and `Export Library Data…` (`full` default, `delta`, `metadata`, `list-only`) run from Modern's `More` menu and Classic's `File` menu through `LibraryJobs`, surviving live Modern/Classic shell switches.
- **List tree, CRUD, membership, and Manual Order:** Modern `NavigationView` and Classic `TreeView` rebuild only on committed reset, List upsert, or List deletion ([track browsing](../presentation/track-browsing.md)). The List editor shows direct-parent **Inherited Filter**, **Effective Filter**, and full-ancestry count-only preview (no sample rows), refreshing live on committed changes; Create/Save cancels pending debounce and revalidates synchronously, writes the per-List preset pin (clearing missing custom pins opened as `Auto`), and navigates with `Override`. Row context menus submit Playlist add/remove via `ListMembershipAuthoringSession` and Manual Order (`Move Up`, `Move Down`, `Move to Top`, `Move to Bottom` — also bound to `Alt+Up/Down/Home/End` as native non-schema actions — plus menu-only `Reset Order`; no drag reorder or `Forget Hidden Positions`) via `ListOrderAuthoringSession`, posting results to both the feed and Classic's status line.
- **Track Properties:** admitted via row menu, Modern `More`, Classic `View`, or `Alt+Enter` (or inspector Credits actions) over captured track IDs ([authoring](../presentation/authoring.md)). Inline `TrackCreditsEditorControl` runs inside the existing dialog rather than nesting a second `ContentDialog`, blocking parent Save while active. Unadded text in the tag or new custom key/value inputs also blocks Save with an inline hint. `Busy` on a still-current binding allows retry; stale or unavailable bindings disable mutation and offer explicit discard-confirmed **Reload** (or close-discard) without automatic rebinding. WinUI offers no Credits Undo bar.

## Theme reload and persistence boundaries

`Reload Theme` parses and validates the complete `windows-theme.yaml` candidate before swapping resources; missing files revert to system/built-in defaults, while read or schema errors keep the last valid theme and surface the diagnostic.

Desktop window placement (capturing restored bounds separately from maximized state and flooring undersized dimensions), shell mode, and draggable pane widths persist in the global `desktop` group; per-List presets and columns persist independently in `winui_layout.yaml`; playback session state uses `windows-playback.yaml`; workspace state checkpoints alongside desktop settings and shutdown.

## Failure and cancellation

WinUI distinguishes invariant-bearing UI teardown from optional OS integration boundaries (`WinUiErrorBoundary.h`):

- **UI teardown is fail-fast:** window close, timer stop, routed-handler removal, popup/flyout retirement, and property detachment run on the owning dispatcher thread without catching `winrt::hresult_error`; a failed HRESULT after thread and lifetime preconditions are met is an unrecoverable fault, not a recoverable state. During restart release, ordinary exceptions from explicit release still proceed to successor launch (since the parent is exiting), whereas `noexcept` destructor/teardown violations abort before launch.
- **Optional WinRT degradation (`runOptionalWinRt`):** used only when a safe fallback is already in place and failure leaves no dangling callback or lifetime obligation (such as Mica falling back to solid brushes, or final SMTC metadata disablement after command admission, subscriptions, and artwork tasks have retired). It catches `winrt::hresult_error` and logs the HRESULT (falling back to debugger output if logging is down), while `std::bad_alloc` and non-WinRT C++ exceptions propagate normally.

## Related documents

- [Frontend composition](README.md)
- [Desktop library lifecycle](../desktop-library-lifecycle.md)
- [Track browsing and layout](../presentation/track-browsing.md)
- [Track and List-order authoring](../presentation/authoring.md)
- [Cover-art delivery](../cover-art-delivery.md)
- [Windows desktop state reference](../../reference/windows/desktop-state.md)
