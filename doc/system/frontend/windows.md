---
id: shell.windows-desktop
---

# Windows desktop shell

## Scope

This specification owns the native WinUI 3 shell and session: Modern and Classic presentation, library-switch adaptation, track-table interaction and Properties, output, Soul, theme reload, and Windows media integration.
[Windows library workflows](windows-library-workflows.md) owns active-session scanning, YAML transfer, List authoring, membership, saved order, and their modal lifetimes.

It does not redefine the [shared desktop library lifecycle](../desktop-library-lifecycle.md), its [private successor arguments](../../reference/application/desktop-successor-protocol.md), library scan semantics, playback engine behavior, or the exact Windows YAML fields. Those remain with their shared owners and the [Windows desktop state reference](../../reference/windows/desktop-state.md).

## Code boundary

The [system architecture](../overview.md) defines the runtime-to-UIModel-to-frontend dependency direction. The [application shell architecture](../shell/README.md) owns shell composition. Cross-desktop root, startup, protocol, and detached-launch rules live in the shared desktop-launch library; shared presentation policy lives under `app/include/ao/uimodel/`. Windows-only lifecycle effects, policy, XAML, controls, and adapters live in the Windows-only WinUI library under `app/windows-winui/`, while `aobus-winui` is the thin final-link and deployed-resource target.

## Terminology

- **Library session**: the library-bound owner of one runtime, settings, scan workflow, and playback-command surface; one process-lifetime `LibraryWindowSession` owns it together with its `MainWindow`.
- **Modern**: the default integrated-title-bar shell with navigation, track list, inspector, and persistent Now Playing area.
- **Classic**: the system-title-bar, high-density shell with menus, toolbar, library tree, property panel with artwork, status bar, and GTK-compatible playback-strip order.

## Invariants

