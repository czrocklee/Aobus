# Runtime track field catalog

The runtime track-field catalog maps logical [track model](track.md) data onto stable lowercase slugs used by persisted presentation state, CLI/TUI commands, sorting, grouping, value completion, and [predicate language](../../query/predicate-language.md) variables. Display labels below show the English root baseline; localized copy belongs to the [presentation text catalog](../../../system/presentation/text-catalog.md).

## Field catalog

Every defined field is presentable as a table column.

### Curated metadata

All rows below have category `Metadata`.

| Stable ID         | Root label      | Value kind      | Editable | Sort ID          | Group ID       | Query variable    | Value completion |
| ----------------- | --------------- | --------------- | :------: | ---------------- | -------------- | ----------------- | :--------------: |
| `title`           | Title           | `Text`          |   Yes    | `title`          | —              | `$title`          |        No        |
| `artist`          | Artist          | `Text`          |   Yes    | `artist`         | `artist`       | `$artist`         |       Yes        |
| `album`           | Album           | `Text`          |   Yes    | `album`          | `album`        | `$album`          |       Yes        |
| `album-artist`    | Album Artist    | `Text`          |   Yes    | `album-artist`   | `album-artist` | `$albumArtist`    |       Yes        |
| `genre`           | Genre           | `Text`          |   Yes    | `genre`          | `genre`        | `$genre`          |       Yes        |
| `composer`        | Composer        | `Text`          |   Yes    | `composer`       | `composer`     | `$composer`       |       Yes        |
| `conductor`       | Conductor       | `Text`          |    No    | `conductor`      | `conductor`    | `$conductor`      |       Yes        |
| `ensemble`        | Ensemble        | `Text`          |    No    | `ensemble`       | `ensemble`     | `$ensemble`       |       Yes        |
| `work`            | Work            | `Text`          |   Yes    | `work`           | `work`         | `$work`           |       Yes        |
| `movement`        | Movement        | `Text`          |   Yes    | `movement`       | —              | `$movement`       |       Yes        |
| `soloist`         | Soloist         | `Text`          |    No    | `soloist`        | —              | `$soloist`        |       Yes        |
| `year`            | Year            | `Number`        |   Yes    | `year`           | `year`         | `$year`           |        No        |
| `disc-number`     | Disc            | `Number`        |   Yes    | `disc-number`    | —              | `$discNumber`     |        No        |
| `disc-total`      | Total Discs     | `Number`        |   Yes    | —                | —              | `$discTotal`      |        No        |
| `track-number`    | Track           | `Number`        |   Yes    | `track-number`   | —              | `$trackNumber`    |        No        |
| `track-total`     | Total Tracks    | `Number`        |   Yes    | —                | —              | `$trackTotal`     |        No        |
| `movement-number` | Movement No.    | `Number`        |   Yes    | `movement`       | —              | `$movementNumber` |        No        |
| `movement-total`  | Total Movements | `Number`        |   Yes    | —                | —              | `$movementTotal`  |        No        |
| `recording-date`  | Recording Date  | `RecordingDate` |   Yes    | `recording-date` | —              | `$recordingDate`  |        No        |

- **Movement sort sharing:** `movement` and `movement-number` project onto the same `movement` sort key (ordered by movement number), while column-header overrides preserve which column ID was clicked.
- **Credit projections:** `conductor`, `ensemble`, and `soloist` project read-only first-entry text (plus duplicate-inclusive `+N` counts in table rows) from structured `Credits` ([track browsing](../../../system/presentation/track-browsing.md)), sort and group by first entry, complete over all names of that kind, and open the scoped Credits editor rather than inline scalar editing ([authoring](../../../system/presentation/authoring.md)). `$performer` and `$credit` exist in the query language without dedicated table columns.

### Tags and technical fields

None of the rows below are editable, groupable, or value-completable.

