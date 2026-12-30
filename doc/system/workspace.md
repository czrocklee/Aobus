# Workspace

`WorkspaceService` and `ViewService` (`app/runtime/include/ao/rt/`) own the interactive runtime's open track-list views, active focus, transient navigation history, custom presentation presets, and per-library workspace session persistence.
Persisted YAML fields and compatibility rules belong to the [workspace session-state reference](../reference/workspace/session-state.md); source membership and row projections belong to [library sources and projections](library/sources-and-projections.md), and presentation sorting, grouping, and per-list defaults belong to [track browsing](presentation/track-browsing.md).

## Ownership, view identity, and commit rules

```text
TrackSourceCache + MusicLibrary
  -> ViewService
       process-local ViewId + TrackSourceLease + TrackListProjection + filter + presentation + selection
  -> WorkspaceService
       WorkspaceSnapshot (openViews, activeViewId, customPresets, revision, focusGeneration)
       + bounded NavigationHistory (semantic points)
```

- **Single lifecycle authority:** `AppRuntimeOwner` owns one `ViewService` and one `WorkspaceService`. `ViewService` owns per-view state and projections (`createView` and full-presentation setters are private to `WorkspaceService`), while `WorkspaceService` is the sole authority that opens, reuses, focuses, or closes views and commits `WorkspaceSnapshot`. Neither service depends on playback; `AppRuntime::jumpToAlbum(trackId)` composes `WorkspaceService::navigate()` (`AllTracks` with an `Override` carrying the built-in albums preset) followed by playback reveal submission.
- **Process-local `ViewId`:** A `ViewId` is valid only within the `ViewService` instance that allocated it and never substitutes for `ListId` or enters history or disk state. In `WorkspaceSnapshot`, `openViews` contains unique live non-zero IDs, and `activeViewId` is either `kInvalidViewId` (when `openViews` is empty) or occurs once in `openViews`.
- **Executor confinement and deferred observation:** All reads, subscriptions, and mutations on `WorkspaceService` and `ViewService` are confined to the runtime callback executor; off-executor calls fail fast. View preparation finishes before a no-fail aggregate swap that increments `revision` once, advances `focusGeneration` only when `activeViewId` changes (distinguishing leaving-and-returning to a view from unrelated workspace commits), and queues an owning `WorkspaceChanged{snapshot, cause}` on a later callback-executor turn. No-ops neither advance `revision` nor publish, recoverable errors leave `snapshot` and history untouched, destruction weak-retires queued events, and escaping observer exceptions are fatal ([execution](execution.md)). Because queued events can outlive a view, observers must query `ViewService::findTrackListState(viewId)` (`NotFound` on stale IDs) rather than precondition-checked `trackListState(viewId)`.

## Navigation, column sorting, and history replay

### Target resolution and presentation intent

`navigate(request)` resolves `NavigationTarget` before mutating the workspace:

- A plain `ListId` (or `GlobalViewKind::AllTracks` for the virtual All Tracks list; unknown global kinds return `InvalidInput`) reuses an already open, unfiltered view for that list, or creates a new unfiltered view when none exists.
- A `FilteredListTarget{listId, filterExpression}` is never reusable and always creates a distinct view.

| `request.optPresentation`                    | Reused open view                   | Newly created view                     |
| -------------------------------------------- | ---------------------------------- | -------------------------------------- |
| `std::nullopt`                               | Preserve current view presentation | Use `ViewService` default presentation |
| `NavigationPresentationMode::Override`       | Normalize and apply supplied spec  | Normalize and apply supplied spec      |
| `NavigationPresentationMode::NewViewDefault` | Preserve current view presentation | Normalize and apply supplied spec      |

Navigating to the already-active equivalent state returns `activeViewId` as a no-op. `focusView(viewId)` switches focus to an already open view (`Focus` cause) without recording history; `navigateToOpenView(viewId)` focuses an open view whose saved List still exists while recording the live departure and destination together (`Navigation` cause).

`navigateToList(listId, newViewPresentation, prepare)` uses the plain List and `NewViewDefault` rules. When supplied, `prepare` runs synchronously before commit with the exact destination `ViewId`, even when the view is already active. The caller can inspect the projection but must not mutate the views or workspace. A rejected new view is destroyed. Rejection never changes the open views, focus or history.

### Source-first current-track reveal

`navigateToTrackSource(trackId, sourceListId, newViewPresentation)` resolves **List membership before view visibility**:

1. If `sourceListId` is valid, exists, and its `TrackSource` currently contains `trackId`, that List wins even if another open view also shows `trackId`. If `sourceListId` is invalid, missing, `AllTracks`, or lacks `trackId`, resolution falls back to `AllTracks` (returning `NotFound` if absent there).
2. A saved List whose stored filter fails evaluation propagates its error (such as `FormatRejected`) without changing workspace or history, rather than masking the broken List via `AllTracks`.
3. If the active view belongs to the resolved List and currently contains `trackId`, navigation returns `activeViewId` without publishing or touching history. Otherwise it focuses an open unfiltered view for that List or creates a new unfiltered view (consulting `newViewPresentation` only on creation and never reusing an inactive filtered view), recording the live departure and destination together. Row selection and scrolling remain caller responsibilities.

### Presentation changes, column-header sort, and custom presets

