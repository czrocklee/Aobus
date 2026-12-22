# Presentation

Presentation is the boundary where runtime state becomes platform-neutral view state and interactive user intent becomes runtime commands. Public UIModel interfaces live under [`app/uimodel/include/ao/uimodel/`](../../../app/uimodel/include/ao/uimodel) with implementations under [`app/uimodel/src/`](../../../app/uimodel/src), sitting between [`app/runtime/include/ao/rt/`](../../../app/runtime/include/ao/rt) and the GTK, WinUI, TUI, and AppKit adapters.

## Layer and dependency boundary

Interactive frontends follow one dependency direction:

```text
Runtime state and commands (ao::rt)
          |
          v
Platform-neutral UIModel (ao::uimodel)
          |
          v
GTK / WinUI / TUI / AppKit adapters
```

The CLI invokes `CoreRuntime` directly for non-interactive commands without constructing UIModel state or an interactive `MessageCatalog`. It uses the header-only tag formatter in [`TagText.h`](../../../app/uimodel/include/ao/uimodel/field/TagText.h), not the layout interface or either UIModel implementation.

- **Runtime** owns canonical identities, library and workspace state, track-source membership, playback, notifications, and mutations, exposing typed snapshots and signals without toolkit vocabulary.
- **UIModel** owns deterministic presentation policy: combining snapshots, deriving semantic view state, formatting display values, retaining transient edit drafts or gestures, and emitting runtime commands or typed authoring requests. It never owns storage transactions, playback succession, audio-device control, retry policy, or native object lifetimes.
- **Frontend adapters** own windows, widgets, terminal cells, input routing, native icons, platform scheduling, responsive layout, dialogs, and ordered teardown. Cross-frontend rules live in Runtime or UIModel rather than being reimplemented per adapter.

Runtime must not depend on UIModel or frontend code, and UIModel must not depend on any platform UI library. Within `ao/library/`, UIModel may include only the exact [`RecordingDate.h`](../../../core/library/include/ao/library/RecordingDate.h) and [`Credits.h`](../../../core/library/include/ao/library/Credits.h) headers for independent values and pure admission or formatting operations; storage views, builders, stores, LMDB transactions, write authority, and audio control remain excluded and must not be re-exported behind wrappers or aliases.

## Value flow and lifetime invariants

State flows outward from semantic snapshots and structured report arguments through UIModel projections into native rendering; user intent flows inward from native events through UIModel interaction policy into runtime commands or revision-bound mutations.

- Presentation never changes track-source membership: a `ListId` and filter select a source, while grouping, sorting, visible fields, and redundant-field suppression shape its view.
- Display text must never be parsed for control flow or persisted as identity. UI-local persisted schemas use explicit versions and stable tokens rather than C++ enum ordinals, and never replace canonical runtime state.
- UIModel values carry semantic kinds rather than toolkit handles, CSS classes, native icon names, or pixel/cell geometry.
- Interactive composition roots inject immutable `MessageCatalog` handles ([localization](localization.md), [text semantics](text-catalog.md)). Locale-aware text ordering is an independent leaf policy: new projections capture the active policy, replacing it rebuilds active workspace projections, and an already detached playback projection retains its captured policy and order until released.
- Frontends tear down subscriptions, timers, and view models before the runtime services they observe disappear, and runtime snapshots remain authoritative across widget-tree or frame rebuilds.
- Asynchronous UIModel facades (`TrackAuthoringSession`, `ListOrderAuthoringSession`) retain shared operation state after a value facade is moved or destroyed; composition must keep borrowed runtime services alive until settlement while frontend teardown cancels or drains its workflow.

## Derived status and summary projections

### Selection count and duration

`ViewService` owns each view's selected `TrackId` set. Selection count equals the number of stored selection IDs, not currently visible or realized rows. `ViewService` aggregates known durations in one library read transaction over those stored IDs, skipping records absent from the snapshot; empty selections and unknown views aggregate to zero. `TrackSelectionSummary` formats count and positive total duration (`m:ss` below one hour, `h:mm:ss` at or above) without reading storage. Interactive adapters read the active view's selection on bind and view switch, and recompute a nonempty selection's duration only after a library reset or a committed insertion, mutation, or deletion touching a selected ID.

