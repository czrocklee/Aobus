# Decision 0001: unify saved Lists with an independent order overlay

Aobus gives every saved List one derived-membership shape with an optional manual rank overlay instead of distinct Manual, Smart, Folder, and Playlist kinds.

## Context

Aobus centers library curation on tags and predicate expressions, while presentation presets already handle grouped and sorted views.
Maintaining separate Manual, Smart, Folder, and Playlist persisted kinds introduced a competing copied-membership model, branched editor and transfer rules, and gave tree nesting two incompatible meanings (source derivation versus visual folders), even though listeners still needed an authored track sequence that survives temporary switches to album, artist, or custom sort views.

## Decision

Every persisted List uses one representation: `parentId` selects the upstream source, `filter` restricts local membership (empty means identity), and `orderTrackIds` stores an optional rank overlay that never defines membership.
**New Playlist…** is an authoring workflow over a membership tag plus the `list-order` presentation preference, and virtual All Tracks owns no persisted rank record.

Effective source order places current members found in `orderTrackIds` first in rank order, followed by unranked current members in filtered parent order, while presentation `sortBy` remains the final display and playback ordering step.
The first effective manual move lazily materializes all current members into `orderTrackIds`; ranks outside current membership persist as hidden positions until explicitly forgotten or removed via **Remove from Playlist**, and reorder commits validate against the runtime instance and committed library revision.

## Alternatives considered

- **Retain Manual, Smart, Folder, and Playlist kinds:** splits membership across predicates and copied ID lists, multiplies lifecycle and YAML rules, and makes tree indentation ambiguous.
- **Store manual order inside presentation presets:** couples reusable sort/group/column presets to a single List and destroys authored sequence when switching views.
- **Give virtual All Tracks a persisted order:** adds an unbounded implicit global rank record when a root saved List with an empty filter expresses whole-library order explicitly.
- **Prune hidden ranks on every reorder or membership edit:** makes temporary tag or filter edits and unrelated track moves silently erase returning tracks' prior positions.
- **Eagerly materialize ranks or store sparse anchors:** bloats Lists that are never manually arranged, or fails to represent arbitrary total orders across changing parent tails.
- **Persist explicit field offsets or a 32-byte header:** redundant with canonical length-derived packing and introduces extra validation and corruption states without adding capability.
- **Use view-source generation as write authority:** relies on downstream replicas that cannot prove an LMDB write transaction current against committed revisions.

## Consequences

- Parent derivation plus predicate evaluation is the sole membership authority across tree navigation, projections, playback, and YAML transfer.
- Switching presentations never destroys saved rank, while hidden positions and unranked tails remain explicit states across mutation, transfer, and UI surfaces.
- Each effective move rewrites the full List record (requiring keyboard auto-repeat suppression) and fails as stale after concurrent library commits.
- Deleting a List rejects child dependents unless explicitly cascaded and clears orphaned per-List presentation preferences.

## Related documents

- [List model](../reference/library/model/list.md)
- [Library database](../reference/library/storage/database.md)
- [Library YAML format](../reference/library/format/yaml.md)
- [Library structure](../system/library/structure.md)
- [Sources and projections](../system/library/sources-and-projections.md)
- [Library mutation and publication](../system/library/mutation-and-publication.md)
- [Track browsing](../system/presentation/track-browsing.md)
- [Authoring](../system/presentation/authoring.md)
- [Organize with Lists](../user/organize-with-lists.md)
