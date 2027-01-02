# Music and audio terminology

Examples come from the [shipped catalogs](../../app/i18n/catalog/). [Chinese metadata terminology](../system/presentation/text-catalog.md#chinese-metadata-terminology) takes precedence across frontends.

## Library and lists

- **Library** is the indexed music collection. A saved **List** defines membership by a filter. **Playlist** signals [direct tag-backed membership editing](../system/library/mutation-and-publication.md#tag-backed-membership-editing), not manual ordering or a separate saved kind. `smart_list_*` doesn't imply “Smart List”: the GTK creation dialogs say `New List` or `New Playlist`.
- **Source** in a [List preview](../system/presentation/text-catalog.md#mapping-and-fallback-contracts) means the parent List's tracks or the whole library. Neither the source nor a Playlist is a playback queue; [playback follows a live track list](../system/playback/cursor.md#source-states-and-live-anchors). Removing tracks from a Playlist (`Retirer` in French, `Quitar` in Spanish) keeps track records and audio files — distinct from deleting an entity (`Supprimer`, `Eliminar`) — though it still removes the membership tag (affecting other Lists that use it) and forgets saved positions.
- **Presentation** in the picker and **View** in `Create Custom View…` both refer to [grouping, sorting, and columns](../system/presentation/track-browsing.md#track-list-presentation-grouping-and-sorting), not which tracks belong to the List.

## Metadata and classical fields

English `Track` labels both a playable item (`gtk_smart_list_track`) and its editable number (`track_field_track_number`). French distinguishes `Morceau` from `Piste`, Japanese `曲` from `トラック番号`, and German `Titel` from `Titel-Nr.`. Spanish uses `Pista` for both.

`Track #` (`track_field_display_track_number`) is the [formatted disc/track position](../reference/library/model/track-field.md#synthetic-fields) and appears alongside `Track` (`track_field_track_number`) in column pickers and compact headers, so every locale must give them distinct, concise labels (`碟-曲` vs `曲目编号`, `Disc/#` vs `Titel-Nr.`). `CUE Track Number` is the [segment ordinal](../system/library/scan-and-identity.md#cue-binding), even when it matches the editable number. In Chinese, a library item is `曲目` even if it came from a CUE sheet; the CUE ordinal is `CUE 音轨编号` / `CUE 音軌編號`.

- The [Artists and Performers presets](../reference/presentation/track-preset.md#preset-identifiers) need distinct labels from both each other and **Credits** (`track_credits_heading`, e.g., German `Titelinterpreten` vs `Mitwirkende`). **Artists** groups by **Album Artist** and **Performers** by per-track **Artist**, including guests.
- **Tags** are library classifications, not embedded tag containers; keep UI widget **Label** terms (`gtk_layout_component_label`) distinct where literal translations would collide (`静态文本`/`靜態文字`/`Rótulo` vs `标签`/`標籤`/`Etiqueta`), and keep layout **Preset** (`範本`, `preajuste`) distinct from **Default** or **Settings**. **Genre** is musical style.
- **Work** is the composition; **Movement** is a subdivision. `Movement No.` gives the position within a work, `Disc` within a release.

## Audio path and quality findings

- **Output device** is the endpoint; **backend** is the audio system (see [device and backend labels](../system/presentation/text-catalog.md#mapping-and-fallback-contracts)). **Shared** and **Exclusive** describe system mixing versus direct device access, not audio quality.
- **Bit Depth** means source precision, not necessarily [PCM container width](../system/presentation/text-catalog.md#locale-neutral-formatting). A PCM **frame** contains one sample per channel (`帧`/`音框`, `trama`; never a video frame `影格`/`fotograma`). CUE `INDEX` timestamps use CD frames (`1/75` s), converted to PCM frames at the carrier's sample rate. **Mono** and **Stereo** name counts in track fields but [specific speaker layouts](../system/playback/quality.md#uimodel-formatting-headline-precedence-and-channel-notes) in runtime quality reports.
- **Device volume change (source unverified)** means the [origin of the gain](../system/playback/quality.md#node-property-findings) is unknown, not necessarily hardware. Software amplification signals `Clipping risk`, not `Signal clipping detected`. Both refer to audio peaks, not truncated UI text.
- **Bit-transparent** describes a [lossless conversion](../system/playback/quality.md#format-transitions-and-integer-round-trip-proof). Preserve the qualifier in `Bit-perfect PCM (observed software path)`: it promises neither hardware fidelity nor correct speaker routing. `Clean lossy delivery` means the source was already lossy, not that the pipeline degraded it.

## Cross-locale register and typography

Keep terms consistent across frontends without forcing menu titles, placeholders and hints to use identical wording. Follow [catalog typography](localization.md#3-author-the-english-pattern), including the ellipsis `…`. AppKit menu wording can differ: in `zh_Hans`, `View` is `显示` rather than the picker's `视图`, `Copy` is `拷贝`, and `Reveal in Finder` is `在访达中显示`.

| Locale    | Library / List / Playlist                  | Presentation / Audio Pipeline | Register and punctuation                                                                                                                                                 |
| --------- | ------------------------------------------ | ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `zh_Hans` | 音乐库 / 列表 / 播放列表                   | 视图 / 音频链路               | Concise `请…`; `“…”` (`「…」` in `tui_playback_mode_hint`), `（…）`, `：`. `音乐库正忙`, `放弃修改`.                                                                     |
| `zh_Hant` | 音樂庫 / 列表 / 播放清單                   | 檢視 / 音訊鏈路               | Concise `請…`; `「…」`, `（…）`, `：`. `音樂庫正忙`, `捨棄修改`.                                                                                                         |
| `ja`      | ライブラリ / リスト / プレイリスト         | 表示 / オーディオパイプライン | Polite `です・ます` in sentences, short labels; `フォルダー`, `設定`, `スキャン`. `「…」`, `（…）`, ASCII colon and space in errors but `クラシック：` in preset titles. |
| `de`      | Bibliothek / Liste / Wiedergabeliste       | Ansicht / Audiokette          | Formal `Sie`, infinitive actions; `Einstellungen`, `scannen`, `„…“`.                                                                                                     |
| `fr`      | bibliothèque / liste / liste de lecture    | vue / chaîne audio            | Formal `vous`, infinitive actions; `Paramètres`, `Analyser`, `« … »`, space before `: ; ? !`.                                                                            |
| `es`      | biblioteca / lista / lista de reproducción | vista / cadena de audio       | Informal `tú` (`elige`, `introduce`, `guarda`); `Ajustes`, `Escanear`, `«…»`, `¿…?`.                                                                                     |
