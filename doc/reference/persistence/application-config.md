# Application managed-state surface

Interactive frontends persist configuration, session checkpoints, shortcuts, and presentation preferences in grouped YAML files plus standalone shell state files. Platform file paths belong to [managed file locations](location.md), and atomic replacement, candidate isolation, and protected-group mechanics belong to [persistence and managed state](../../system/persistence/README.md) and [managed files](../../system/persistence/managed-files.md).

## Logical documents

Each logical document maps to a distinct physical file ([managed file locations](location.md)). Dots inside `trackView.columnLayouts` and `trackView.presentations` are literal characters in a single top-level YAML key, not nested mappings. AppKit's `desktop.plist` uses Foundation property-list serialization outside this YAML registry.

| Logical document           | Scope                     | Registered top-level YAML surface                                                       |
| -------------------------- | ------------------------- | --------------------------------------------------------------------------------------- |
| Global GTK config          | Application-global (GTK)  | `window`, `runtime`, `session`, `shortcuts`, `playback-session`                         |
| Global TUI config          | Application-global (TUI)  | `runtime`, `shortcuts`, `preferences`                                                   |
| Runtime workspace config   | Per-library or `--config` | `workspace`; also `playback-session` in TUI                                             |
| AppKit library state       | Per-library (AppKit)      | `workspace`, `playback-session`, `trackView.presentations`                              |
| GTK library presentation   | Per-library (GTK)         | `trackView.columnLayouts`, `trackView.presentations`                                    |
| TUI library presentation   | Per-library (TUI)         | `trackView.columnLayouts`, `trackView.presentations`, `navigation`, `panels`            |
| Windows desktop settings   | Application-global (Win)  | `desktop`, `shortcuts`                                                                  |
| Windows playback session   | Application-global (Win)  | `playback-session` (isolated so playback write-sealing never rewrites desktop settings) |
| WinUI library presentation | Per-library (WinUI)       | `trackView.columnLayouts`, `trackView.presentations`                                    |
| Shell layout preset        | Per-preset (GTK)          | `layout`                                                                                |
| Shell component state      | Per-preset (GTK)          | Standalone YAML root (`version`, `preset`, `components`; no top-level group wrapper)    |
| Windows theme              | Application-global (Win)  | Standalone YAML root (`shared`, `modern`, `classic`; read-only to Aobus)                |

### Group registry

