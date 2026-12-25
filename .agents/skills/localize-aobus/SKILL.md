---
name: localize-aobus
description: Translate, add, or review UI copy, i18n catalogs (zh_Hans, zh_Hant, root.txt, message inventories), and locales for GTK, TUI, WinUI, or AppKit. Skip CLI text and Unicode or collation work without copy changes.
---

# What does the user see in this state, and which words are ours to translate?

Trace the UI through any formatter to the typed ID in the
[shared](../../../app/i18n/include/ao/i18n/SharedMessageInventory.def),
[GTK](../../../app/i18n/include/ao/i18n/GtkMessageInventory.def),
[TUI](../../../app/i18n/include/ao/i18n/TuiMessageInventory.def),
[AppKit](../../../app/i18n/include/ao/i18n/AppKitMessageInventory.def), or
[WinUI](../../../app/i18n/include/ao/i18n/WinUiMessageInventory.def) inventory,
then to the [English pattern](../../../app/i18n/catalog/root.txt). Choose the
[inventory](../../../doc/development/localization.md#2-add-the-canonical-identity) by semantic ownership,
not the key prefix or the number of current consumers.
Translate the meaning, not the key. Leave [external values and machine identities](../../../doc/system/presentation/text-catalog.md#text-ownership-boundary)
intact. Review without editing unless fixes are requested.

Identical English labels can name different [music concepts](../../../doc/development/music-audio-terminology.md).
Before sharing a key, check whether the same translation would work in every
[consumer and grammatical role](../../../doc/development/localization.md#choose-the-text-owner).
Follow the [Chinese metadata terminology](../../../doc/system/presentation/text-catalog.md#chinese-metadata-terminology).

A missing translation can be a [deliberate fallback](../../../doc/development/localization.md#1-establish-meaning-and-reachability).
Check which locale actually supplied the message. Preserve the [ICU argument contract](../../../doc/system/presentation/localization.md#message-and-argument-contract).

For [WinUI](../../../doc/development/localization.md#5-add-only-required-winui-projection-metadata),
project `{0}` only for a plain single argument and `x:Uid` property aliases
only for zero arguments. Never edit generated `.resw` files.

When [adding a locale](../../../doc/development/localization.md#add-a-maintained-locale),
check [ICU and MRT fallback](../../../doc/system/presentation/localization.md#icu-and-mrt-compatibility-matrix).
[Validate](../../../doc/development/localization.md#validation) the rendered text at
normal and constrained widths; catalog tests alone cannot show clipping.
