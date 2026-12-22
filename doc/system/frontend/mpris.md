# Linux MPRIS system-media integration

`//app/systemmedia:linux` (`app/systemmedia/src/linux/`, public headers under `app/systemmedia/include/ao/systemmedia/linux/`) implements the shared Linux D-Bus MPRIS adapter for [GTK](gtk.md) and [TUI](tui.md) over `rt::PlaybackService`, `uimodel::PlaybackActions`, GIO, and host callbacks, with no GTK or FTXUI dependency. Exact D-Bus interfaces, properties, and metadata mappings belong to the [MPRIS reference](../../reference/linux/mpris.md).

## Bus session and executor transfer

Each `MprisBusSession` runs a private GIO connection on a dedicated thread and `GMainContext` without touching GIO's global session-bus singleton, autolaunching a bus, or reconnecting after disconnect or name loss:

- **Address selection and authentication:** an explicit bridge address (empty = disabled) overrides `DBUS_SESSION_BUS_ADDRESS` (which, when set, is used as-is and never replaced by fallback discovery); only when `DBUS_SESSION_BUS_ADDRESS` is unset does discovery probe a same-user `$XDG_RUNTIME_DIR/bus` socket. Non-Unix transports (such as `autolaunch`) are skipped while malformed lists, unsupported Unix fields, or lists with no Unix candidate reject the address. The session opens the stream with an acquisition cancellable, performs Unix-credential `EXTERNAL` authentication (without FD negotiation), verifies any address GUID against the server GUID, adopts the stream as a `GDBusConnection`, issues `Hello`, registers interfaces, and calls non-queued `RequestName` before activating the bridge. `NameLost` is honored only from `org.freedesktop.DBus` for this session's exact requested name.
- **Executor handoff:** native method calls wrap the `GDBusMethodInvocation` in an RAII handle (`InvocationDeleter`) and `Executor::defer` it onto the frontend callback executor, which reads live `PlaybackService` state, dispatches commands, and replies on the thread-safe `GDBusConnection` without blocking the D-Bus worker or polling GLib from the UI loop. Unanswered invocations dropped during retirement return a D-Bus error if the connection is still open or release cleanly after close.

## Playback state, commands, and frontend identity

The bridge subscribes to playback and command availability only after acquiring its bus name, reading live state on the owner executor rather than cached property mirrors:

- **Transport and positioning:** `Play`, `Pause`, `PlayPause`, `Stop`, `Next`, and `Previous` route through `PlaybackActions` (`CanPlay` is true when active or when [primary Play](../playback/application-commit.md) can resume or start the host's focused selection in GTK or cursor track in TUI; `CanPause` requires a current track). `CanSeek` requires a current track, nonzero `PlaybackOccurrenceId`, and positive duration. Relative `Seek` queues `seekBy` with `PlaybackRelativeSeekEndBehavior::Next`; `SetPosition` validates the occurrence-qualified `/org/mpris/MediaPlayer2/Track/<TrackId>_<PlaybackOccurrenceId>` path and `[0, duration]` bounds; stale occurrences produce no seek or `Seeked` signal. `Position` queries live `elapsed()` correlated to the published occurrence so successor audio lookahead never pairs with old metadata. Nonzero finite `Rate` writes succeed as no-ops, `0.0` pauses, and non-finite values fail.
- **Frontend identities and `Quit`:** GTK claims `org.mpris.MediaPlayer2.aobus` (`Identity = "Aobus"`, `DesktopEntry = "aobus"`, advertising `Raise` and `Quit` only when attached to a `Gtk::Application`; secondary instances failing `RequestName` continue without MPRIS). Linux TUI claims `org.mpris.MediaPlayer2.aobus.tui.<unique-suffix>` (`Identity = "Aobus TUI"`, no `Raise`, and `DesktopEntry` omitted from introspection and `GetAll`), routing `Quit` into `ExitController`. On every host, `Quit` sends its empty D-Bus reply before scheduling the host quit callback on a subsequent executor turn so host teardown never destroys the bridge mid-invocation.

## Content-addressed artwork export

`MprisArtUrlSession` tracks the active cover `ResourceId` with one callback scope and one request interest, invalidating the scope and clearing `mpris:artUrl` before cancelling a superseded request so stale completions never publish. `MprisArtUrlCache` reads encoded bytes from the shared [cover-art cache](../cover-art-delivery.md) off the owner executor and writes owner-only files to the `mpris-art-v2` cache directory specified in the [MPRIS reference](../../reference/linux/mpris.md#metadata-and-cover-art-export) (reusing in-process memoized paths while regular-file status and byte size match, with no automatic eviction).

## Failure, build flags, and teardown

Bus, authentication, registration, or name-ownership failures log a warning and leave the session inert without posting user notifications or disturbing playback; post-acquisition attachment exceptions clean up partial subscriptions, join the bus thread, and propagate to the executor fatal boundary.

Linux builds enable `//app/systemmedia:linux` by default (`//bazel:system_media_enabled`, independent of `//bazel:gtk_enabled`; see [build guide](../../development/build.md)). The [TUI `--system-media` option](../../reference/tui/command.md) skips all MPRIS bridge, thread, and artwork setup in `off` mode; `auto` stays inert when the Linux build excludes the adapter or cannot reach a usable session bus.

On retirement, the bridge revokes owner callbacks, subscriptions, and artwork interests before stopping the private context. The context unregisters objects, runs an asynchronous connection flush bounded by a `250ms` deadline, initiates local `close` (which also cancels pending socket I/O and releases the bus name), waits for both async-close completion and connection-closed observation, drains queued native completions, and joins the dedicated thread without requiring further frontend-executor turns.

## Related documents

- [Frontend composition](README.md)
- [GTK desktop](gtk.md)
- [TUI shell and authoring](tui.md)
- [Playback](../playback/README.md)
- [Cover-art delivery](../cover-art-delivery.md)
- [MPRIS reference](../../reference/linux/mpris.md)
