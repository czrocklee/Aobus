# Architectural decisions

Decision records capture why high-reversal-cost choices were made, which alternatives failed, and what tradeoffs were accepted.
They do not define current behavior; [system contracts](../system/README.md) and [references](../reference/README.md) own live interfaces, protocols, and persisted formats.

Add a record here only when reversing a choice would be expensive and future maintainers are likely to revisit the rejected options.
File names use a four-digit sequence and a concise slug (`0001-unified-list-ordering.md`); see [documentation maintenance](../development/documentation.md#proposals-and-decisions) for admission and retirement rules.

## Decisions

- [Decision 0001: unify saved Lists with an independent order overlay](0001-unified-list-ordering.md)
- [Decision 0003: terminate on live library publication fault](0003-terminate-on-library-publication-fault.md)
- [Decision 0004: adopt layout documents for WinUI shell composition](0004-adopt-layout-documents-for-winui-shell-composition.md)
- [Decision 0005: use process restart for desktop library switching](0005-use-process-restart-for-desktop-library-switching.md)
- [Decision 0007: unify fatal diagnostics and abort](0007-unify-fatal-diagnostics-and-abort.md)
- [Decision 0008: close library admission and trust live storage](0008-close-library-admission-and-trust-live-storage.md)
- [Decision 0010: never write to an audio file](0010-never-write-to-audio-files.md)
- [Decision 0011: adopt ICU for Unicode text](0011-adopt-icu-for-unicode-text.md)
- [Decision 0012: adopt ICU resource catalogs](0012-adopt-icu-resource-catalogs.md)
- [Decision 0013: adopt ICU collation](0013-adopt-icu-collation.md)
- [Decision 0014: admit scan plans by item evidence](0014-admit-scan-plans-by-item-evidence.md)
- [Decision 0015: sequence live-runtime library writes](0015-sequence-live-runtime-library-writes.md)
- [Decision 0016: compose the interactive runtime](0016-compose-interactive-runtime.md)
- [Decision 0017: evaluate concept metrics as a vector](0017-evaluate-concept-metrics-as-a-vector.md)
- [Decision 0018: choose consistent Chinese metadata terminology](0018-chinese-metadata-terminology.md)
- [Decision 0019: keep play statistics off the library revision](0019-keep-play-statistics-off-the-library-revision.md)
- [Decision 0020: version persisted data for explicit upgrade](0020-versioning-and-upgrade-policy.md)
- [Decision 0021: own test executables by runtime and link needs](0021-own-test-executables-by-runtime-needs.md) (build-backend mechanism superseded by [Decision 0022](0022-single-native-build-backend.md))
- [Decision 0022: use Bazel as the single native build backend](0022-single-native-build-backend.md)
- [Decision 0023: keep full declared inputs for native lint reports](0023-full-input-native-lint-reports.md)
- [Decision 0024: retain mapped media input and accept the risk of external truncation](0024-retain-mapped-media-input.md)
- [Decision 0025: protect open library storage during export](0025-protect-open-library-storage-during-export.md)
