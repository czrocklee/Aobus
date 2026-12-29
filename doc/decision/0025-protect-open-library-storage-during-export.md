# Decision 0025: protect open library storage during export

## Context

An atomic rename guarantees a complete output, not a safe choice of destination. On POSIX an export can replace `data.mdb` while LMDB continues using the old mapping. The next open then finds YAML or image bytes instead of a database. Replacing a lock file can leave two processes holding locks on different files under the same name.

## Decision

The open library decides whether YAML and cover exports may use a destination. It checks the path the atomic writer will use, but follows links for the safety check. A link needed to reach storage normally resolves either to a directory along the way or to the storage file itself. Reject both classes rather than trying to prove which links the library traverses.

Reserve storage names in the database directory independently of what they resolve to. In particular, the first writer may not have created its lock yet, so there is no file identity to compare.

## Alternatives considered

- **Compare path strings or ban the database directory.** Different paths can reach the same file, and a lock can live behind a link outside the directory. A directory ban also rules out unrelated backups inside it.
- **Resolve the exact directory entry a rename would remove.** This would allow independent links to storage. It requires distinguishing hard links from alternate spellings of one entry and reconstructing intermediate link dependencies. On Linux, expanding link text produced paths too long to inspect even when kernel lookup succeeded. A procfs link's displayed target could also lead the traversal back to itself.
- **Put the restriction in the atomic writer.** That layer has no open library and cannot know which database or locks to protect.

## Consequences

A caller may have to choose another filename even when replacing an independent link would have been harmless. This costs less than losing a library or splitting its writer lock. The check relies on stable path bindings; it does not reserve a destination against concurrent changes.

See [export destinations](../system/library/yaml-transfer.md#export-destinations) for the current policy and [atomic replacement](../system/persistence/managed-files.md#atomic-file-replacement-aoutilityatomicfile) for installation guarantees.