- One process owns at most one `LibrarySession`, one unique runtime, and one main window; opening a different root replaces the process rather than adding another graph.
- A different-root restart prepares the still-live graph by checkpointing state and terminally retiring playback persistence. Retirement failure leaves that graph usable and launches no successor.
- The successor does not restore playback or admit playback writes until its selected root is durable. A failed root commit preserves the prior live settings snapshot, permanently seals playback writes, and posts the shared [unsaved-library-switch report](../desktop-library-lifecycle.md#launch-and-activate-the-successor), which also takes the status line it shares with the [initial scan](windows-library-workflows.md#scan); the successor continues with its in-memory root, so the previous library opens on the next launch. When a newer version saved the desktop settings, no previous library opens on the next launch either; the settings' startup warning already says that this version keeps no startup library, so the session posts no unsaved-library-switch report.
- Switching shells changes presentation only; it neither scans the library nor interrupts playback or an admitted library task.
- The current output route remains Runtime state. Both shells select it through
  the same UIModel output-device model used by GTK and TUI.
- All runtime and UIModel callbacks that touch XAML state execute through the window dispatcher.
- Replacing track-table items suppresses native selection publication, restores the Runtime-owned selection, and keeps the top visible track anchored by stable id whenever it survives the replacement.
- The window detaches its observers and controllers before its session destroys the unique runtime.
- Modern is the first-run shell. Both shells follow the effective Windows light or dark theme unless semantic theme tokens override their surfaces.
- Windows shell copy, dynamic status templates, and column labels resolve through the WinUI resource system. The presentation picker consumes shared UIModel captions. Library metadata, device names, paths, and diagnostics supplied by lower layers remain data rather than resource identifiers.
- The track table remains usable at every supported width. The inspector collapses before navigation; narrow layouts also collapse navigation.
- Soul radius, anchor geometry, brand colors, aura interpretation, gradient stops, and animation periods come from shared UIModel constants. Theme YAML cannot replace them.
- A shell mode may apply a positive stroke width and inner-glyph scale to fit its allocated control size without changing those shared brand and motion constants.
- One main window presents at most one track-properties dialog, and the dialog never retargets its captured selection after it opens.
- The window admits one modal workflow across Properties, List authoring, and library transfer, and blocks workspace-history gestures while it is active; the [workflow contract](windows-library-workflows.md#shared-workflow-and-modal-admission) owns the exact admission and cancellation rules.
- A callback-admission token reports only whether its generation is current; it does not retain raw window, session, coordinator, or dialog memory.

## State model

The shell mode is `modern` or `classic`.
Responsive state is derived from the current client width.
Below 720 effective pixels navigation uses the minimal overlay presentation and the inspector is available as an explicit overlay.
From 720 through 1119 navigation uses the compact presentation and the inspector remains an explicit overlay.
At 1120 or wider navigation is expanded and the inspector is inline.
In Modern's minimal presentation, the workspace toolbar remains below the native
Back and pane-toggle controls. NavigationView owns that chrome clearance; the
compact and expanded presentations return the reserved band to the workspace.
The open/close toggle's hit target stays inside the navigation pane and does not cover the first track-table header.
Below the wide tier the browser summary yields its space to the filter. At the
narrow tier the Now Playing artwork and text yield their space to transport,
time, volume, and overflow commands.

Library reads, playback, runtime resources, commands, and activity status always derive from the same active runtime.
After registering providers and before binding controls, WinUI submits the saved output preference if it identifies a backend, endpoint, and profile. WASAPI has no empty-id default. An incomplete WASAPI preference leaves normal discovery in effect without erasing the setting or failing startup.
A complete request for an unavailable route remains binding: a track start cannot substitute another endpoint, but the picker allows an explicit change. Runtime owns the [pending route and interrupted playback](../playback/application-commit.md#snapshot-borrowing-and-output-intent).
An ordinary startup starts playback-session observation and restores listening
intent after workspace and providers are ready but before controllers bind. A
successor startup instead begins in `AwaitingRootCommit`; commit success moves
it to ready observation, commit failure moves it to the runtime write seal, and
terminal parent preparation moves it to retired.

Soul frame updates run only while the control is loaded, its app window is
visible and not minimized, and playback requires animation. Window focus alone
does not pause an otherwise visible animation. The separate [Soul window](../../../app/windows-winui/playback/FullscreenSoulWindow.h) owns its own control and playback binding. Showing it again activates the existing window; closing it releases the binding without stopping playback. Retiring the main window closes any open Soul window before releasing the playback service.
Modern applies the compact control-local values `strokeWidth: 5.0` and `glyphScale: 0.85`, and renders the Play/Pause glyph independently of the rotating ring so it remains upright.
Classic renders a 32 by 32 glyph-free Soul with the shared default stroke width independently from its ordinary Play/Pause and Stop buttons.

## Commands and transitions

Selecting Modern or Classic saves the selection and updates title-bar ownership before showing the selected shell. Existing list selection, library data, and playback continue.

Track Details shows the inspector and, given again, hides it. Both shells offer
it: Modern in the browser summary bar, Classic in the View menu. Until it is
given, each presentation answers for itself: an inline inspector shows and an
overlay stays hidden. Once given, the request holds across width changes and
shell selection for as long as the window lives, and is not persisted. A hidden
inspector returns its width to the workspace. A shown overlay covers the
workspace at the inspector's persisted width without taking width from it, does
not take the pointer, and keeps following the selection underneath.

Open Library uses the Windows folder picker initialized from the current `AppWindow` id.
Selecting the already active filesystem directory, including an equivalent
alias, is a no-op.
A different-root request is accepted once and posted to the application dispatcher; the picker coroutine returns before destructive work begins.
That dispatcher turn runs the [shared parent preparation and release](../desktop-library-lifecycle.md#prepare-and-release-the-parent): Windows captures window and workspace state best effort, and a terminal-retirement failure is reported in the still-usable window before returning to the running phase. Successful release destroys `MainWindow`, `LibrarySession`, its runtime, and application-state stores before launching the exact current executable and exiting.

In the successor, native window and process-wide playback adapters become active before the copied desktop-settings candidate is saved and installed. This is WinUI's effect boundary for the shared [strict startup and durable-root gate](../desktop-library-lifecycle.md#launch-and-activate-the-successor); target construction, idle startup, permanent playback-write sealing on commit failure, and no rollback follow that contract.
There is no live-runtime exchange inside `LibrarySession`. Initial scan, Rescan, and scan cancellation during a root switch follow the [active-session scan workflow](windows-library-workflows.md#scan); scan failure does not roll back an active root.

Both shells expose the same [import/export](windows-library-workflows.md#import-and-export), [List tree and navigation](windows-library-workflows.md#list-tree-and-navigation), and [List authoring](windows-library-workflows.md#create-and-edit-lists) workflows. Shell switching preserves admitted work, and committed library publication—not an optimistic native refresh—updates their results.
At startup WinUI attaches the restored active view, including its exact presentation. Only when there is no restored active view does it open All Tracks using the [ordinary sidebar default](windows-library-workflows.md#list-tree-and-navigation).

The track list supports extended selection, keyboard navigation supplied by
`ListView`, double-click playback, native recycling, and sortable headers backed
by sortable runtime fields. Double-click playback targets the row under the
gesture regardless of any existing multi-row selection.
Headers and row cells are generated from the active presentation. Per-list
width, order, and visibility follow the [shared column policy](../presentation/track-column-layout.md).
A header edge resizes its column, a header context menu moves it, and the
Columns menu toggles visibility without changing saved widths or positions.
The menu rejects hiding the last visible field in the current presentation.
A restored layout or presentation switch can still leave a nonempty table with
no visible columns. The table then shows **No track columns are visible in this
presentation.** and a **Columns...** button that opens the same menu. Showing
the prompt or opening its menu does not change stored visibility or clear the
rows. Checking a field explicitly shows it and dismisses the prompt.
The header arrow marks only the clicked [column override](../workspace/navigation.md#sort-a-view-by-column), not the preset's leading sort and not another column that shares its order key. Clicking the marked header reverses that override; clicking another sortable header, including such an alias, replaces it and starts ascending.
The shared width solver uses the current viewport, and a single horizontal
surface keeps headers and rows aligned when minimum widths overflow.
When the fields and widths stay the same, sorting updates the arrow without replacing the header controls or moving focus off the clicked header.
Replacing the row source restores the still-projected selected track ids as display-index ranges, without reading each selected row or changing which track has playback priority. If the viewport is at the top and nothing is selected, the refresh shows the new first row. Otherwise it anchors to the already realized top row's track when that track remains, rather than reading an unrealized index from the source being replaced. An explicit reveal still takes precedence.
A retired row source retains only the rows still in its cache. An uncached read of that retired source does not query the replacement projection. Row gestures affect selection, playback, or track menus only after the table finishes binding the current source and restoring selection; a row still visible from a retired source cannot act on the track now at that position.
Presentation grouping inserts non-playable group headers through a display-index adapter. Playback captures a flat effective sort, not the grouped section order or the display index.
Group headers are not selectable tracks. A header-only native selection keeps the
Runtime-selected tracks; mixed selection and Select All retain only valid tracks,
while a genuine clear still empties the selection.
An explicit UI Automation Selection query on the list returns providers for selected tracks in the current projection, including virtualized rows. SelectionItem events identify the tracks whose selection changed, not intermediate changes while correcting group headers or restoring a selection. For a bulk change, or when replacing a row source with selected items, the list raises Selection Invalidated so clients can query the new providers. Sending that notification does not fetch every selected row.
The presentation menu resolves built-in and restored custom presets through the shared catalog and picker policy.
An explicit named choice submits the complete spec to Workspace with history recording.
Only after Runtime accepts it does the picker pin that choice for the base List. Rejection reports an error and changes neither view, history, nor pin. Back and Forward restore the recorded spec, not the current pin.
A [column-header sort](../workspace/navigation.md#sort-a-view-by-column) updates the live view without adding a history entry or replacing the saved preference. The presentation button keeps the original preset name. Choosing that preset again clears the override.
A successful header sort requests the [coalesced workspace save](../workspace/session.md#frontend-lifecycle-integration). A refused sort does not.
An unavailable custom preset uses its canonical hexadecimal key as the active caption. That bare id is not the localized missing-pin row. The button's tooltip and accessible name retain the complete label when its allocated layout space constrains the painted text.
The Reveal Current Track command (default `Ctrl+L`) uses [source-first workspace navigation](../workspace/navigation.md#navigate-to-the-playback-source). WinUI adopts the destination view before selecting the track and resolving its scroll position. If the track has been removed, it cannot be revealed. An explicit view-targeted reveal instead uses the supplied destination; it does not bypass that view's filter to scroll a hidden row.

Quick Filter adapts the shared completion and filtering policy. Its [Create List action](windows-library-workflows.md#create-and-edit-lists) enters the ordinary List workflow with the resolved expression.

Properties is available for a non-empty track selection from the row context menu, the Modern overflow menu, the Classic View menu, and the fixed window-local `Alt+Enter` accelerator.
Right-clicking an unselected track selects it before presenting the row menu; group headings do not expose track authoring.
Opening Properties captures the current stable track ids, binds one revision-bound `TrackAuthoringSession`, and copies ordinary fields, tags, custom values, and complete per-kind Credits from the same short-lived snapshot, released before installing controls.
The native dialog projects the shared compact form: ordinary built-in metadata and common custom values are editable, mixed values are identified without becoming replacement text, tags common to all targets can be added or removed, new custom keys can be added, and technical audio properties remain read-only.
For writable **built-in** fields in a batch, typing a replacement stages it for all targets, while erasing it preserves each original value. Only the separate control naming the field and track count stages a clear. This [built-in field rule](../presentation/metadata-editing.md#built-in-metadata) does not turn custom values or Credits into scalar metadata edits.
Credit category fields are read-only first-name/count previews; category/all-kind actions open the shared scoped list model.
The native Credits child has name/role inputs with suggestions, add/delete and within-kind move controls, and an all-kind-only kind selector.
Its all-kind Add selector starts at the shared default kind, and each row command sets a row-specific automation name.
Mixed scopes require explicit replacement intent; Clear is a separate scope-labelled action. Invalid rows retain draft/focus/errors and disable child Save.
Child Save stages only the Properties draft. Sequential scopes overlay one pending replacement, and reopening uses that pending state plus the captured baseline, not a new snapshot.
An active child blocks parent Save, including programmatic metadata/tag submission; final Save commits one composed patch.
Metadata, tag, custom-key, scoped credit-name, and global role suggestions use the active runtime completion vocabulary.
Unadded text in the tag or new custom key/value inputs blocks Save, including when other fields are ready. An inline hint tells the user to add or erase the unfinished input. Doing so removes that block without discarding other edits. Closing with unfinished input requires a discard decision.
Save is disabled for an unchanged or invalid draft and prevents the dialog's default synchronous close while work is pending. Submitting freezes every mutable built-in, tag, custom-metadata, and suggestion control and rejects repeated Save routing; accepted submission stays frozen through the native deferred close.
If a write returns `Busy` while the binding is still current, the user can retry. An invalid field takes precedence over the retry message. Correcting it restores the retry message if an edit remains; reverting the last edit removes the message. If the binding became stale during the write, the dialog offers Reload instead of suggesting a retry.
Stale or unavailable bindings keep all mutation disabled. A failed write keeps its specific error and the Reload action visible even when the form is scrolled. Reload requires an explicit discard decision before replacing the draft for the captured targets. Cancel or Escape during that decision keeps the draft open; it does not turn Reload into a request to close. If a confirmed reload cannot bind the targets, the discarded controls are replaced by an unavailable form showing the error. There is no automatic merge or rebind.
Closing with pending changes or an active child whose draft differs from its baseline follows the same discard decision; an unchanged child closes without it. The Credits child is inline in the existing dialog, not another `ContentDialog`.
Window retirement closes the dialog and suppresses late completion before releasing its runtime and selection owners.
WinUI provides no scoped Credits Undo offer.

The selected-row menu also offers [membership and saved-order actions](windows-library-workflows.md#membership-and-saved-order) over a captured stable selection.

The native row source reports the full display count and creates a row only when that index is read. Assigning the source does not enumerate the collection. It is read-only: membership and order stay with the projection. Its row cache holds at most 2048 entries.
Category table cells own only first-name text/count projections and render localized `+N` including duplicates; sorting/grouping uses the primary name, not all-credit membership.
Inspector Credits use complete owning sections, displaying every name/kind/role and independent per-kind mixed state. Its all-kind/category edit actions open Properties at the requested scope.
Both shells pin the selection's cover above the scrolling Inspector fields. Classic uses a smaller size cap than Modern. Now Playing instead follows the playback track, including a restored track before playback resumes. [WinUI cover delivery](../resource/cover-art-delivery.md#winui) owns the shared cache, placeholder states, and cancellation rules.

The Classic playback strip is ordered Soul, Play/Pause, Stop, Seek, Time, Volume. Clicking Classic Soul opens output selection, right-clicking opens the system menu, holding opens a full-screen Soul surface, and hovering describes the audio pipeline.

Modern Soul handles right-click, hold, and hover like Classic Soul. Its click instead follows [primary Play policy](../playback/application-commit.md#primary-play), as does Classic's separate Play/Pause button.

Both shells bind a [seek drag](../playback/README.md#position-and-keyboard-seeking) to the pointer captured by the slider or its template part. A release or capture loss from another pointer cannot end it. If the owner is canceled or the slider detaches mid-drag, the control discards its preview rather than committing a position.

Enabled, engaged shuffle and repeat icons use a live accent theme resource in
their element's resource scope. The icon style keeps the accent independent of
the native button's hover and pressed foreground states. The repeat glyph and
engagement reflect its mode; Repeat One has a distinct glyph from Repeat All.
Tooltips and accessible names use the shared command labels (“Repeat” in English
for repeat), not Off/All/One announcements.
Off or unavailable transport releases the engagement icon style and
inherits the native button foreground, including its disabled state. Command
availability and native button activation remain unchanged.

Selecting an output row in either shell submits its backend, device, and profile
ids through the shared UIModel selector and updates that exact requested tuple
in memory. The selector performs no synchronous settings write; the next
ordinary settings checkpoint persists the preference without replacing it with
the engine-confirmed Runtime snapshot. Presentation rows and operating-system
device names are not persisted.

### How SMTC availability follows playback

The SMTC bridge attempts the initial button and metadata updates before enabling the native session. The availability subscription updates buttons, including Play on selection-only changes. Playback snapshots update transport status, title, artist, and album; when the cover changes, the bridge requests replacement artwork asynchronously. The two updates have independent optional-WinRT boundaries: failure of either does not suppress the other or prevent initial enablement.

SMTC advertises Play during active playback or when the [shared Play target policy](../playback/application-commit.md#primary-play) allows resume or start. Pause is advertised when there is a current track; Stop, Next, and Previous follow `PlaybackActions::isEnabled()`. Other buttons are ignored.

The native press handler queues delivery without retaining the window's controls. On the dispatcher, a still-live bridge uses the same `PlaybackActions` as the window's transport controls against the current transport and focused selection. A press has no playback-result reply; repeated Play during active playback and repeated Pause while paused leave transport unchanged.

## Failure and cancellation

Folder-picker cancellation makes no change.
Before terminal playback retirement succeeds, a preparation failure leaves the
old process as the active retry target. Once preparation succeeds and release
begins, the old process is not a rollback target.
The restart coordinator attempts the successor launch after an explicit release operation either completes or throws an ordinary exception: the parent is exiting either way, so a half-released dying parent is not observable while a successor that never starts costs the user their session.
If the user closes the old window after restart is queued, the already-retired window/session pair counts as completed quiescence; the queued coordinator still launches the successor and exits the parent.
An exception that violates a destructor or other no-throw teardown boundary is instead an invariant fault and enters the process terminate boundary before successor launch; it is not a recoverable release result.
Native process-creation failure is reported by the already-retired parent,
which then exits. The shared launcher does not inherit unrelated handles and
preserves UTF-8 arguments across native quoting, including whitespace, quotes,
Unicode, and trailing backslashes.
Target validation, open, and window-activation failures are reported by the successor, which exits without changing the prior durable root.
A later ordinary launch may therefore reopen that prior root.
Scan and library-modal failures follow [Windows library workflows](windows-library-workflows.md). Retirement closes callback admission before requesting cancellation and retains callback dependencies through settlement; cancellation alone never proves that owners can be destroyed.

WinUI lifecycle cleanup calls window close, timer stop, routed-handler removal, popup or flyout retirement, and property detachment directly on the owning dispatcher thread.
The frontend does not catch those calls merely because teardown is in progress: a failed HRESULT after the owners have met their thread and lifetime contracts is an invariant or native-runtime fault, and continuing through a partially retired graph is not a supported recovery path.

An optional WinRT operation may degrade only when its fallback is already complete and the failed operation leaves no callback or lifetime obligation behind.
That boundary catches `winrt::hresult_error`, records its message and HRESULT in the application log, and preserves the fallback; allocation failure and non-WinRT C++ exceptions continue to the ordinary exception boundary.
Mica uses the solid theme as its fallback, while final SMTC metadata disablement may be abandoned after command admission, subscriptions, and artwork work have already been retired.
If application logging itself is unavailable, the diagnostic boundary writes a debugger fallback; terminal application exit separately falls back to posting the native quit message.

Theme reload parses and validates a complete candidate before applying resources. A missing theme file uses built-in/system values. Any other read, syntax, token, type, or color failure keeps the last valid theme and displays the exact diagnostic.

Late cover-art results, late runtime events, and callbacks delivered after shell teardown are suppressed by generation, cancellation, or subscription lifetime.

## Persistence and versioning

Window placement, shell mode, library root, and pane sizes belong to the versioned Windows `desktop` group. Inline navigation and inspector boundaries are draggable, save their widths after a completed drag, and reuse those widths in both shells.
Window placement saves the native restored rectangle independently from the
maximized state, so saving while maximized does not replace them with maximized
screen bounds. Native capture floors undersized restore dimensions to the
[persisted minimum](../../reference/windows/desktop-state.md#surface) before
installing live settings, without resizing the current window.
Per-list presentation choice and column state use the shared `trackView.presentations` and `trackView.columnLayouts` groups.
Track-property drafts and dialog state are not persisted; accepted metadata, custom metadata, and tags use ordinary library mutation. [Library workflows](windows-library-workflows.md#persistence) owns List and transfer state and their persistence boundaries.
The global `desktop` group and the two per-library presentation groups have separate writers and save boundaries. Each presentation store saves only its own group in `winui_layout.yaml`, preserving siblings; a desktop-settings checkpoint does not atomically commit all three groups. `windows-theme.yaml` remains independent.
`LibrarySession` restores the per-library workspace before controllers bind and checkpoints it with Windows settings changes and at shutdown.
The [workspace checkpoint](../workspace/session.md) captures each view's exact presentation, including its sort.
`LibrarySession` owns the process-global `windows-playback.yaml` store separately from desktop settings and passes it to `AppRuntimeOwner::open()` as a borrowed playback-store override. Its ordinary restore, successor durability gate, and parent retirement follow [desktop library lifecycle](../desktop-library-lifecycle.md). After a failed selected-root commit, later ordinary Windows settings checkpoints retain the prior root rather than retrying the failed target.
Exact paths, fields, defaults, validation, and versioning are defined by the [Windows desktop state reference](../../reference/windows/desktop-state.md).

## Frontend observations

Modern uses an integrated title bar, navigation, primary table, optional inspector, and persistent Now Playing surface. Classic uses a system title bar and dense desktop chrome. Neither visual treatment changes the runtime meaning of playback, output, selection, quality, or Soul aura.
Classic has no activity surface, so its status bar is the only presentation of a status message. The message takes the width the track count leaves; a longer message ends in an ellipsis, and its tooltip shows the full text.
Controls without text of their own still carry a UI Automation name. Glyph buttons take their tooltip, including each control that hides a notification; the activity strip's detail button instead carries its “View activity details” tooltip only while a real detail action exists. Its accessible name still takes the words the strip shows, or “Notifications” when nothing is active. A Soul takes the Play/Pause label when its primary click drives transport; when a layout action owns that click, it retains the “Aobus Soul” name. The shipped Modern and Classic layouts select those respective behaviors. Inspector section headers and navigation entries take the title they show. Track rows use the logical track title (or filename/id fallback), even when the Title column is hidden; group rows use their primary heading. The seek slider, pane boundaries, and column-resize grippers name what they adjust.
The activity detail button is enabled, hit-testable, and keyboard-focusable only
when there is detail content to open; otherwise it is disabled and its flyout is
detached, so UI Automation Invoke rejects the empty action instead of silently
doing nothing for an ordinary Info message. The strip's informational label and
status glyph take the window's `ButtonForeground` theme-resource styles, keeping
the message and idle icon at normal theme-aware contrast independent of the
disabled button chrome. The reserved idle notification entry remains visible;
retained details can still be opened from it after their compact notification is
hidden.

For explicit names known at construction, `platform/NamedControl.h` supplies
`makeNamed<T>(localizedName)`, returning the native WinUI type without a wrapper
or IDL boundary. Empty names violate its construction contract. It sets no content,
tooltip, style, or enablement. Text content and `LabeledBy` remain valid native
name sources; dynamic adapters own subsequent name updates. The layout registry
supplies an authored node id as AutomationId for diagnostics, never as a name fallback.
The explicit Windows naming gate checks resolved native names, including controls
created without the factory; it does not prove that a nonempty name is semantically correct.

WinUI packages the shared `note`, `vinyl`, and `equalizer` SVG sources plus the Soul brand mark and its license, even though the fixed Windows slot mapping currently selects only `monogram`, `vinyl`, and `equalizer`.
UIModel supplies style, monogram, and deterministic monogram foreground-color values; WinUI owns transparent XAML foreground rendering, responsive vinyl geometry, its current-theme-accent outer ring and one-third-diameter muted center label, and asset decoding.

## Implementation map

- [`app/windows-winui/BUILD.bazel`](../../../app/windows-winui/BUILD.bazel) owns the WinUI static library and thin `aobus-winui` executable boundary.
- [`App`](../../../app/windows-winui/App.xaml.h) owns the dispatcher, queued restart state, and [`LibraryWindowSession`](../../../app/windows-winui/app/LibraryWindowSession.h).
- [`LibraryWindowSession`](../../../app/windows-winui/app/LibraryWindowSession.cpp) owns one immutable window/session relationship and window-before-session release; [`LibrarySession`](../../../app/windows-winui/app/LibrarySession.h) owns one nested runtime graph, playback restore/admission, transactional selected-root commit, and the [active-session scan workflow](windows-library-workflows.md#scan). [`CallbackAdmissionGate`](../../../app/windows-winui/include/ao/winui/CallbackAdmissionGate.h) names dispatcher-confined owner/workflow generation admission without claiming owner lifetime.
- The [desktop-launch library](../../../app/desktop) owns common root, startup, protocol,
  and detached-launch rules. [`ProcessLauncher`](../../../app/windows-winui/platform/ProcessLauncher.cpp)
  owns real Win32 argument extraction and exact-executable discovery before
  delegating process creation.
- [`MainWindow`](../../../app/windows-winui/MainWindow.xaml) defines the window frame, its resources, its modal-owner admission rule, and the single region a shell is built into; [`ShellState`](../../../app/windows-winui/include/ao/winui/layout/ShellState.h) resolves its Windows-only responsive state, and the two shipped preset documents under [`app/windows-winui/layout/`](../../../app/windows-winui/layout) define both native shells.
- [`MainWindow.xaml.cpp`](../../../app/windows-winui/MainWindow.xaml.cpp) orchestrates shell switching, title-bar updates, theme application and shell rebuilds, window-state checkpoints, and the Open Library folder picker. [`MainWindowTrack.cpp`](../../../app/windows-winui/track/MainWindowTrack.cpp) holds track-specific code-behind; XAML and generated code-behind declarations remain at the target root because WinUI generated-file association requires them.
- [`NativeWindow`](../../../app/windows-winui/platform/NativeWindow.h) provides stateless Win32 helpers for handle lookup, window placement, and the system menu. The frame decides when to capture or restore placement and checkpoints settings through `LibrarySession`.
- [`MainWindowPlayback`](../../../app/windows-winui/playback/MainWindowPlayback.h) is a frame-owned adapter for menu transport commands and optional [system media controls](../../../app/windows-winui/platform/SmtcBridge.h). It takes playback services from the frame without depending on the concrete frame or library session.
- [`TrackListController`](../../../app/windows-winui/track/TrackListController.h), [`TrackItemView`](../../../app/windows-winui/track/TrackItemView.h), [`TrackDisplayIndex`](../../../app/include/ao/uimodel/library/track/TrackDisplayIndex.h), and [`IndexedTrackRowCache`](../../../app/include/ao/uimodel/library/track/IndexedTrackRowCache.h) own the grouped lazy table, selection reveal, and display/source index boundary.
- [`MainWindow.xaml.cpp`](../../../app/windows-winui/MainWindow.xaml.cpp) adapts playback reveal events to the window's own track list. Navigation and List-tree adapters are mapped in [library workflows](windows-library-workflows.md#implementation-map).
- [`TrackPropertiesPresenter`](../../../app/windows-winui/track/TrackPropertiesPresenter.h) owns the window’s current Properties dialog. The ordinary command captures the track-list selection; a detail Credits action uses the tracks and category captured by the detail control instead. [`TrackPropertiesCoordinator`](../../../app/windows-winui/track/TrackPropertiesCoordinator.h) owns the revision-bound editing session for that request, and [`TrackPropertiesAdapter`](../../../app/windows-winui/include/ao/winui/track/TrackPropertiesAdapter.h) keeps shared form and vocabulary mapping WinRT-free.
- [`TrackPropertiesCredits.cpp`](../../../app/windows-winui/track/TrackPropertiesCredits.cpp) owns parent-draft Credits integration and confirmed discard/reload; [`TrackCreditsEditorControl`](../../../app/windows-winui/track/TrackCreditsEditorControl.h) adapts scoped list controls without storage or normalization policy.
- [`TrackDetailControl.cpp`](../../../app/windows-winui/track/TrackDetailControl.cpp) renders complete per-kind Credits and routes edit scopes into Properties; [`TrackRowItem.cpp`](../../../app/windows-winui/track/TrackRowItem.cpp) formats compact row projections.
- [`TrackTable`](../../../app/windows-winui/layout/component/track/TrackTable.cpp) and [`ShellBuilder`](../../../app/windows-winui/layout/ShellBuilder.cpp) route row and shell menu actions. [`MainWindow`](../../../app/windows-winui/MainWindow.xaml.cpp) admits Properties only when no other modal workflow is active.
- [`CoverArtPlaceholder`](../../../app/include/ao/uimodel/presentation/CoverArtPlaceholder.h), [`ResourceByteMemoryCache`](../../../app/include/ao/rt/resource/ResourceByteMemoryCache.h), and [`CoverArtPresenter`](../../../app/windows-winui/image/CoverArtPresenter.h) own shared placeholder policy, runtime byte delivery, and WinUI presentation respectively.
- [`AobusSoulControl`](../../../app/windows-winui/playback/AobusSoulControl.h) adapts the shared [`AobusSoulViewModel`](../../../app/include/ao/uimodel/playback/soul/AobusSoulViewModel.h).
- [`OutputDeviceControl`](../../../app/windows-winui/playback/OutputDeviceControl.h)
  adapts shared [`OutputDeviceViewModel`](../../../app/include/ao/uimodel/playback/output/OutputDeviceViewModel.h)
  rows; [`OutputSelection`](../../../app/include/ao/uimodel/playback/output/OutputSelection.h)
  owns pure restore admission and fallback resolution;
  [`DesktopOutputSelection`](../../../app/windows-winui/include/ao/winui/app/DesktopOutputSelection.h)
  adapts that rule to Windows settings, while `LibrarySession` submits the
  resolved runtime command and checkpoints requested intent.
- [`ThemeCoordinator`](../../../app/windows-winui/theme/ThemeCoordinator.h) loads and validates the Windows theme override. [`SurfaceBrushes`](../../../app/windows-winui/theme/SurfaceBrushes.h) applies or clears frame theme resources and resolves authored shell surface brushes.
- [`StringResources`](../../../app/windows-winui/platform/StringResources.h) resolves dynamic authored copy from the same PRI resource system used by XAML `x:Uid`.
- [`WinUiErrorBoundary`](../../../app/windows-winui/include/ao/winui/WinUiErrorBoundary.h) owns optional-WinRT degradation and terminal diagnostic fallbacks; ordinary UI teardown does not use it.

## Test map

- [`ShellStateTest.cpp`](../../../test/winui/layout/ShellStateTest.cpp) protects Windows breakpoints and shell-mode behavior.
- [`ShellDocumentTest.cpp`](../../../test/winui/layout/ShellDocumentTest.cpp) protects the shipped presets' roles, including the Classic status message's claim on the status bar's remaining width.
- [`TrackDisplayIndexTest.cpp`](../../../test/uimodel/library/track/TrackDisplayIndexTest.cpp) and [`IndexedTrackRowCacheTest.cpp`](../../../test/uimodel/library/track/IndexedTrackRowCacheTest.cpp) protect grouping, source/display index mapping, and lazy row caching; runtime resource-byte tests protect shared cover delivery and stale-flight fencing.
- [`AobusSoulViewModelTest.cpp`](../../../test/uimodel/playback/soul/AobusSoulViewModelTest.cpp) protects shared geometry, colors, aura, periods, and frame gating.
- [`OutputSelectionTest.cpp`](../../../test/uimodel/playback/output/OutputSelectionTest.cpp)
  protects catalog-aware persisted-route admission and fallback resolution.
- [`DesktopOutputSelectionTest.cpp`](../../../test/winui/app/DesktopOutputSelectionTest.cpp)
  protects Windows startup resolution and the deferred-checkpoint preference update.
- [`DesktopSettingsYamlSchemaTest.cpp`](../../../test/winui/DesktopSettingsYamlSchemaTest.cpp) and [`ThemeTest.cpp`](../../../test/winui/ThemeTest.cpp) protect strict persistence and fallback.
- [`TrackPropertiesAdapterTest.cpp`](../../../test/winui/track/TrackPropertiesAdapterTest.cpp) protects control-kind projection, mixed-state preservation, edit parsing, command eligibility, Busy retry feedback, and vocabulary suggestions on every host.
- [`WinUiActivityStatusProbe.cpp`](../../../test/winui/probe/WinUiActivityStatusProbe.cpp) checks the native activity component's enabled states, theme resources, compact deadline, retained details, and flyout retirement.
- [`WinUiAutomationProbe.cpp`](../../../test/winui/probe/WinUiAutomationProbe.cpp) checks loaded controls in both shells and visited popups, including the presentation picker, workspace history, and count-only List preview. Its history checks call workspace commands, not keyboard or pointer gestures. The [native naming gate](../../development/windows.md#ui-automation-naming-gate) covers materialized controls, not unvisited UI, visual appearance, or assistive-technology acceptance.
- [`WinUiCreditsProbe.cpp`](../../../test/winui/probe/WinUiCreditsProbe.cpp) exercises native Credits controls, including automation-driven kind dropdown choice and row command names, parent staging, and guarded submission; the shared scoped editor/form tests own replacement and overlay semantics.
  Its Properties tag cases invoke the empty-name remove and restore controls, select suggestions through the native list, post Enter to the focused tag field, and invoke Add through its automation peer. They check exact saved names, rejection of a retired Add after reload, and one commit and publication per Save without changing unselected tracks. These paths do not exercise physical input.
- [Library workflow tests](windows-library-workflows.md#test-map) cover scan decisions, transfer reports, committed List refresh, and native saved-order accelerators.
- In addition to the [shared desktop tests](../desktop-library-lifecycle.md#test-map), [`DetachedProcessLauncherWindowsTest.cpp`](../../../test/windows/desktop/DetachedProcessLauncherWindowsTest.cpp) checks Windows argument quoting and pipe handle inheritance.
- [`DestructiveLibraryRestartTest.cpp`](../../../test/winui/app/DestructiveLibraryRestartTest.cpp)
  and [`SelectedRootCommitTest.cpp`](../../../test/winui/app/SelectedRootCommitTest.cpp)
  protect preparation failure, release-before-launch ordering, and fail-closed
  root candidate mutation.
- [`StartupWarningsTest.cpp`](../../../test/winui/app/StartupWarningsTest.cpp) protects the startup warnings' status line: their order, and that only an initial scan that did not fail gives the line back to them, once.
- [`CallbackAdmissionGateTest.cpp`](../../../test/winui/app/CallbackAdmissionGateTest.cpp) protects idempotent retirement and proves that renewing a workflow cannot make an old generation token admissible again.
- [`WinUiErrorBoundaryTest.cpp`](../../../test/winui/WinUiErrorBoundaryTest.cpp) proves that the optional boundary contains WinRT HRESULT failures without hiding ordinary C++ exceptions.
- WinUI-owned tests under [`test/winui/`](../../../test/winui) that
  need a native host are compiled only by the native Windows profile. Windows
  shell policy carrying no WinRT dependency - settings compatibility,
  output-preference resolution, root-commit sequencing, the startup warnings'
  status line, the component schema, and the keyboard-accelerator plan -
  compiles into the core test binary on every
  host, as do the shared desktop rule tests.
- Native Debug and Release `winui` builds protect the WinUI library, generated C++/WinRT, XAML, process launch, PRI resources, WASAPI, picker, and SMTC integration.

## Related documents

- [Windows library workflows](windows-library-workflows.md)
- [Interactive session lifecycle architecture](../session-lifecycle.md)
- [Desktop library lifecycle specification](../desktop-library-lifecycle.md)
- [Desktop successor protocol reference](../../reference/application/desktop-successor-protocol.md)
- [Playback session persistence specification](../playback/session-persistence.md)
- [Presentation architecture](../presentation/README.md)
- [List presentation preference](../presentation/list-preference.md)
- [Windows desktop state reference](../../reference/windows/desktop-state.md)
- [Use the Windows desktop](../../user/use-windows-desktop.md)
