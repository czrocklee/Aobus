# Filtering and completion

`classifyTrackFilter` in UIModel determines the input mode for filter resolution, completion, and the TUI's filter hints. Completion uses live runtime vocabularies (`CompletionService` and `MetadataValueCompleter` under `app/runtime/include/ao/rt/completion/`). Query grammar and expression evaluation belong to the [predicate language](../../reference/query/predicate-language.md) and [query evaluation](../query-evaluation.md); field capability flags belong to [track fields](../../reference/library/model/track-field.md).

## Filter input classification and Quick expansion

`resolveTrackFilter` trims leading and trailing whitespace. For known expressions, `TrackFilterSyntax::Expression` treats any nonblank draft as an expression for both resolution and completion, even if it starts with a constant. The default (`TrackFilterSyntax::Auto`) classifies input as follows:

- **`None`:** blank input or a Quick search with only empty terms resolves to an empty expression and restores the view's base List source.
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

`CompletionService` records its constructing thread as its owner. Vocabulary access, invalidation, synchronous rebuilds and publication of prepared results must stay on that thread. `LibraryChanges` and the preparation runtime must deliver callbacks there. The service checks thread affinity on vocabulary access and change delivery.

- **Invalidation and single-pass scan:** committed track insertions, mutations, deletions, and library resets mark the shared snapshot dirty; List-only commits leave caches valid. On the next non-empty synchronous vocabulary request, `CompletionService` scans `TrackStore` once (hot and cold data) to count live non-empty inline titles, tags, custom metadata keys, dictionary-backed scalar fields (via `TrackFieldDefinition`'s typed query bridge), all-credit names and non-empty roles, and per-kind credit names (including `Performer` and non-first credit entries, at most one vote per track per vocabulary, ignoring unused append-only dictionary IDs).
- **Materialization and locale ordering:** individual vocabularies materialize their entries on first read and sort by descending frequency → active locale collation key (computed once per entry) → raw NFC bytes. Replacing the text-ordering policy invalidates only the sorted vocabularies, not the frequency counts, alias records, or unordered aggregate. `aggregateValues(spec)` adds the votes for equal text across requested fields and tags. The service caches one aggregate until the snapshot is rebuilt or the requested fields or tag inclusion change.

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

`TrackFilterCompleter::complete()` always completes synchronously, including on a service with preparation enabled. AppKit and WinUI use this path. For Quick input, `QuickFilterMatcher::complete()` scans the service's unordered aggregate on the owner thread, keeping only the best matches up to the result limit in each tier. It tests alias prefixes only if literal matches leave room. Matchers retain no index.

GTK and the TUI call `CompletionService::enableQuickPreparation()` with an independent ICU alias policy for the worker before constructing their filter clients. Both use `TrackFilterCompleter::query()`, which returns a final response synchronously for Expression input or when preparation was never enabled.

With preparation enabled, the first Quick query with a valid prefix and nonzero limit starts a build shared by all clients of the service. For a full build, the worker counts Quick field and tag values in one read transaction, copies the text and closes the transaction before building the index. When aliases are enabled, the worker and synchronous clients use equivalent policies but separate instances and caches.

`onQuickReady()` tells clients waiting for results to re-query the **current** text and caret on the owner thread. It carries no input or results and does not report library invalidations. Quick queries distinguish three outcomes:

- **Pending:** The response is empty until the literal index is ready. While aliases are pending, it can include usable literal matches. No rows yet does not imply a miss.
- **Complete:** Results are definitive once aliases are ready, or earlier if direct and word matches fill the limit, the prefix cannot match aliases, or the worker has no policy or eligible values.
- **Alias failure:** The error code ends the wait but does not establish an alias miss. Only literal matches are available. Further queries against that index do not retry. The first build after invalidation retries alias derivation.

Track changes, resets and revision gaps withdraw the prepared index and supersede pending work. The service discards superseded results and refreshes the index for pending or new queries.

`CompletionService::onQuickInvalidated()` reports the same track changes and resets that mark the synchronous snapshot dirty, not List-only commits. It runs during owner-thread `LibraryChanges` publication, independently of readiness, and applies even to final results. `LibraryChanges` owns this subscription: neither stopping preparation nor destroying the service disconnects it. Clients disconnect it before releasing state borrowed by the callback.

Clients unsubscribe independently. `stopQuickPreparation()` prevents later opt-in, requests cancellation for all clients and disconnects readiness observers. New readiness subscriptions are empty. If the service had enabled preparation, `query()` returns a definitive empty response for Quick input after the stop. Otherwise it continues to complete synchronously.

`CoreRuntime` binds its own async runtime when it constructs the completion service. It stops preparation before shutting down that runtime. A standalone owner that enables preparation binds a runtime at construction and follows the same order: stop preparation on the owner thread (or destroy the service) while the runtime is live, then call `requestStop()` and `join()` before releasing the library. Joining stops worker execution, but [coroutine cleanup](../execution.md#cooperative-cancellation-and-task-ownership) can run later. The worker policy's destructor must not depend on the service, runtime or library.

### GTK filter entries

- **Presentation:** GTK starts staged completion only when the entry is mapped, sensitive and focused. While consecutive edits or refreshes return matches, GTK keeps the popover open and updates its list model in place, retaining unchanged leading rows. The popover grows to fit wider suggestions and truncates titles that exceed the available space. After layout, GTK scrolls a restored or newly selected row into view unless the user has since changed the scroll position. Scrolling past a list boundary without moving the viewport does not cancel this automatic scroll. Further keyboard navigation brings the selected row back into view. Appending matches without changing the selection preserves manual scrolling.
- **Readiness:** Each entry re-queries only its own pending request, provided the text, caret, text selection and workspace focus generation still match. On refresh, GTK keeps the highlighted candidate if the same insertion text is available for the same replacement span, even at a different rank. If a rebuild temporarily offers only literals, GTK restores the selected alias when it returns unless the user selects another row.
- **Invalidation:** GTK responds to `onQuickInvalidated()` by clearing stale rows and re-querying active Quick requests with preparation enabled, even for final results or pending requests without rows. An empty alias failure ends the wait but keeps the request active for the next invalidation; a definitive miss ends the request. GTK dismisses synchronous suggestions, including Expression results, rather than rebuilding a vocabulary during publication.
- **Dismissal:** `Escape` or a press with any mouse button elsewhere in the window, outside both the entry and the popover, ends the request even before rows appear. Entry focus loss, unmapping and workspace focus changes also end it. Late readiness cannot reopen the dismissed popover.
- **Input methods:** Starting IME preedit dismisses suggestions. Composition notifications that leave the committed entry text unchanged neither reopen the popover nor restart the filter debounce.
- **Acceptance:** Hovering over a suggestion does not change the selection in staged filter entries. Even before aliases are ready, a single click accepts the row under the pointer, while `Tab` or `Return` accepts the highlighted row. Acceptance ends the request, closes the popover and edits the draft immediately. Late readiness cannot reopen it. Filter submission follows the normal debounce; readiness alone neither edits nor submits the draft.

### TUI filter inputs

The TUI passes the [Quick Filter draft](../frontend/tui.md#input-hierarchy-workspace-navigation-and-selection)'s current `TrackFilterSyntax` to the completer, but always uses `TrackFilterSyntax::Auto` for `:filter <text>`. See [Quick Filter and Command Palette keys](../../reference/tui/command.md#quick-filter-and-command-palette-keys) for how editing and history affect syntax.

For `:filter <text>`, the TUI subtracts the UTF-8 byte length of the command prefix (`filter` plus a space) from the caret offset and adds it back to both replacement bounds. The `:` prompt is not part of the draft. Metadata and non-filter command completion are synchronous.

- **Readiness:** Edits and caret moves normally query completion immediately. When readiness arrives for a pending Quick request, the owner thread schedules a redraw. While that redraw is pending, queued edits and caret moves in both inputs skip the Quick provider. The TUI re-queries the current draft and caret at paint time so queued input cannot accept newly ready suggestions before they appear.
- **Invalidation and dismissal:** Track changes and resets refresh active Quick requests, even final ones, and dismiss Expression suggestions. Closing the input or changing workspace focus retires the request. Late readiness cannot reopen it or submit the draft.
- **Results:** Users can accept suggestions while preparation continues. With no rows, the TUI shows a no-match message only for a final response without an alias error.
- **Selection:** The TUI restores an explicit choice by insertion text and replacement span, even across a temporary literal-only result, unless the user chooses another row. A default highlight does not override a complete typed `:filter <text>` command on `Return`.

## Quick Filter index lifetime and fallback

Only background Quick preparation builds an index. The service shares it across clients, independently of the synchronous aggregate and locale ordering. The worker maps each `TrackId` to its title's vocabulary slot and the sequence of dictionary IDs contributed by Quick fields and tags. A separate **48 MiB budget for requested storage** covers these rows, their dictionary IDs and temporary title views used to preserve scan order. If the views do not fit, the worker can keep the repair rows without them. The prepared index retains no borrowed views, Track objects or transactions.

If the worker reads a revision ahead of [library publication](../library/mutation-and-publication.md), the service defers the build until publication catches up. List-only changes preserve the untouched index and pending mutation IDs for another repair attempt.

- **Repair:** After successful final publication, the worker can take exclusive ownership of the index to repair a batch of mutations. A batch can list up to 256 track IDs before deduplication. The worker rereads the affected tracks and requires an exact match for each dictionary ID sequence. Successive title edits update frequencies and ranking. The worker derives aliases for eligible new titles and retires values from all tiers when their last vote disappears. The matcher scans the bounded suffix of appended titles linearly without adding word keys.
- **Cumulative repair limit:** Between full builds, repairs can add or retire at most 256 values combined, with 1 MiB of text bytes in total. Additions and retirements count separately. For example, replacing the last vote for an old title with a never-seen title uses two entries. If no other limit intervenes, the 129th such replacement forces a full rebuild.
- **Full rebuild:** A reset, revision gap, insertion, deletion or overlapping track change requires a full rebuild. After an alias error, the next invalidation also requires a full rebuild. The worker falls back to a full build if it cannot verify a track's contributions, a retired value returns or a repair limit is exceeded.

The **32 MiB word-index budget** applies once per prepared index. It covers word keys, exception records, suffix summaries and extra sort scratch beyond the value and alias keys. It is not a total memory cap: the aggregate, value and alias indexes, ranking and deduplication tables, and shared sort scratch scale with the vocabulary and its aliases.

The matcher verifies prefixes longer than the packed key against the full value or alias. Fallback scans preserve exact matching, tier order, ranking and deduplication for values omitted from the word index, including oversized values and titles appended by repair. The budget does not bound worst-case lookup time.

## Related documents

- [Presentation](README.md)
- [Track browsing and layout](track-browsing.md)
- [Query evaluation](../query-evaluation.md)
- [Sources and projections](../library/sources-and-projections.md)
- [Predicate language](../../reference/query/predicate-language.md)
- [Track field catalog](../../reference/library/model/track-field.md)
