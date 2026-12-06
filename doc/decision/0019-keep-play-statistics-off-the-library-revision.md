# Decision 0019: keep play statistics off the library revision

Recording playback history — plays, skips, and last-played timestamps — must never increment the library revision or occupy the live-runtime write lane.

## Context

Aobus shipped its version-1 library schema without a play-history store because
adding a named database later is a routine schema upgrade, whereas coupling play
counts to the library revision would lock in a contract expensive to reverse
once projections and editors depend on it.
Track authoring bindings validate against the committed library revision so
concurrent semantic edits fail as `Stale`, and the live `LibraryWriteLane`
([Decision 0015](0015-sequence-live-runtime-library-writes.md)) admits at most
one interactive command and one background mutation at a time before returning
`Busy` or `ResourceBusy`.

## Decision

Play counts, skip counts, and last-played timestamps must never advance the
library revision, traverse `LibraryWriteLane`, or publish through library
revision change sets.
When play statistics are introduced, they will live in non-revisioned storage
with dedicated write and notification paths.
Explicit user ratings remain curated metadata edits outside this rule.

## Alternatives considered

- **Record each play as an ordinary revisioned library write:** advances the revision on every track transition, turning open metadata editors `Stale` and contending with interactive edits on `LibraryWriteLane`.
- **Batch plays into periodic revisioned writes:** lowers write frequency, but still invalidates open editors unpredictably without any user-authored change.

## Consequences

- Future play-statistics views will require their own durability and refresh notifications rather than relying on library revision publication.
- Introducing a statistics database requires a library format upgrade under [Decision 0020](0020-versioning-and-upgrade-policy.md) because [closed admission](0008-close-library-admission-and-trust-live-storage.md) verifies the exact named-database catalog.
- Listening history prior to shipping that store is not recorded.

## Related documents

- [Library database](../reference/library/storage/database.md)
- [Library mutation and publication](../system/library/mutation-and-publication.md)
- [Authoring](../system/presentation/authoring.md)
- [Decision 0008: close library admission and trust live storage](0008-close-library-admission-and-trust-live-storage.md)
- [Decision 0015: sequence live-runtime library writes](0015-sequence-live-runtime-library-writes.md)
- [Decision 0020: version persisted data for explicit upgrade](0020-versioning-and-upgrade-policy.md)
