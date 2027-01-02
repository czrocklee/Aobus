# Change messages, translations, and locales

Use this workflow when adding or updating interactive GTK, TUI, WinUI, or AppKit copy, translations, or locales under `app/i18n/`.
Runtime resolution and fallback rules live in [interactive localization](../system/presentation/localization.md); semantic ownership and domain mappings live in [presentation text semantics](../system/presentation/text-catalog.md).
CLI output stays outside `MessageCatalog`, and Unicode normalization or collation changes are separate unless displayed copy also changes.

[`app/i18n/catalog/package.lst`](../../app/i18n/catalog/package.lst) owns the maintained catalog set: English `root` (`en`), `de`, `zh_Hans`, `zh_Hant`, `ja`, `es`, and `fr` under [`app/i18n/catalog/`](../../app/i18n/catalog/), plus the generated diagnostic pseudo-locale `qps_Ploc`.

## Choose the text owner

Trace displayed text from its UI consumer back to its semantic producer before editing.
Follow [music and audio terminology](music-audio-terminology.md) and normative [Chinese metadata terminology](../system/presentation/text-catalog.md#chinese-metadata-terminology):

- Store only authored interactive UI copy in `MessageCatalog`; keep stable IDs, query/command tokens, user-authored names, file paths, OS device names, and diagnostic/protocol strings outside it per the [text ownership boundary](../system/presentation/text-catalog.md#text-ownership-boundary).
- Reuse a message only when meaning, grammatical role, arguments, and behavior match. For example, a stale editor that can reload in place needs different guidance from one that must close and reopen.
- Call `i18n::requiredText` / `i18n::requiredFormat` directly with the typed message ID for fixed lookups rather than wrapping single-ID lookups in extra helpers.

## Add or change a message

### 1. Establish meaning and reachability

Check every state that renders the message (empty values, plural counts, `select` branches, errors, and narrow layouts), preferring complete grammatical sentences over concatenated fragments. Update shared UIModel formatters and tests rather than duplicating domain logic per frontend.

Treat English `root.txt` and maintained locale files as user-visible contracts: never rewrite unrelated copy or fill intentional sparse-locale omissions as cleanup, and preserve the dedicated fallback probes (`pilot_english_fallback` in `root.txt` only; `pilot_simplified_only_probe` in `root.txt` and `zh_Hans.txt` only).

### 2. Add the canonical identity

Retain existing IDs and keys for wording-only refinements. Choose one inventory by **who defines the meaning**, not by how many frontends display it:

- Use Shared for product concepts, actions, and outcomes, even if only one frontend exposes them. For example, a missing audio file is a library state; the terminal marker for it belongs to the TUI. Use a semantic prefix such as `common_*`, `settings_*`, `shell_*`, `list_*`, or `playback_*` for new shared keys.
- Use a frontend inventory when the wording depends on that frontend's controls, workflow, or platform conventions. Examples include terminal key hints, GTK layout extensions, and macOS system menus. Prefix new keys with `gtk_*`, `tui_*`, `winui_*`, or `appkit_*`.

| Semantic owner           | Inventory                                                                                 | ID header                     | Bazel dependency                        |
| ------------------------ | ----------------------------------------------------------------------------------------- | ----------------------------- | --------------------------------------- |
| Shared product semantics | [`SharedMessageInventory.def`](../../app/i18n/include/ao/i18n/SharedMessageInventory.def) | `<ao/i18n/SharedMessageId.h>` | `//app/i18n/include:shared_message_ids` |
| GTK only                 | [`GtkMessageInventory.def`](../../app/i18n/include/ao/i18n/GtkMessageInventory.def)       | `<ao/i18n/GtkMessageId.h>`    | `//app/i18n/include:gtk_message_ids`    |
| TUI only                 | [`TuiMessageInventory.def`](../../app/i18n/include/ao/i18n/TuiMessageInventory.def)       | `<ao/i18n/TuiMessageId.h>`    | `//app/i18n/include:tui_message_ids`    |
| AppKit only              | [`AppKitMessageInventory.def`](../../app/i18n/include/ao/i18n/AppKitMessageInventory.def) | `<ao/i18n/AppKitMessageId.h>` | `//app/i18n/include:appkit_message_ids` |
| WinUI only               | [`WinUiMessageInventory.def`](../../app/i18n/include/ao/i18n/WinUiMessageInventory.def)   | `<ao/i18n/WinUiMessageId.h>`  | `//app/i18n/include:winui_message_ids`  |

Omit the redundant frontend prefix from the enum member. For example, `AO_I18N_MESSAGE(ShellQuit, "gtk_shell_quit")` in the GTK inventory declares `ao::i18n::GtkMessageId::ShellQuit`.

When moving a message, keep the canonical key and translations intact, even if the prefix reflects the original frontend. Update typed callers and dependencies. Check WinUI string lookups, YAML `textResourceKey` values, and XAML `x:Uid` bindings as well as C++ references. A frontend must not depend on another frontend's private inventory.

### 3. Author the English pattern

Add each inventory key once in [`root.txt`](../../app/i18n/catalog/root.txt) using named ICU MessageFormat arguments (never positional indices) per the [message contract](../system/presentation/localization.md#message-and-argument-contract):

- Choose semantic argument names (`count`, `destination`, `detail`), keep each argument's ICU type consistent across branches, and include `other` in every `plural`, `select`, and `selectordinal` block. Use `plural` when a count governs an inflected noun phrase (even if the English wording is compact), because translations must match the `root.txt` argument kind; keep pure numeric counters (such as `{track, number} of {total, number}` or `+{count}`) as plain values.
- Use the typographic apostrophe `’` (U+2019) for prose contractions and possessives; escape literal ASCII apostrophes as `''` when ASCII `'` is required, and preserve ICU quoting around `{`, `}`, and `#`. Keep selector tokens (`yes`/`no`, state keys) untranslated, and pass external values as arguments rather than pre-interpolating strings.
- Use the typographic ellipsis `…` (U+2026) instead of `...` in menu items, placeholders, and progress copy.

### 4. Bind the consumer

Include the relevant ID header and add its Bazel dependency. `MessageCatalog.h` does not define the domain enums. Keep inventory `.def` includes out of consumers' public headers. Use the domain enum for single-domain data and `i18n::MessageRef` from `<ao/i18n/MessageRef.h>` for data that mixes domains. Each enum converts implicitly to `MessageRef`.

Use `requiredText` for zero-argument messages, `requiredFormat` when the caller already owns the arguments, and a semantic UIModel formatter when domain state selects messages, computes hidden selectors, or applies open-ID fallbacks ([presentation text semantics](../system/presentation/text-catalog.md)). Keep native string conversion at the frontend leaf, and update exhaustive switch coverage when extending closed enums.

### 5. Add only required WinUI projection metadata

Generated WinUI resources preserve canonical keys automatically; never edit generated `.resw` files or move shared copy into WinUI-only lists.
Edit [`WinUiResourceProjection.h`](../../app/i18n/src/WinUiResourceProjection.h) only when a native `std::vformat` caller requires one-argument `{0}` projection (supported only on plain single-argument patterns without `plural`/`select`) or XAML `x:Uid` requires a property-qualified alias on a zero-argument message. Projection rule changes require native Windows parity evidence.

## Translate a maintained locale

Edit `app/i18n/catalog/<locale>.txt` as a sparse override table, leaving untranslated keys absent so English fallback stays observable:

1. Preserve every English argument name, argument kind (`Value`, `Plural`, `Select`), closed `select` token, `#`, and `other` branch while reordering placeholders to fit target grammar. In `plural` blocks, author only the CLDR categories the target language distinguishes (for example, `other` alone in Chinese and Japanese rather than duplicating `one`). Use `’` (U+2019) for prose apostrophes (such as French elisions `l’`, `d’`) rather than `''`, and replace ASCII quotes around `{placeholder}` tokens with the locale's native quotation marks ([register and punctuation](music-audio-terminology.md#cross-locale-register-and-typography)).
2. Keep paths, metadata, app/device names, commands, and shortcut tokens unchanged.
3. Verify singular/plural grammar, bounded-preview vs all-results distinctions, and domain terminology; never distort an accurate translation to paper over a layout bug.

## Add a maintained locale

Deliver a new locale as one cohesive catalog, build, fallback, and parity change:

1. Choose the canonical ICU resource stem and public BCP 47 tag, and author `app/i18n/catalog/<icu-locale>.txt`.
2. Add `<icu-locale>.res` to [`package.lst`](../../app/i18n/catalog/package.lst), keeping `root.res` first and generated `qps_Ploc.res` diagnostic-only (never user-selectable); let `//app/i18n:catalog_codegen` derive `.res`, `.dat`, selectable tags, AppKit bundle localizations, and WinUI `.resw` qualifiers without manual duplicate lists.
3. Add `//app/i18n:i18n_test` coverage (admission, direct translation, intentional `root` fallback, selectable tag metadata) and [`WinUiLocalizationProbe.cpp`](../../frontend/windows-winui/test/probe/WinUiLocalizationProbe.cpp) parity cases (including script/regional fallback).
4. Update the [ICU and MRT compatibility matrix](../system/presentation/localization.md#icu-and-mrt-compatibility-matrix) when supported locale policy changes, and inspect every interactive frontend with fluent review.

## Validation

Follow [validation and review](test/validation-and-review.md) (and [documentation validation](documentation.md#validation) when docs change):

- **Test assertion boundary:** assert widget and adapter wiring against `i18n::requiredText` / `i18n::requiredFormat` by message ID so copy tweaks do not break behavior tests; reserve literal string assertions for `//app/i18n:i18n_test` and semantic formatter unit tests guarding plurals, interpolation, fallback, pseudo-localization, and normative terminology.
- **Catalog-only edits in an existing locale:** build affected frontends to regenerate resources, run `bazel test //app/i18n:i18n_test` plus affected UIModel/adapter tests, and visually inspect normal and constrained widths (including GTK minimum width, terminal widths, and native WinUI/AppKit surfaces that render the key).
- **New messages, locales, argument signatures, or WinUI projections:** run `./ao check --extend` (`ao.bat check --extend` on Windows) plus native Windows `//frontend/windows-winui:winui_localization_probe_test` parity evidence, reporting inspected locales, fallback paths, window/DPI sizes, and any unverified native surface.
