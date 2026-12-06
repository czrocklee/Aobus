# Linux MPRIS reference

This page defines the D-Bus object path, bus names, `org.mpris.MediaPlayer2` and `org.mpris.MediaPlayer2.Player` wire members, metadata/artwork keys, signals, and session-bus discovery rules exported on Linux by GTK and TUI.
The surface is unversioned; executor affinity, failure isolation, and retirement belong to the [Linux MPRIS specification](../../system/frontend/mpris.md).

## Endpoint identity

Every active session registers `/org/mpris/MediaPlayer2` with `org.mpris.MediaPlayer2`, `org.mpris.MediaPlayer2.Player`, and `org.freedesktop.DBus.Properties`:

| Frontend | Requested bus name (`DO_NOT_QUEUE`)                 | `Identity`  | `DesktopEntry` |
| -------- | --------------------------------------------------- | ----------- | -------------- |
| GTK      | `org.mpris.MediaPlayer2.aobus`                      | `Aobus`     | `aobus`        |
| TUI      | `org.mpris.MediaPlayer2.aobus.tui.instance<suffix>` | `Aobus TUI` | Not exported   |

GTK requests its canonical name without queueing, so at most one GTK instance owns it. Each TUI session derives `<suffix>` from its D-Bus unique connection name by stripping the leading `:` and replacing `.` with `_` (`:1.42` → `org.mpris.MediaPlayer2.aobus.tui.instance1_42`).

## Root interface (`org.mpris.MediaPlayer2`)

| Member                | Kind / D-Bus type | GTK behavior / value                              | TUI behavior / value                                     |
| --------------------- | ----------------- | ------------------------------------------------- | -------------------------------------------------------- |
| `Raise()`             | method            | Presents the GTK window                           | Returns `org.mpris.MediaPlayer2.Error.NotSupported`      |
| `Quit()`              | method            | Submits D-Bus reply, then defers application quit | Submits D-Bus reply, then defers normal TUI exit         |
| `CanRaise`            | read `b`          | `true` when raise callback is installed           | `false`                                                  |
| `CanQuit`             | read `b`          | `true` when quit callback is installed            | `true`                                                   |
| `Fullscreen`          | read `b`          | `false`                                           | `false`                                                  |
| `CanSetFullscreen`    | read `b`          | `false`                                           | `false`                                                  |
| `HasTrackList`        | read `b`          | `false`                                           | `false`                                                  |
| `Identity`            | read `s`          | `"Aobus"`                                         | `"Aobus TUI"`                                            |
| `DesktopEntry`        | optional read `s` | `"aobus"`                                         | Omitted from introspection/`GetAll`; `Get` returns error |
| `SupportedUriSchemes` | read `as`         | `[]`                                              | `[]`                                                     |
| `SupportedMimeTypes`  | read `as`         | `[]`                                              | `[]`                                                     |

`OpenUri` is not exported.

## Player methods

| Method (`org.mpris.MediaPlayer2.Player`) | Aobus mapping                                                                                                      |
| ---------------------------------------- | ------------------------------------------------------------------------------------------------------------------ |
| `PlayPause()`                            | Issues `Pause` if mapped `PlaybackStatus` is `"Playing"`, otherwise `Play`                                         |
| `Play()`                                 | `PlaybackCommand::Play`                                                                                            |
| `Pause()`                                | `PlaybackCommand::Pause`                                                                                           |
| `Stop()`                                 | `PlaybackCommand::Stop`                                                                                            |
| `Next()` / `Previous()`                  | Capability-gated `PlaybackCommand::Next` / `Previous`                                                              |
| `Seek(Offset: x)`                        | Queues occurrence-guarded relative seek; execution-time live elapsed decides clamped seek or past-end `Next`       |
| `SetPosition(TrackId: o, Position: x)`   | Queues occurrence-guarded final seek when `TrackId` matches the current occurrence path and `Position` is in range |

Method return messages acknowledge request dispatch only (including valid no-ops); they do not wait for audio transition completion.

## Player properties

| Property         | Access / type | Mapping / value                                                                                                                 |
| ---------------- | ------------- | ------------------------------------------------------------------------------------------------------------------------------- |
| `PlaybackStatus` | read `s`      | `"Playing"` (`Opening`, `Seeking`, `Playing`), `"Paused"` (`Buffering`, `Paused`), or `"Stopped"` (`Idle`, `Stopping`, `Error`) |
| `LoopStatus`     | readwrite `s` | `"None"` (`Off`), `"Track"` (`One`), or `"Playlist"` (`All`)                                                                    |
| `Rate`           | readwrite `d` | Reads `1.0`; writing `0.0` dispatches `Pause`; other finite values succeed as no-ops; non-finite fails                          |
| `Shuffle`        | readwrite `b` | Sequence shuffle `Off` / `On`                                                                                                   |
| `Metadata`       | read `a{sv}`  | Track dictionary below                                                                                                          |
| `Volume`         | readwrite `d` | `PlaybackState::volume.level` / `PlaybackCommands::setVolume`                                                                   |
| `Position`       | read `x`      | Occurrence-correlated `PlaybackService::elapsed()` in microseconds                                                              |
| `MinimumRate`    | read `d`      | `1.0`                                                                                                                           |
| `MaximumRate`    | read `d`      | `1.0`                                                                                                                           |
| `CanGoNext`      | read `b`      | `PlaybackActions::isCapable(Next)`                                                                                              |
| `CanGoPrevious`  | read `b`      | `PlaybackActions::isCapable(Previous)`                                                                                          |
| `CanPlay`        | read `b`      | `PlaybackActions::isCapable(Play)`                                                                                              |
| `CanPause`       | read `b`      | `PlaybackActions::isCapable(Pause)`                                                                                             |
| `CanSeek`        | read `b`      | Valid current `TrackId`, nonzero `PlaybackOccurrenceId`, and positive `duration`                                                |
| `CanControl`     | read `b`      | `true`                                                                                                                          |

