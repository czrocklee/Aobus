# Decision 0019: keep play statistics off the library revision

Recording playback history — plays, skips, and last-played timestamps — must never increment the library revision or occupy the live-runtime write lane.

## Context

Play history was deferred while the version-1 library schema took shape:
adding a named database is a routine schema change, whereas coupling play
counts to the library revision would lock in a contract expensive to reverse
once projections and editors depend on it. Before the first release, version 1
gained the `play_stats` table so recorded history would not need a format
upgrade later.
Track authoring bindings validate against the committed library revision so
concurrent semantic edits fail as `Stale`, and the live `LibraryWriteLane`
([Decision 0015](0015-sequence-live-runtime-library-writes.md)) admits at most
one interactive command and one background mutation at a time before returning
`Busy` or `ResourceBusy`.

## Decision

Recording playback history must never advance the library revision, traverse
`LibraryWriteLane`, or publish through library revision change sets.
Recorded statistics will reach the `play_stats` table through dedicated write
and notification paths.
A library YAML import that carries play statistics is a user-authored write
and applies them in its own revisioned transaction.
Explicit user ratings remain curated metadata edits outside this rule.

## Alternatives considered

- **Record each play as an ordinary revisioned library write:** advances the revision on every track transition, turning open metadata editors `Stale` and contending with interactive edits on `LibraryWriteLane`.
- **Batch plays into periodic revisioned writes:** lowers write frequency, but still invalidates open editors unpredictably without any user-authored change.

## Consequences

- Future play-statistics views will require their own durability and refresh notifications rather than relying on library revision publication.
- The version-1 `play_stats` table holds only a play count and a last-played instant per Track. Skip counts, per-play history, or any other new statistics table requires a library format upgrade under [Decision 0020](0020-versioning-and-upgrade-policy.md), because [closed admission](0008-close-library-admission-and-trust-live-storage.md) verifies the exact named-database catalog and each row's exact size.
- Listening history prior to shipping the recorder is not recorded.

## Related documents

- [Library database](../reference/library/storage/database.md)
- [Library mutation and publication](../system/library/mutation-and-publication.md)
- [Authoring](../system/presentation/authoring.md)
- [Decision 0008: close library admission and trust live storage](0008-close-library-admission-and-trust-live-storage.md)
- [Decision 0015: sequence live-runtime library writes](0015-sequence-live-runtime-library-writes.md)
- [Decision 0020: version persisted data for explicit upgrade](0020-versioning-and-upgrade-policy.md)
