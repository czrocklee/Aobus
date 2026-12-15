# Filtering and completion

Interactive track filtering and field completion share one mode boundary (`resolveTrackFilter` and `TrackFilterCompleter` in UIModel) over live runtime vocabularies (`CompletionService` and `MetadataValueCompleter` under `app/include/ao/rt/completion/`). Query grammar and expression evaluation belong to the [predicate language](../../reference/query/predicate-language.md) and [query evaluation](../query-evaluation.md); field capability flags belong to [track fields](../../reference/library/model/track-field.md).

## Filter input classification and Quick expansion

`resolveTrackFilter` trims leading and trailing whitespace first:

- **`None`:** empty trimmed input resolves to an empty expression and restores the view's base List source.
- **`Expression`:** input whose first meaningful token (after optional whitespace, `(`, `not`, or `!`) starts with `$`, `@`, `#`, or `%` passes through verbatim to `ViewService`. Punctuation later in plain text (`P!nk`, `Live (1999)`, `A+B`) does not trigger `Expression` mode.
- **`Quick`:** all other input splits on whitespace outside single or double quotes, tolerates unmatched trailing quotes, ignores empty terms, and decodes quoted string escapes (`\xHH` two-digit ASCII hex → `U+00HH`, `\\` → `\`, while unquoted backslashes and unknown or incomplete escapes stay literal). Each term expands to a parenthesized disjunction joined across terms with `and`:

  ```text
  ($title ~ "term" or $artist ~ "term" or $album ~ "term" or $albumArtist ~ "term"
   or $genre ~ "term" or $composer ~ "term" or $work ~ "term" or #<serialized-tag>)
  ```

  Text branches use Unicode default full case-folding substring `~` (`Straße` matches `STRASSE`, while accents remain distinct); the tag branch serializes exact tag identity. Whole-expression parser complexity limits apply without silently dropping trailing terms.

## Filter view state, runtime replacement, and Create List

Filtering narrows view membership via an ad-hoc `(baseListId, filterExpression)` source weak-cached while leased (see [sources and projections](../library/sources-and-projections.md)) without changing or persisting the view's `TrackPresentationSpec`.

- **Continuous-focus submission guard:** `TrackFilterViewModel` tracks whether its observed `ViewId` has held workspace focus continuously. Leaving and returning to the same view invalidates pending debounce timers and unsubmitted drafts before notifications arrive, preventing stale timer ticks or restored text from overwriting another view. Surfaces with an unsubmitted draft keep it across external commits (and discard it on focus change); surfaces without a draft adopt externally committed expressions while preserving raw Quick spelling after their own submission.
- **Error propagation:** invalid transient expressions and broken ancestor List expressions install an accepted view state with empty membership and a contextual `FormatRejected` error rather than corrupting the base source; `ViewService` refreshes inherited source errors on every committed library revision so repairing a parent List clears the filter error indicator. Resource-acquisition failures return a failed `Result` and keep the previous runtime resources intact.
- **Create List draft derivation:** **Create List from current filter** is enabled only when the resolved expression is non-empty and the view has no filter error. It seeds the Saved-List editor beneath the active saved source (or at the root from a virtual source) using the resolved predicate expression, never raw Quick text.

## Live completion vocabularies

`CompletionService` builds and caches synchronous vocabularies on its owner thread. Access, invalidation and publication, including `LibraryChanges` notifications, run on that executor:

- **Invalidation and single-pass scan:** committed track insertions, mutations, deletions, and library resets mark the shared snapshot dirty; List-only commits leave caches valid. On the next non-empty request, `CompletionService` scans `TrackStore` once (hot and cold data) to count live non-empty inline titles, tags, custom metadata keys, dictionary-backed scalar fields (via `TrackFieldDefinition`'s typed query bridge), all-credit names and non-empty roles, and per-kind credit names (including `Performer` and non-first credit entries, at most one vote per track per vocabulary, ignoring unused append-only dictionary IDs).
- **Materialization and locale ordering:** individual vocabularies materialize their entries on first read and sort by descending frequency → active locale collation key (computed once per entry) → raw NFC bytes. Replacing the text-ordering policy invalidates only the sorted vocabularies, not the frequency counts, alias records, or unordered aggregate. `aggregateValues(spec)` adds the votes for equal text across requested fields and tags. Quick Filter ranks only matching candidates.

## Tiered matching, romanized aliases, and replacement

Candidate matching compares the query prefix in three strict tiers (a higher-frequency match in a lower tier never displaces an earlier tier):

1. ASCII-case-insensitive prefix of the complete value.
2. ASCII-case-insensitive prefix starting after an ASCII non-alphanumeric delimiter (without fuzzy matching or Unicode word segmentation, so `pinnock` matches `Trevor Pinnock` while `innock` and `pinnok` do not).
3. Lowercase ASCII romanized alias prefix of at least three ASCII letters/digits (disabled whenever the typed prefix contains any non-ASCII byte).

For synchronous completion, `CompletionService` derives aliases lazily. Inline titles and dictionary entries with identical text share the result, even when it is empty. Each snapshot rebuild keeps cached results only for text that is still live in at least one vocabulary. Eviction checks titles and published dictionary IDs without consulting the reverse index being prepared by a writer. Consumers borrow alias spans only for the lifetime of the materialized vocabulary.

The interactive `CompletionAliasPolicy` (`IcuCompletionAliases`) derives aliases independently of UI locale. Admitted text containing U+0000 remains available for literal matching but receives no alias. Aliases are never written to the library or used during predicate evaluation:

| Source text shape     | Derived ASCII alias                                                                                                                               |
| --------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------- |
| ASCII or non-CJK text | None.                                                                                                                                             |
| Hiragana or Katakana  | Each contiguous Kana run (`>= 3` ASCII chars), plus one concatenated whole-value alias when runs are separated only by whitespace or punctuation. |
| Mixed Han and Kana    | Kana runs only; Han characters receive no inferred Japanese reading (`宇多田ヒカル` exposes `hikaru`).                                            |
| Han with no Kana      | One whole-value Mandarin-pinyin alias (`周杰倫` exposes `zhoujielun`; `久石譲` exposes Mandarin `jiushirang`, never `hisaishijoe`).               |

Consumers select and apply candidates according to their input contract:

- **Metadata, Credits, and tag/custom-key editors:** call `selectCompletionVocabularyEntries()` over pre-sorted vocabularies (preserving frequency/locale order within each tier) and replace the **entire** field text with the exact admitted source value. Fixed-category Credits editors use that category's name vocabulary, all-kind Credits editors use the selected row's kind, `$credit` / `$performer` queries use all-credit / Performer vocabularies, and role editors use the global role vocabulary without changing row kind.
- **Quick Filter versus Expression Filter:** `TrackFilterCompleter` delegates `Expression`-mode input to `QueryExpressionCompleter` ([query evaluation](../query-evaluation.md)). In `Quick` mode, it decodes quotes and escapes up to the caret and searches the unordered aggregate of the seven fields and tags in the Quick expansion above (excluding conductor, ensemble, movement, soloist, and technical fields). Within each tier, higher frequency wins, then ascending raw text bytes. Accepting a candidate replaces only the active term's UTF-8 byte span with one quoted string literal (WinUI and AppKit convert between UTF-8 byte offsets and UTF-16 code units).

## Quick Filter readiness

GTK uses the synchronous `TrackFilterCompleter::complete()` path. `query()` also returns a final response synchronously for Expression input or when Quick preparation is disabled.

After `CompletionService::enableQuickPreparation()`, the first Quick query with a valid prefix and nonzero limit starts a background build shared by all clients of the service. The worker counts Quick field and tag values in one read transaction and copies the text before closing it. Indexing runs outside the transaction. The worker uses its own equivalent alias policy and cache when aliases are enabled; editors do not reuse prepared aliases.

Clients subscribe to `onQuickReady()` and re-query the **current** text and caret on the owner thread. Notifications carry no input or results. While the literal index builds, queries return an empty, non-final response. Once the index is ready:

- Direct and word matches are final if they fill the limit, the prefix cannot match aliases, or the worker has no policy or eligible values.
- Otherwise the response is partial, possibly empty, until alias preparation finishes. If derivation fails, `isFinal` ends the wait and `optAliasError` marks a literal-only result, not a definitive alias miss. The next build retries failed derivations.

Track changes and resets invalidate the index and supersede pending work. The service rebuilds on demand, not incrementally. It discards superseded results and waits for [library publication](../library/mutation-and-publication.md) if the read revision is ahead. Clients unsubscribe independently. `stopQuickPreparation()` cancels shared work and disconnects observers. After this terminal stop, even new subscribers receive no readiness notifications, and Quick queries return a final empty response. Runtime joins workers before releasing the library.

## Quick Filter index lifetime and fallback

Each synchronous Quick Filter matcher reuses its own index on the completion service's owner thread. For a nonzero result limit, it requests the aggregate before checking its generation: a snapshot rebuild through any vocabulary or a change of aggregate specification invalidates the index, but changing locale does not. The matcher releases stale tables before building their replacements.

The **32 MiB budget per index** applies separately to each synchronous matcher's index and once to the service's shared prepared index. It covers word-key storage, fallback indices and the extra sort scratch needed beyond the value and alias keys. It is not a total memory cap: the aggregate, value and alias indexes, ranking and deduplication tables, and shared sort scratch scale with the vocabulary and its aliases.

When direct matches leave room, the matcher checks indexed word candidates against the original text and scans values omitted from the word index before considering aliases. Index limits affect lookup cost, not which results qualify or how they rank.

## Related documents

- [Presentation](README.md)
- [Track browsing and layout](track-browsing.md)
- [Query evaluation](../query-evaluation.md)
- [Sources and projections](../library/sources-and-projections.md)
- [Predicate language](../../reference/query/predicate-language.md)
- [Track field catalog](../../reference/library/model/track-field.md)
