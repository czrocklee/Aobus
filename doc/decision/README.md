---
id: decision.index
---

# Architectural decisions

Decision records preserve why a consequential choice was made, the alternatives considered, and the accepted consequences.
They do not own current behavior; [system topics](../system/README.md) and [references](../reference/README.md) remain the current sources of truth.

Use a decision record when reversing the choice would be expensive or when future maintainers are likely to revisit the rejected alternatives.
Do not create retroactive decisions merely to fill this directory.

File names use a four-digit sequence and a concise noun phrase, for example `0001-runtime-uimodel-separation.md`.
Accepted decisions are immutable except for status and links that mark them superseded.
A normal change requires neither a proposal nor a decision record.
A short local rationale may remain with its current topic; use a separate record only when future readers benefit from revisiting the choice.
See [documentation maintenance](../development/documentation.md#proposals-and-decisions) for proposals and historical context.

## Accepted decisions

- [Decision 0001: unify saved Lists with an independent order overlay](0001-unified-list-ordering.md)
- [Decision 0003: terminate on live library publication fault](0003-terminate-on-library-publication-fault.md)
- [Decision 0004: adopt layout documents for WinUI shell composition](0004-adopt-layout-documents-for-winui-shell-composition.md)
- [Decision 0005: use process restart for WinUI library switching](0005-use-process-restart-for-winui-library-switching.md)
- [Decision 0007: unify fatal diagnostics and abort](0007-unify-fatal-diagnostics-and-abort.md)
- [Decision 0008: close library admission and trust live storage](0008-close-library-admission-and-trust-live-storage.md)
- [Decision 0009: use process restart for GTK library switching](0009-use-process-restart-for-gtk-library-switching.md)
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
- [Decision 0021: own test executables by runtime and link needs](0021-own-test-executables-by-runtime-needs.md); its ownership mechanism is superseded by Decision 0022.
- [Decision 0022: use Bazel as the single native build backend](0022-single-native-build-backend.md)
- [Decision 0023: keep full declared inputs for native lint reports](0023-full-input-native-lint-reports.md)
- [Decision 0024: retain mapped media input and accept the risk of external truncation](0024-retain-mapped-media-input.md)

## Superseded decisions

- [Decision 0002: fail closed at the library integrity boundary](0002-fail-closed-library-integrity.md), superseded by [Decision 0006](0006-validate-open-fail-fast-live-iterator.md).
- [Decision 0006: validate before exposure and fail fast on live iterator faults](0006-validate-open-fail-fast-live-iterator.md), superseded by [Decision 0008](0008-close-library-admission-and-trust-live-storage.md).
