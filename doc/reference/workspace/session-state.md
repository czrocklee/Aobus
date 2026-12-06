# Workspace session state

The `workspace` YAML group (`presentationVersion: 3`) persists open track-list views, active view focus, and user-defined custom presentation presets for one library. Session capture, candidate view installation, and failed-load retention belong to [workspace](../../system/workspace.md); file placement belongs to [managed file locations](../persistence/location.md).

## Group schema

### Group root

The literal top-level `ConfigStore` key is `workspace`, containing one closed mapping with five required fields:

| Field                 | YAML type                          | Meaning                                                                   |
| --------------------- | ---------------------------------- | ------------------------------------------------------------------------- |
| `presentationVersion` | Unsigned 32-bit integer            | Must equal `3` (versions nested presentation tokens; checked first)       |
| `libraryId`           | Canonical UUID string              | `8-4-4-4-12` hex UUID of the library whose `listId` values are referenced |
| `openViews`           | Sequence of view mappings          | Ordered view reconstruction entries (no transient `ViewId` is stored)     |
| `activeViewIndex`     | Unsigned 32-bit integer            | Zero-based active index in `openViews` (`0` when `openViews` is empty)    |
| `customPresets`       | Sequence of custom-preset mappings | Workspace-owned custom presentation definitions                           |

### Track-list view entry

Each element of `openViews` is a closed mapping:

| Field              | YAML type               | Requirement and meaning                                                        |
| ------------------ | ----------------------- | ------------------------------------------------------------------------------ |
| `listId`           | Unsigned 32-bit integer | Required, nonzero (`1..UINT32_MAX - 1` stored List or `4294967295` All Tracks) |
| `filterExpression` | String                  | Required; `""` means no transient view filter                                  |
| `presentation`     | Presentation mapping    | Required complete presentation spec for the view                               |

### Presentation mapping

Used by both `openViews[].presentation` and `customPresets[].spec`:

| Field             | YAML type                          | Requirement and rules                                                                                 |
| ----------------- | ---------------------------------- | ----------------------------------------------------------------------------------------------------- |
| `kind`            | `builtin` or `custom`              | Required (`customPresets[].spec` must use `custom`)                                                   |
| `presetId`        | String                             | Required; [built-in slug or 16-hex-digit custom key](../presentation/track-preset.md) matching `kind` |
| `group`           | Stable group-key ID                | Required, known ([runtime track field catalog](../library/model/track-field.md#group-keys))           |
| `sort`            | Sequence of `{field, direction}`   | Required (may be empty); `field` values are unique known sort-field IDs                               |
| `columnSort`      | Mapping `{column, direction}`      | Optional on `openViews[].presentation` (omitted when absent); forbidden on `customPresets[].spec`     |
| `visibleFields`   | Sequence of stable track-field IDs | Required, non-empty, known, unique                                                                    |
| `redundantFields` | Sequence of stable track-field IDs | Required, known, unique                                                                               |

Sort terms and column-header sort overrides use distinct member keys:

| Container    | Key         | Accepted values                                                                                 |
| ------------ | ----------- | ----------------------------------------------------------------------------------------------- |
| `sort[]`     | `field`     | Stable sort-field ID ([track-field catalog](../library/model/track-field.md#sort-fields))       |
| `sort[]`     | `direction` | `ascending` or `descending`                                                                     |
| `columnSort` | `column`    | Sortable stable track-field ID (e.g. `display-track-number`, never a sort-field ID or sequence) |
| `columnSort` | `direction` | `ascending` or `descending`                                                                     |

Because each view embeds its complete `presentation`, `openViews` entries with `kind: custom` need not match an entry in `customPresets`.

### Custom presentation preset

Each element of `customPresets` is a closed mapping:

| Field          | YAML type            | Meaning                                                      |
| -------------- | -------------------- | ------------------------------------------------------------ |
| `label`        | String               | User-visible preset name                                     |
| `basePresetId` | String               | Built-in slug, 16-hex-digit custom key, or `""` when unbased |
| `spec`         | Presentation mapping | Complete preset spec with `kind: custom` and no `columnSort` |

## Validation rules

- `presentationVersion` is checked first; any value other than `3` returns `NotSupported` before sibling fields are interpreted.
- Every mapping is closed: unknown, missing, or duplicate keys, wrong node kinds, malformed scalars, `field` inside `columnSort`, `column` inside `sort[]`, or `columnSort` inside `customPresets[].spec` reject the entire group.
- `activeViewIndex` must be `0` when `openViews` is empty and `< openViews.size()` otherwise (`FormatRejected` on violation).
- All `kind`, `presetId`, `group`, `sort[].field`, `columnSort.column` (must be sortable), `visibleFields`, `redundantFields`, and `direction` tokens must match their closed case-sensitive vocabularies, with no duplicates inside `sort`, `visibleFields`, or `redundantFields`, and non-empty `visibleFields`.
- `libraryId` matching and `listId` existence in the open library are checked during session restore rather than YAML deserialization ([workspace](../../system/workspace.md)).
- Canonical serialization deduplicates `visibleFields` and `redundantFields`, supplies `title` if `visibleFields` would be empty, and omits `columnSort` when unset.

## Compatibility and versioning

Only `presentationVersion: 3` is accepted; earlier pre-release versions (`1`, `2`), unversioned payloads, `kind: columnSort`, legacy `id` aliases, and numeric enums are rejected without migration. On a non-missing load failure, the runtime retains the unread `workspace` group in that file until explicit group removal rather than overwriting it on the next checkpoint ([workspace](../../system/workspace.md)). Renaming any closed presentation, field, sort, group, or direction slug requires a version bump.

## Example

```yaml
workspace:
  presentationVersion: 3
  libraryId: 123e4567-e89b-12d3-a456-426614174000
  openViews:
    - listId: 4294967295
      filterExpression: '$genre = "Classical"'
      presentation:
        kind: builtin
        presetId: albums
        group: album
        sort:
          - field: album
            direction: ascending
          - field: title
            direction: ascending
        columnSort:
          column: display-track-number
          direction: descending
        visibleFields:
          - title
          - artist
          - duration
        redundantFields:
          - album
  activeViewIndex: 0
  customPresets:
    - label: Works
      basePresetId: library
      spec:
        kind: custom
        presetId: 00000000000000ab
        group: work
        sort:
          - field: work
            direction: ascending
        visibleFields:
          - title
          - movement
        redundantFields:
          - work
```

## Related documents

- [Workspace](../../system/workspace.md)
- [Persisted presentation state](../presentation/persisted-state.md)
- [Track presentation presets](../presentation/track-preset.md)
- [Runtime track field catalog](../library/model/track-field.md)
- [Application managed-state surface](../persistence/application-config.md)
