# Interactive session lifecycle

`AppRuntimeOwner` (`app/runtime/include/ao/rt/AppRuntime.h`) is the lifetime root for every interactive session across GTK, WinUI, AppKit, and TUI. Each composition root places the owner in final storage before wiring providers or borrowers, binds one runtime graph to one music root for its entire lifetime, and proves that callbacks and producers quiesce before their targets are destroyed.

## Interactive runtime composition

`AppRuntimeOwner`'s pinned `Impl` constructs `CoreRuntime` first, followed by `ResourceByteMemoryCache`, `ViewService`, `PlaybackTransport`, `PlaybackSuccession`, `PlaybackBootstrap`, `PlaybackService`, `WorkspaceService`, the owned workspace `ConfigStore`, `PlaybackSessionPersistence`, and the `AppRuntime` service facade. Core-borrowing members initialize only after `CoreRuntime` reaches its final address inside `Impl` and tear down in reverse member order before `CoreRuntime`.

`AppRuntimeOwner::open()` validates an executor and owning workspace `ConfigStore`, opens `CoreRuntime` (validating the database, acquiring `WritableMusicLibrary`, and loading initial tracks), moves `CoreRuntime` into `Impl`, and only then constructs interactive services:

- `AppRuntimeOwner` and `CoreRuntime` are move-only handles whose moves transfer the heap-pinned `Impl` pointer without relocating internal services; moved-from handles are inert.
- Mutable lvalue qualifiers guard `runtime()`, `libraryCommands()`, and `libraryJobs()` so temporary factory results cannot publish dangling borrows.
- Ordinary consumers receive `AppRuntime&`, which exposes neither `shutdown()` nor `LibraryCommands`. Calling `async().requestStop()` closes callback resumption and task futures and stops workers, but neither seals library write admission nor joins workers.
- If `playbackSessionConfigStore` is non-null, that borrowed override store must outlive `AppRuntimeOwner`; null selects the owned workspace store.
- Frontends must move `AppRuntimeOwner` once into named session storage before registering audio providers, restoring workspace/playback state, subscribing observers, or publishing borrows.

```text
resolve and validate paths -> construct callback executor and stores
  -> AppRuntimeOwner::open() -> move once into final session storage
  -> register audio providers, restore state, and bind UIModel/frontend borrowers
  -> run event loop
  -> checkpoint or terminally retire persistence; close callback admission and observers
  -> stop and join audio/worker producers -> destroy runtime graph
  -> release external stores, executor dependencies, fatal sink, and logger
```

Live `MusicLibrary` instances are never retargeted in place: desktop library switches replace the graph across processes under [desktop library lifecycle](desktop-library-lifecycle.md), and TUI has no library-switch command.

## Frontend placement and teardown proofs

### GTK

GTK moves `AppRuntimeOwner` into a shared `WindowOwner` (holding the global `ConfigStore`, `AppRuntimeOwner`, and `MainWindow` C++ wrapper) before constructing `MainWindow`, returning an aliasing `Glib::RefPtr` so reverse member destruction destroys `MainWindow` and its observers before the runtime and borrowed store (GObject finalization alone does not prove C++ wrapper retirement). Preparation builds library pages, workspace, and layout; activation selects ordinary playback restore or successor idle startup, starts optional MPRIS, and presents the window.

Native callbacks defer destructive lifecycle transitions until the callback returns. `MainContextCallbackScope` rejects late chooser completions, teardown closes callback admission and removes the single handoff idle source before releasing `MainWindow`, scoped unwind destroys dialogs, MPRIS, producers, runtime services, stores, style state, and `Gtk::Application`, and process signal sources detach last ([GTK frontend](frontend/gtk.md)).

### WinUI

`App` owns one heap-pinned `LibraryWindowSession` containing the `DispatcherQueue`, global stores, and `optional<RuntimeGraph>` (owning `AppRuntimeOwner` and its nested `optional<InteractiveBorrowers>`). `RuntimeGraph` is emplaced once before provider registration, restoration, or callback binding.

