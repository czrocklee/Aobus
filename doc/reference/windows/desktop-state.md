# Windows desktop state

The Windows (WinUI) frontend persists global shell settings in the `desktop` group (`version: 1`) of `%LOCALAPPDATA%\Aobus\windows-settings.yaml` and reads optional theme overrides from `%LOCALAPPDATA%\Aobus\windows-theme.yaml` ([managed file locations](../persistence/location.md)). Per-List column layouts and presentation pins live separately in per-library `winui_layout.yaml` ([persisted presentation state](../presentation/persisted-state.md)); runtime shell behavior belongs to the [Windows desktop frontend](../../system/frontend/windows.md).

## Desktop settings (`desktop` group)

`windows-settings.yaml` is a `ConfigStore` YAML file containing `desktop` and `shortcuts` ([application managed state](../persistence/application-config.md)). The closed `desktop` mapping requires `version` (`1`) and treats every other field (including nested `window` keys) as optional over the caller's seed:

| Field                  | YAML type               | Default  | Bounds and rules                                                                                 |
| ---------------------- | ----------------------- | -------- | ------------------------------------------------------------------------------------------------ |
| `version`              | Unsigned 32-bit integer | `1`      | Required (`1`); checked before sibling fields                                                    |
| `window.x`             | Signed 32-bit integer   | `80`     | Normal-state window X in Windows workspace coordinates                                           |
| `window.y`             | Signed 32-bit integer   | `80`     | Normal-state window Y in Windows workspace coordinates                                           |
| `window.width`         | Signed 32-bit integer   | `1280`   | Normal-state width (`>= 640`)                                                                    |
| `window.height`        | Signed 32-bit integer   | `800`    | Normal-state height (`>= 480`)                                                                   |
| `window.maximized`     | Boolean                 | `false`  | Applied independently of normal-state bounds                                                     |
| `shellMode`            | `modern` or `classic`   | `modern` | Selects `windows.modern` or `windows.classic` ([shell layout schema](../shell/layout-schema.md)) |
| `lastLibraryPath`      | String                  | `""`     | Selected music-library root path                                                                 |
| `lastOutputBackendId`  | String                  | `""`     | Preferred audio backend ID                                                                       |
| `lastOutputProfileId`  | String                  | `""`     | Preferred backend profile ID                                                                     |
| `lastOutputDeviceId`   | String                  | `""`     | Preferred concrete endpoint ID                                                                   |
| `navigationPaneWidth`  | Finite number           | `240`    | Inclusive range `120..360`                                                                       |
| `inspectorPaneWidth`   | Finite number           | `320`    | Inclusive range `160..480`                                                                       |
| `recordPlayStatistics` | Boolean                 | `true`   | Reserved opt-out for recording play statistics; this build stores it and records no plays        |

- **Window bounds normalization:** Capturing live window bounds floors normal `width` and `height` to `640x480` in memory without resizing the native window so small normal bounds never block later settings saves; YAML deserialization still rejects stored values below `640x480`.
- **Output route restore:** When `lastOutputBackendId`, `lastOutputProfileId`, and `lastOutputDeviceId` are all non-empty, Windows restores that route as a binding pending request even if the endpoint is currently absent, without rewriting the file or substituting another device ([playback application commit](../../system/playback/application-commit.md)). Because WASAPI publishes concrete endpoint IDs, an empty `lastOutputDeviceId` does not restore a WASAPI route, and `desktop` carries no system-rerouting consent flag.

## Theme document (`windows-theme.yaml`)

`windows-theme.yaml` is an optional, unversioned standalone YAML root read by Aobus and never written by it. When present, all three top-level mappings and every token below are required:

| Mapping   | Field                  | Default                  | Validation rules                   |
| --------- | ---------------------- | ------------------------ | ---------------------------------- |
| `shared`  | `fontFamily`           | `Segoe UI Variable Text` | Non-empty string                   |
| `shared`  | `accent`               | `#06B6D4`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `shared`  | `windowBackground`     | `#111827`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `shared`  | `surface`              | `#1F2937`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `shared`  | `textPrimary`          | `#F9FAFB`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `shared`  | `textSecondary`        | `#9CA3AF`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `shared`  | `divider`              | `#374151`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `shared`  | `selection`            | `#334155`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `modern`  | `navigationBackground` | `#0F172A`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `modern`  | `inspectorBackground`  | `#172033`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `modern`  | `nowPlayingBackground` | `#0B1220`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `classic` | `chrome`               | `system`                 | `system` or `retro`                |
| `classic` | `toolbarBackground`    | `#F3F4F6`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `classic` | `treeBackground`       | `#FFFFFF`                | Hex color `#RRGGBB` or `#AARRGGBB` |
| `classic` | `statusBackground`     | `#E5E7EB`                | Hex color `#RRGGBB` or `#AARRGGBB` |

Soul geometry, brand colors, gradients, and motion are not configurable through `windows-theme.yaml`.

## Validation, compatibility, and versioning

- Unknown or duplicate keys in `desktop`, `window`, `shared`, `modern`, or `classic`, missing required theme tokens, out-of-range dimensions, or `version: 0` reject the candidate and leave defaults active (`desktop` and `shortcuts` load independently).
- Both `desktop` and `windows-theme.yaml` are protected configuration ([persistence and managed state](../../system/persistence/README.md), [decision 0020](../../decision/0020-versioning-and-upgrade-policy.md)):
  - A `desktop` group with `version > 1` is neither read nor overwritten for the entire session: WinUI runs on defaults, posts a startup warning to the notification feed and status line, and cannot persist a newly selected startup library root ([desktop library lifecycle](../../system/desktop-library-lifecycle.md)).
  - An invalid `windows-theme.yaml` at startup keeps stock Windows appearance and posts a warning to the notification feed and status line; an invalid live Reload keeps the previous appearance and reports the error on the status line. Before any post-release incompatible token change, `windows-theme.yaml` gains an explicit version marker.

## Examples

`windows-settings.yaml`:

```yaml
desktop:
  version: 1
  window: {x: 80, y: 80, width: 1280, height: 800, maximized: false}
  shellMode: modern
  lastLibraryPath: 'D:\Music'
  lastOutputBackendId: wasapi
  lastOutputProfileId: shared
  lastOutputDeviceId: '{0.0.0.00000000}.example'
  navigationPaneWidth: 240
  inspectorPaneWidth: 320
  recordPlayStatistics: true
```

`windows-theme.yaml`:

```yaml
shared:
  fontFamily: Segoe UI Variable Text
  accent: '#06B6D4'
  windowBackground: '#111827'
  surface: '#1F2937'
  textPrimary: '#F9FAFB'
  textSecondary: '#9CA3AF'
  divider: '#374151'
  selection: '#334155'
modern:
  navigationBackground: '#0F172A'
  inspectorBackground: '#172033'
  nowPlayingBackground: '#0B1220'
classic:
  chrome: system
  toolbarBackground: '#F3F4F6'
  treeBackground: '#FFFFFF'
  statusBackground: '#E5E7EB'
```

## Related documents

- [Windows desktop frontend](../../system/frontend/windows.md)
- [Desktop library lifecycle](../../system/desktop-library-lifecycle.md)
- [Shell layout schema](../shell/layout-schema.md)
- [Application managed-state surface](../persistence/application-config.md)
- [Persistence and managed state](../../system/persistence/README.md)
- [Use the Windows desktop](../../user/use-windows-desktop.md)
