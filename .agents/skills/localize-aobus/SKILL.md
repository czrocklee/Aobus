---
name: localize-aobus
description: Translate, add, or review UI copy, i18n catalogs (zh_Hans, zh_Hant, root.txt, MessageInventory.def), and locales for GTK, TUI, WinUI, or AppKit. Skip CLI text and Unicode or collation work without copy changes.
---

# Localize Aobus

**What does the user see in this state, and which words are ours to translate?**

Trace the UI through its [message ID](../../../app/i18n/include/ao/i18n/MessageInventory.def)
and any formatter to the [English pattern](../../../app/i18n/catalog/root.txt).
Translate the meaning, not the key: `gtk_shell_preferences` displays `Settings…`.
Check [music terminology](references/music-audio-terminology.md)
and [Chinese metadata terms](../../../doc/system/presentation/text-catalog.md#chinese-metadata-terminology).
Keep [external values and machine identities](../../../doc/system/presentation/text-catalog.md#text-ownership-boundary)
intact. Review without editing unless fixes are requested.

A missing [catalog entry](../../../app/i18n/catalog) can be deliberate.
Preserve [sparse fallback](../../../doc/development/localization.md#1-establish-meaning-and-reachability):
`pilot_english_fallback` belongs only in `root`, and `pilot_simplified_only_probe`
only in `root` and `zh_Hans`. Reorder phrases without changing the [ICU argument contract](../../../doc/system/presentation/localization.md#message-and-argument-contract).

For [WinUI](../../../doc/development/localization.md#5-add-only-required-winui-projection-metadata),
project `{0}` only for a plain single argument and `x:Uid` property aliases
only for zero arguments. Never edit generated `.resw` files. When [adding a locale](../../../doc/development/localization.md#add-a-maintained-locale),
check [ICU and MRT fallback](../../../doc/system/presentation/localization.md#icu-and-mrt-compatibility-matrix).
[Validate](../../../doc/development/localization.md#validation) the rendered text
at normal and constrained widths; catalog tests alone cannot show clipping.
