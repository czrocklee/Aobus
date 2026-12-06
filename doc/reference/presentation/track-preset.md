# Track presentation presets

Built-in and custom presentation presets identify named combinations of grouping, base sort order, and visible/redundant columns for track-list views. Runtime behavior, recommendation, and column-header overrides belong to [track browsing](../../system/presentation/track-browsing.md); localized names and descriptions belong to the [presentation text catalog](../../system/presentation/text-catalog.md).

## Preset identifiers

A serialized preset key (`TrackPresetId`) has one of two disjoint canonical string forms:

- **Built-in preset:** One of the 13 closed lowercase slugs below, listed in frontend menu order.
- **Custom preset:** Exactly 16 lowercase hexadecimal digits (`0000000000000000`–`ffffffffffffffff`, with leading zeros and no `0x` prefix) encoding an unsigned 64-bit `CustomPresetId`.

| Menu order | Built-in slug          | Grouping and structural intent                                                       |
| ---------: | ---------------------- | ------------------------------------------------------------------------------------ |
|          1 | `library`              | Flat album-artist / album / disc / track order (global default)                      |
|          2 | `list-order`           | Flat stored source order (**Manual Order**; default for New Playlist)                |
|          3 | `songs`                | Flat title / artist / album order                                                    |
|          4 | `albums`               | Album groups with track-oriented columns                                             |
|          5 | `artists`              | Album-artist groups in discography order                                             |
|          6 | `performers`           | Track-artist groups                                                                  |
|          7 | `genres`               | Genre groups in album-artist discography order                                       |
|          8 | `years`                | Year groups in album-artist discography order                                        |
|          9 | `classical-composers`  | Composer groups with Work, Movement, and Recording Date columns                      |
|         10 | `classical-conductors` | Conductor groups with Work, Composer, Ensemble, Movement, and Recording Date columns |
|         11 | `classical-works`      | Work groups with Movement rows and Recording Date visible                            |
|         12 | `tagging`              | Flat curation view with raw disc/track numbers and tags                              |
|         13 | `technical`            | Flat technical summary, file size, and file path                                     |

Custom presets follow built-ins in menus and carry a user-authored label, optional `basePresetId`, and complete presentation spec (with no column-header sort override).

`list-order` (**Manual Order**) uses an empty base `sortBy` to expose the List's effective source order ([list model](../library/model/list.md)). Stored Lists accept manual rank-overlay edits only while the active presentation is flat and unsorted; applying a column-header sort temporarily blocks manual reordering until **Manual Order** is reselected. Virtual All Tracks owns no rank overlay, so frontends disable `list-order` on All Tracks.

## Validation and compatibility

- Parsing accepts only exact case-sensitive built-in slugs and 16-digit lowercase hex custom keys; existence of a custom ID in the active workspace is resolved separately ([track browsing](../../system/presentation/track-browsing.md)).
- Presentation spec normalization deduplicates `visibleFields` and `redundantFields` and supplies `title` when `visibleFields` is empty.
- Built-in slugs are persisted in [workspace session state](../workspace/session-state.md) and [persisted presentation state](persisted-state.md); renaming or removing a slug requires a versioned compatibility path.

## Related documents

- [Track browsing](../../system/presentation/track-browsing.md)
- [Persisted presentation state](persisted-state.md)
- [Workspace session state](../workspace/session-state.md)
- [Runtime track field catalog](../library/model/track-field.md)
- [Presentation text catalog](../../system/presentation/text-catalog.md)
