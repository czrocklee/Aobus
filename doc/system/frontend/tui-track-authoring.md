---
id: tui.track-authoring
---

# TUI track authoring

## Scope

This specification owns the terminal frontend's full Properties editor and tags-only editor after the shell chooses an effective track selection.
It defines captured-target and revision binding, coherent preparation, modal input ownership, editor pages, metadata completion and validation, tag intent, stale/reload behavior, submission outcomes, and the lifetime of an admitted write through graceful exit.

The [TUI interaction specification](tui.md) owns formation and reconciliation of focus, marks, and visual selection; editor entry; workspace gesture retirement; exclusive-input precedence; and general exit checkpoint ordering.
Exact user-facing shortcuts and commands belong to the [TUI command reference](../../reference/tui/command.md).
Frontend-neutral patch and authoring-session semantics belong to the [metadata-editing specification](../presentation/metadata-editing.md), while runtime binding, atomicity, and outcome semantics belong to [library mutation](../library/mutation.md).

## Targets and coherent preparation

The full Properties entry (`e`, `:edit`, or `:properties`) and quick tag entry (`t` or `:tags`) each ask `TrackEditController` to open over the `selectedTrackIds()` supplied by the interaction layer.
The controller captures that vector once.
Nothing during the editor's lifetime adds, removes, or reorders those ids; changing the target set requires closing and opening a new editor.

Preparation is one attempt on the callback executor.
It opens one short-lived `LibrarySnapshot`, binds a `TrackAuthoringSession` against that snapshot over the complete captured vector, and copies every required field, per-kind Credits baseline, target identity, tag count, and suggestion from it.
The snapshot is released before editor installation, submission, or waiting; the owning baseline describes exactly the revision through which the draft can write.
Tags-only preparation omits the metadata/property form but retains target identities and tag membership.

An empty selection, a bind failure, and a revision mismatch all refuse without opening, each posting its own Warning.
A bind-time missing target reports the incomplete selection rather than a generic availability refusal; a target missing from the matching snapshot also refuses the complete selection.
A refusal changes nothing, and another open is refused while an editor or its prior submitted write is active.

The shell's [entry transition](tui.md#track-authoring-entry) retires transient gestures and completes any visual range without changing the captured target vector.

## Modal ownership and rendering

The full editor is composed as a centered modal over the live workspace using a dimmed backdrop.
The workspace remains visible but inert: every keyboard event and mouse gesture that reaches the open editor is consumed, including keys the editor does not use.
No root action, overlay toggle, or mouse gesture can run behind geometry the user cannot see.
The modal fills an `80x24` terminal and leaves the workspace visible around its bounded box on larger terminals.

Cover art is neither requested nor painted while an editor is active.
Kitty artwork is written outside FTXUI's cell buffer after frame flush, so the Kitty owner removes its image while an editor is active or exit is in progress instead of allowing it to paint over the modal.

Editor tabs, metadata fields, tag rows, completion candidates, and footer actions have rendered mouse targets.
Clicking inside an editable value places the caret at a grapheme boundary.
Wheel input navigates the active page or its completion list.
Mouse footer actions use the same confirmation, validation, and submission protocol as their keys; stale or submitting drafts cannot bypass those gates.
The header × control follows the same `Esc` protocol: it dismisses active completion or a nonempty tag query before requesting editor closure.
A dimmed Apply control consumes a click without requesting submission.
The read-only Properties and Tracks bodies support wheel scrolling and Up/Down, j/k, PageUp/PageDown, and Home/End navigation without row click actions; page movement uses the rendered viewport. Their tabs and footer controls remain clickable.

The full editor consumes outside clicks without dismissing itself.
Closing a clean full editor is immediate.
Closing or reloading a dirty full editor first asks for confirmation, and declining preserves the draft.
Confirmation and diagnostic text wraps to the modal width; recovery shortcuts occupy their own row so a long translation cannot truncate the key names.

## Full Properties editor

The full editor organizes authoring into `Metadata`, `Tags`, read-only `Properties`, and, for multi-track selections, `Tracks` pages.
`Tab` and `Shift-Tab` cycle forward and backward through available pages, except while the Credits child owns those keys for its controls.
Page changes preserve metadata and tag draft state while retiring page-local completion or query state.
Page editors retain their own baseline and draft values rather than borrowing the enclosing modal's members.

### Metadata editing and validation