- **Active presentation:** `setActivePresentation(spec, options)` and `setActivePresentation(presetId, options)` require an active view (`InvalidState` if none, `NotFound` if a `CustomPresetId` is absent), normalize and install the full `TrackPresentationSpec`, and optionally commit a history point. Re-applying a `TrackPresetId` installs its base definition with `optColumnSort = std::nullopt`, clearing any header sort.
- **Column-header sort:** `ViewService::setColumnSort(viewId, sort)` validates view existence (`NotFound`) and field sortability (`InvalidInput`), stores `TrackColumnSort{column, direction}` in `optColumnSort` while keeping `presetId`, base `sortBy`, grouping, and field lists intact, and emits `ViewService::PresentationChanged` without advancing workspace `revision`, moving the history cursor, or updating saved List preferences ([track browsing](presentation/track-browsing.md)). Shared sort keys (`DisplayTrackNumber` and `TrackNumber` both prepend disc then track in the same direction; `Movement` and `MovementNumber` share `TrackSortField::Movement`) keep header-arrow identity and toggle state (`nextColumnSort`, ascending unless already ascending on that exact `column`) on `TrackColumnSort::column`.
- **Custom presets:** `addCustomPreset` and `removeCustomPreset` require a `CustomPresetId` and `optColumnSort == std::nullopt` (returning `InvalidInput` for built-in IDs or header overrides). Replacement keys by `CustomPresetId` rather than display label and publishes one `Presets` commit.

### Bounded semantic history and list deletion

`NavigationHistory` retains up to 256 transient `NavigationPoint{listId, filterExpression, presentation}` entries. Committing an equal point is a no-op; committing after `goBack()` truncates Forward entries. Quick-filter edits (`ViewService::setFilter`) and column sorts do not append stops by themselves, but when a recorded navigation departs or `goBack()` / `goForward()` traverses away from a live view whose `(listId, filterExpression)` and non-`optColumnSort` presentation match the current history point, history checkpoints `optColumnSort` in place without adding a stop or discarding Forward.

`goBack()` and `goForward()` (`NotFound` at boundaries; `canGoBack()` / `canGoForward()` re-read after `WorkspaceChanged`) reuse a matching `(listId, filterExpression)` open view or create a replacement, apply the stored presentation, and commit snapshot and cursor atomically without appending stops.

`closeView(viewId)` removes the view, focuses the last remaining open view when closing the active view, commits once (`Close`), and destroys the view in `ViewService` (releasing its projection and `TrackSourceLease`). Committed library List deletion or a library reset that removes saved Lists closes all affected open views in one `ListDeletion` commit while preserving virtual views (`AllTracks`). Replaying a history point for a deleted List fails reconstruction without moving the cursor; if the current history point still names a deleted List, the next successful recorded navigation commits the live fallback view as the departure point before appending the destination.

## Workspace session save and restore

`saveSession(store)` and `restoreSession(store)` serialize per-library workspace state in the `"workspace"` group of `ConfigStore` (`WorkspaceSessionYamlSchema`, `presentationVersion: 3`; see [managed files](persistence/managed-files.md) and [workspace session state](../reference/workspace/session-state.md)):

- **Capture and save:** `saveSession` snapshots ordered `{listId, filterExpression, presentation}` (including any live `optColumnSort`), `activeViewIndex` (`0` when `openViews` is empty, or the verified zero-based index of `activeViewId`), `customPresets`, and the open library's `libraryId`. Save is best-effort and logs recoverable `ConfigStore` errors without blocking shutdown or library switching.
- **Strict decode and group preservation:** `restoreSession` treats a missing `"workspace"` group (`NotFound`) as a no-op success. Any other load failure — including `NotSupported` for an unknown `presentationVersion`, `FormatRejected` for missing/extra YAML keys or invalid `activeViewIndex`, or I/O failure — calls `ConfigStore::preserveGroup("workspace")` on that store instance before returning the error. While preserved, `save` and `saveTogether` touching `"workspace"` return `InvalidState` without overwriting the rejected bytes until `removeGroup("workspace")` succeeds; sibling groups on the same store remain writable.
- **Library identity and atomic installation:** If the decoded `libraryId` differs from the open library's `libraryId`, restore drops `openViews` and resets `activeViewIndex` to `0` (because `ListId`s belong to the other library) while still restoring `customPresets`. Otherwise restore creates every candidate view through `ViewService` first, destroying all created candidates and leaving live state untouched if any creation fails. On success, it installs the created `ViewId`s, sets focus to `createdViewIds[activeViewIndex]` (when non-empty), replaces `customPresets`, seeds the restored active view as the single initial history stop, and publishes one `Restore` commit.

### Frontend session sequencing

- **GTK:** Restores workspace after constructing the library runtime and before restoring playback, keeping restored view presentations verbatim (`NewViewDefault` applies per-list preferences only when ordinary navigation or playback restore creates a new view). Only after a genuine empty restore does GTK open `AllTracks` and immediately checkpoint; it checkpoints again on window hide, window destroy, shutdown, and library switch ([GTK](frontend/gtk.md)).
- **TUI:** Restores workspace before constructing `LibraryController`, which attaches `WorkspaceSnapshot::activeViewId` directly (accepting valid empty projections and navigating to `AllTracks` only if no usable active view exists). Reload re-materializes the existing `activeViewId` while preserving filter drafts and chooser highlights; normal exit cancels transient modals, saves workspace best-effort, and then checkpoints and stops playback ([TUI](frontend/tui.md)).
- **WinUI:** Runs a best-effort workspace checkpoint ahead of the checked desktop-settings save that gates durable library-root switches, coalesces deferred workspace saves after accepted column-header sorts (disarmed before shutdown), and checkpoints best-effort during session teardown ([Windows](frontend/windows.md)).

## Related documents

- [System overview](overview.md)
- [Session lifecycle](session-lifecycle.md)
- [Workspace session state](../reference/workspace/session-state.md)
- [Track preset reference](../reference/presentation/track-preset.md)
- [Managed files](persistence/managed-files.md)
- [Library sources and projections](library/sources-and-projections.md)
- [Track browsing](presentation/track-browsing.md)
