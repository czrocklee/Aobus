# Decision 0012: adopt ICU resource catalogs

Interactive Aobus frontends author localized UI copy as ICU resource bundles compiled into one embedded data archive, keeping Core and the CLI free of localization dependencies.

## Context

Interactive frontends needed stable semantic message IDs, whole-message plural and select formatting, build-time placeholder verification, deterministic fallback and pseudo-localization, and generated WinUI `.resw` tables from one canonical catalog source.
[Decision 0011](0011-adopt-icu-for-unicode-text.md) governed ICU for low-level Unicode mechanics in Core, so localization had to adopt ICU `i18n` only at interactive application boundaries without widening Core or the CLI link closure.

## Decision

Interactive copy is authored as ICU resource-bundle text (`root` complete English, sparse maintained locale bundles, and generated `qps_Ploc`) using classic ICU `MessageFormat` patterns validated by `MessagePattern`.
An explicit lookup chain opens exact, parent, and `root` bundles directly so ICU's ambient process locale never enters message resolution, while deterministic build tooling projects the same inventory into WinUI `.resw` resources for explicit MRT language contexts.

Build rules compile bundles with same-version `genrb` and `pkgdata`, embed one `aobus_messages.dat` image into `//app/i18n:i18n`, and register it once via `udata_setAppData` so applications ship zero loose catalog files.
All pattern parsing and `MessageFormat` construction complete single-threaded before publication; published catalogs are immutable and serialize concurrent formatting per cached message formatter while keeping Core and CLI free of ICU `i18n`.

## Alternatives considered

- **GNU gettext PO/MO:** source-string keys and plural-only runtime calls lack stable semantic IDs and arbitrary nested `plural`/`select` patterns without bespoke compiler wrappers.
- **Project-owned YAML or JSON catalogs:** turns plural/select grammar, argument-type validation, pseudo-localization, and WinUI projection into custom i18n infrastructure.
- **Separate native catalogs per frontend:** duplicates English copy and loses one shared placeholder and fallback check for UIModel messages.
- **ICU MessageFormat 2:** its C++ API remained technology preview in ICU 78.3, whereas classic `MessageFormat` provided a stable contract.

## Consequences

- Interactive executables link governed ICU `i18n` from the same exact ICU release as `uc` and `data`, while build-graph checks enforce that the CLI never links `app/i18n` or ICU `i18n`.
- Placeholder parity, English fallback, pseudo-locale generation, and WinUI `.resw` emission are deterministic build-time guarantees rather than runtime conventions.
- Contributors author ICU resource syntax directly unless a translator import/export adapter is introduced later.

## Related documents

- [Interactive localization](../system/presentation/localization.md)
- [Text catalog](../system/presentation/text-catalog.md)
- [Localization workflow](../development/localization.md)
- [Decision 0011: adopt ICU for Unicode text](0011-adopt-icu-for-unicode-text.md)
