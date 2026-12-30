# Unicode text

`ao::utility` (`core/utility/include/ao/utility/UnicodeText.h`, target `//core/utility:unicode_text`) provides strict UTF-8 validation, NFC normalization, locale-independent caseless keys, and UTF-8 byte-offset extended grapheme cluster boundaries. ICU (`78.3` with Unicode `17.0` data across Linux, macOS, and Windows; see [dependency governance](../development/dependency-governance.md)) stays private to `core/utility/src/UnicodeText.cpp`; public headers expose no ICU types.

## Boundaries and invariants

- **Strict scalar-valid UTF-8:** Validation, normalization, caseless key generation, and grapheme operations reject overlong sequences, isolated continuation bytes, truncated sequences, UTF-16 surrogates, and code points above `U+10FFFF` without byte replacement or repair. Successful outputs are always scalar-valid UTF-8.
- **Stateless and non-retaining:** Operations share only immutable ICU data, expose no mutable global state, and never retain iterators or references to caller `std::string_view` storage after returning.
- **Filesystem paths excluded:** Native paths use `core/utility/include/ao/utility/Path.h` and must never pass through NFC normalization, case-folding, or grapheme segmentation.
- **Realtime threads excluded:** Unicode operations may allocate and initialize ICU resources and must never run on a realtime audio thread.
- **Locale and media boundaries:** Caseless keys and root grapheme boundaries are independent of OS locale and UI language ([localization](presentation/localization.md) owns locale-sensitive display behavior). Bytes read from media containers are not assumed valid UTF-8 until validated at library or consumer admission.

## Operations

| Function                                     | Contract                                                                                                                                                                                                                  |
| -------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `validateUtf8(text)`                         | Rejects at the first invalid byte offset. An optional nonzero `diagnosticContextBytes` quotes up to that many bytes on either side of the offending byte.                                                                 |
| `hasUtf8Graphic(text)`                       | Returns `true` on the first Unicode graphic character, skipping malformed bytes. It does not validate the input.                                                                                                          |
| `hasNonIgnorableUtf8Graphic(text)`           | Like `hasUtf8Graphic(text)`, but also skips default-ignorable characters (variation selectors, fillers, `U+034F`). It does not prove that a glyph is visible: `U+2800` still counts.                                      |
| `quoteDiagnosticText(text)`                  | Quotes arbitrary bytes as single-line UTF-8, escaping each malformed byte separately.                                                                                                                                     |
| `isUtf8Nfc(text)`                            | Validates UTF-8, then checks NFC without allocating a normalized string (`""` is NFC).                                                                                                                                    |
| `normalizeUtf8Nfc(text)`                     | Validates UTF-8 and returns idempotent NFC text (copying already-NFC input unchanged).                                                                                                                                    |
| `makeUtf8CaselessKey(text)`                  | Computes `NFC(Default_Case_Folding(NFC(text)))` without locale lowercasing, accent stripping, transliteration, or collation. Derived keys are comparison/search values only and must never replace display text.          |
| `isUtf8GraphemeBoundary(text, offset)`       | Validates `text` and checks whether byte `offset` sits on a root extended grapheme cluster boundary (`0` and `text.size()` are boundaries, including `0` in empty text; interior scalar or cluster bytes return `false`). |
| `previousUtf8GraphemeBoundary(text, offset)` | Validates `text` and returns the boundary before `offset` (`0` stays `0`; an offset inside a multi-byte scalar or cluster resolves to that cluster's start).                                                              |
| `nextUtf8GraphemeBoundary(text, offset)`     | Validates `text` and returns the boundary after `offset` (`text.size()` stays `text.size()`; an offset inside a multi-byte scalar or cluster resolves to that cluster's end).                                             |

Returned grapheme offsets are valid UTF-8 slice boundaries for `std::string::resize()` or `substr()`. Visual cell and pixel widths remain owned by each frontend's layout engine.

## Failure semantics

All operations are synchronous and expose no cancellation point. Operations returning `Result` report these errors without partial output:

| Condition                                                                                              | `ao::Error::Code`   |
| ------------------------------------------------------------------------------------------------------ | ------------------- |
| Malformed UTF-8 sequence (reports first invalid byte offset) or `offset > text.size()` (never clamped) | `InvalidInput`      |
| Input or intermediate UTF-8 buffer exceeds `INT32_MAX` bytes                                           | `ValueTooLarge`     |
| ICU normalizer or break-iterator initialization failure                                                | `InitFailed`        |
| `U_MEMORY_ALLOCATION_ERROR` from ICU                                                                   | `ResourceExhausted` |
| Other unexpected ICU failure status                                                                    | `Generic`           |

## Library admission and consumer rules

- **Library storage:** Before persistence, the library validates and NFC-normalizes dictionary strings, inline Track titles and custom metadata values, and List names and descriptions. List filter expressions are validated as scalar UTF-8 and stored byte-exact so embedded URI literals keep their exact bytes; filesystem URI bytes stay outside NFC. `MusicLibrary::open()` revalidates stored rows and rejects malformed or non-NFC text as `CorruptData`.
- **Derived-key versioning:** Because ICU or Unicode upgrades can change case-folding or collation output, any future persisted caseless or collation key must version its ICU/Unicode identity or rebuild during schema migration (the current library schema persists neither).
- **Interactive editing:** Terminal text fields and command drafts ([TUI frontend](frontend/tui.md)) step, delete, and validate range replacements on extended grapheme boundaries so combining marks, variation selectors, regional flags, and ZWJ emoji sequences remain intact.

## Related documents

- [System overview](overview.md)
- [Decision 0011: adopt ICU for Unicode text](../decision/0011-adopt-icu-for-unicode-text.md)
- [Dependency governance](../development/dependency-governance.md)
- [Localization](presentation/localization.md)
- [TUI frontend](frontend/tui.md)
