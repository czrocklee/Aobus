# Interactive localization

Interactive Aobus processes construct immutable ICU-backed `MessageCatalog` instances at their composition roots (public headers in `app/i18n/include/ao/i18n/`, implementation in `app/i18n/src/`). `tool/catalog/` compiles the catalog resources. `//app/uimodel` uses `//app/i18n` to format display text, but `//app/uimodel:uimodel_headers` depends only on the catalog interface for localization. Core, application runtime, and the CLI link closure (`//frontend/cli:link_closure`) never link `//app/i18n` or the ICU i18n library; CLI output and diagnostics remain English. Catalog output is in-process display text and must never become a persisted identity, query token, grouping key, protocol field, path, URI, or control-flow discriminator.

## Locale model and inventory

- **Requested locale:** the strict canonical BCP 47 tag admitted for one interactive process.
- **Resource locale:** an authored or generated ICU bundle in the explicit search chain.
- **Resolved locale:** the bundle that supplied an individual message (messages within one catalog may resolve at different fallback levels).

[`package.lst`](../../../app/i18n/catalog/package.lst) is the single packaged-locale inventory. From each non-pseudo entry, the build derives the authored `.txt` table, compiled `.res`, embedded `.dat`, WinUI `.resw` and MRT language qualifier, and `availableCatalogLocales()` metadata (`root` maps to public `en`; underscores map to BCP 47 hyphens). Maintained locales are `en`, `de`, `zh-Hans`, `zh-Hant`, `ja`, `es`, and `fr`, with `en` listed first in `availableCatalogLocales()` followed by stable tag order using ICU native display names. Generated `qps-ploc` (`qps_Ploc`) expands literal spans for diagnostic layout checks and is excluded from user-selectable locale metadata.

