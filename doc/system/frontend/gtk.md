# GTK desktop

The GTK frontend (`frontend/linux-gtk/src/`) adapts the [shared desktop library lifecycle](../desktop-library-lifecycle.md), [application shell](../shell.md), and [presentation](../presentation/README.md) policies to `gtkmm` / `Gio::Application`. A process owns at most one active `MainWindow` / `AppRuntimeOwner` pair, retained together by a C++ shared owner so C++ observers, dialogs, and media producers tear down deterministically before the runtime, stores, and `Gtk::Application` unwind.

## Active-library lifecycle and GApplication registration

### Window phases and playback admission

Each composition pair progresses monotonically through `Constructed` → `Prepared` → `Active` → `Retired`, paired with playback admission (`AwaitingRootCommit`, `Ready`, or `Sealed`):

- **`Constructed` → `Prepared`:** builds library pages, restores workspace, creates an `All Tracks` fallback view if needed, refreshes actions, and loads shell layout without restoring playback, starting MPRIS, presenting the window, or writing checkpoints.
- **`Prepared` → `Active`:** registers the window with `Gtk::Application`, starts optional [Linux MPRIS](mpris.md), and presents the window. Ordinary startup restores playback and enters `Ready` (`Observing`); successor startup reads no prior playback state, enters `AwaitingRootCommit` (`Dormant`), and commits the selected-root candidate before another main-loop turn can admit user or deferred playback work. Commit success enters `Ready` (`Observing`); commit failure logs the error and enters `Sealed` (`WriteSealed`), permanently suppressing root and playback writes while leaving window geometry, output preference, column layout, and workspace saves active.
- **`Active` → `Retired`:** terminal retirement during a library switch cancels pending saves, disconnects playback-persistence subscriptions, and clears restorable playback snapshots. If physical playback-group removal fails, the window remains `Active` in its prior admission state and reports a recoverable error without launching a successor.

Active `Ready` (and eligible `Sealed`/`AwaitingRootCommit`) windows checkpoint state on hide, destruction, active-library preparation, and application release, including `SIGINT` / `SIGTERM` and external `GApplication` replacement.

### Registration flags and argument partitioning

`GtkStartupPlan` runs before `Gtk::Application` creation, consuming private successor arguments ([desktop successor protocol](../../reference/application/desktop-successor-protocol.md)) and separating Aobus logging/help/version flags from GTK passthrough arguments (including `--gapplication-replace`).

Every GTK instance registers with `Gio::Application::Flags::ALLOW_REPLACEMENT`; a valid private successor (requiring both private marker and explicit normalized root) additionally sets `REPLACE` so it need not wait for D-Bus to observe the parent's disconnect. Standard `--gapplication-replace` can take over the bus name, causing the displaced instance to quit its main loop, but neither establishes private successor mode nor waits for C++ graph teardown — `GApplication` name replacement is not a serialization or security boundary.

### Open Library and successor handoff

Ordinary startup opens the persisted root or `<temporary-directory>/aobus-empty`. Private successor startup accepts only its strict explicit root, reporting failure directly without falling back to the prior or empty root.

When Open Library selects the already active normalized root (including a symlink alias), GTK reuses and presents the live window and runs any requested bootstrap scan. Selecting a different root schedules a single GLib idle callback so the native chooser completion returns first:

1. The idle turn executes the shared checkpoint and terminal-retirement gate; failure reports a transient dialog on the still-usable active window.
2. On success, GTK requests an optional compositor activation token, stores the restart request, and quits the main loop.
3. Main-loop return closes callback admission, removes the idle and signal sources, and unwinds Preferences, `MainWindow` (dialogs, observers, MPRIS), runtime audio/workers/services, stores, styles, and `Gtk::Application` in owned order.
4. Only after composition fully unwinds does `main()` spawn the current executable (preferring a valid executable `$APPIMAGE`, otherwise `/proc/self/exe`) with inherited standard streams and a clean environment that strips inherited `XDG_ACTIVATION_TOKEN` unless a fresh non-empty token was obtained ([Decision 0005](../../decision/0005-use-process-restart-for-desktop-library-switching.md)). Launch failure after retirement opens a standalone `NON_UNIQUE` diagnostic application and notifies the activation context without reconstructing the old window.

## Window, dialog, and detail lifecycles

### Window and dialog classification