Metadata editing uses direct keyboard input without checkboxes.
A passive changed indicator (`*`) marks edited rows, while an active indicator (`>`) highlights the focused row.
Typing into a field marks it for replacement; typing a common field back to its baseline removes the pending change.
Erasing the input clears an edited single-track field. In a batch it withdraws the replacement: each track keeps its original value, whether the field was common or mixed.
`Ctrl-D` stages a clear of the focused writable field. In a batch, the editor must show the field and target count; a stale-state diagnostic hiding that scope also blocks the shortcut. `Ctrl-G` restores just that field.
`Ctrl-U` and `Ctrl-K` delete text before or after the caret, and `Ctrl-W` deletes the preceding ASCII-space-delimited word.
Those edits preserve an untouched mixed field when its input is already empty; explicit clearing remains `Ctrl-D`.

Inline numeric validation uses the field codec, flags parsing errors, and disables save while preserving the raw draft.
Single-line values refuse control characters, U+2028, and U+2029 rather than sanitizing them, one `insert` call at a time.
FTXUI implements no bracketed paste, so a pasted string arrives as ordinary key events with its newlines as `Return` and cannot be refused as one unit.
A draft can be submitted only when it has effective intent and every included metadata field is valid.

### Metadata completion

Artist, Album, Album Artist, Genre, Composer, Work, and Movement query the runtime `CompletionService` synchronously on the event thread.
Category names are read-only previews; their completion belongs to the Credits child.
Non-empty typing or `Ctrl-N` requests candidates in an anchored popup.
`Up`/`Down` and `PageUp`/`PageDown` navigate candidates; `Enter` replaces the targeted field text through checked range replacement with `tryReplaceRange`; and `Esc` closes completion without dismissing the editor.

The candidate window contains six rows.
Arrow navigation moves the window only when selection leaves it; page navigation advances both selection and window by six rows, clamped at either end.
The metadata viewport follows the selected candidate while completion is open, including in a terminal too short to show the entire popup.
Clicking a candidate accepts that candidate through the same replacement path.

Every chord the popup declines—`Ctrl-S`, `Ctrl-R`, `Ctrl-D`, `Ctrl-G`, `Tab`, and `Shift-Tab`—closes it before the editor acts, so no confirmation prompt or switched page is drawn under candidates that still appear to own input.
Caret navigation (`Left`, `Right`, `Home`, `End`, `Ctrl-A`, `Ctrl-E`, `Alt-B`, `Alt-F`, `Ctrl-Left`, and `Ctrl-Right`) also closes completion rather than leaving candidates attached to an obsolete caret range.

### Credits list editing

Conductor, Ensemble, and Soloist rows are read-only previews of the first name plus a localized additional-entry count, including duplicates.
`Enter` or clicking a category preview opens the shared list editor with that kind locked.
The full Credits row (`Enter`, or `Ctrl-O` anywhere on Metadata) opens every kind with an editable kind control.
Neither route turns a preview string into a scalar mutation.

The focused detail pane opens the same child over the effective edit selection that Properties captures (the marked tracks, otherwise the focused track): `Ctrl-K` selects all kinds, while `1` through `9` select the first nine kinds in `CreditKind` order, Conductor through Engineer; Mixer, DJ-mixer, and Remixer are edited in the all-kind editor.
The focused pane lists the digit of Conductor, Ensemble, Soloist, and Performer, and of another kind only when the focused track has its credits; a digit opens its kind for the edit selection whether or not the pane lists it.
The Credits session begins on the prepared baseline before the Properties editor is installed, so a refused scope opens nothing and reports like any other refused open.
The pane displays those controls while focused, including when Credits are empty.
Its complete owning per-kind facts are cached by focused track and observed library revision, not materialized into table rows or reread on each redraw.
Detail rows retain every name, kind, and optional role; table rows retain only first-name/count projections.

The Credits child uses `Tab`/`Shift-Tab` to select Name, Role, Kind, Add, Delete, Move Up, Move Down, Replace Scope, Clear, Commit, or Cancel.
`Up`/`Down` select an entry; `Enter` activates a control.
Name and Role use the ordinary grapheme-aware input; `Ctrl-N` requests name completion for the selected kind or global role completion.
Completion arrows select candidates, `Enter` accepts, and `Esc` dismisses completion first.
Kind activation cycles every kind only in a full-scope editor and appends the entry to the destination section.
Move controls reorder only within the current kind.
Labels wrap and the focused control scrolls into view in constrained layouts.