### Activity status projection

`ActivityStatusViewModel` synchronously projects immutable `NotificationService` snapshots (see [failure and reporting](../failure-and-reporting.md)) together with `LibraryJobs` task progress without mutating runtime feed entries or creating competing deadlines for `Transient` entries:

- **Compact priority:** the most recently updated active library task (`Processing`) outranks notifications; otherwise `Error` entries outrank `Warning` entries (grouped by severity when multiple exist), and a newly posted `Info` entry appears only when no active task, warning, or error is eligible. Initial subscription does not replay historical `Info` entries into compact status.
- **Task completion:** `LibraryJobs::onProgressFinished()` removes only that finished task and synthesizes no outcome message; compact status falls back to the next active task or eligible warnings/errors while the awaiting workflow posts the terminal outcome.
- **Detail and local suppression:** detail rows show `Warning`, `Error`, and `Pinned` notifications (newest-first) plus active library tasks. Dismissing compact status, auto-dismissing local history/pinned `Info` compact state (`5000ms` steady-clock deadline), or hiding a non-pinned detail row suppresses those source IDs only within the UIModel instance; `Pinned` detail rows cannot be hidden locally, and replacing the `MessageCatalog` rewords live state without restarting an existing compact deadline.

### Finished library-scan reporting

`runLibraryScanAsync` reduces a completed scan workflow to one shared `LibraryScanOutcome` so frontends post a single verdict, severity, and retention lifetime to `NotificationService` instead of deriving independent summaries:

| Verdict               | Condition                                                                                           | Severity  | Lifetime    |
| --------------------- | --------------------------------------------------------------------------------------------------- | --------- | ----------- |
| `UpToDate`            | Planning found nothing to apply.                                                                    | `Info`    | `Transient` |
| `Complete`            | Plan applied with no missing or failed items (stale items deferred to a later scan are not errors). | `Info`    | `Transient` |
| `NeedsReview`         | Plan applied with missing tracks, or notices accompany an otherwise clean or current library.       | `Warning` | `History`   |
| `CompletedWithErrors` | Plan applied with one or more item failures (outranks missing tracks).                              | `Warning` | `History`   |
| `Unreadable`          | Planning found only errors; nothing applied.                                                        | `Error`   | `History`   |
| `Failed`              | Workflow failed, or an actionable plan returned no apply result.                                    | `Error`   | `History`   |

Moved files and filename or directory spelling updates both count as informational relinks. The outcome reduction logs the plan summary, logs every notice once as a warning, and logs unreadable-only plan issues (since no apply pass ran), without duplicating per-item failures already logged during apply. Formatted notification text stays within the runtime UTF-8 notification budget and includes at most five CUE issues plus an omitted-issue count, while `LibraryScanOutcome` and the log retain all issues. When `FastBootstrap` mode deferred audio-identity indexing, `shouldBackfillAudioIdentity` is set and the calling shell must schedule the backfill after presenting the scan outcome.

## Subsystem contracts

- [Interactive localization](localization.md) — locale admission, immutable ICU catalog construction, fallback chains, and WinUI MRT projection.
- [Presentation text semantics](text-catalog.md) — authored-copy versus external-data boundary, open-ID fallbacks, locale-neutral notation, and Chinese metadata terminology.
- [Track browsing and layout](track-browsing.md) — List-navigation tree recovery, `TrackPresentationSpec` grouping/sorting/collation, per-List presentation preferences, and column layout solving.
- [Filtering and completion](filtering-and-completion.md) — Quick versus Expression filter resolution, live library vocabularies, romanized alias matching, and filter-to-List draft derivation.
- [Track and List-order authoring](authoring.md) — revision-bound Properties, scoped Credits, custom metadata, and Tag sessions, plus Saved-List manual-order capabilities and gestures.

Neighboring contracts live in [workspace](../workspace.md), [interactive session lifecycle](../session-lifecycle.md), [application shell](../shell.md), [library structure](../library/structure.md), and [query evaluation](../query-evaluation.md).
