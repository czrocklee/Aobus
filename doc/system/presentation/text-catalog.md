# Presentation text semantics

Presentation code separates [localized catalog copy](localization.md#locale-model-and-inventory) from external user data and machine identities. Catalog construction, locale fallback, and MRT projection belong to [interactive localization](localization.md); asset maintenance belongs to the [localization workflow](../../development/localization.md).

## Text ownership boundary

Runtime and Core publish typed semantic kinds, stable IDs, raw values, and structured report arguments. UIModel maps shared semantic state to `SharedMessageId` values or named semantic formatters. GTK, TUI, WinUI, and AppKit convert or bind native strings without duplicating that selection. CLI output remains outside the interactive catalog.

Product concepts, actions, and results belong to the shared inventory even when only one frontend exposes them. A frontend owns wording that depends on its interaction model or platform conventions. For example, the library can reject a stale edit on any platform, but only the WinUI Properties dialog tells the user to select its Reload button.

The following values are data or machine identity and must never be localized or treated as catalog keys:

- persisted IDs and layout, action, component, property, query, and protocol tokens;
- user-authored List and preset names, tags, metadata, and track text;
- filesystem paths, URIs, OS audio-device descriptions, audio-node names, and external application names;
- CLI/TUI command names, shortcut IDs, and key tokens; and
- already resolved frontend-local completion or notification text.

## Mapping and fallback contracts

Closed domain enums map exhaustively to canonical messages without exposing C++ enum ordinals or identifiers (returning empty text where invalid closed values are tolerated, or conservative failure wording in notification and scan formatters).

Open extension IDs preserve forward compatibility, and non-empty external labels take precedence over authored fallbacks:

- **Audio backends and devices:** non-empty provider device names win over catalog fallbacks, and the empty-ID default device uses localized `System Default` only when the provider supplies no name. Known backends map as follows, while unknown backend or profile IDs display their literal ID with no authored description and use `OutputDevice`:

  | Backend ID  | Display / short label       | Missing-device fallback            | Icon kind      |
  | ----------- | --------------------------- | ---------------------------------- | -------------- |
  | `pipewire`  | `PipeWire` / `PW`           | `PipeWire`                         | `AudioServer`  |
  | `alsa`      | `ALSA` / `ALSA`             | none                               | `OutputDevice` |
  | `wasapi`    | `WASAPI` / `WASAPI`         | localized WASAPI render endpoint   | `OutputDevice` |
  | `coreaudio` | `Core Audio` / `Core Audio` | localized Core Audio output device | `OutputDevice` |

- **Presentation presets:** pickers show localized built-in labels and user-authored custom labels (retaining the base preset label during a column-header sort override). An active unavailable custom preset displays its bare canonical hex key as the active caption, whereas a missing stored per-List pin renders `Unavailable: {id} (Auto)` in GTK's Saved-List editor and AppKit's menu (WinUI's List editor opens a missing pin as `Auto` and clears it on save).
- **Unknown extension tokens and templates:** unrecognized GTK Layout Editor extension values pass through verbatim; unknown notification templates use generic notification fallback, and unknown scan verdicts format conservatively as failure without fabricating an error reason.

Feature formatters select messages strictly from structured state rather than parsing display strings:

- **Selection and channels:** zero-track selection summaries are empty, and nonzero summaries include duration only when positive. Track-field channel labels map count `1` → lexical `Mono`, `2` → lexical `Stereo`, `>2` → plural channel count, and `0` → empty without asserting speaker layout. Runtime [audio quality](../playback/quality.md) instead requires verified `FC` or `FL`/`FR` channel identity for `Mono`/`Stereo` and keeps count-only layouts generic.
- **Playback and output:** playback report subjects fall back from non-empty title → `track <id>` → localized playback subject, and empty failure reasons map to localized unknown error. Pending output-route requests carry distinct pending wording rather than claiming active confirmation, and exclusive-mode rerouting is formatted from explicit policy flags. Volume tooltips give explicit mute precedence over hardware-assisted state.
- **Authoring and Lists:** Smart List membership distinguishes direct tag-backed Playlists from computed predicates; List-membership and manual-order outcomes report counts from runtime mutation replies (never post-mutation UI selection size, and `NoOp` never reports a move or reset).
- **Smart List preview:** an empty local expression describes parent/library tracks rather than filter matches; a valid zero-match expression reports no matches; a query error hides sample rows and shows the diagnostic; source-acquisition failure disables submission and reports an unavailable preview without marking an empty local expression invalid. Count-only hosts (WinUI) state total count without claiming visible rows, whereas sample hosts (GTK, TUI) build up to ten source-order rows and state either full coverage or sample-of-total counts.

## Locale-neutral formatting

Localization governs prose and plural/select grammar, leaving technical and scalar notation locale-neutral across current track-field and audio-quality formatters: ASCII digits, `m:ss` / `h:mm:ss` clock durations, ISO-style recording dates, decimal punctuation, group years, completion frequencies, codec tokens, gain values, and fixed `Hz`, `kHz`, `kbps`, `KB`/`MB`/`GB`, `-bit`, and `dB` unit symbols. PCM container bit width and source track bit depth remain distinct inputs even when both format with `-bit`.

## Chinese metadata terminology

Maintained Chinese catalogs enforce consistent domain distinctions across GTK, TUI, WinUI, and AppKit ([Decision 0018](../../decision/0018-chinese-metadata-terminology.md)):

| English concept                      | `zh_Hans`                                                  | `zh_Hant`                                                  | Distinction                                                                                                                                                                            |
| ------------------------------------ | ---------------------------------------------------------- | ---------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Metadata / Custom Metadata           | `元数据` / `自定义元数据`                                  | `後設資料` / `自訂後設資料`                                | Distinct from `Audio Properties`, `Properties`, and `Tags`; YAML Metadata export covers curated text, custom metadata, Tags, and Lists ([YAML transfer](../library/yaml-transfer.md)). |
| List / Playlist                      | `列表` / `播放列表`                                        | `列表` / `播放清單`                                        | Use `列表` whenever the general Aobus `List` hierarchy is meant.                                                                                                                       |
| Library Track / Disc Track           | `曲目` / `音轨`                                            | `曲目` / `音軌`                                            | Reserve `音轨` / `音軌` for physical disc or CUE track numbers.                                                                                                                        |
| Key bindings, Settings, Repeat, Scan | `快捷键`/`绑定`, `设置`, `循环` (`全部循环`), `扫描音乐库` | `快捷鍵`/`綁定`, `設定`, `循環` (`全部循環`), `掃描音樂庫` | Shared `zh_Hant` serves `zh-TW`, `zh-HK`, and related tags without promising region-specific variants; user metadata keys/values are never rewritten.                                  |