| Logical document                        | Literal group             | Version key and value                      | Durability class                        | Field schema owner                                                                  |
| --------------------------------------- | ------------------------- | ------------------------------------------ | --------------------------------------- | ----------------------------------------------------------------------------------- |
| Global GTK config                       | `window`                  | None                                       | Losable state                           | [Global GTK window group](#global-gtk-window-group)                                 |
| Global GTK / TUI config                 | `runtime`                 | Required `version: 1`                      | Protected configuration                 | [Global runtime-preference group](#global-runtime-preference-group)                 |
| Global GTK config                       | `session`                 | None                                       | Losable state                           | [Global GTK application-session group](#global-gtk-application-session-group)       |
| Global GTK / TUI / Windows settings     | `shortcuts`               | Required `version: 1`                      | Protected configuration                 | [Global shortcut group](#global-shortcut-group), [keyboard map](../shell/keymap.md) |
| Global TUI config                       | `preferences`             | Required `version: 1`                      | Protected configuration                 | [Global TUI preferences](#global-tui-preferences)                                   |
| GTK / TUI / Windows / AppKit playback   | `playback-session`        | Required `schemaVersion: 1`                | Losable state                           | [Playback session state](../playback/session-state.md)                              |
| GTK / TUI / Windows / AppKit workspace  | `workspace`               | Required `presentationVersion: 3`          | Losable state (retained on failed load) | [Workspace session state](../workspace/session-state.md)                            |
| GTK / TUI / WinUI presentation          | `trackView.columnLayouts` | Required `version: 1`                      | Losable state                           | [Persisted presentation state](../presentation/persisted-state.md)                  |
| GTK / TUI / WinUI / AppKit presentation | `trackView.presentations` | Required `version: 1`                      | Losable state                           | [Persisted presentation state](../presentation/persisted-state.md)                  |
| TUI library presentation                | `navigation`              | Required `version: 1`                      | Losable state                           | [TUI navigation and panel groups](#tui-navigation-and-panel-groups)                 |
| TUI library presentation                | `panels`                  | Required `version: 1`                      | Losable state                           | [TUI navigation and panel groups](#tui-navigation-and-panel-groups)                 |
| Windows desktop settings                | `desktop`                 | Required `version: 1`                      | Protected configuration                 | [Windows desktop state](../windows/desktop-state.md)                                |
| Shell layout preset                     | `layout`                  | Required `version: 1`                      | Protected configuration                 | [Shell layout document](../shell/layout-document.md)                                |
| Shell component state                   | _(standalone root)_       | Root `version: 1`, entry `stateVersion: 1` | Losable state                           | [Shell layout document](../shell/layout-document.md#runtime-component-state)        |
| Windows theme                           | _(standalone root)_       | None                                       | Protected configuration                 | [Windows desktop state](../windows/desktop-state.md)                                |

## Inline group schemas

### Global GTK window group

`window` stores unversioned window geometry:

| Field       | YAML type         | Default | Validation and checkpoint rule                                                           |
| ----------- | ----------------- | ------- | ---------------------------------------------------------------------------------------- |
| `width`     | Signed 32-bit int | `989`   | Scalar range only; retains last positive unmaximized width across maximized checkpoints  |
| `height`    | Signed 32-bit int | `801`   | Scalar range only; retains last positive unmaximized height across maximized checkpoints |
| `maximized` | Boolean           | `false` | Canonical boolean; maximized checkpoints update only `maximized`                         |

Missing known fields retain the caller's seed, unknown fields are ignored, and duplicate or malformed known fields reject the group.

### Global runtime-preference group

`runtime` (GTK and TUI) requires `version: 1` (checked before sibling keys), tolerates unknown keys, rejects duplicate keys or malformed present scalars, and retains seeded values for omitted optional keys:

| Field                      | YAML type   | Default | Meaning                                                                                   |
| -------------------------- | ----------- | ------- | ----------------------------------------------------------------------------------------- |
| `version`                  | Unsigned 32 | `1`     | Required schema version (`1`)                                                             |
| `lastOutputBackendId`      | String      | `""`    | Preferred audio backend ID                                                                |
| `lastOutputProfileId`      | String      | `""`    | Preferred backend profile ID                                                              |
| `lastOutputDeviceId`       | String      | `""`    | Preferred output device ID                                                                |
| `lastLayoutPreset`         | String      | `""`    | Selected shell-layout preset ID                                                           |
| `lastThemePreset`          | String      | `""`    | Selected theme preset ID                                                                  |
| `allowSystemOutputReroute` | Boolean     | omitted | Optional PipeWire rerouting consent                                                       |
| `recordPlayStatistics`     | Boolean     | `true`  | Reserved opt-out for recording play statistics; this build stores it and records no plays |

Output restore rules ([playback application commit](../../system/playback/application-commit.md), [audio execution](../../system/playback/audio-execution.md)):

- **Binding route:** Restore requires non-empty `lastOutputBackendId` and `lastOutputProfileId`. When `lastOutputDeviceId` is non-empty, the preference is binding even if the backend, device, or profile is unavailable; Aobus never substitutes another endpoint.
- **Empty device ID:** Requests a provider-defined default (requiring a published empty-ID catalog entry, except PipeWire `shared` which may be requested before discovery; WASAPI and Core Audio publish concrete endpoint IDs).
- **PipeWire and ALSA identifiers:** Named PipeWire devices persist as `node:<node.name>` (legacy numeric object IDs do not match). Direct ALSA endpoints persist as `alsa:port:v1:<topology-id>` (legacy `hw:C,D` strings remain unresolved until reselected, never matching by current card slot).
- **`allowSystemOutputReroute`:** Grants rerouting permission iff unquoted `true` is stored alongside explicit `lastOutputBackendId: pipewire`, non-empty NUL-free `lastOutputDeviceId: node:...`, and `lastOutputProfileId` of `shared` or `exclusive`. Missing, `false`, quoted, or malformed values grant no permission without rejecting an otherwise valid route. Serialization emits `true` or `false` for eligible PipeWire routes and omits the key otherwise.

### Global GTK application-session group

`session` records unversioned reopen state and the last engine-confirmed audio output (distinct from `playback-session`):

| Field                 | YAML type | Default | Meaning                                  |
| --------------------- | --------- | ------- | ---------------------------------------- |
| `lastLibraryPath`     | String    | `""`    | Last selected music-library root path    |
| `lastOutputBackendId` | String    | `""`    | Last engine-confirmed audio backend ID   |
| `lastOutputProfileId` | String    | `""`    | Last engine-confirmed backend profile ID |
| `lastOutputDeviceId`  | String    | `""`    | Last engine-confirmed output device ID   |

Missing fields retain the seed, unknown keys are ignored, and duplicate or malformed known keys reject the group. GTK consults `session` output fields only when `runtime` provides no usable preference, applies the same endpoint-ID rules as `runtime`, and never grants `allowSystemOutputReroute` from `session`.

### Global TUI preferences

`preferences` in `<config>/tui.yaml` is a closed mapping requiring `version: 1` (checked first); omitted fields use defaults, while unknown, duplicate, or out-of-range fields reject the group:

| Field                     | Default                | Accepted values                                                                                 |
| ------------------------- | ---------------------- | ----------------------------------------------------------------------------------------------- |
| `version`                 | `1`                    | Required unsigned integer `1`                                                                   |
| `language`                | `""`                   | `""` (follow system), `en`, `de`, `es`, `fr`, `ja`, `zh-Hans`, `zh-Hant`                        |
| `coverArtMode`            | `auto`                 | `auto`, `kitty`, `blocks`, `off`                                                                |
| `panelSeparator`          | `single`               | `single` (shared border), `double` (adjacent borders)                                           |
| `terminalTitleFormat`     | `$artist " - " $title` | Scalar [format expression](../query/format-language.md); `""` disables terminal-title ownership |
| `terminalTitleSoul`       | `true`                 | Boolean (prefix enabled terminal title with the 3-cell Soul animation)                          |
| `revealIndicatorsOnHover` | `false`                | Boolean                                                                                         |
| `dimBackdrop`             | `true`                 | Boolean                                                                                         |
| `reducedMotion`           | `false`                | Boolean                                                                                         |
| `mouseEnabled`            | `true`                 | Boolean                                                                                         |
| `qualityHover`            | `true`                 | Boolean                                                                                         |
| `wheelStep`               | `3`                    | Integer `1..10` tracks                                                                          |
| `seekSeconds`             | `5`                    | Integer `1..60` seconds                                                                         |
| `volumePercent`           | `5`                    | Integer `1..10` percentage points                                                               |

Invalid `preferences` fall back to defaults with a startup warning without rewriting the file; Settings persists accepted candidates before publishing live changes while preserving sibling groups (`runtime`, `shortcuts`, and unknown groups).

### Global shortcut group

`shortcuts` (GTK, TUI, and Windows) is a closed mapping requiring `version: 1` (checked first) and `bindings`:

```yaml
shortcuts:
  version: 1
  bindings:
    playback.playPause:
      - Ctrl+Shift+P
    playback.cycleRepeat: []
```

Each present `<action-id>` replaces that action's complete default chord list (`[]` unbinds; omitted actions keep defaults), and saves emit only non-default actions. Missing `bindings`, unknown root keys, empty or duplicate action IDs, non-sequence values, or null/non-scalar chords reject the group; unparseable chord strings within a structurally valid sequence are skipped individually ([keyboard map](../shell/keymap.md)). GTK and TUI persist edited shortcuts before publishing live bindings; Windows reads hand-authored `shortcuts` without an in-app editor.

### TUI navigation and panel groups

`<root>/.aobus/tui_layout.yaml` includes two closed TUI-only groups saved atomically alongside `trackView.columnLayouts` and `trackView.presentations`:

| Group        | Required fields                            | Rules and fallback                                                                                                |
| ------------ | ------------------------------------------ | ----------------------------------------------------------------------------------------------------------------- |
| `navigation` | `version: 1`, `enabled` (boolean)          | Missing or invalid group defaults to `enabled: true`; checkpoints run only on explicit enable/disable             |
| `panels`     | `version: 1`, `navigation`, `detail` (int) | Nonnegative terminal-cell widths including borders (`0` = automatic); transient drag/clamp previews never persist |

## Validation rules

- Group keys are exact and case-sensitive; duplicate top-level group keys reject file initialization.
- Every group validates a complete typed candidate before replacing in-memory state; unregistered top-level groups are preserved untouched when rewriting known groups.
- TUI rejects `--config` paths that alias `tui_layout.yaml` or `<config>/tui.yaml` before constructing stores.

### Frontend policy without a persistent application location

When no persistent `<config>` directory is available ([managed file locations](location.md)):

- **GTK:** Opens global config and layout stores in no-location mode and runs on survivable defaults.
- **TUI:** Opens `<config>/tui.yaml` in no-location mode (logging once at startup), while still requiring `<root>/.aobus/` or `--config` workspace preparation to succeed. Explicit Settings saves (`preferences` and `shortcuts`) fail with `NotFound` when no persistent location exists rather than claiming volatile changes were persisted.
- **WinUI and AppKit:** Reject startup when their required state root cannot be resolved or prepared.

## Compatibility and versioning

- **Protected configuration** (`runtime`, `shortcuts`, `preferences`, `desktop`, `layout`): When a group carries a `version` higher than supported, the store refuses to read, overwrite, or delete it for the session, keeping defaults in memory and posting one startup warning per newer surface ([persistence and managed state](../../system/persistence/README.md), [decision 0020](../../decision/0020-versioning-and-upgrade-policy.md)). Every post-release schema change increments `version` while keeping older released versions readable. (Pre-release builds that predate `allowSystemOutputReroute` in `runtime` version `1` ignore it on read.)
- **Losable state** (`window`, `session`, `playback-session`, `trackView.columnLayouts`, `trackView.presentations`, `navigation`, `panels`, shell component state): Malformed or unsupported versions fall back to seeded defaults and may be replaced by later saves (except AppKit `trackView.presentations` within the failing session, and `workspace`, which retains unread bytes until explicit group removal; see [workspace](../../system/workspace.md)).

## Examples

```yaml
window:
  width: 989
  height: 801
  maximized: false
runtime:
  version: 1
  lastOutputBackendId: pipewire
  lastOutputProfileId: shared
  lastOutputDeviceId: "node:speakers"
  lastLayoutPreset: classic
  lastThemePreset: classic
  allowSystemOutputReroute: false
  recordPlayStatistics: true
session:
  lastLibraryPath: /music
  lastOutputBackendId: pipewire
  lastOutputProfileId: shared
  lastOutputDeviceId: "node:speakers"
shortcuts:
  version: 1
  bindings:
    playback.playPause:
      - Ctrl+Shift+P
    playback.cycleRepeat: []
```

## Related documents

- [Managed file locations](location.md)
- [Playback session state](../playback/session-state.md)
- [Workspace session state](../workspace/session-state.md)
- [Persisted presentation state](../presentation/persisted-state.md)
- [Windows desktop state](../windows/desktop-state.md)
- [Keyboard map](../shell/keymap.md)
- [Shell layout document](../shell/layout-document.md)
- [Persistence and managed state](../../system/persistence/README.md)
- [Managed files](../../system/persistence/managed-files.md)
