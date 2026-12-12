# Playback session state

The `playback-session` YAML group (`schemaVersion: 1`) persists restorable listening state for one music library across interactive restarts. Capture, identity verification, debounce scheduling, write sealing, and library-switch behavior belong to [playback session persistence](../../system/playback/session-persistence.md).

## Group schema

The literal top-level `ConfigStore` key is `playback-session` ([managed file locations](../persistence/location.md)). Every root field below is required on read except `currentTrackOrdinal` (omission defaults to `0`, denoting a whole-file Track) and is always emitted on save:

| Field                   | YAML type               | Default     | Meaning                                                                                |
| ----------------------- | ----------------------- | ----------- | -------------------------------------------------------------------------------------- |
| `schemaVersion`         | Unsigned 32-bit integer | `1`         | Exact compatibility gate (`1`), checked before sibling fields                          |
| `libraryId`             | Canonical UUID string   | Nil UUID    | `8-4-4-4-12` hex UUID of the library the session belongs to                            |
| `sourceListId`          | Unsigned 32-bit integer | `0`         | Library-scoped source `ListId` (or `4294967295` for All Tracks)                        |
| `quickFilterExpression` | String                  | `""`        | Ad-hoc [predicate](../query/predicate-language.md) over the source List                |
| `sortBy`                | Sequence of mappings    | `[]`        | Up to `17` (`kTrackSortFieldCount`) sort terms                                         |
| `currentTrackId`        | Unsigned 32-bit integer | `0`         | Restorable subject `TrackId`                                                           |
| `currentTrackUri`       | String                  | `""`        | Canonical `LibraryUri` last confirmed for the subject (never empty in a saved payload) |
| `currentTrackOrdinal`   | Unsigned 16-bit integer | `0`         | `0` for a whole-file Track; `1..99` for a CUE carrier segment                          |
| `anchorIndex`           | Unsigned 64-bit integer | `0`         | Saved playback cursor anchor                                                           |
| `positionMs`            | Unsigned 64-bit integer | `0`         | Transport offset in milliseconds                                                       |
| `shuffleMode`           | Signed/unsigned integer | `0` (`Off`) | Numeric `ShuffleMode` ordinal                                                          |
| `repeatMode`            | Signed/unsigned integer | `0` (`Off`) | Numeric `RepeatMode` ordinal                                                           |
| `volume`                | Floating-point number   | `1.0`       | Normalized application volume in `[0, 1]`                                              |
| `muted`                 | Boolean                 | `false`     | Mute state                                                                             |

Each `sortBy` element is a closed mapping:

| Field       | YAML type             | Meaning                                                                                                                  |
| ----------- | --------------------- | ------------------------------------------------------------------------------------------------------------------------ |
| `field`     | Signed 32-bit integer | Raw `TrackSortField` value (`0..16`) from the [runtime track field catalog](../library/model/track-field.md#sort-fields) |
| `ascending` | Boolean               | `true` for ascending; `false` for descending                                                                             |

### Transient exclusions

`playback-session` never persists materialized queue IDs, projection rows, workspace `ViewId` or selection, prepared-next tokens, shuffle history, decoder/engine generations, or audio output device routing (which lives in `runtime`, `session`, or `desktop`; see [application managed state](../persistence/application-config.md)).

## Validation rules

- `schemaVersion` is read first; any value other than `1` fails with `NotSupported` before sibling fields are interpreted.
- Root and `sortBy` mappings reject unknown or duplicate keys, missing required fields, wrong node kinds, and malformed elements before live state changes.
- `libraryId` must be a canonical `8-4-4-4-12` hexadecimal UUID; `currentTrackUri` must be a canonical `LibraryUri`; `currentTrackOrdinal` must be in `0..99`.
- `volume` must be finite and in `[0, 1]`; `anchorIndex` and `positionMs` must fit runtime index and duration bounds without overflow; `shuffleMode` and `repeatMode` must be valid enum ordinals.
- `sortBy` fields must be valid, non-repeating `TrackSortField` raw values, and `quickFilterExpression` must parse and compile against the active library.
- Restore drops any candidate whose `libraryId`, `sourceListId`, `currentTrackId`, `currentTrackUri`, or `currentTrackOrdinal` no longer matches the open library ([playback session persistence](../../system/playback/session-persistence.md)).

## Compatibility and versioning

Only `schemaVersion: 1` is accepted (`playback-session` is losable state, with no migration from pre-release versions `1..5`). Version `1` couples to the [predicate language](../query/predicate-language.md) grammar and semantics of `quickFilterExpression` and to the numeric `TrackSortField` raw ordinals (`0..16`).

Two kinds of addition stay within version `1`: appended `TrackSortField` ordinals and new optional root fields. A newer build reads an older payload unchanged. An older build rejects the newer payload under the [validation rules](#validation-rules) and falls back to defaults, as it does for any rejected losable state. Any other change after the first public release, such as renumbering ordinals, changing a field's meaning, or changing the predicate language incompatibly, requires a `schemaVersion` bump or an explicit compatibility reader ([decision 0020](../../decision/0020-versioning-and-upgrade-policy.md)).

## Example

```yaml
playback-session:
  schemaVersion: 1
  libraryId: "123e4567-e89b-12d3-a456-426614174000"
  sourceListId: 1
  quickFilterExpression: "$artist = 'Example'"
  sortBy: []
  currentTrackId: 42
  currentTrackUri: "Example/Album/01 Opening.flac"
  currentTrackOrdinal: 0
  anchorIndex: 7
  positionMs: 12500
  shuffleMode: 0
  repeatMode: 0
  volume: 0.8
  muted: false
```

## Related documents

- [Playback session persistence](../../system/playback/session-persistence.md)
- [Application managed-state surface](../persistence/application-config.md)
- [Predicate language](../query/predicate-language.md)
- [Runtime track field catalog](../library/model/track-field.md)
- [Persisted presentation state](../presentation/persisted-state.md)
