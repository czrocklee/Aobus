# Decision 0011: adopt ICU for Unicode text

Aobus governs one cross-platform ICU release behind a narrow Core facade for UTF-8 validation, NFC normalization, default case folding, and extended grapheme segmentation.

## Context

Handwritten UTF-8 helpers and frontend-local checks could not supply full Unicode normalization, caseless matching, or extended grapheme boundaries, allowing canonically equivalent spellings or malformed sequences to diverge across operations.
Because search, grouping, and ordering keys depend on versioned Unicode tables, differing platform libraries on Linux, macOS, and Windows would produce inconsistent results when rebuilding the same music library.

## Decision

Aobus pins one exact ICU release and Unicode version across Linux (Nix) and macOS/Windows (vcpkg) — adopted at ICU 78.3 and Unicode 17.0 — behind the Core `//core/utility:unicode_text` target.
Public Core headers expose only `std::string`, `std::string_view`, byte offsets, and `Result` without leaking ICU headers, types, locales, or exceptions.

Filesystem paths remain native `std::filesystem::path` values that cross UTF-8 boundaries without NFC normalization so on-disk path spellings are never altered.
Unicode text operations are control-plane work and must never execute on realtime audio callbacks.

## Alternatives considered

- **Maintain custom Unicode tables and algorithms:** duplicates large generated character databases and ongoing Unicode conformance work inside the repository.
- **Use OS-native APIs (GLib, Core Foundation, Win32):** ties normalization, case-folding, and grapheme behavior to divergent platform APIs and OS release schedules.
- **Use Boost.Locale with its ICU backend:** introduces an unused locale layer and risks pulling a second transitive ICU release when packaged Boost builds link a different ICU version.
- **Accept ungoverned system ICU versions:** lets derived keys and cursor/grapheme boundaries drift across platforms and machines.

## Consequences

- Nix and vcpkg must resolve the governed ICU version and declared Unicode capabilities identically across supported hosts.
- Only targets that depend on `//core/utility:unicode_text` link ICU `uc`, keeping ICU headers private to the implementation.
- Upgrading ICU requires behavior review, and any persisted derived keys would require version stamping or atomic rebuilds.

## Related documents

- [Unicode text](../system/unicode-text.md)
- [Dependency governance](../development/dependency-governance.md)
- [TUI frontend](../system/frontend/tui.md)
