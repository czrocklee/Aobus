# Decision 0005: use process restart for desktop library switching

Desktop frontends (GTK and WinUI) switch to a different library by tearing down the active session graph in-process and spawning a successor process rather than overlapping two live runtime graphs.

## Context

In-process library switching originally constructed a candidate window, session, and `AppRuntime` while keeping the active graph alive to preserve rollback on open failure.
Overlapping two library-bound graphs inside one process created concurrent `ConfigStore` snapshots over the same settings and playback files, contended over single-instance OS media adapters (SMTC, MPRIS, Now Playing), and required fragile observer, async-task, and window destruction ordering while a native folder-picker callback or coroutine still held the retiring window.

On Linux, GTK's fixed `GApplication` D-Bus name added a platform race: destroying the local `Gtk::Application` object does not prove the D-Bus daemon has processed connection close, so a newly spawned child could be classified as a remote invocation, activate the exiting parent, and terminate.

## Decision

Each desktop process owns at most one library-bound window and runtime graph; selecting the already-active root reuses it, while selecting a different root schedules a destructive restart after the picker callback returns.
The parent checkpoints session state, terminally retires playback-session persistence, destroys its entire window, media-adapter, runtime, and store graph through normal C++ teardown, and only then launches the current executable with the private `--aobus-successor` and `--library-root` arguments before exiting.

On GTK, every instance registers with `Gio::Application::Flags::ALLOW_REPLACEMENT`, and validated private successors additionally pass `REPLACE` so D-Bus name takeover succeeds immediately without waiting on parent socket closure, while standard `--gapplication-replace` remains ordinary GTK passthrough rather than successor authorization.
Every desktop successor opens its explicit root strictly without empty-library fallback and commits the new durable root only after window activation; failed switches leave the previous durable root intact for the next ordinary launch.

## Alternatives considered

- **Overlap candidate and active graphs in-process:** requires concurrent runtime graphs, shared-config write coordination, and complex cross-generation callback cancellation solely to support rollback the product does not need.
- **Two-phase parent/child IPC readiness handshake:** keeps parent and child graphs alive simultaneously and adds cross-process protocol failure states just to preserve the old window on target open errors.
- **Simultaneous multi-library windows or non-unique instances:** turns library switching into an unbrokered multi-instance mode with competing global config writers, audio output, and OS media-control owners.
- **External restart helper executable:** introduces an extra deployed binary and failure owner when the unwound process entry point can spawn its successor directly.
- **GTK post-destruction polling, inherited pipes, or temporary `GApplication` leases:** pipe closure and local object destruction are unordered with D-Bus name release, retry loops inject arbitrary delays, and a temporary `GApplication` still leaves name-free gaps without waiting for displaced-instance teardown.

## Consequences

- No desktop process overlaps two live `AppRuntime` graphs or concurrent settings/playback writers during a library switch, and normal C++ teardown remains mandatory before spawning.
- Switching libraries stops playback and replaces PID, window, focus, and OS media-session identity with visible cold-start latency.
- Once terminal playback retirement succeeds, process-launch or target-open failures surface as native diagnostics and exit rather than restoring the closed window.
- Permanent GTK `ALLOW_REPLACEMENT` permits explicit same-user `GApplication` replacement and does not serialize against independently launched processes during name transfer.

## Related documents

- [Desktop library lifecycle](../system/desktop-library-lifecycle.md)
- [Session lifecycle](../system/session-lifecycle.md)
- [Desktop successor protocol](../reference/application/desktop-successor-protocol.md)
- [GTK frontend](../system/frontend/gtk.md)
- [Windows frontend](../system/frontend/windows.md)
