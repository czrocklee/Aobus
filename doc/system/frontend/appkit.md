# AppKit desktop

The macOS AppKit slice (`frontend/macos-appkit/src/`, see [macOS native desktop slice](../../development/macos.md#native-desktop-development-slice)) composes native AppKit windows, menus, sheets, and `MediaPlayer` integration around `LibrarySession` and `AppRuntime` without layout documents.

## Session, window, and scan lifecycle

`AobusDesktopDelegate` coordinates presentation owners over `LibrarySession` ([interactive session lifecycle](../session-lifecycle.md) and [desktop library lifecycle](../desktop-library-lifecycle.md)):

- **Window close versus Quit / library switch:** closing the main window hides it without releasing `LibrarySession`, after any open editor discard confirmation and attached sheets settle. On Quit or an accepted different-root open, editor sheets settle first, `MediaPlayerAdapter` closes command admission, and presentation owners (`LibraryBrowser`, `TrackInspector`, `PlaybackBar`) detach while borrowed models remain alive before `LibrarySession` tears down or cancels an active scan.
- **Initial scan and `File → Scan Library`:** creating a session on startup restore or explicit open (including `--library`) starts an initial scan only if the database marker is absent; reselecting the active library retains the session and any in-flight scan without rechecking the marker. While a scan runs, menu validation disables `File → Scan Library` and direct requests are ignored without posting busy notices or queueing retries; completion clears the scan flag and fires library invalidation before posting the outcome to `NotificationService`.

## Browser, seek slider, completion, and MediaPlayer

- **Library browser (`LibraryBrowser`):** borrows `LibraryBrowserModel` without direct write authority (dropping tracks onto a writable List delegates to `AobusDesktopDelegate` to open the membership flow; `LibraryEditorModel` posts `listMembershipEditNotification` on status replies, keeps operation errors inline, and suppresses late posts after retirement). Sidebar selection follows workspace focus immediately, while the table retains its rendered view's selection until the new view renders; header sort clicks name the rendered `ViewId` and become no-ops if workspace focus has already moved.
- **Playback seek (`PlaybackBar`):** pointer drags preview against the captured `PlaybackOccurrenceId` and duration, submitting one guarded final seek on release only if the value changed. Playback replacement, loss of seekability, or an external position-revision bump mid-drag snaps the thumb to the new position and fences remaining tracking callbacks; `LibrarySession` re-verifies the revision at dispatch. Unmodified Left/Right keys queue relative steps against live `elapsed()`.
- **Text completion (`EntryCompletionAdapter`):** maps UTF-8 replacement byte spans to exact UTF-16 field-editor ranges (`Tab` accepts anywhere; `Return` accepts only in search fields; `Escape`, caret/selection moves, or app deactivation dismiss). Acceptance is refused during marked IME composition, live selection, disabled/read-only state, invalid UTF-8 conversion, or stale source/caret state, and each owner detaches its adapter before retiring the field or `CompletionService`.
- **Now Playing and remote commands (`MediaPlayerAdapter`):** registers `Play`, `Pause`, `Play/Pause`, `Stop`, `Previous`, `Next`, and `Change Playback Position` while explicitly disabling all other native commands. Callbacks use revocable admission without retaining `LibrarySession`, returning `NoActionableNowPlayingItem` synchronously when a command is unavailable. Main-thread delivery rechecks live transport, occurrence, and [primary Play](../playback/application-commit.md) focused selection (treating duplicate `Play`/`Pause` as handled without resetting the clock anchor). `Change Playback Position` validates `[0, duration]` against the captured occurrence and truncates sub-end positions to milliseconds. Now Playing updates preserve the elapsed clock anchor across metadata/artwork-only refreshes and clear when idle without a deferred-resume track or on retirement.

## Track Properties, Credits, and sheet settlement

`TrackInspector` reads owning per-kind credit sections from a short-lived [detail projection](../library/sources-and-projections.md) without holding a read transaction across UI updates; missing tracks are omitted from display aggregates, whereas opening **Edit Properties…** (including from the compact inspector sheet, which closes before the Properties sheet attaches) requires every captured target to exist.

- **Single-snapshot draft (`LibraryEditorModel`):** captures one `TrackAuthoringSession` binding alongside ordinary fields, tags, and complete per-kind Credits ([authoring](../presentation/authoring.md)), with `AobusTrackCreditsEditor` acting as an inline child of that draft (sharing the Properties sheet and taking over `Return`/`Escape` key equivalents while active, blocking parent Save and programmatic Save). Before building a patch, Properties Save asks the active native control to commit editing; if a tag token fails to commit, the sheet keeps the draft open without submitting a partial patch. Tag clipboard operations transfer raw tag names rather than `#` query syntax.
- **Stale drafts and close confirmation:** `Busy` preserves the draft for retry; any intervening library commit marks the session stale and freezes controls without an inline Reload button — refreshing requires closing and reopening Properties. Closing with dirty ordinary/tag edits or an active Credits child that differs from its baseline prompts discard confirmation (detaching completion adapters before retiring the model on confirm); window close and Quit join that confirmation and any pending Save settlement. AppKit provides no Credits Undo bar.

## Related documents

- [Frontend composition](README.md)
- [Interactive session lifecycle](../session-lifecycle.md)
- [Desktop library lifecycle](../desktop-library-lifecycle.md)
- [Track and List-order authoring](../presentation/authoring.md)
- [macOS development](../../development/macos.md#native-desktop-development-slice)
