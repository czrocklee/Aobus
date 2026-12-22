# Library format changes

Use this workflow when modifying the LMDB library layout or library YAML interchange format so every released format version remains upgradable without losing user curation ([Decision 0020](../decision/0020-versioning-and-upgrade-policy.md)).
Application-managed configuration files follow [managed-state schemas](managed-state-schemas.md) instead; compatibility rules belong to the [library database](../reference/library/storage/database.md), [library YAML](../reference/library/format/yaml.md), and [predicate language](../reference/query/predicate-language.md) references.

## Version constants

Each format tracks its active version alongside the latest shipped release (`0` before the first release, enforced at compile time by [`LibraryFormatFixtureTest.cpp`](../../app/runtime/test/library/LibraryFormatFixtureTest.cpp)):

| Format           | Current version                                                                                          | Last released version            |
| ---------------- | -------------------------------------------------------------------------------------------------------- | -------------------------------- |
| Library database | `kLibraryVersion` in [`MetadataLayout.h`](../../core/library/include/ao/library/MetadataLayout.h)        | `kLastReleasedLibraryVersion`    |
| Library YAML     | `kYamlFormatVersion` in [`LibraryTransfer.h`](../../app/runtime/include/ao/rt/library/LibraryTransfer.h) | `kLastReleasedYamlFormatVersion` |

After a release, the current version equals the last released version until the first incompatible change in the next cycle increments it by one; subsequent incompatible changes in the same unreleased cycle amend that version without incrementing again. Any predicate-language change that alters evaluation of previously valid filter text is incompatible for both formats.

## Amend an unreleased version

While `kLibraryVersion > kLastReleasedLibraryVersion` (including version `1` prior to the first release), incompatible changes require no upgrade step:

1. Update the binary layout or YAML schema together with its admission/validation checks.
2. Update the owning [database](../reference/library/storage/database.md) or [YAML](../reference/library/format/yaml.md) reference to match exact read/write behavior.
3. Regenerate affected fixtures per [`LibraryFormatFixtureTest.cpp`](../../app/runtime/test/library/LibraryFormatFixtureTest.cpp), generating each platform's LMDB fixture natively on that platform.

## Increment after a release

The first incompatible change after a release increments `kLibraryVersion` or `kYamlFormatVersion` by one. [`MusicLibrary.cpp`](../../core/library/src/MusicLibrary.cpp) and [`LibraryYamlImporter.cpp`](../../app/runtime/src/library/LibraryYamlImporter.cpp) fail compilation at their version-1 static assertions until replaced with the upgrade path from the prior version:

- **Database:** add an upgrade step with its own frozen decoder (the first post-release increment also introduces the step runner, pre-upgrade backup, rollback, confirmations, and an internal environment-open path reusing the exclusive open lock held throughout upgrade/rollback rather than conflicting with `MusicLibrary::open`'s shared lock). Never relocate the database directory or its sibling lock files.
- **YAML:** add a YAML tree-transformation step from the prior version that never opens audio files.
- **Fixtures:** add native per-platform fixtures for the new version alongside frozen released fixtures (never regenerating released fixtures), plus frozen per-platform key/value dumps of every named database that upgrading the prior fixture must reproduce byte-for-byte.

## Release cut and validation

A release commit sets `kLastReleasedLibraryVersion` and `kLastReleasedYamlFormatVersion` equal to their current versions, freezing those version fixtures permanently (the first release also removes the pre-release notices from the database and YAML references).
`LibraryFormatFixtureTest` reads every platform's checked-in fixtures on all hosts; complete the native host matrix required by [validation and review](test/validation-and-review.md).
