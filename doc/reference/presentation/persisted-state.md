# Persisted presentation state

Interactive frontends persist per-List table column layouts in `trackView.columnLayouts` (`version: 1`) and per-List presentation preset pins in `trackView.presentations` (`version: 1`). GTK, TUI, and WinUI store both groups in per-library layout files (`gtk_layout.yaml`, `tui_layout.yaml`, `winui_layout.yaml`); AppKit stores `trackView.presentations` in `appkit-workspace.yaml` ([managed file locations](../persistence/location.md)). Runtime behavior and fallback belong to [track browsing](../../system/presentation/track-browsing.md).

## Shared vocabulary

Both groups and [workspace session state](../workspace/session-state.md) (`presentationVersion: 3`) share one case-sensitive lowercase token vocabulary:

- **Field, sort-field, and group-key IDs:** [Runtime track field catalog](../library/model/track-field.md).
- **Sort directions:** `ascending` and `descending`.
- **Preset keys:** Built-in slugs or 16-character lowercase hexadecimal custom IDs ([track presentation presets](track-preset.md)). Column-header sort overrides are transient view state in `workspace`, never preset keys.

## Column-layout group

The literal top-level key is `trackView.columnLayouts`:

```yaml
trackView.columnLayouts:
  version: 1
  libraryId: 123e4567-e89b-12d3-a456-426614174000
  layouts:
    - listId: 10
      columns:
        - field: artist
          width: -1
          weight: 1.75
          visibility: default
        - field: duration
          width: 200
          weight: -1
          visibility: hide
        - field: album
          visibility: show
```

| Mapping     | Field        | YAML type                 | Requirement and rules                                                                             |
| ----------- | ------------ | ------------------------- | ------------------------------------------------------------------------------------------------- |
| Root        | `version`    | Unsigned 32-bit integer   | Required; must equal `1` (checked first)                                                          |
| Root        | `libraryId`  | Canonical UUID string     | Required `8-4-4-4-12` hex UUID of the owning library                                              |
| Root        | `layouts`    | Sequence of layout maps   | Required (may be empty)                                                                           |
| `layouts[]` | `listId`     | Unsigned 32-bit integer   | Required, nonzero, unique across `layouts`                                                        |
| `layouts[]` | `columns`    | Sequence of column maps   | Required; `field` values must be unique within `columns`                                          |
| `columns[]` | `field`      | Stable track-field ID     | Required and known                                                                                |
| `columns[]` | `width`      | Signed 32-bit integer     | Positive geometry units (pixels in GTK/WinUI; terminal cells in TUI, clamped to `8..160`) or `-1` |
| `columns[]` | `weight`     | Floating-point number     | Finite positive flex weight or `-1`                                                               |
| `columns[]` | `visibility` | `default`, `show`, `hide` | Required on write (`default` follows preset; `show`/`hide` record explicit overrides)             |

Sizing and visibility rules per column entry:

- **Dimensions:** A column either supplies both `width` and `weight` or omits both. Omitting both requires `visibility` to be `show` or `hide` (visibility-only override with no saved column order). Entries carrying dimensions define saved column order and must match the field's fixed-vs-flexible role: fixed fields require `width > 0` and `weight == -1`; flexible fields require `width == -1` and finite `weight > 0`.
- **Legacy boolean visibility:** On read, `visible: true` (mapped to `default`) or `visible: false` (mapped to `hide`) is accepted in place of `visibility` when both `width` and `weight` are present; supplying both `visible` and `visibility` rejects the group. Saves always emit `visibility`.
- **Frontend-local geometry:** Desktop pixel widths and TUI terminal-cell widths are never shared or converted across frontends.

## List-presentation preference group

The literal top-level key is `trackView.presentations`:

```yaml
trackView.presentations:
  version: 1
  libraryId: 123e4567-e89b-12d3-a456-426614174000
  preferences:
    - listId: 10
      presentationId: albums
```

| Mapping         | Field            | YAML type               | Requirement and rules                                       |
| --------------- | ---------------- | ----------------------- | ----------------------------------------------------------- |
| Root            | `version`        | Unsigned 32-bit integer | Required; must equal `1` (checked first)                    |
| Root            | `libraryId`      | Canonical UUID string   | Required `8-4-4-4-12` hex UUID of the owning library        |
| Root            | `preferences`    | Sequence of mappings    | Required (may be empty)                                     |
| `preferences[]` | `listId`         | Unsigned 32-bit integer | Required, nonzero, unique across `preferences`              |
| `preferences[]` | `presentationId` | String                  | Required canonical built-in slug or 16-hex-digit custom key |

A well-formed 16-hex-digit custom `presentationId` need not exist in the current workspace to deserialize; fallback resolution belongs to [track browsing](../../system/presentation/track-browsing.md).

## Validation rules

- `version` is checked first (`NotSupported` for values other than `1`); unknown, missing, or duplicate keys, malformed elements, duplicate `listId` or `field` entries, and mismatched fixed/flexible dimensions reject the entire group without mutating seeded state.
- `trackView.columnLayouts` and `trackView.presentations` load independently so a rejected sibling never discards a valid group, and frontends install loaded snapshots before connecting change-save observers.
- **Cross-library and deleted-List pruning:** When `libraryId` differs from the open library's UUID, deserialization retains only virtual-List entries (`4294967295` All Tracks) rather than rejecting the group. On restore against the matching library, entries whose `listId` is neither a live stored List nor a virtual List are dropped.

## Compatibility and versioning

Both groups accept only `version: 1` as losable state ([persistence and managed state](../../system/persistence/README.md)): rejected groups leave defaults active and may be replaced on a subsequent checkpoint (AppKit suppresses `trackView.presentations` saves for the remainder of a session whose load failed). Renaming any field, group, or built-in preset slug requires an explicit compatibility decision.

## Related documents

- [Track browsing](../../system/presentation/track-browsing.md)
- [Runtime track field catalog](../library/model/track-field.md)
- [Track presentation presets](track-preset.md)
- [Workspace session state](../workspace/session-state.md)
- [Application managed-state surface](../persistence/application-config.md)