`Buffering` maps to `"Paused"` so MPRIS clients do not extrapolate `Position` while preroll holds the clock; `PlayPause` during `Buffering` therefore dispatches `Play` (keeping the pending start intact), whereas explicit `Pause` holds playback when preroll finishes.

## Metadata and cover-art export

An invalid `TrackId` or zero `PlaybackOccurrenceId` exports an empty `a{sv}` map. Otherwise `mpris:trackid` is always present and non-empty optional fields are added:

| Key             | D-Bus type | Value                                                                                    |
| --------------- | ---------- | ---------------------------------------------------------------------------------------- |
| `mpris:trackid` | `o`        | `/org/mpris/MediaPlayer2/Track/<TrackId>_<PlaybackOccurrenceId>` (e.g. `.../Track/42_7`) |
| `xesam:title`   | `s`        | Current title                                                                            |
| `xesam:artist`  | `as`       | Single-element `[artist]` array                                                          |
| `xesam:album`   | `s`        | Current album                                                                            |
| `mpris:length`  | `x`        | Positive duration in microseconds (e.g. `125` s → `125000000`)                           |
| `mpris:artUrl`  | `s`        | Local `file://` URI once exported; omitted while async export is pending or unavailable  |

Cover art exports atomically to `<cache>/aobus/mpris-art-v2/<sha256-hex><ext>` with magic-detected extension `.png`, `.jpg`, `.gif`, `.webp`, or fallback `.img`. Memoized cache hits validate that the regular file still exists with the recorded byte size without re-hashing.

## Signals and positioning rules

- **`org.freedesktop.DBus.Properties.PropertiesChanged`:** Emitted on `org.mpris.MediaPlayer2.Player` only when exported wire values change (`Buffering` ↔ `Paused` emits no `PlaybackStatus` change). `Metadata` emits whenever `PlaybackOccurrenceId`, now-playing fields, or duration changes (including repeats of the same track), and emits again if `mpris:artUrl` finishes exporting while its `ResourceId` is still current.
- **`org.mpris.MediaPlayer2.Player.Seeked(Position: x)`:** Emitted in microseconds on committed non-preview runtime seeks.
- **Time and seek bounds:** Millisecond-to-microsecond output saturates at signed 64-bit bounds; microsecond inputs truncate toward zero (`value / 1000`). `Seek` samples live elapsed at execution: positive offsets strictly past a known duration advance via `Next` only when a successor exists and runtime/audio occurrences match (exact duration remains a clamped seek; negative targets clamp to `0`). `SetPosition` ignores mismatched `TrackId` paths, negative positions, and positions past a known positive duration. Stale occurrences queued behind busy transitions finish as silent no-ops. `Position` reads the committed clock anchor whenever the live audio item no longer matches the published occurrence.
- **Error replies:** Unknown interfaces, unknown properties, read-only `Set` calls, wrong `GVariant` signatures, invalid `Rate`/`LoopStatus` values, and unsupported methods return D-Bus/GIO error replies rather than closing the connection.

## Availability

MPRIS is compiled only into Linux binaries with the system-media build setting enabled ([build guide](../../development/build.md)). TUI `--system-media=auto` (default) enables it best-effort and `--system-media=off` skips construction ([TUI command reference](../tui/command.md)).

Session-bus address resolution never autolaunches a bus or reconnects after loss/disconnect:

1. Explicit `MprisBridgeOptions::optBusAddress` if provided (an explicit empty string disables MPRIS).
2. `DBUS_SESSION_BUS_ADDRESS` if set in the environment (an empty value disables MPRIS without fallback).
3. `$XDG_RUNTIME_DIR/bus` only when `DBUS_SESSION_BUS_ADDRESS` is unset, `XDG_RUNTIME_DIR` starts with `/`, and `stat()` confirms a socket owned by `geteuid()`.

From the semicolon-separated address list, the session retains `unix:path=...` and `unix:abstract=...` entries (with optional valid `guid=...`) in order, skips non-Unix entries, rejects malformed `unix:` entries or lists with no supported Unix entry, and authenticates with Unix credentials + `AUTH EXTERNAL`.

## Related documents

- [Linux MPRIS specification](../../system/frontend/mpris.md)
- [Playback architecture](../../system/playback/README.md)
- [Cover-art delivery](../../system/cover-art-delivery.md)
