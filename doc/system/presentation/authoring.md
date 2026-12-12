# Track and List-order authoring

Interactive metadata, Credits, custom-metadata, Tag, and Saved-List manual-order edits run through revision-bound UIModel sessions (`TrackAuthoringSession` and `ListOrderAuthoringSession`) backed by a `LibraryEditing` capability grant constructed from `LibraryCommands&` at composition. Interactive frontends never invoke `LibraryCommands` or mutate `MusicLibrary` stores directly; underlying storage transactions and change publication belong to [library mutation and publication](../library/mutation-and-publication.md).

## Revision-bound track authoring sessions

`TrackDetailProjection` supplies `TrackDetailSnapshot` (`SelectionKind::{None, Single, Multiple}`, ordered `TrackId`s, `AggregateValue<TrackFieldRawValue>`, complete per-kind `AggregateValue<vector<Credit>>` sections, `CustomMetadataItem` presence flags, common tag IDs, single-selection cover ID, and captured `libraryRevision`; see [sources and projections](../library/sources-and-projections.md)).

`TrackAuthoringSession::begin()` returns a move-only facade over shared asynchronous `State` bound to one runtime instance, one committed library revision, and one exact ordered `TrackId` sequence:

- **Preparation:** coherent Properties preparation opens one short-lived `LibrarySnapshot`, validates every target (`NotFound` rejects the entire batch; surviving-subset edits are never admitted), binds the session, and populates `TrackPropertiesFormModel` ordinary fields, per-kind Credits, tags, and custom metadata before releasing the snapshot prior to UI installation or suspension. Foreign snapshots return `InvalidInput`; stale snapshots or unavailable write lanes return `InvalidState`.
- **Single-flight submission and invalidation:** `State` subscribes to authoring availability and immediately reconciles post-bind state. It admits one pending command at a time. `Applied` and `NoOp` remain accepted even if another commit invalidates the binding before the editor receives the reply (`NoOp` keeps the current binding when still valid; `Applied` advances it to the reply's new revision, and a live editor closes on acceptance). Only a `Busy` refusal depends on whether the binding is still current (retrying on the same draft when current, or requiring reload/reopen otherwise); any intervening effective commit, maintenance entry, runtime fault, or `Stale`/`Unavailable`/operational error invalidates the session without silently rebinding the draft.
- **Coroutine and fault lifetime:** submitted coroutines retain shared `State` if the public facade moves or is destroyed, so composition must keep the runtime owning `LibraryCommands` alive until settlement. Post-commit publication failure faults the runtime and propagates out of the session without reporting `Applied`.

## Built-in metadata, Credits, custom metadata, and Tags

### Built-in metadata and `<Multiple Values>`

Technical and synthetic display fields are read-only. In multi-track Properties, `<Multiple Values>` is a display marker rather than editable text (GTK inline custom editors also reject saving the literal marker). UIModel decodes and stages raw field text per field (invalid text withdraws only that field's staged edit while keeping the UI text for correction); typing a valid value stages a replacement for all bound targets (text fields preserve whitespace; numeric and date fields trim surrounding ASCII whitespace), even on a mixed field when equal to the first target's value, while omitting replacements equal to a common baseline (`02003` for `2003`). Erasing a multi-track input (`""`, `0`, or absent date) withdraws the staged replacement so each track keeps its original value; only the explicit field-and-count `Clear` action stages a batch clear (omitted on non-`Title` fields when already matching the common baseline), and `Restore` withdraws either edit. On a single track, erasing clears the field; a named `Title` clear emits an empty title patch even against a common empty baseline (exposed on single-track and multi-track Properties in GTK and WinUI) to record an explicit title clear ([track model](../../reference/library/model/track.md)).

### Scoped Credits replacement

`MetadataPatch::optCredits` carries a `CreditReplacement` kind bitmask plus owning entries, replacing every selected kind atomically, clearing selected kinds absent from entries, and preserving unselected kinds per target without touching `RecordingDate` or scalar fields. Category table/preview fields (`Conductor`, `Ensemble`, `Soloist`, `Performer`, plus other kinds when populated or show-empty is active) are read-only first-name + `+N` summaries (`<Multiple Values>` when mixed) and never accept scalar text edits.

`TrackCreditsEditorModel` locks kind for a category entry and exposes kind reclassification (appending to the destination kind; default new row kind is the locked kind or `Performer`) for Full Credits. Common scopes load full ordered entries with roles and duplicates; mixed scopes start unseeded and require explicit **Replace this scope on all selected tracks** intent, while clearing requires explicit **Clear this scope** intent (persisting through that child session). Accepting a child overlays its mask and entries onto the parent `TrackPropertiesFormModel` without writing to storage, and an active child blocks parent Save until accepted or cancelled.

### Custom metadata and undo eligibility

Custom keys trim and normalize to NFC, rejecting writes to `credits`, the play statistics keys `play-count` and `last-played`, or any exact case-sensitive `TrackField` ID while still permitting deletion of legacy reserved keys. Updates apply the value (including empty string) to every bound target; deletions remove the key from every bound target.

Scoped clear/delete undo (exposed by GTK's 5-second detail undo bar) is eligible only after `Applied` when every bound target shared one common stored custom value (including common empty) or one common non-empty Credits scope; replay submits the inverse patch through the post-commit `TrackAuthoringSession` and becomes stale if any intervening commit lands.

### Tag display

Shared tag formatting renders an empty tag name as `#""` and serializes any stored tag starting with `#"` as a tag expression so literal `#""` remains visually distinct from the empty tag; other names render verbatim. Table rows join labels with `, ` for display only — mutations always pass exact runtime tag names. Interactive tag editors normalize new names to NFC, never create an empty-name tag from blank input, and sort tag suggestions and writable-List choosers with the active locale ordering policy (falling back to `ListId` / UTF-8 bytes) without changing tag identity.

### Combined Properties save

When a Properties surface includes tags alongside metadata, Credits, or custom metadata, Save submits one `TrackPropertiesPatch` through the retained session. Runtime applies all parts in one write transaction and publishes at most one revision and changeset, rolling back completely if any target fails validation or record-size limits.

## Saved-List manual-order authoring

`describeListOrderCapabilities()` derives independent flags for general authoring, gap drag, relative moves, absolute moves, `Reset Order`, and `Forget Hidden Positions`, surfacing the highest-priority blocking reason:

1. **Virtual source:** `All Tracks` never has saved-order capability.
2. **Authoring availability:** maintenance or unavailable write lane (`Library is busy. Manual ordering will be available when maintenance finishes.`).
3. **Source validity:** an invalid filter on the saved List or any ancestor disables all order actions until repaired.
4. **Presentation shape:** requires `groupBy == None`, empty base `sortBy`, and no `optColumnSort` (when `optColumnSort` is the sole blocker, the reason instructs reselecting the current preset to clear the header override).
5. **Active quick filter:** disables gap drag and relative `Move Up` / `Move Down`, while keeping `Move to Top`, `Move to Bottom`, `Reset Order`, and `Forget Hidden Positions` enabled over the complete base-List sequence.

`ListOrderAuthoringSession::begin()` requires `LibraryEditing` and `ViewService`, binds runtime identity, committed revision, `ListId`, and the complete effective base-List `TrackId` sequence (rejecting `kInvalidTrackId` with `InvalidInput`; native row indexes never cross the runtime boundary), and invalidates on any availability, revision, presentation, projection, or view change, or any terminal outcome other than `NoOp` or `Busy`:

- **Drag, relative, and absolute moves:** dragging a selected row moves all selected tracks in effective source order; dragging an unselected row selects and moves only that track. Drop gaps scan forward to the next unselected effective `TrackId` as `beforeTrackId` (or `nullopt` for end), normalizing drops adjacent to the moving block into writer no-ops. `Move Up` and `Move Down` shift the selected block by one unselected track; `Move to Top` and `Move to Bottom` target the complete base-List endpoints even under a quick filter.
- **Keyboard dispatch and generation fencing:** shipped bindings are `Alt+Up` (`Move Up`), `Alt+Down` (`Move Down`), `Alt+Home` (`Move to Top`), and `Alt+End` (`Move to Bottom`) (`Reset Order` and `Forget Hidden Positions` have no default global chords). GTK suppresses auto-repeat via `KeyRepeatGuard` so each physical press/release moves once; WinUI registers the four actions outside the layout-document schema alongside its row context menu; TUI maps the four Alt chords and `:order up|down|top|bottom|reset` palette aliases through a single-flight gate that drops overlapping presses. Frontend generation tokens fence retired views and windows against late UI updates while shared `State` lets already-admitted writes finish.

## Related documents

- [Presentation](README.md)
- [Track browsing and layout](track-browsing.md)
- [Library mutation and publication](../library/mutation-and-publication.md)
- [Sources and projections](../library/sources-and-projections.md)
- [Track model](../../reference/library/model/track.md)
- [Keyboard map](../../reference/shell/keymap.md)