The [shared and frontend-specific inventories](../../development/localization.md#2-add-the-canonical-identity) define independent message ID types for one ICU catalog. Each domain ID converts implicitly to `MessageRef` at the catalog boundary. [`root.txt`](../../../app/i18n/catalog/root.txt) must define every key across all five inventories exactly once. Maintained locale files are sparse override tables whose omitted keys fall back rather than duplicating English; generated `.res`, `.dat`, and `.resw` outputs must not be hand-edited. See the [localization workflow](../../development/localization.md) for asset maintenance.

## Catalog lifecycle and ownership

Each interactive composition root resolves a locale at startup and injects `MessageCatalog` explicitly; production code provides no implicit default-English constructor, and catalog copies share immutable backing storage. Construction is all-or-nothing:

1. Register embedded ICU catalog data once for process lifetime.
2. Validate and canonicalize the requested BCP 47 tag.
3. Load the explicit resource chain.
4. Select a pattern for every message across that chain.
5. Parse every selected pattern and construct its ICU formatter.
6. Pre-render and cache all zero-argument messages before publishing the catalog.

A published catalog performs no filesystem I/O, bundle loading, or pattern parsing. Concurrent `format(id, arguments)` calls serialize per cached ICU formatter while keeping argument conversion and returned `std::string` + resolved-locale output call-owned. `text(id)` returns a borrowed `std::string_view` valid while any copy of the catalog lives and rejects messages that require arguments.

GTK, WinUI, and AppKit retain their startup catalog for the session. TUI Settings may replace the catalog on its callback executor; state surviving replacement must own its strings, and a failed replacement leaves the active catalog intact with a recoverable error. WinUI additionally configures one explicit native MRT language context via `configureResourceLanguage()` before `InitializeComponent()` and resets it via `resetResourceLanguage()` only after tearing down the window/session graph (same-tag reconfiguration is idempotent; changing a live tag returns a conflict).

| Failure condition                                                                                                                    | Error code          |
| ------------------------------------------------------------------------------------------------------------------------------------ | ------------------- |
| Invalid explicit locale tag, missing/extra/mistyped/out-of-range/non-UTF-8 format argument, or `text(id)` on a parameterized message | `InvalidInput`      |
| Out-of-range message ID                                                                                                              | `NotFound`          |
| Incomplete, unreadable, or malformed embedded catalog                                                                                | `CorruptData`       |
| ICU allocation failure                                                                                                               | `ResourceExhausted` |
| Other initialization failure                                                                                                         | `InitFailed`        |

Startup catalog or WinUI resource-context failure is fatal. TUI persists only the requested language tag (empty = follow system) in the global `preferences` group of [application config](../../reference/persistence/application-config.md), never resolved text.

## Locale admission and fallback

`MessageCatalog::create(tag)` requires one complete strict UTF-8 BCP 47 tag (admitting `root` as `en`) and rejects empty, malformed, partial, or embedded-NUL tags without consulting the ambient C locale or silently falling back to English. `MessageCatalog::createForSystemLocale()` queries the OS UI language once — Windows first preferred UI language, macOS System Settings preferred language (ignoring `LANG`/`LC_*`, including in macOS TUI when its language override is empty), and Linux ICU default locale (`LC_ALL`, `LC_MESSAGES`, `LANG`) — falling back to `en` only when the OS provides no admissible tag.

For an admitted tag, message lookup walks: exact resource locale → ICU likely-subtags expansion → successive parent locales → English `root`, never consulting ICU's ambient default locale. `qps-ploc` walks `qps_Ploc` → `root`.

### ICU and MRT compatibility matrix

Sparse maintained bundles fall back to `en` per omitted message:

| Requested tag                        | ICU catalog resolution                 | WinUI MRT qualifier chain |
| ------------------------------------ | -------------------------------------- | ------------------------- |
| `en-GB`                              | English root                           | `en`                      |
| `de-DE`, `de-AT`                     | neutral German, then English root      | `de`, then `en`           |
| `zh-CN`, `zh-Hans`                   | Simplified Chinese, then English root  | `zh-Hans`, then `en`      |
| `zh-TW`, `zh-Hant`                   | Traditional Chinese, then English root | `zh-Hant`, then `en`      |
| `ja-JP`                              | Japanese, then English root            | `ja`, then `en`           |
| `es-ES`                              | Spanish, then English root             | `es`, then `en`           |
| `fr-FR`                              | French, then English root              | `fr`, then `en`           |
| Valid unsupported tag (e.g. `sv-SE`) | English root                           | `en`                      |
| `qps-ploc`                           | generated pseudo, then English root    | `qps-ploc`, then `en`     |

## Message and argument contract

`requiredText(catalog, id)` and `requiredFormat(catalog, id, arguments)` are fail-closed calls that abort on catalog/caller signature mismatch.

- **Signatures:** `root.txt` defines each message's named ICU `MessageFormat` signature. Every locale override must preserve the exact argument names and kinds, and every `plural`, `select`, and `selectordinal` block must include an `other` branch. Callers supply each expected argument name once in any order, with no unknown names and one consistent kind per reused name.
- **Argument types:** valid UTF-8 `std::string_view`, `std::int64_t`, `std::uint64_t` (within signed 64-bit ICU range), and `double`. Numeric branches (`plural`, `selectordinal`, `choice`) require numeric values; `select` requires text. Booleans and C++ enums must be mapped explicitly by presentation code to closed untranslated selector tokens (such as `yes`/`no` or state names).
- **Quoting and external values:** literal apostrophes in ICU patterns are written `''`. External arguments (paths, metadata, key tokens) pass through unchanged even when placeholders reorder, and `qps-ploc` mutates literal spans only while preserving placeholders, selectors, and `#` markers.

## Frontend resolution and WinUI projection

GTK, TUI, and AppKit resolve typed message IDs directly from the injected `MessageCatalog` (GTK copies borrowed `text(id)` views when widget APIs take ownership; AppKit converts UTF-8 at its `NSString` boundary and declares selectable locales in `CFBundleLocalizations` for macOS system menus and panels).

WinUI binds its MRT `ResourceContext` `Language` qualifier from the catalog's requested locale rather than ambient `ResourceLoader` defaults. Generated `.resw` files preserve canonical keys except where [`WinUiResourceProjection.h`](../../../app/i18n/src/WinUiResourceProjection.h) applies a bounded projection:

- replacing one plain named argument with `{0}` for `std::vformat` (rejecting plural/select syntax, multi-argument patterns, mismatched names, or unsafe ICU apostrophe quoting); or
- emitting a property-qualified XAML `x:Uid` alias (such as `.Text`).

MakePri uses neutral `en` as default; maintained `.resw` files emit only authored overrides so MRT falls back to `en`, while `en` and `qps-ploc` emit all governed keys. Checked-in WinUI-only English strings are restricted to product titles, sort suffixes, and internal diagnostic text merged into the neutral `en` PRI input. Frontend layout/action IDs remain untranslated ([text ownership boundary](text-catalog.md#text-ownership-boundary)).

## Related documents

- [Presentation](README.md)
- [Presentation text semantics](text-catalog.md)
- [Unicode text operations](../unicode-text.md)
- [Decision 0012: adopt ICU resource catalogs](../../decision/0012-adopt-icu-resource-catalogs.md)
- [Localization workflow](../../development/localization.md#validation)