Common scopes load their complete lists, including roles, order, and duplicates, even when other categories differ.
Mixed scopes start without a seeded draft and require the explicit Replace Scope action before editing; accepting an untouched empty replacement cannot clear them.
Clear is a distinct action under the visible scope and captured target count.
Validation retains the draft and focuses the first invalid row on Commit.
`Ctrl-S` accepts the child into the parent draft; it does not submit to the library.
`Esc` cancels only the child and restores the prior pending parent state.
Opening or cancelling emits no replacement.
Sequential accepted scopes overlay one pending replacement and reopen from that pending state, never from a fresh unrelated snapshot.

An active child blocks parent Apply and patch construction, even when tags or ordinary metadata are dirty.
After accepting the child, parent `Ctrl-S` submits Credits, metadata, and tags together through the captured session.
Busy and stale outcomes preserve the draft; `Ctrl-R` requires explicit confirmation before discarding a pending Credits replacement or an active Credits draft that differs from its baseline; an unchanged active child is not a dirty draft.

### Tags page

Every tag row starts with a three-state box showing what all captured targets would carry after submission: `[x]` for every target, `[ ]` for none, and `[~]` for only some.
A pending intent moves and colours the box immediately and names the change as `Add` or `Remove`.
Because the box shows destination rather than origin, only partly carried tags also show the `carried/captured` fraction.

