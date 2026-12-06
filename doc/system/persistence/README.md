# Persistence and versioning

Aobus has no monolithic persistence service: each component that owns a value's live behavior owns its typed model, explicit schema, compatibility rules, and save/restore policy, layered over shared LMDB, YAML, and atomic-file mechanisms.

```text
semantic owner -> coherent candidate / snapshot -> explicit owner schema
               -> ConfigStore or specialized store -> ao::yaml -> AtomicFile -> composition-root path
```

## Storage mechanisms and domain owners

| Stored surface                                          | Mechanism and authority                                                                                                                                                                                                                                                                                    |
| ------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Durable music-library records                           | `ao::library::MusicLibrary` ([library structure](../library/structure.md), [database schema](../../reference/library/storage/database.md)) over [`ao::lmdb`](lmdb-operation.md)                                                                                                                            |
| Grouped managed state, YAML trees, and file replacement | [`ConfigStore`, `ao::yaml`, and `AtomicFile`](managed-files.md); group registry in [application configuration](../../reference/persistence/application-config.md); paths in [managed locations](../../reference/persistence/location.md)                                                                   |
| Interactive sessions and preferences                    | [Workspace](../workspace.md), [playback session](../playback/session-persistence.md), [presentation](../presentation/README.md), and [shell layouts](../shell.md) ([layout documents](../../reference/shell/layout-document.md))                                                                           |
| Portable library YAML interchange                       | [Library YAML format](../../reference/library/format/yaml.md) and [YAML transfer](../library/yaml-transfer.md) (never `ConfigStore`)                                                                                                                                                                       |
| Regenerable caches and logs                             | [Cover art caches](../cover-art-delivery.md), [Linux MPRIS art](../frontend/mpris.md), and [logs](../../reference/persistence/location.md); deleting caches never changes library or managed-state facts, though cached cover bytes may be the last surviving copy if all carrier audio files were removed |

## Ownership and composition invariants

- **Explicit owner schemas:** Every managed payload uses an explicit `ConfigSchema` beside its semantic owner (`ao/yaml/Reflect.h` is one-way output only and forbidden in application managed-state code). Deserialization produces an isolated candidate that the semantic owner validates before installing into live state.
- **Path discovery boundary:** Composition roots resolve platform config/cache directories, overrides, and store sharing; runtime `LibraryPaths` derives only canonical `<root>/.aobus/...` database, managed-data, and log paths from a supplied music root.
- **Single writer per target:** Each durable target has one application writer authority. Desktop restarts checkpoint or terminally retire playback state and release all old writers before spawning the successor ([desktop library lifecycle](../desktop-library-lifecycle.md), [session lifecycle](../session-lifecycle.md)); borrowed stores must outlive runtime shutdown.
- **Library IDs in global stores:** Global files may hold library identities only when their lifecycle pairs the payload with the active library and validates those identities on restore.
- **Composite multi-store saves:** Operations spanning independent files define per-store outcomes without cross-file rollback (for example, WinUI's desktop-settings commit runs a best-effort workspace checkpoint first, while only the atomic desktop-settings save determines operation success and durable-root admission).

## Format versioning and persisted data classes

Each versioned format uses a monotonically increasing integer starting at `1` in the first release (pre-release development data is unsupported). Versions advance at most once per release cycle; builds read only documented versions and refuse newer ones without forward-compatibility flags ([Decision 0020](../../decision/0020-versioning-and-upgrade-policy.md)). Every persisted format belongs to one of three classes; the first two are closed lists whose membership requires a policy change.

### Library data

The [library database](../../reference/library/storage/database.md) and [library YAML](../../reference/library/format/yaml.md) hold irreplaceable user curation. Both accept version `1` only today, refuse newer versions without modifying them, and after the first release migrate every earlier released version forward without data loss ([library format changes](../../development/library-format-changes.md)).

### Protected configuration

Protected formats hold deliberate user configuration that an older build must never silently discard or overwrite:

- `ConfigStore` groups (`ProtectedConfigSchema`, mapping with `uint32` `version`): `shortcuts` (GTK, TUI, Windows), `runtime` (GTK, TUI), TUI `preferences`, and Windows `desktop`;
- shell layout presets (`ShellLayoutStore`);
- AppKit `desktop.plist` (unversioned Foundation dictionary);
- Windows user-authored theme document (currently unversioned, read-only).

For versioned protected groups and shell layout presets:

- Every schema change (including additive fields) increments `kVersion`, and every older released version remains readable ([managed-state schemas](../../development/managed-state-schemas.md)).
- When stored `version > kVersion`, the build keeps session defaults, refuses `load()`, `save()`, `saveTogether()`, and `removeGroup()` with `NotSupported` (`ShellLayoutStore` likewise refuses removing newer or unreadable preset files), and carries newer sibling groups through unchanged on other group writes ([managed files](managed-files.md#protected-groups)).
- On load, GTK, TUI, and Windows post one member-keyed warning to the [notification feed](../failure-and-reporting.md) stating that this version ignores and will not overwrite the member; subsequent save refusals add no duplicate feed warning unless the initiating command reports its own failure (such as shortcut editing).
- Because `ConfigStore` caches its initial file snapshot without rereading external edits, concurrent writes by a newer build while an older build is already running can be overwritten on the older build's next sibling save; `ShellLayoutStore` rereads per preset save and avoids this window.

AppKit `desktop.plist` rewrites the dictionary whole while preserving unknown top-level keys: existing top-level keys never change value or subtree schema, new settings use new top-level keys, and type-checked reads fall back per key (or skip invalid list items). The read-only Windows theme document leaves native Windows appearance active and posts a startup warning on load failure, and will gain a version before any breaking token change.

### Losable state and caches

All other persisted artifacts — such as GTK `window`/`session` groups, playback sessions, `workspace`, shell component state, per-library presentation files, and caches — fall back to defaults on version mismatch or rejection, and later saves may overwrite them. The sole exception is `workspace`: when restore fails for any reason other than group absence, the session calls `ConfigStore::preserveGroup("workspace")` to retain the unread bytes until explicit removal while running an in-memory fallback view ([workspace](../workspace.md)).

## Related documents

- [LMDB operations](lmdb-operation.md)
- [Managed files, YAML, and atomic replacement](managed-files.md)
- [Managed file locations](../../reference/persistence/location.md)
- [Application configuration](../../reference/persistence/application-config.md)
- [Decision 0020: versioning and upgrade policy](../../decision/0020-versioning-and-upgrade-policy.md)
- [Library format changes](../../development/library-format-changes.md)
- [Managed-state schemas](../../development/managed-state-schemas.md)
