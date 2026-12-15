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

Before constructing the library window, GTK calls `CompletionService::enableQuickPreparation()` with an independent ICU alias policy for the worker. GTK filter entries use `TrackFilterCompleter::query()`, which returns a final response synchronously for Expression input or when preparation is disabled. AppKit, WinUI and the TUI use `complete()`, which always runs synchronously.

With preparation enabled, the first Quick query with a valid prefix and nonzero limit starts a build shared by all clients of the service. For a full build, the worker counts Quick field and tag values in one read transaction, copies the text and closes the transaction before building the index. When aliases are enabled, the worker and synchronous clients use equivalent policies but separate instances and caches.

`onQuickReady()` tells clients waiting for results to re-query the **current** text and caret on the owner thread. It carries no input or results and does not report library invalidations. Until the literal index is available, queries return an empty, non-final response. Once it is available:

- Direct and word matches are final if they fill the limit, the prefix cannot match aliases, or the worker has no policy or eligible values.
- Otherwise the response is partial, possibly empty, until alias preparation finishes. If derivation fails, `isFinal` ends the wait and `optAliasError` marks a literal-only result, not a definitive alias miss. Further queries against that index do not retry. The first build after invalidation retries alias derivation.

Track changes, resets and revision gaps withdraw the prepared index and supersede pending work. The service discards superseded results and refreshes the index for pending or new queries.

`CompletionService::onQuickInvalidated()` reports the same track changes and resets that mark the synchronous snapshot dirty, not List-only commits. It runs during owner-thread `LibraryChanges` publication, independently of readiness, and applies even to final results. `LibraryChanges` owns this subscription: neither stopping preparation nor destroying the service disconnects it. Clients disconnect it before releasing state borrowed by the callback.

Clients unsubscribe independently. `stopQuickPreparation()` requests cancellation for all clients and disconnects readiness observers. After this terminal stop, even new subscribers receive no readiness notifications, and `query()` returns a final empty response for Quick input.

`CoreRuntime` stops preparation before shutting down its own async runtime. A standalone owner follows the same order: stop preparation on the owner thread (or destroy the service) while the supplied runtime is live, then call `requestStop()` and `join()` before releasing the library. Joining stops worker execution, but [coroutine cleanup](../execution.md#cooperative-cancellation-and-task-ownership) can run later. The worker policy's destructor must not depend on the service, runtime or library.

### GTK filter entries

- **Presentation:** While consecutive edits return matches, GTK keeps the popover open and updates its list model in place, retaining unchanged leading rows.
- **Readiness:** Each entry re-queries only its own pending request, provided the text, caret, text selection and workspace focus generation still match. On refresh, GTK keeps the highlighted candidate if the same insertion text is available for the same replacement span, even at a different rank.
- **Invalidation:** GTK responds to `onQuickInvalidated()` by clearing stale rows and re-querying active Quick requests with preparation enabled, even for final results or pending requests without rows. It dismisses synchronous suggestions, including Expression results, rather than rebuilding a vocabulary during publication.
- **Dismissal:** `Escape` or a press with any mouse button elsewhere in the window, outside both the entry and the popover, ends the request even before rows appear. Entry focus loss, unmapping and workspace focus changes also end it. Late readiness cannot reopen the dismissed popover.
- **Input methods:** Starting IME preedit dismisses suggestions. Composition notifications that leave the committed entry text unchanged neither reopen the popover nor restart the filter debounce.
- **Acceptance:** Clicking a candidate or pressing `Tab` or `Return` accepts a visible suggestion even before aliases are ready. Acceptance closes the popover and edits the draft immediately. Filter submission follows the normal debounce; readiness alone neither edits nor submits the draft.

## Quick Filter index lifetime and fallback

Each synchronous Quick Filter matcher reuses its own index on the completion service's owner thread. For a nonzero result limit, it requests the aggregate before checking its generation: a snapshot rebuild through any vocabulary or a change of aggregate specification invalidates the index, but changing locale does not. The matcher releases stale tables before building their replacements.

Only background Quick preparation supports incremental repair. The worker maps each `TrackId` to its title's vocabulary slot and the sequence of dictionary IDs contributed by Quick fields and tags. A separate **48 MiB budget for requested storage** covers these rows, their dictionary IDs and temporary title views used to preserve scan order. If the views do not fit, the worker can keep the repair rows without them. The prepared index retains no borrowed views, Track objects or transactions.

If the worker reads a revision ahead of [library publication](../library/mutation-and-publication.md), the service defers the build until publication catches up. List-only changes preserve the untouched index and pending mutation IDs for another repair attempt.

- **Repair:** After successful final publication, the worker can take exclusive ownership of the index for up to 256 pending mutation IDs. It rereads the affected tracks and requires an exact match for each dictionary ID sequence. Successive title edits update frequencies and ranking. The worker derives aliases for eligible new titles and retires values from all tiers when their last vote disappears. The matcher scans the bounded suffix of appended titles linearly without adding word keys.
- **Full rebuild:** A reset, revision gap, insertion, deletion or overlapping track change requires a full rebuild. After an alias error, the next invalidation also requires a full rebuild. The worker falls back to a full build if it cannot verify a track's contributions, a retired value returns or a repair limit is exceeded.

The **32 MiB budget per index** applies separately to each synchronous matcher's index and once to the service's shared prepared index. It covers word-key storage, fallback indices and the extra sort scratch needed beyond the value and alias keys. It is not a total memory cap: the aggregate, value and alias indexes, ranking and deduplication tables, and shared sort scratch scale with the vocabulary and its aliases.

Within a full block of identical packed word keys, the index promotes the highest-ranked candidate in place. The matcher can skip the block only when the result list is full and that candidate cannot beat the cutoff. When repair changes an indexed value's rank, the matcher conservatively disables this shortcut for affected ASCII-folded word initials until the next full build.

The matcher verifies prefixes longer than the packed key against the full value or alias. When direct matches leave room, it checks indexed word candidates against the original text and scans values omitted from the word index before considering aliases. Index limits affect lookup cost, not which results qualify or how they rank.

## Related documents

- [Presentation](README.md)
- [Track browsing and layout](track-browsing.md)
- [Query evaluation](../query-evaluation.md)
- [Sources and projections](../library/sources-and-projections.md)
- [Predicate language](../../reference/query/predicate-language.md)
- [Track field catalog](../../reference/library/model/track-field.md)
