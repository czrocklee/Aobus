# Decision 0020: version persisted data for explicit upgrade

Aobus classifies persisted state into lossless library data, non-clobbering protected configuration, and disposable state/caches, upgrading released libraries only through explicit user-confirmed transactions.

## Context

Pre-release builds freely broke persisted formats without migrations, but once released, a library database holds irreplaceable curation (tags, Lists, saved order, and edited metadata) often stored beside music on removable drives shared across machines, while user-authored shortcuts, layout presets, and audio/theme preferences also represent real setup effort.
With one maintainer supporting four frontends and a CLI, forward-exclusion locks and newer-version config protections had to ship in version 1 even before the first upgrade runner exists.

## Decision

All versioned formats reset to `1` at first release, increment at most once per release cycle without reusing released numbers, and pin LMDB as part of the library format; every library open acquires a shared `.aobus-open.lock` beside the writer lease and rejects newer versions rather than attempting partial compatibility.
Persisted data divides into three closed policy classes:

- **Library data** (LMDB database and library YAML): every later release brings every earlier released version forward without losing curation; predicate-grammar changes that alter existing valid filters require a library version bump and filter rewrite, while order mutations refuse when a List's filter fails to parse.
- **Protected configuration** (`shortcuts` and `runtime` config groups, TUI preferences, shell layout presets, Windows desktop/theme documents, and additive AppKit `desktop.plist` keys): older versions stay readable, and older builds use session defaults with a notice rather than overwriting newer versions.
- **Losable state and caches** (window geometry, playback sessions, workspaces, and presentation caches): reset or dropped on version mismatch.

Library upgrades are always explicit (`aobus lib upgrade` or frontend confirmation): they save an unmodified backup copy first, hold `.aobus-open.lock` exclusively, run permanent self-contained per-version steps and current open validation inside one LMDB write transaction preserving IDs and revision without opening audio files, and treat a commit error as an uncertain outcome (reopening and inspecting the library before reporting).
`aobus lib rollback` saves the current `data.mdb` as an additional rollback-eligible copy, syncs both copies, and atomically renames the chosen copy over `data.mdb` with a fresh `libraryId`; if power loss on exFAT interrupts replacement, rerunning `rollback` restores the copy (retaining any interim empty database created by an open as one more copy).
YAML imports convert earlier released documents through pure tree steps without opening audio files.

## Alternatives considered

- **Forward-compatible opens by older builds:** an older writer cannot maintain invariants of newer named databases (such as cleaning up rows in stores it does not know).
- **Automatic silent upgrade on open:** locks out other machines sharing a removable music drive that still run an older Aobus release.
- **Publish upgrades by renaming a rebuilt database:** file/directory replacement is not crash-safe on exFAT removable volumes, whereas an in-place LMDB transaction commit is.
- **Drop old upgrade steps after a deprecation window:** strands older libraries once historical binaries no longer run on current operating systems.
- **Treat all application configuration as losable:** discards user-authored keymaps, layout presets, and output preferences on routine updates.
- **Multiplex open and writer locks on one lock file:** whole-file `flock`/`LockFileEx` writer leases preclude shared readers on the same file, and POSIX byte-range `fcntl` locks drop when any descriptor for that file closes.

## Consequences

- Pre-release development databases and state files are discarded at the version-1 reset, while version 1 ships `.aobus-open.lock`, distinct newer-version diagnostics, release-bump guards, and protected-config non-overwrite rules ahead of the upgrade runner.
- Every post-release library schema change requires permanent LMDB and YAML conversion steps plus frozen cross-platform database and dump fixtures.
- After a rollback, peripheral state bound to the old `libraryId` remains unused rather than deleted, and reinstalling an older release against upgraded state is not promised.

## Related documents

- [Persistence overview](../system/persistence/README.md)
- [Library format changes](../development/library-format-changes.md)
- [Managed-state schemas](../development/managed-state-schemas.md)
- [Library database](../reference/library/storage/database.md)
- [Library YAML format](../reference/library/format/yaml.md)