- **`PreferencesWindow`:** single non-modal top-level window (`app.preferences` / `Ctrl+,`) editing General, Appearance, Playback/Output, Layout, and Keyboard settings. Appearance applies immediately; Output submits the route command and persists requested intent while the summary tracks live runtime state; Keyboard persists the candidate before publishing live accelerators. Closing Preferences with an unpersisted failed shortcut switches to Keyboard and prompts `Retry`, `Discard`, or keep editing (reusing a single prompt on repeated close requests and treating prompt dismissal as keep editing, whereas hiding the main application window dismisses Preferences and retires any live prompt).
- **`AppDialog` modal object editors:** parent-bound modal dialogs (`SmartListDialog`, `TrackPropertiesDialog`, `TrackCustomViewDialog`, `LayoutEditorDialog`) place actions in the header bar, hide window-manager title buttons, and destroy with their parent window without running nested main loops. Native `Gtk::FileDialog`, `Gtk::AboutDialog`, and `Gtk::MessageDialog` remain GTK-managed.

### Saved-List dialog assembly

`MainWindow` owns `ListNavigationController` for the window's lifetime (across shell layout rebuilds) as an explicit bounded composition root exempted in `gtk-leaf` (`frontend/linux-gtk/src/list/ListNavigationController.{h,cpp}`):

- It borrows `AppRuntime` (`rt::Library`, `rt::WorkspaceService`, `rt::ViewService`, `rt::TrackSourceCache`, `rt::CompletionService`, and `async::Runtime`) plus window-owned `TrackRowCache` and `LibraryEditing` to wire the List tree, List actions, and `SmartListDialog` create/edit/delete workflows, delegating navigation and per-List preference persistence through `MainWindow` callbacks.
- `MainWindow` revokes List action registrations before destroying the controller, and controller destruction cancels its task scope before detaching workspace subscriptions. Closing a dialog invalidates its guarded result-presentation callback without revoking an already-admitted runtime write; if cancellation races after commit, the List mutation remains durable while post-save preference/selection callbacks are skipped.

### Editor transactions and detail undo

- **Layout editor (`LayoutEditorDialog`):** Property edits schedule a preview that survives node selection changes. `Apply` and other immediate previews supersede it; hiding the editor cancels it. Each draft follows its [preset's panel state and reset rules](../shell.md#component-state-bindings-reset-promotion-and-layout-editor). `Save` closes on success and restores the persisted application theme; `Cancel` discards the drafts and restores the theme active when the editor opened. The theme picker is preview-only.
- **Custom view editor (`TrackCustomViewDialog`):** queues one preset draft for the active view on Save; hiding the parent window, removing the picker, or changing the active view before commit discards or skips view selection without deleting an already-published preset.
- **Track Properties and detail undo:** `TrackPropertiesDialog` freezes mutable controls during its single-flight Save, closing on the next main-context turn after `Applied` or `NoOp`, keeping the draft open on `Busy`/stale/error, and prompting before closing with an accepted or modified Credits child draft. In the shell detail scope (`TrackDetailScope`), `TrackDetailUndo` manages one 5-second mutually exclusive undo slot shared by common-value custom-key deletion and common non-empty Credits-scope clear: a newer current offer displaces the previous one, selection changes or overlapping edits clear it, `Busy` keeps it retryable, and stale/rejected replays clear only their own opportunity ID and post an error notification. Inline detail and Credits row generations retire on deferred idle turns so signal emission never destroys active widgets.

## Dialog failure and cancellation

- **Native choosers and background tasks:** expected file-dialog dismissal is a silent no-op; other chooser errors log and present a parent-bound message. `ImportExportCoordinator` invalidates its `MainContextCallbackScope` before cancelling its shared `Gio::Cancellable`, and `LibraryImportExportWorkflow` closes its presentation scope before cancelling tasks. Coroutines capture task inputs and pre-create `MainContextCallbackScope`-guarded closures before suspension, invoking only that guarded closure after `co_await` without dereferencing the workflow owner or adding another hop. `Scan Library` stays disabled from admission through settlement (including fast-bootstrap audio-identity backfill) and releases on failure for retry.
- **Saved-List and layout diagnostics:** `SmartListDialog` retains write errors until a List field changes or Save retries (preset selection and background preview debounce ticks do not erase write errors; blocking preview errors appear on a separate line and disable Save). Create/Save cancels pending filter debounce and refreshes the preview synchronously before admitting a write. Layout-editor validation or persistence failure keeps the dialog and draft open with a transient error message.

## Related documents

- [Frontend composition](README.md)
- [Linux MPRIS](mpris.md)
- [Desktop library lifecycle](../desktop-library-lifecycle.md)
- [Application shell](../shell.md)
- [GTK lifetime rules](../../development/gtk-lifetime.md)
- [Decision 0005: process restart for desktop library switching](../../decision/0005-use-process-restart-for-desktop-library-switching.md)
