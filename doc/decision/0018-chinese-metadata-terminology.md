# Decision 0018: choose consistent Chinese metadata terminology

Maintained Chinese catalogs translate metadata and custom metadata as `元数据` / `自定义元数据` in Simplified Chinese and `後設資料` / `自訂後設資料` in Traditional Chinese across all interactive frontends.

## Context

Review of Chinese localization copy questioned `中繼資料` and called for one
researched, repository-wide terminology choice across GTK, TUI, WinUI, and
AppKit.
While Simplified Chinese consistently uses `元数据`, Traditional Chinese divides
across regional and vendor usage (`後設資料`, `詮釋資料`, `元資料`, `中繼資料`,
and `元數據`), and Aobus maintains one shared `zh_Hant` catalog serving `zh-TW`,
`zh-HK`, and other Traditional Chinese locales.

## Decision

Use `元数据` and `自定义元数据` in Simplified Chinese (`zh_Hans`) and `後設資料`
and `自訂後設資料` in Traditional Chinese (`zh_Hant`) across every interactive
frontend, allowing surrounding sentence grammar to adapt per message.

Simplified Chinese follows established Mainland terminology including
[GB/T 42743-2023](https://openstd.samr.gov.cn/bzgk/std/newGbInfo?hcno=4CF4B6F5A6389B7C89CC841DFE81BF02).
Taiwan's National Academy for Educational Research
([Ministry of Education dictionary](https://pedia.cloud.edu.tw/Entry/Detail/?search=%E8%A9%AE%E9%87%8B%E8%B3%87%E6%96%99&title=%E8%A9%AE%E9%87%8B%E8%B3%87%E6%96%99))
lists `詮釋資料`, `後設資料`, and `元資料`; Aobus selects `後設資料`, matching
consumer audio usage such as Apple's
[Traditional Chinese audio requirements](https://podcasters.apple.com/zh-tw/support/893-audio-requirements).

## Alternatives considered

- **Retain Microsoft's [`中繼資料`](https://learn.microsoft.com/zh-tw/powerquery-m/m-spec-operators):** established Windows platform terminology, but rejected in favor of `後設資料` as one consistent cross-platform term across all Aobus frontends.
- **Use `詮釋資料` or `元資料`:** recognized dictionary synonyms, but less idiomatic in consumer media applications than `後設資料`.
- **Use Hong Kong government terminology ([`元數據`](https://www.hkmapmeta.gov.hk/mcs/home/tc/metadata.htm)):** valid regional usage, but a single shared `zh_Hant` catalog cannot match every region's local preference simultaneously.

## Consequences

- All interactive frontends present one consistent Chinese noun pair for metadata and custom metadata without splitting `zh_Hant` into regional sub-bundles.
- Display terminology does not affect message keys, persisted schema tokens, query field names, or user-authored metadata keys and values.
- New localized messages touching metadata must follow the canonical terminology table.

## Related documents

- [Chinese metadata terminology](../system/presentation/text-catalog.md#chinese-metadata-terminology)
- [Interactive localization](../system/presentation/localization.md)
- [Localization workflow](../development/localization.md)