| Stable ID       | Root label  | Category    | Value kind      | Sort ID    | Query variable |
| --------------- | ----------- | ----------- | --------------- | ---------- | -------------- |
| `duration`      | Duration    | `Technical` | `Duration`      | `duration` | `@duration`    |
| `tags`          | Tags        | `Tag`       | `TagList`       | —          | —              |
| `file-path`     | File Path   | `Technical` | `FilePath`      | —          | —              |
| `codec`         | Codec       | `Technical` | `TechnicalText` | —          | `@codec`       |
| `sample-rate`   | Sample Rate | `Technical` | `TechnicalText` | —          | `@sampleRate`  |
| `channels`      | Channels    | `Technical` | `TechnicalText` | —          | `@channels`    |
| `bit-depth`     | Bit Depth   | `Technical` | `TechnicalText` | —          | `@bitDepth`    |
| `bitrate`       | Bitrate     | `Technical` | `TechnicalText` | —          | `@bitrate`     |
| `file-size`     | File Size   | `Technical` | `TechnicalText` | —          | —              |
| `modified-time` | Modified    | `Technical` | `TechnicalText` | —          | —              |

`tags` has no single fixed query variable because each tag uses `#name` syntax.

### Synthetic fields

All rows below have category `Synthetic` and are not editable, groupable, value-completable, or query-mapped.

| Stable ID              | Root label | Value kind      | Sort ID        | Meaning                                     |
| ---------------------- | ---------- | --------------- | -------------- | ------------------------------------------- |
| `display-track-number` | Track #    | `TechnicalText` | `track-number` | Formatted disc/track position               |
| `technical-summary`    | Technical  | `TechnicalText` | —              | Combined codec, sample rate, bit depth, bps |
| `quality`              | Quality    | `TechnicalText` | —              | Derived audio quality label                 |

`display-track-number` shares the `track-number` sort key with `track-number` while recording `display-track-number` on a column-header sort override.

### Sort fields

| Stable ID        | Playback-session ordinal |
| ---------------- | -----------------------: |
| `artist`         |                        0 |
| `album`          |                        1 |
| `album-artist`   |                        2 |
| `genre`          |                        3 |
| `composer`       |                        4 |
| `conductor`      |                        5 |
| `ensemble`       |                        6 |
| `work`           |                        7 |
| `movement`       |                        8 |
| `soloist`        |                        9 |
| `year`           |                       10 |
| `disc-number`    |                       11 |
| `track-number`   |                       12 |
| `title`          |                       13 |
| `duration`       |                       14 |
| `recording-year` |                       15 |
| `recording-date` |                       16 |

`recording-year` derives from `recording-date` without a separate stored or editable field.

### Group keys

Valid group-key slugs are `none`, `artist`, `album`, `album-artist`, `genre`, `composer`, `conductor`, `ensemble`, `work`, and `year`.

## Validation rules

- Stable field, sort-field, and group-key IDs are exhaustive, unique within their domain, lowercase, and matched case-sensitively (`""`, unknown tokens, and differently cased spellings fail lookup).
- Every exact field ID above, plus `credits` and the play statistics keys `play-count` and `last-played`, is a reserved key forbidden in Track `custom` metadata ([library YAML format](../format/yaml.md#credits)).
- Every canonical core `$` or `@` query variable maps to one runtime field except `$coverArt`, `$performer`, and `$credit`.
- Value completion is enabled only for fields backed by dictionary scalars or credit-member vocabularies ([filtering and completion](../../../system/presentation/filtering-and-completion.md)).

## Compatibility and versioning

- Presentation and workspace YAML documents ([persisted presentation state](../../presentation/persisted-state.md), [workspace session state](../../workspace/session-state.md)) persist stable text IDs, never raw enum ordinals; renaming or rebinding a slug requires a versioned schema change.
- [Playback session state](../../playback/session-state.md) persists numeric `TrackSortField` raw values (`0..16`); reordering or renumbering `TrackSortField` therefore requires a playback-session compatibility decision even when textual slugs stay unchanged.

## Related documents

- [Track model](track.md)
- [Predicate language](../../query/predicate-language.md)
- [Persisted presentation state](../../presentation/persisted-state.md)
- [Playback session state](../../playback/session-state.md)
- [Track browsing](../../../system/presentation/track-browsing.md)
- [Filtering and completion](../../../system/presentation/filtering-and-completion.md)
- [Presentation text catalog](../../../system/presentation/text-catalog.md)
