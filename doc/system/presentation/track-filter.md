---
id: presentation.track-filter
---

# Track filtering

## Scope

This specification defines the frontend-neutral behavior of the interactive track filter.
It owns classification of raw input as empty, quick search, or explicit expression; quick-term expansion and completion; runtime view replacement; filter status; and the policy for deriving a saved-List draft.

The complete expression syntax and predicate truth rules belong to the [predicate language](../../reference/query/predicate-language.md) and [predicate evaluation](../query/predicate-evaluation.md) owners.
Saved-List persistence and source membership belong to the [list model](../../reference/library/model/list.md) and [track source](../library/track-source.md) contracts.
Presentation grouping and ordering belong to [track-list presentation](track-presentation.md).

## Code boundary

This contract spans the **UIModel**, **application runtime**, and frontend layers from the [system architecture](../overview.md), refined by the [track expression](../query/README.md), [library](../library/structure.md), and [presentation](README.md) architectures.
UIModel filter policy is public under `app/include/ao/uimodel/library/track/`; runtime view filtering is public through `app/include/ao/rt/ViewService.h`.
The interactive controls adapt those boundaries.

## Terminology

- **Raw filter** is the text retained by the interactive control.
- **Resolved expression** is the predicate text sent to `ViewService`.
- **Quick mode** expands plain search terms into predicates over common text fields and tags.
- **Expression mode** passes text with an explicit leading query variable through unchanged.
- **Aggregate vocabulary** is the distinct set of live values from the Quick-filter fields and tags, with occurrence frequencies merged across those sources.
- **Base source** is the source for the view's current `ListId` before the transient filter.

## Invariants

- Filtering changes membership but does not choose or persist a presentation.
- Clearing the filter restores the base source while retaining the active presentation.
- A transient filter is represented by base `ListId` plus expression text; it is not a stored List.
- The interactive track filters use the same UIModel resolver and completer and therefore share the value set, ranking, replacement, and expression boundary.
- Runtime evaluates resolved text through the same source and predicate path used by saved Lists.
- An invalid expression is observable in the view state and empty filtered membership without corrupting the base source.
- An error inherited from the saved-List base source is observable through the same view-state error field and keeps the projection empty.
- Creating a saved List uses the resolved expression, not the user's unresolved quick-search text.

## Input resolution

Leading and trailing whitespace is removed first.
An empty result resolves to `None` with an empty expression.

Input resolves to `Expression` only when its first meaningful token is a query variable beginning with `$`, `@`, `#`, or `%`.
Whitespace, opening parentheses, and unary `not`/`!` may precede that variable.
Classification is a UI authoring boundary rather than expression validation: punctuation later in plain text does not switch modes, so values such as `P!nk`, `Live (1999)`, and `A+B` remain Quick filters.