Picker coroutines and native handlers post destructive lifecycle work to a later dispatcher turn. Shutdown begins dispatcher closing, retires the callback admission generation token (tokens carry generation identity only, never raw session ownership), clears outward callbacks, cancels tasks, destroys `MainWindow` and `InteractiveBorrowers`, calls `AppRuntimeOwner::shutdown()`, runs `completeClosing()` for the bounded final executor drain, and releases `RuntimeGraph` while stores and dispatcher remain alive ([Windows frontend](frontend/windows.md)).

### AppKit

Startup calls `disableWindowRestoration()` before `[NSApplication sharedApplication]`, merging `ApplePersistenceIgnoreState=YES` into `NSArgumentDomain` and marking the main window non-restorable so `desktop.plist` is the sole window-geometry owner. `LibrarySession` emplaces `AppRuntimeOwner` over `MainRunLoopExecutor` before providers, workspace/playback restore, or UIModel borrowers.

Closing the main window hides it and retains the session. Quit and library-switch requests are admitted in native callbacks and serviced on later run-loop turns once editors (sharing one pending Keep/Discard decision), sheets, menu tracking, executor callbacks, and MediaPlayer deliveries settle (`LibrarySession::canClose()`). Session close retires MediaPlayer admission and Now Playing, requests scan cancellation, destroys the media adapter and UIModel subscriptions, calls `AppRuntimeOwner::shutdown()`, drains permitted main-run-loop turns, and releases remaining editor state. During a library switch, the session and application-state lease stay alive through checkpoint and terminal playback retirement before detaching and launching the successor ([AppKit frontend](frontend/appkit.md), [desktop library lifecycle](desktop-library-lifecycle.md)).

### TUI

TUI declares `ScreenInteractive` on the stack before moving `AppRuntimeOwner` into its final stack slot, ensuring the executor's screen borrow outlives runtime teardown. On exit, TUI retires active scan/edit/settings workflows, cancels transient interactions and cover reads, runs final layout/workspace/playback checkpoints, requests ordinary playback stop, and destroys controllers and subscriptions before the runtime shutdown scope guard runs ([TUI frontend](frontend/tui.md)).

## Reentrancy, cancellation, and destruction

Synchronous observers and object-owning native callbacks must never destroy their emitting owner or start composition-root shutdown on the active callback stack; they post a later executor turn.

`AppRuntimeOwner::shutdown()` and `CoreRuntime::shutdown()` are idempotent and enforce this teardown order:

1. Reject new lifecycle and frontend callback work.
2. Destroy frontend subscriptions, callback generations, and native command targets.
3. Stop playback-session scheduling and quiesce audio/device callback producers (`PlaybackService` and `PlaybackBootstrap`).
4. Seal library command and change-publication admission (`LibraryOwner::beginClosing()`) while callback delivery remains open so write-lane owner leases can release.
5. Call `async::Runtime::requestStop()` and `join()` while storage and notification collaborators remain alive.
6. Run only the frontend's explicitly bounded final executor drain (coroutine frame destructors retained by an external queue may still run after `Runtime` destruction and must own their cleanup state).
7. Destroy runtime collaborators and release the callback executor.
8. Unregister the fatal sink and shut down logging after every fatal producer has quiesced.

Callback gates and weak tokens block new entry without proving active-callback quiescence; cooperative stop requests do not prove blocking codec/foreign calls returned; and `join()` waits for worker threads without draining external UI queues.

## Related documents

- [System overview](overview.md)
- [Runtime execution and signals](execution.md)
- [Desktop library lifecycle](desktop-library-lifecycle.md)
- [GTK frontend](frontend/gtk.md)
- [Windows frontend](frontend/windows.md)
- [AppKit frontend](frontend/appkit.md)
- [TUI frontend](frontend/tui.md)
- [Persistence and versioning](persistence/README.md)
