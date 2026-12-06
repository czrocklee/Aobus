# List model

A stored List defines a derived, hierarchically scoped track collection with an optional local predicate and an optional manual rank overlay. Mutation rules belong to [library mutation and publication](../../../system/library/mutation-and-publication.md), and effective membership materialization belongs to [library sources and projections](../../../system/library/sources-and-projections.md).

## Surface

| Field           | Type                                        | Meaning                                                                                           |
| --------------- | ------------------------------------------- | ------------------------------------------------------------------------------------------------- |
| `ListId`        | Unsigned 32-bit (`1..UINT32_MAX - 1`)       | Durable list identity, never reused after deletion (`0` is invalid; `UINT32_MAX` is never stored) |
| `parentId`      | `ListId` (`0` or existing stored `ListId`)  | Parent List; `0` denotes the virtual All Tracks root                                              |
| `name`          | Scalar-valid UTF-8 NFC text (`<= 65,535` B) | User-visible List name                                                                            |
| `description`   | Scalar-valid UTF-8 NFC text (`<= 65,535` B) | Optional user-authored description                                                                |
| `filter`        | Scalar-valid UTF-8 text (`<= 65,535` B)     | Byte-exact local [predicate](../../query/predicate-language.md) (`""` means identity `true`)      |
| `orderTrackIds` | Unique ordered `TrackId` sequence           | Optional rank overlay (`TrackId` values `1..lastTrackId`); never defines membership               |

The virtual All Tracks root uses runtime identity `kAllTracksListId = UINT32_MAX` and has no stored row in `lists`.

## Unified semantics

Every stored List uses one unified representation — there is no persisted Manual, Smart, Folder, or Playlist enum — and `filter` and `orderTrackIds` operate independently:

1. **Source derivation:** A List evaluates its local `filter` over its parent's complete effective ordered Track sequence, so hierarchy always scopes membership and fallback order rather than acting as display-only folders.
2. **Rank overlay:** Matching Tracks present in `orderTrackIds` appear first in stored rank order, followed by remaining matching Tracks in parent order.
3. **Hidden ranks:** An ID in `orderTrackIds` that does not currently match the effective expression is omitted from visible membership without being erased, resuming its saved rank if it later matches again.

### Tag-backed Lists

Frontends present a List whose local `filter` is a single positive tag (`#name`) as a **Playlist**, editing membership by adding or removing that tag on Tracks ([tag-backed membership editing](../../../system/library/mutation-and-publication.md#tag-backed-membership-editing), [decision 0001](../../../decision/0001-unified-list-ordering.md)):

- Membership is a set: a Track appears at most once, and `orderTrackIds` deduplicates IDs to first occurrence.
- Playlists naming the same `#tag` share Track-tag state (scoped by each Playlist's `parentId` chain), and any other List referencing `#tag` observes the same tag edits.
- Because tags live on Tracks, a `list-only` [YAML transfer](../../../system/library/yaml-transfer.md) transfers a Playlist's `filter` and `order` without Track tags; only target Tracks already carrying `#tag` match until tags are present.
- Removing `#tag` from every Track empties the Playlist while keeping its `filter` expression intact.

## Validation rules

- `name`, `description`, and `filter` must be scalar-valid UTF-8 and at most `65,535` bytes each (`name` and `description` after NFC normalization; `filter` byte-exact so path literals retain filesystem identity).
- `orderTrackIds` entries must be nonzero, unique (first occurrence retained by builders), and at most `IdSpace.lastTrackId`; runtime commands and YAML import additionally require newly authored rank IDs to reference existing Tracks.
- `parentId` must be `0` or an existing stored `ListId` and must never point to self or form a cycle.
- Core storage preserves `filter` byte-exactly without query parsing; invalid stored expressions materialize as empty-membership expression-error sources at runtime ([library sources and projections](../../../system/library/sources-and-projections.md)).

## Compatibility and versioning

Physical layout, rank encoding, and the predicate-language version of stored `filter` strings are gated by `kLibraryVersion` ([library database](../storage/database.md)).

## Related documents

- [Library database](../storage/database.md)
- [Library YAML format](../format/yaml.md)
- [Predicate language](../../query/predicate-language.md)
- [Query evaluation](../../../system/query-evaluation.md)
- [Library mutation and publication](../../../system/library/mutation-and-publication.md)
- [Library sources and projections](../../../system/library/sources-and-projections.md)