Other input resolves to `Quick`.
Quick input splits on whitespace outside single or double quotes, removes the quote delimiters, and ignores empty terms.
Inside quotes it decodes the [shared string escapes](../../reference/query/predicate-language.md#validation-rules), including lowercase `\x` followed by two ASCII hex digits (either case) as Unicode scalar U+00HH.
Backslashes outside quotes and unknown or incomplete escapes inside quotes stay literal.
Inside quotes, `\\` yields one literal backslash, so `"\\x85"` searches for the literal spelling `\x85`, not U+0085.
Every term becomes a parenthesized disjunction over:

```text
$title
$artist
$album
$albumArtist
$genre
$composer
$work
#tag
```

The quick-search policy retains that list as typed runtime `TrackField` values and derives each canonical `$` variable through the field's typed query bridge.
The field list remains UIModel authoring policy rather than a query-language capability flag.

Text fields use substring `~`, whose text semantic is Unicode-caseless; the tag branch uses a serialized tag variable and retains exact tag identity.
Caseless matching is locale-independent Unicode default full case folding: case-only and full-fold variants such as `Straße`/`STRASSE` match, while accent differences remain significant.
The resolver wraps each term's disjunction in one pair of parentheses and joins the groups with `and`.
The [predicate parser limits](../../reference/query/predicate-language.md#complexity-admission) apply to the whole expression; no terms are dropped.
Sixteen short terms fit the structural token limit, but seventeen do not. Longer terms can reach the byte limit sooner.

The resolver serializes each term as an expression string constant and serializes the tag branch through the core query serializer.
The generated expression therefore preserves backslashes and both quote styles without substituting term content.
An unmatched quote is tolerated through end of input.

## Completion

`TrackFilterCompleter` applies the same mode boundary as the resolver.
Expression-mode text delegates unchanged to `QueryExpressionCompleter`.
Quick-mode text completes the non-empty term at the cursor from live title, artist, album, album artist, genre, composer, work, and tag values.
Empty values are not suggested. The vocabulary does not include merely queryable fields such as conductor, ensemble, movement, soloist, or technical properties.
Completion applies the same tolerant decoding to the prefix before the caret, even inside a still-open quote: `"NEL\x85` completes against `NEL` followed by U+0085, not a literal backslash and digits.
Replacement offsets count UTF-8 bytes in the original input, not in the decoded prefix.

Direct matching is ASCII-case-insensitive and has two tiers: prefixes of the complete value, then prefixes beginning after an ASCII non-alphanumeric delimiter.
It performs neither fuzzy correction nor Unicode word segmentation, so `pinnock` may select `Trevor Pinnock`, while `innock` and misspelled `pinnok` do not.
When the interactive runtime provides completion aliases, an ASCII romanized prefix of at least three alphanumeric characters may also select a value derived from Kana or from the explicitly Mandarin Han transform.
Any non-ASCII byte in the typed prefix disables this alias path.
Identical text contributed by several fields, tags, or tracks is one candidate whose frequency is the sum of those live occurrences.
Whole-value, interior-word, and alias-only candidates form three strict tiers; a higher-frequency lower-tier candidate can never displace a higher-tier match.
Within each tier candidates rank by descending frequency and then ascending value, and the requested result limit is applied after tiering.
Distinct source values sharing an alias remain distinct candidates.
An empty term does not open an arbitrary whole-library candidate list.

A selected value is serialized as one quoted string term and replaces only the term containing the cursor, including any unfinished quoted text or suffix after the cursor.
The resolver decodes that serialized term before building its predicate, so spaces, quotes, backslashes, and control escapes round-trip without changing the Quick-filter meaning.
An alias match still serializes the exact admitted source value.
Submitting romanized text without selecting its candidate remains an ordinary Quick term expanded to the existing Unicode-caseless `~` predicates; filtering itself performs no transliteration.
The runtime owns aggregate vocabulary storage and invalidation; the selected field set, expression boundary, ranking use, and insertion policy remain UIModel behavior.

## State model

`TrackFilterViewModel` retains active `ViewId`, raw entry text, resolved expression, and optional filter error.
No focused view disables the control and clears its state.

Submitting raw text checks whether the view last observed by the model has held workspace focus continuously. If not, the model ignores the submission without rendering or writing to either view. Otherwise, with a focused view, it resolves the text immediately and calls synchronous `ViewService::setFilter()` with either an empty expression or the resolved expression.
On success the model reads the installed expression error from `TrackListViewState`; a command failure becomes the displayed error without replacing the preceding runtime resources.
The model renders once for the completed call.
Multiple surfaces may target the same view. They reconcile committed expressions and errors through projection replacement observations, reading the current view state rather than replaying stale notices.
GTK and WinUI record an unsubmitted draft before starting the debounce timer. Leaving and returning to the same view invalidates the old input even before either notification arrives; closing a different view or changing presets does not. The timer submits only a pending draft, never the restored text of a newly focused view.
External commits preserve a pending draft, and Create List stays disabled until submission succeeds. A focus change discards the preceding view's draft.
A surface without a draft adopts an external committed expression as entry text; its own successful submission retains the raw Quick-mode spelling.

The frontend-neutral view exposes:

- raw entry text;
- resolved expression;
- enabled state;
- error presence and tooltip;
- whether Create List is allowed.

Create List is allowed only when the resolved expression is non-empty and the current state has no error.

## Runtime transition

For a changed expression, `ViewService` acquires an ad-hoc source over the existing base list, constructs a new `TrackListProjection` with the existing `TrackPresentationSpec`, and then installs the resources atomically into the view entry.

After installation it updates expression text and its optional expression error, then publishes the projection replacement.
An identical expression is a no-op.
A missing or source-less view returns a typed error without installing partial resources.

The ad-hoc source is weak-cached by `(baseListId, filterExpression)` while leased.
Its detailed membership and expression-error behavior is owned by [track sources](../library/track-source.md).

## Failure and cancellation

Quick-mode resolution itself does not parse or reject the produced text.
Parsing and compilation happen in the runtime source path.

An invalid transient expression or inherited stored source expression remains an accepted view state with an attached contextual `FormatRejected` error and empty membership.
The view service refreshes inherited source errors after each applied library revision and emits a focused error-state change when the code or message changes.
The active filter view model updates its tooltip and action eligibility from that event, so repairing a stored ancestor does not leave stale error UI.
Resource-acquisition failures that prevent construction return a failed `Result` and preserve the preceding installed view resources.

Resolution, source compilation, and view replacement are synchronous on their owning path and have no cancellation point.

## Persistence and versioning

Quick filters do not create independent presentation preferences or library list records.
Workspace/navigation state may retain base list, expression text, and exact presentation snapshot according to its owning persistence contract.

Choosing Create List opens the ordinary List mutation flow using the resolved expression.
Only a successful library mutation turns that text into durable list data.
The saved List retains the ordinary `~` expression and needs no hidden search-policy flag.
Quick input decoding applies only to raw filter text; it does not reinterpret or rewrite saved predicates.

## Frontend observations

GTK binds the shared track-filter completer to its entry, lets Return accept the selected candidate for this host, renders clear and Create List actions, and keeps Create disabled while the current expression is empty or erroneous.
The clear action submits empty text.
The create action emits the resolved expression.

TUI routes the live `/` input and explicit `:filter` arguments through the same completer and resolves applied text through the same UIModel helper before calling `ViewService`.
Its live input debounces edits, accepts a highlighted candidate on Return, and keeps the literal edited text when Escape is used instead; exact timing, keys, and the intentional distinction from Command Palette submission belong to the [TUI interaction specification](../frontend/tui.md).
If that runtime call returns Error, TUI retains its draft, active source and view, rows, sections, and selection, and presents the Error through the shared notification surface.
WinUI projects the shared completion items into its native suggestion list without letting arrow-key navigation rewrite the literal draft.
Restoring a view's committed expression does not start a new edit, even if the native control later reports the displayed text as user input. Restoring the predicate `true` keeps all rows in the base source; submitting `true` as new input searches for that word.
Tab accepts the highlighted candidate and keeps focus in the filter.
Return submits the current text immediately, first applying a chosen suggestion if present. Accepting a field, alias, non-postfix operator, or logical operator instead keeps focus without submission because another expression token is still required.
Escape closes the native suggestion list while retaining the literal draft.
Its adapter maps native UTF-16 caret and replacement positions to the shared UTF-8 byte-range contract, including supplementary characters and mid-text replacement.
Its composed component shows Create List only when the shared state permits it and passes the resolved expression to the ordinary List editor beneath the active saved source.
AppKit binds its search fields to the shared filter and completer; candidate acceptance and editing behavior belong to the [AppKit text completion contract](../frontend/appkit.md#text-completion).
Frontend-specific debounce timing, focus styling, popover rendering, and command syntax remain adapter concerns.

## Implementation map

- [`resolveTrackFilter`](../../../app/include/ao/uimodel/library/track/TrackFilter.h) defines input modes and resolution.
- [`TrackFilterCompleter`](../../../app/include/ao/uimodel/library/track/TrackFilter.h) composes Quick and expression completion.
- [`TrackFilterViewModel`](../../../app/include/ao/uimodel/library/track/TrackFilterView.h) owns frontend-neutral filter state.
- [`ViewService`](../../../app/include/ao/rt/ViewService.h) owns runtime view replacement and observations.
- [`TrackSourceCache`](../../../app/include/ao/rt/source/TrackSourceCache.h) owns ad-hoc source acquisition.
- [`TrackQuickFilter`](../../../app/linux-gtk/track/TrackQuickFilter.h) and [`TrackQuickFilterControl`](../../../app/windows-winui/track/TrackQuickFilterControl.h) are completion adapters; [`QuickFilterCompletionAdapter`](../../../app/windows-winui/include/ao/winui/track/QuickFilterCompletionAdapter.h) owns the WinUI UTF-8/UTF-16 and semantic-row boundary, while [`TrackComponents.cpp`](../../../app/windows-winui/layout/component/track/TrackComponents.cpp) owns the composed create action.
- TUI [`App.cpp`](../../../app/tui/App.cpp) composes command and filter completion callbacks, `EventController` owns live input timing, and `LibraryController` applies TUI filters.

## Test map

- [`TrackFilterResolutionTest.cpp`](../../../test/uimodel/library/track/TrackFilterResolutionTest.cpp) protects classification, exact mixed-quote preservation, tolerant escape decoding, and serialized caseless expansion.
- [`TrackFilterCompleterTest.cpp`](../../../test/uimodel/library/track/TrackFilterCompleterTest.cpp) protects the live field set, ranking, limits, replacement, and the Quick/expression boundary. It checks quoted hex prefixes at the caret and verifies exact track membership after accepting values containing controls or literal escape spellings.
- [`TrackFilterViewModelTest.cpp`](../../../test/uimodel/library/track/TrackFilterViewModelTest.cpp) protects state, end-to-end caseless Quick-filter membership, synchronous failure handling, single-render policy, and rejection of stale timer and explicit submissions before focus notifications arrive.
- [`ViewServiceListFilterTest.cpp`](../../../test/runtime/ViewServiceListFilterTest.cpp) protects runtime replacement, transient expression errors, contextual stored-parent errors with empty projections, and List order membership that is refused until the stored parent is repaired and then ignores the quick filter.
- Source tests under [`test/runtime/source/`](../../../test/runtime/source) protect source membership and dependency propagation.
- GTK Quick Filter tests plus TUI event-controller and library-controller tests protect completion acceptance, debounce/cancellation, error presentation, and frontend adaptation.
- [`QuickFilterCompletionAdapterTest.cpp`](../../../test/winui/track/QuickFilterCompletionAdapterTest.cpp) runs on every host and protects WinUI caret/range conversion plus semantic completion-row projection without naming WinRT types.
- The [WinUI desktop probe](../../../test/winui/probe/WinUiAutomationProbe.cpp) checks that restoring a view after a native edit preserves its committed predicate and that a subsequent edit still filters the rows.

## Related documents

- [Track expression architecture](../query/README.md)
- [Presentation architecture](README.md)
- [Predicate language](../../reference/query/predicate-language.md)
- [Predicate evaluation](../query/predicate-evaluation.md)
- [Track sources](../library/track-source.md)
- [List presentation preference](list-preference.md)