Suggested library tags that no captured target carries follow the selection's own tags.
They need no separate heading because the empty box already reports their selection state.
Rows use the [shared tag display label](../presentation/metadata-editing.md#tag-display). The editor shows an empty-name tag only when at least one captured target carries it; it is never suggested.
The editor displays suggestions in [tag vocabulary order](../presentation/metadata-editing.md#tags), caps them at 50, and reports how many it omitted.
Draft-marked tags and exact query matches do not count toward the cap.

The query above the list is always live rather than a second interaction mode.
Printable input, `Backspace`, `Delete`, and caret navigation edit it; `Up`/`Down` and `PageUp`/`PageDown` move result selection.
The query filters the selection's tags, draft tags, and eligible library suggestions by substring before the suggestion cap is applied. Matching uses NFC and Unicode default case folding.
The query is not part of the draft; `Esc` clears a nonempty query before requesting editor closure.
A query wider than the modal scrolls horizontally to retain the caret and remains one line tall.

Accepting an existing tag preserves its stored spelling. A valid query offers a trailing creation row only when it is neither empty nor ASCII-whitespace-only and has no exact match after normalization and case folding.
Creation normalizes the new name to NFC without changing case or stripping surrounding spaces.

For tags with nonempty names, `Enter` advances only through intents that would write something:

- when no target carries a tag: `AddToAll`, then baseline;
- when every target carries it: `RemoveFromAll`, then baseline;
- when only some carry it: `AddToAll`, `RemoveFromAll`, then baseline.

An empty-name tag toggles only between `RemoveFromAll` and its original membership, even when only some targets carry it. Restoring the baseline cancels the pending removal; it does not add the tag to other targets.

Activating a selected existing match edits that tag rather than creating a new one. A created tag joins the captured tags rather than the suggestions.
Committing an intent clears the query and keeps selection on that tag; `Ctrl-G` restores the selected tag to baseline.

## Tags-only editor

The quick tag entry uses `TrackEditorMode::Tags` in the same controller, captured session, invalidation, reload, and submission lifecycle as the full editor.
It presents a compact centered popover without the full editor's page strip and excludes metadata from its patch.
When available height is below 12 rows, it omits the single-track subtitle and navigation hints so the query and submission/recovery controls remain available.
Narrow rows prioritize the tag name and intent checkbox over membership count and status text, preserving readable names before and after intent changes.
At 80 columns the maintained locale labels fit on one action row; narrower terminals may stack the actions.

Query and result focus are distinct.
Space toggles a focused result, while spaces entered with query focus remain text.
Arrow or page navigation returns focus to results, and wheel input moves result focus.
`Tab` and `Shift-Tab` switch focus between query and results.

`Enter` applies the pending tag patch.
With query focus it first adds an offered new name even when partial matches also exist; with result focus it creates only from the selected creation row.
An exact search match alone never changes an existing tag.
A clean `Enter` closes without writing.

`Esc`, the exit footer, or an outside left press cancels the draft directly, without the full editor's discard prompt.
The footer says Close for a clean view and Discard changes when tag intents or an offered new tag would be lost.
`Ctrl-R` reloads the same targets only in Failed or Stale state, where the footer advertises recovery; while Ready it preserves the draft.
During submission, all dismissal and editing input remains blocked.

## Stale state and reload

The retained session's invalidation signal is observed on the callback executor.
It changes a Ready editor to Stale, disables Save, and preserves the raw draft.
Any effective library commit can invalidate the session, including a commit unrelated to the captured tracks.
Invalidation while a write is in flight is ignored because that write reconciles its own binding and reports its terminal result.

`Ctrl-R` runs the same one-attempt preparation against the complete captured id vector and retains the current editor mode.
A successful reload replaces the baseline, raw inputs, and session together.
A failed reload preserves the previous draft and reports its diagnostic.
No draft is ever reattached automatically to a fresh session, and no reload retargets the editor to the current workspace selection.

## Submission and outcomes

`Ctrl-S` in the full editor and the apply path in tags-only mode build one `TrackPropertiesPatch` and submit it through the retained session with `submitPropertiesAsync()`.
The full patch combines metadata edits with `tagsToAdd` and `tagsToRemove`; tags-only mode supplies only tag changes.
Entry into the lazy session submission and terminal-result handling both run on the callback executor alongside session invalidation.
Only one submission can be pending, and a submitting editor consumes all dismissal and editing input.

Metadata and tags are one runtime command and transaction.
Changed targets across both parts are deduplicated into one mutation count.
A reply with fewer change records than captured targets means some targets already carried the requested value; it is not partial failure.
The outcomes are presented as follows:

- `Applied` and `NoOp` close the editor and post the applied or no-change result.
- `Busy` preserves the draft and binding and re-enables Save only if the session remains current; otherwise the editor becomes Stale. Its retryable diagnostic clears on the next keyboard event so ordinary shortcuts return.
- `Stale` and `Unavailable` preserve the draft and offer Reload or Close.
- A recoverable operational `Result` error preserves the draft and offers Reload or Close with its own message.
- Cancellation while the editor remains active changes it to Stale and preserves the draft for Reload or Close; it does not claim that a durable commit rolled back.

Pending-submission bookkeeping clears before any presentation work, so a presentation failure cannot leave exit waiting for a write that already settled.

## Admitted-write lifetime and exit

Creating the submission task transfers retention to shared authoring Session State before the editor can close.
The task keeps that State alive until the write settles, even if the editor closes. State stores a copy of the `LibraryEditing` grant, which borrows the commands and gives access to their reader without extending the runtime's lifetime.
Controller retirement suppresses late presentation but never cancels the write.
The controller destructor drops only the editor, invalidation observer, and output callbacks; it does not dispatch, cancel, or present.
The runtime must outlive that admitted operation.

The App-owned `ExitController` asks exactly once, before retirement, whether a submitted Properties write is settling.
There is at most one admitted write, so the handshake needs no count or second pending ledger.
With no pending write, the first request retires scan/editor presentation and transient input, then posts loop exit.
With a pending write, the gate enters `WaitingForSubmittedWrite`: the status row shows the waiting message, ordinary input is consumed before reaching editor or workspace, and retirement removes presentation without cancelling the write.
Write settlement posts loop exit exactly once.
A second exit request ends the application-level wait and posts loop exit exactly once; runtime shutdown may still stop and join work.
A settlement outside the waiting phase is a no-op.

The general exit sources, interaction retirement, persistence checkpoints, playback stop, and destruction ordering remain defined by the [TUI interaction specification](tui.md#exit-and-teardown).

## Implementation map

- [`TrackEditController.h`](../../../app/tui/TrackEditController.h) defines the single-editor controller and pending-submission handoff; [`TrackEditController.cpp`](../../../app/tui/TrackEditController.cpp) owns coherent preparation, retained authoring session, invalidation, reload, submission outcomes, and retirement.
- [`TrackPropertiesEditor.h`](../../../app/tui/TrackPropertiesEditor.h) defines modes, pages, status, owner requests, and patch summaries; [`TrackPropertiesEditor.cpp`](../../../app/tui/TrackPropertiesEditor.cpp) owns full-modal input, confirmation, page composition, validation gating, and combined patch construction.
- [`TrackPropertiesEditorTagPopover.cpp`](../../../app/tui/TrackPropertiesEditorTagPopover.cpp) owns tags-only rendering, query/result focus, dismissal, and local input.
- [`TrackMetadataEditor.cpp`](../../../app/tui/TrackMetadataEditor.cpp) owns metadata rows, explicit intent, codec validation, completion, and read-only Properties projection.
- [`TrackCreditsEditor.cpp`](../../../app/tui/TrackCreditsEditor.cpp) binds keyboard list controls and scoped completion to the shared Credits model; the Properties form owns pending replacements and the active child.
- [`TrackTagEditor.cpp`](../../../app/tui/TrackTagEditor.cpp) owns tag intent, Unicode query matching, suggestion capping, creation, and patch projection.
- [`TrackAuthoringSessions.h`](../../../app/include/ao/uimodel/library/track/TrackAuthoringSessions.h) defines stable targets, bound revision, invalidation, and the retained asynchronous facade; [`TrackAuthoringSession.cpp`](../../../app/uimodel/library/track/TrackAuthoringSession.cpp) owns Session State and result reconciliation.
- [`ExitController.cpp`](../../../app/tui/ExitController.cpp) owns the idempotent pending-write exit gate; [`App.cpp`](../../../app/tui/App.cpp) wires pending-state inspection, settlement notification, waiting input ownership, and status rendering.

## Test map

- [`TrackEditControllerTest.cpp`](../../../test/tui/TrackEditControllerTest.cpp) protects whole-selection preparation and refusal, one active editor, callback-executor submission, unified patches, staleness, reload rebinding, tags-only target retention, and settlement after editor/controller retirement.
- [`TrackPropertiesEditorTest.cpp`](../../../test/tui/TrackPropertiesEditorTest.cpp) protects modal consumption, page focus, mixed-value intent, explicit clear/restore, validation, refused Credits baselines, patch construction, confirmations, submission-state rendering, short-terminal layout, and cross-page draft preservation.
- [`TrackCreditsEditorTest.cpp`](../../../test/tui/TrackCreditsEditorTest.cpp) protects scoped keyboard controls, empty-scope Add focus, mixed intent, validation focus, attribute preservation, and constrained layouts; [`LibraryCreditsCacheTest.cpp`](../../../test/tui/LibraryCreditsCacheTest.cpp) protects owning focused facts across redraw, focus, publication, deletion, and reset.
- [`TrackPropertiesEditorCompletionTest.cpp`](../../../test/tui/TrackPropertiesEditorCompletionTest.cpp) protects completion request and acceptance, six-row paging, dismissal ownership, caret invalidation, and selected-candidate visibility in short terminals.
- [`TrackPropertiesEditorTagsTest.cpp`](../../../test/tui/TrackPropertiesEditorTagsTest.cpp) protects three-state intent, removal and restoration of a partly carried empty-name tag, Unicode matching and normalization, creation priority, query ownership, suggestion caps, wide queries, and membership counts.
- [`TrackTagPopoverTest.cpp`](../../../test/tui/TrackTagPopoverTest.cpp) protects tags-only patches, query/result focus, direct cancellation, localized Close/Discard transitions, mouse and narrow-layout targets, and submission/recovery controls.
- [`EditorMouseTest.cpp`](../../../test/tui/EditorMouseTest.cpp) protects field, tab, tag, completion, confirmation, and grapheme-position mouse routing.
- [`ExitControllerTest.cpp`](../../../test/tui/ExitControllerTest.cpp) protects pending-state inspection before retirement, wait settlement, second-request override, reentrancy, and one exit publication.
- Shared [`TrackAuthoringSessionTest.cpp`](../../../test/uimodel/library/track/TrackAuthoringSessionTest.cpp) and [`LibraryCommandsTrackPropertiesTest.cpp`](../../../test/runtime/library/LibraryCommandsTrackPropertiesTest.cpp) protect retained submission lifetime, binding advancement/invalidation, combined publication, and rollback.

## Related documents

- [TUI interaction specification](tui.md)
- [TUI command reference](../../reference/tui/command.md)
- [Metadata-editing specification](../presentation/metadata-editing.md)
- [Library access and mutation](../library/mutation.md)
- [Interactive session lifecycle architecture](../session-lifecycle.md)
