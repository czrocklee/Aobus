# Shell layout document

GTK and Windows build their shell widget trees from version-1 YAML layout documents, and GTK additionally persists per-node interactive state in standalone version-1 component-state YAML files. Component types, properties, and action IDs belong to the [shell layout schema](layout-schema.md); runtime expansion, fallback, editing, and state promotion belong to [application shell](../../system/shell.md).

## Layout document (`version: 1`)

### Document root

A layout document is a closed mapping (stored under the `layout` top-level `ConfigStore` group in GTK `<config>/layouts/<preset-id>.yaml`, and as standalone files in Windows `Assets\Layout\`):

| Key         | YAML type                            | Required | Meaning                                               |
| ----------- | ------------------------------------ | -------- | ----------------------------------------------------- |
| `version`   | Unsigned integer                     | Yes      | Must equal `1` (checked before `root` or `templates`) |
| `root`      | `LayoutNode` mapping                 | Yes      | Root node of the authored shell tree                  |
| `templates` | Mapping from `<template-id>` to node | No       | Reusable authored subtrees (exact case-sensitive IDs) |

GTK compiles built-in `classic` and `modern` presets from `default_layout.yaml` and `modern_layout.yaml`; Windows ships `windows.modern` and `windows.classic` in `Assets\Layout\` ([shell layout schema](layout-schema.md#windows-layout-schema)).

### Node mapping

Every `LayoutNode` is a closed mapping limited to six keys:

| Key        | YAML type                            | Emission            | Meaning                                                         |
| ---------- | ------------------------------------ | ------------------- | --------------------------------------------------------------- |
| `id`       | String                               | Omitted when empty  | Optional node identity (required for stateful/reconciled nodes) |
| `type`     | Non-empty string                     | Always emitted      | Registered component type ID or `template`                      |
| `props`    | Mapping from string to `LayoutValue` | Omitted when empty  | Component-specific properties and action bindings               |
| `layout`   | Mapping from string to `LayoutValue` | Omitted when empty  | Common placement and shell-dialect styling fields               |
| `children` | Sequence of `LayoutNode`             | Omitted when empty  | Ordered child nodes                                             |
| `tooltip`  | `LayoutNode` mapping                 | Omitted when absent | Authored tooltip subtree (GTK only)                             |

Common `layout` placement fields shared across shells are `hexpand` and `vexpand` (`bool`), `halign` and `valign` (`fill`, `start`, `end`, `center`), `widthRequest` and `heightRequest` (finite numbers `<= 2,147,483,647`; negative values clear any minimum, omission keeps shell default), and `visible` (`bool`).

### Value types

Every entry in `props` and `layout` decodes into one `LayoutValue` variant:

| Variant         | YAML representation                                            |
| --------------- | -------------------------------------------------------------- |
| Null            | Explicit YAML null                                             |
| Boolean         | Unquoted `true` or `false`                                     |
| 64-bit integer  | Unquoted signed 64-bit integer scalar                          |
| Double          | Unquoted floating-point scalar                                 |
| String          | Quoted scalar, or unquoted scalar not matching bool/int/double |
| String sequence | Sequence of non-null scalar strings                            |

Nested mappings and sequences containing null or non-scalar elements are rejected. Schema property descriptors classify expected values as `Bool`, `Int`, `Double`, `String`, `Enum`, `StringList`, or `Size`.

### Template expansion

A node with `type: template` expands a named entry from `templates`:

```yaml
type: template
props:
  templateId: playback.defaultBar
```

`templateId` is reserved to name the target template; any `id`, other `props`, `layout` entries, appended `children`, or `tooltip` on the reference node overlay the expanded template ([application shell](../../system/shell.md)). Missing, unknown, or recursive `templateId` references become diagnostic placeholder nodes in GTK (within resource limits) and reject the candidate in Windows.

### Resource limits

Every layout document must satisfy both file and tree budgets (`ValueTooLarge` on overflow):

| Budget dimension                            |   Limit |
| ------------------------------------------- | ------: |
| Serialized layout file size                 | 256 KiB |
| Authored entries (`root` + all `templates`) |   4,096 |
| Authored tree depth (root = `1`)            |      64 |
| Authored owned string bytes                 | 256 KiB |
| Effective entries after template expansion  |   2,048 |
| Effective depth (including template hops)   |      64 |
| Effective owned string bytes                | 512 KiB |

Each node, template-map entry, `props`/`layout` entry, and string-list element counts as one entry; owned string bytes sum node `id`/`type` strings, map keys, string values, and string-list elements (including template overlays before replacement). File ceilings apply before YAML parsing and before atomic write replacement; YAML encoding and decoding also cap tree depth at `64`.

### Layout validation and versioning

- Unknown or duplicate keys in root or node maps, empty or duplicate keys in `props`/`layout`/`templates`, unsupported `version`, empty `type`, or malformed sequence items reject the entire document.
- Preset filenames reject empty IDs and `/`, `\`, or `..`.
- User layout presets are protected configuration ([persistence and managed state](../../system/persistence/README.md), [decision 0020](../../decision/0020-versioning-and-upgrade-policy.md)): when `<config>/layouts/<preset-id>.yaml` has `version > 1`, GTK falls back to the built-in preset, posts one newer-layout warning, and refuses to overwrite or delete (`Reset`) that file (`NotSupported`). `Reset` also refuses to delete a file whose bytes cannot be read or exceed `256 KiB`.
- A dangling symbolic link reads as a missing preset. A single override write or removal with no selection change replaces or removes the link itself. A [Save that may require rollback](../../system/shell.md#component-state-bindings-reset-promotion-and-layout-editor) (multiple presets or a selection write) rejects a dangling link at any affected override path before changing files.

```yaml
layout:
  version: 1
  root:
    id: app-root
    type: box
    props:
      orientation: vertical
    children:
      - id: playback-bar
        type: template
        props:
          templateId: playback.defaultBar
        layout:
          valign: start
  templates:
    playback.defaultBar:
      type: box
      props:
        orientation: horizontal
        spacing: 6
      children:
        - type: playback.transportButton
          props:
            command: playPause
```

## Runtime component state

GTK persists interactive divider positions and pane reveal state per preset in `<state>/aobus/layout-state/<preset-id>.yaml` ([managed file locations](../persistence/location.md)) as a standalone YAML mapping (not a `ConfigStore` group):

| Mapping          | Key            | YAML type                            | Meaning                                                            |
| ---------------- | -------------- | ------------------------------------ | ------------------------------------------------------------------ |
| Root             | `version`      | Unsigned integer                     | Required; must equal `1` (checked first)                           |
| Root             | `preset`       | Non-empty string                     | Required; must match filename `<preset-id>`                        |
| Root             | `components`   | Mapping from `<node-id>` to entry    | Required (may be empty; non-empty unique `<node-id>` keys)         |
| `components[id]` | `type`         | Non-empty string                     | Required component type ID                                         |
| `components[id]` | `stateVersion` | Unsigned integer                     | Required; must equal `1` (checked first per entry)                 |
| `components[id]` | `baselineHash` | Non-empty string                     | Required 16-char XXH3-64 hex hash of state-relevant authored props |
| `components[id]` | `state`        | Mapping from string to `LayoutValue` | Required type-specific runtime state                               |

### Stateful components and promotion

Only expanded nodes with non-empty unique `id` and `persistentState: true` persist runtime state:

| Type               | Runtime `state` keys                   | Authored `baselineHash` inputs                                                                              | Promotion to authored layout                                                                                 |
| ------------------ | -------------------------------------- | ----------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------ |
| `split`            | `positionPercent` (number)             | `orientation`, `initialPositionPercent`, `position`, `resizeStart`, `resizeEnd`, `shrinkStart`, `shrinkEnd` | Writes clamped `initialPositionPercent`; clears fixed `position` and removes runtime `positionPercent`       |
| `collapsibleSplit` | `size` (integer), `revealed` (boolean) | `orientation`, `collapseSide`, `initialPositionPercent`, `position`, `revealed`                             | Writes `position` (`>= 50`); removes local `initialPositionPercent` and runtime `size`, retaining `revealed` |

Promotion writes to the node or template reference that supplies the instance. On a `split` reference, `position: -1` clears an inherited fixed position. On a `collapsibleSplit`, the promoted position takes precedence over an inherited percentage.

### Component-state validation and compatibility

- Root and entry mappings reject unknown or duplicate keys, unsupported `version` or `stateVersion` (`NotSupported`), empty/duplicate dynamic keys, malformed `LayoutValue` entries, or `preset` mismatch against `<preset-id>` (which additionally rejects NUL bytes).
- State resolution requires `version == 1`, `stateVersion == 1`, matching node `type`, and an exact `baselineHash` match; editing a node's state-relevant authored properties changes `baselineHash`, automatically invalidating and pruning stale runtime entries.
- Restore and promotion ignore invalid fields individually. `positionPercent` must be a finite number, `size` a positive integer no greater than `2147483647`, and `revealed` a boolean. For example, `size: 200.0` is a floating-point value, not an integer. GTK ignores that size, keeps a valid `revealed` flag and preserves the numeric type when saving other panels.
- A `split` without `initialPositionPercent` has a different baseline from an explicit `0` (automatic sizing versus zero percent). Previously saved divider state for a split without a percentage no longer matches. The built-in GTK presets specify percentages.
- Component state is regenerable losable state: deleting or rejecting the file leaves the authored layout intact.

```yaml
version: 1
preset: classic
components:
  library-detail-split:
    type: collapsibleSplit
    stateVersion: 1
    baselineHash: 0a1b2c3d4e5f6789
    state:
      size: 420
      revealed: true
```

## Related documents

- [Application shell](../../system/shell.md)
- [Shell layout schema](layout-schema.md)
- [Managed file locations](../persistence/location.md)
- [Application managed-state surface](../persistence/application-config.md)
