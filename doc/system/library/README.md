# Library

The library subsystem connects durable Track, List, dictionary, manifest, and cover-resource records in LMDB to asynchronous commands, background jobs, leased track sources, and live UI projections:

```text
MusicLibrary storage and transactions (core/library/include/ao/library/)
  -> runtime Library reads, LibraryCommands, LibraryJobs, and LibraryChanges
  -> TrackSourceCache and leased TrackSource sequences
  -> TrackListProjection and TrackDetailProjection
  -> workspace, playback, UIModel, and frontends
```

`CoreRuntime` owns physical storage, the runtime library roles, `LibraryChanges`, and `TrackSourceCache` for one music root (used directly by the CLI without interactive projections). `AppRuntimeOwner` composes `ViewService`, projections, workspace, and playback above `CoreRuntime` ([system overview](../overview.md)).

## Subsystem contracts

| Task or boundary                                                                                                               | Contract                                                                 |
| ------------------------------------------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------ |
| Physical capabilities, open-time admission, live-storage trust, `LibraryWriteLane`, `Maintenance`, and `Closing`               | [Structure and storage ownership](structure.md)                          |
| Snapshot reads, `LibraryCommands`, authoring bindings, tag-backed Lists, revision settlement, and `LibraryJobs` execution      | [Mutation, publication, and task execution](mutation-and-publication.md) |
| Filesystem scan planning, two-phase item admission, case/move relinking, CUE binding, and audio-identity backfill/verification | [Scan and audio identity](scan-and-identity.md)                          |
| YAML export/import modes, baselines, preview-bound restore, alias budgets, and atomic publication                              | [YAML transfer](yaml-transfer.md)                                        |
| `TrackSource` leases, expression + saved-rank algebra, `TrackListProjection` deltas, and `TrackDetailProjection` aggregation   | [Sources and projections](sources-and-projections.md)                    |

## Neighboring contracts and references

- **Media and artwork:** [Media reading](../media-reading.md) extracts tags, technical properties, CUE sheets, and audio payloads; [cover-art delivery](../cover-art-delivery.md) resolves digest-keyed bytes without storing image payloads in LMDB.
- **Queries, views, and authoring UI:** [Query evaluation](../query-evaluation.md) compiles List predicates and scalar formats; [workspace](../workspace.md) owns view identities and sessions; [authoring](../presentation/authoring.md) owns UIModel edit drafts above runtime bindings.
- **Storage mechanics and schemas:** [LMDB operation](../persistence/lmdb-operation.md) defines native transactions below library policy; the [database](../../reference/library/storage/database.md), [Track](../../reference/library/model/track.md), [List](../../reference/library/model/list.md), [track-field](../../reference/library/model/track-field.md), and [YAML format](../../reference/library/format/yaml.md) references define persisted layouts and field rules.
