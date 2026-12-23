# System overview

Aobus serves five frontends — GTK, WinUI, AppKit (incremental native development slice), TUI, and CLI — over shared Core libraries, an application runtime, and a platform-neutral UIModel layer. Detailed concurrency, lifecycle, storage, and failure contracts live under their [system topics](README.md).

## Layer graph

Arrows mean "depends on":

```text
GTK ----+-> uimodel -> app runtime -> core libraries
TUI ----+
WinUI --+
AppKit -+
CLI --------------------> app runtime -> core libraries

GTK, WinUI, AppKit ----> desktop_launch --------> utility / Boost.Process
GTK, Linux TUI --------> systemmedia:linux -----> GIO / D-Bus
WinUI, Windows TUI ----> systemmedia:windows ---> SMTC (Windows Runtime ABI)
AppKit, macOS TUI -----> systemmedia:macos -----> MediaPlayer

core libraries: utility, async, lmdb, media, library, query, audio
```

## Layer responsibilities

- **Core libraries (`core/<component>/`):** Reusable mechanisms for storage (`lmdb`), encoded media (`media`), library records (`library`), query/format plans (`query`), async execution and signals (`async`), audio decoding/rendering (`audio`), and text/file utilities (`utility`). Core owns neither workspace state, user notifications, UI policy, nor cross-service orchestration.
- **Application runtime (`app/runtime/include/ao/rt/`, `app/runtime/src/`):** Composes Core into frontend-neutral services. `CoreRuntime` is the non-interactive graph used by CLI; `AppRuntimeOwner` adds interactive views, workspace, playback, workspace config ownership, playback-session persistence, and read-through cover byte caching. Its `AppRuntime&` borrow exposes read/playback/workspace services without owner shutdown or library write commands (`libraryCommands()` and `libraryJobs()` remain separate capability borrows). `LibraryPaths` derives canonical `<root>/.aobus/...` paths from a supplied music root without discovering platform config or cache directories. Factories return complete graphs or typed `Result` errors, never partial instances; see [session lifecycle](session-lifecycle.md#interactive-runtime-composition).
- **UIModel (`app/uimodel/include/ao/uimodel/`, `app/uimodel/src/`):** Translates runtime state into platform-neutral presentation, edit drafts, input gestures, layout models, and UI preferences without becoming a second authority for library, workspace, or playback truth ([presentation](presentation/README.md)).
- **Desktop launch support (`app/desktop/include/ao/desktop/`, `app/desktop/src/`):** Supplies pure root normalization, startup/switch planning, private successor-argument codecs, and detached Boost.Process V2 creation to GTK, WinUI, and AppKit without depending on runtime, UIModel, stores, or toolkits ([desktop library lifecycle](desktop-library-lifecycle.md)).
- **System media (`app/systemmedia/include/ao/systemmedia/`, `app/systemmedia/src/`):** Adapters translate native media commands and publish playback state without becoming a second playback authority. The Linux adapter serves GTK and TUI ([MPRIS](frontend/mpris.md)), the Windows adapter serves WinUI and TUI (SMTC), and the macOS adapter serves [AppKit](frontend/appkit.md).
- **Frontends (`frontend/linux-gtk/src/`, `frontend/windows-winui/src/`, `frontend/macos-appkit/src/`, `frontend/tui/src/`, `frontend/cli/src/`):** Composition roots and native adapters ([frontends](frontend/README.md)). Each resolves platform directories, constructs the executor and stores, places the runtime in final storage before registering audio providers or observers, and retires observers before tearing down the services they observe.

## Executable boundary constraints

`script/ao/portal/guardrails.py` and the [Bazel target graph](../development/bazel.md) enforce these dependency rules at the completion gate:

- Core never includes `ao/rt/`, `ao/uimodel/`, or frontend/toolkit headers.
- Public runtime headers (`app/runtime/include/ao/rt/`) hide `ao/lmdb/`, direct `MusicLibrary`/store/view headers, `WriteTransaction`/`WritableMusicLibrary`, and audio control-plane internals (`Player`, `Engine`, `Backend`, `BackendProvider`).
- `//app/desktop:desktop_launch` (`ao::desktop`) never depends on runtime, UIModel, library/storage internals, or toolkit types. System media adapters never enter Core, runtime, UIModel, `ao::desktop`, `ao/i18n`, or CLI, and do not depend on frontend code.
- UIModel files never name a frontend (`Gtk*`, `WinUi*`, `Tui*`, `AppKit*`, etc.), include toolkit/AppKit/WinRT/FTXUI vocabulary, or include Core storage/library/audio-control headers beyond value types (`RecordingDate.h`, `Credits.h`).
- Interactive frontends never reach `CoreRuntime`, `ao/lmdb/`, direct library stores, or `LibraryCommands` outside composition-granted capabilities; in GTK and WinUI, leaf components outside explicit composition roots cannot reference `AppRuntime` (or WinUI `LibrarySession`).
- CLI uses runtime facades for behavior-bearing mutations and reserves `CoreRuntime::musicLibrary()` for low-level inspection, dump, verification, relink, and YAML interchange ([CLI](frontend/cli.md)).
- Generic signals live exclusively in `ao::async` ([execution](execution.md)).

## Control flow and cross-system routes

```text
platform event -> frontend adapter -> UIModel policy or runtime command -> runtime service -> Core mechanism
Core result/callback -> runtime snapshot or typed event -> UIModel projection -> frontend rendering
```

| Workflow                                | Contract chain                                                                                                                                                                   |
| --------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Mutate library state and update views   | [Mutation and publication](library/mutation-and-publication.md) → [sources and projections](library/sources-and-projections.md)                                                  |
| Read encoded files and reconcile tracks | [Media reading](media-reading.md) → [scan and identity](library/scan-and-identity.md)                                                                                            |
| Deliver cover artwork                   | [Database resource records](../reference/library/storage/database.md) → [cover art delivery](cover-art-delivery.md)                                                              |
| Filter, format, and browse tracks       | [Query evaluation](query-evaluation.md) → [sources and projections](library/sources-and-projections.md) → [presentation](presentation/README.md)                                 |
| Start and advance playback              | [Workspace](workspace.md) → [application commit](playback/application-commit.md) and [cursor](playback/cursor.md) → [audio execution](playback/audio-execution.md)               |
| Inspect playback signal fidelity        | [Playback quality](playback/quality.md) → [audio execution](playback/audio-execution.md) → [presentation](presentation/README.md)                                                |
| Open, switch, or close a session        | [Persistence](persistence/README.md) → [session lifecycle](session-lifecycle.md) and [desktop library lifecycle](desktop-library-lifecycle.md) → [frontends](frontend/README.md) |
| Compose shell layouts and shortcuts     | [Shell](shell.md) → [frontends](frontend/README.md)                                                                                                                              |
| Classify, recover, or report failures   | [Execution](execution.md) → [failure and reporting](failure-and-reporting.md)                                                                                                    |

For contributor review rules on layer placement, see [design review](../development/design-review.md) and [UIModel organization](../development/uimodel-organization.md).
