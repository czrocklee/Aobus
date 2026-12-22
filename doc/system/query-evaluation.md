# Query evaluation

Core Query (`core/query/include/ao/query/`) parses track expressions over one typed field catalog (`FieldCatalog.h`) into boolean `ExecutionPlan` predicates, scalar `FormatPlan` string formatters, or tolerant cursor-completion contexts.
Exact expression syntax, variable names, aliases, operators, units, and compatibility rules belong to the [predicate language reference](../reference/query/predicate-language.md) and [format language reference](../reference/query/format-language.md); runtime source ordering belongs to [library sources and projections](library/sources-and-projections.md), and interactive quick-filter/completion UI policy belongs to [filtering and completion](presentation/filtering-and-completion.md).

## Shared expression boundary

`//core/query` depends on `//core/library` read views and `//core/utility`, never on runtime, UIModel, or frontends:

```text
expression text -> shared parser + complexity limits
                     |-- compileQuery      -> ExecutionPlan -> PlanBinding   -> bool
                     |-- compileFormat     -> FormatPlan    -> FormatBinding -> std::string
                     `-- analyzeQueryCompletion (tolerant tail scan, no AST required)
```

- **Library-free plans:** Compilation reads no `DictionaryStore` and stores no `MusicLibrary` or dictionary pointer. Plans are in-memory values that own all normalized string literals and symbol text needed for later binding.
- **Orthogonal membership and presentation:** Saved Lists persist raw scalar-valid UTF-8 filter text (not ASTs or bytecode). `ExecutionPlan` determines source membership, saved List rank overlays order, and `TrackPresentationSpec` controls grouping, sorting, and columns; `FormatPlan` formats one scalar string per track (for CLI `track show --format` and TUI `terminalTitleFormat`) and never defines columns, sort keys, or file paths.
- **Compatibility:** Database admission treats saved List filter text as opaque UTF-8, while the database and YAML schema versions own the [predicate language](../reference/query/predicate-language.md) contract. Stored text that fails to parse or compile exposes a runtime source error with empty membership rather than corrupting the database.

## `ExecutionPlan` compilation, batch binding, and predicate evaluation

Predicate evaluation runs in four synchronous, non-cancellable stages:

1. `parse(text)` validates parser complexity bounds and returns an `Expression` AST or `Error::Code::FormatRejected`. (`SmartListSource` treats an empty filter string as constant `true`, and `LibraryCommands` stores empty List filters as the identity predicate.)
2. `compileQuery(ast)` enforces boolean result type (rejecting bare non-tag variables and incompatible text/numeric/boolean operands without implicit string-to-number conversion), validates UTF-8, normalizes user-visible string constants, tag names, and custom-metadata keys to NFC, precomputes NFC Unicode full-case-folded keys for text `~` literals, and returns `Result<ExecutionPlan>` without throwing on user input. Internal filesystem URI literals remain byte-exact.
3. `PlanBinding(plan, dictionary)` resolves the plan's dictionary symbols and tag bloom mask once for a bounded batch under a single committed `DictionaryReadContext` lock (`PlanBinding(plan)` suffices when `requiresDictionary` is false). When evaluating transaction-backed `TrackView`s, callers must open the `ReadTransaction` before constructing `PlanBinding` so dictionary state is never older than the track snapshot; a later batch's binding automatically resolves symbols interned by newer commits without recompiling the plan.
4. `PlanEvaluator::matches(binding, track)` (or `matchesFullPlan`) evaluates one track without mutating track or library state. Neither `PlanEvaluator` nor `PlanBinding` may be shared concurrently across threads; `DictionaryReadContext` holds no mutable state, so concurrent batches may share one.

`PlanBinding` maintains bounded, collision-replacing, batch-local caseless-key caches (indexed by dictionary ID for interned fields and by admitted text for title and custom values). Eviction recomputes keys identically, and no ICU-derived key is ever persisted.

### Field existence, comparison, and typed selectors

- **Existence (`?`):** Title and URI exist when non-empty; dictionary metadata (`$artist`, `$album`, `$albumArtist`, `$genre`, `$composer`, `$work`, `$movement`) when the dictionary ID is valid; numeric scalars, durations, bitrates, sample rates, channels, and bit depths when `> 0`; `$recordingDate` when `year != 0`; credit selectors (`$conductor`, `$ensemble`, `$soloist`, `$performer`, `$credit`) when the selected entry slice is non-empty; `@codec` when not `UNKNOWN`; `@hasCover` / cover existence when primary cover `ResourceId` is valid; `#tag` (or `#tag?`) when the track carries that tag ID; and `%key?` when the custom key is present on the track, even if its stored string is `""`.
- **Missing values and dictionary comparisons:** Unresolved tags never match. An unresolved dictionary equality constant never matches `=` or `in [...]` and matches `!=`. A custom key absent on the evaluated track never matches `=`, `in`, `<`/`<=`/`>`/`>=`, or `~` (and matches `!=`), including field-to-field comparisons, whereas a present key with value `""` compares as an empty string. In field-to-field dictionary comparisons, two missing IDs are equal (`=` is true) and unequal to `""`, while ordering (`<`, `..`) and dictionary substring (`$artist ~ ''`) treat a missing dictionary ID as `""`.
- **String, numeric, and unit operators:** `=`, `!=`, `<`, `<=`, `>`, `>=`, `in [a, b]`, and closed ranges `in lower..upper` are case-sensitive on NFC text (resolving dictionary IDs to text for ordering and ranges). Public `~` requires a direct text or credit field on the left and a string literal on the right, matching by locale-independent Unicode default full case folding normalized to NFC (internal evaluator URI `~` is byte-exact). With `@codec` directly on the left, codec names and raw integer IDs compile to codec values. Unit literals scale in left-field context to milliseconds, bits per second, or hertz; non-integer scaled values fail compilation with `FormatRejected`. Nested predicates yield booleans (`false < true`) without leaking inner operand symbols or conversion context.
- **Typed `RecordingDate` and Credit fields:** Neither field allows field-to-field comparison, reversed operand order, or implicit scalar conversion. `RecordingDate` accepts canonical partial-date strings or integer years, comparing at each literal's or range bound's precision while keeping unknown stored month/day as `0`; absent dates match only `!=`. Credit selectors test individual entries in the selected kind (`$credit` tests all kinds), ignoring roles: `=` and `in` test case-sensitive name-ID membership (`!=` complements the whole selection, matching empty selections), while `~` tests individual names via the batch caseless-key cache (empty selections never match even `''`, and ordering/ranges are rejected).

## Cold-data requirements (`AccessProfile`)

Compilation classifies every `ExecutionPlan` (`accessProfile(plan)`) and `FormatPlan` (`plan.accessProfile`) as `NoTrackData`, `HotOnly`, `ColdOnly`, or `HotAndCold` (`combineAccessProfiles()` forms unions across plans). Constant predicates and literal-only format plans report `NoTrackData`; `RecordingDate`, custom metadata, and credit fields require cold track data (credit existence is dictionary-free, whereas credit name matching and formatting also set `requiresDictionary`).

Supplying every `TrackView` storage tier named by the plan's `AccessProfile` is a strict caller precondition of `PlanEvaluator::matches()`, `matchesFullPlan()`, and `FormatEvaluator::evaluate()`, enforced before constant-plan shortcuts or output clearing. Callers such as `SmartListEvaluator` map `NoTrackData` and `HotOnly` to `TrackStore` hot reads (confirming row existence), `ColdOnly` to cold reads, and `HotAndCold` to paired reads.

## `FormatPlan` compilation and scalar evaluation

`compileFormatText(text)` (which enforces parser complexity limits) and `compileFormat(ast)` flatten grouping and `+` concatenation into ordered `AppendLiteral` and `AppendField` instructions with deduplicated plan-owned UTF-8 literals (kept byte-exact) and NFC custom-key symbols, returning `FormatRejected` on predicate operators, unknown fields, tags, or cover lists.

`FormatBinding(plan, dictionary)` resolves custom-key symbols once per batch (`FormatBinding(plan)` when `requiresDictionary` is false; open any `ReadTransaction` before constructing the binding). `FormatEvaluator::evaluate(binding, track, output)` synchronously clears `output` and appends instructions left-to-right with no implicit separators:

- Missing dictionary fields, unresolved or absent custom keys, `0` numeric sentinels, absent recording dates, `UNKNOWN` codecs, and empty credit selections append nothing while leaving adjacent literal text intact (`"[" + $albumArtist + "]"` yields `"[]"` when absent).
- Present recording dates append canonical `YYYY`, `YYYY-MM`, or `YYYY-MM-DD` at stored precision.
- Credit selectors (`$conductor`, `$ensemble`, `$soloist`, `$performer`, `$credit`) join all selected names with `"; "` in canonical kind and within-kind order, preserving duplicates and omitting roles. Because names themselves may contain `"; "`, this output is a lossy display string and never an editable or predicate representation.
- CLI `track show --format` prints one formatted line per readable track in plain mode (treating `--format ""` as an omitted option, `"\"\""` as an empty-line expression, and any non-empty expression in JSON/YAML mode as an error). TUI evaluates `terminalTitleFormat` via `LibrarySnapshot::formatTrack()` (empty disables custom title) and applies single-line control sanitization, 512-column capping, and escape emission in the frontend.

## Tolerant cursor-context completion

`analyzeQueryCompletion(text, cursor)` ([`<ao/query/Completion.h>`](../../core/query/include/ao/query/Completion.h)) analyzes incomplete predicate text at UTF-8 byte offset `cursor` without requiring a complete AST or touching `MusicLibrary`. It shares complete-token lexical rules with the parser, scans only incomplete trailing tokens tolerantly, blocks inside string literals or triggers glued to preceding identifiers, and returns `std::nullopt` or one `QueryCompletionAnalysis` variant carrying a half-open UTF-8 byte replacement range `[replaceBegin, replaceEnd)`:

| Context                          | Trigger & eligibility                                                                     | Suggestions & insertion                                                                                                                                                                                                                                                                   |
| -------------------------------- | ----------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `QueryVariableCompletion`        | `$`, `@`, `#`, or `%` prefix                                                              | `$` / `@`: static `FieldCatalog` (exact aliases precede ASCII-insensitive canonical prefixes, deduplicated, always inserting canonical variable syntax). `#` / `%`: active library tag and custom-key vocabularies, serialized with quoting when required.                                |
| `QueryOperatorCompletion`        | After a complete LHS variable                                                             | Text/dictionary/custom/credit: `=`, `!=`, `~`, `in`, `?`. Numeric/duration/date: adds `<`, `<=`, `>`, `>=`. Tag: `?`. Other scalars: `=`, `!=`, `in`, `?`. Binary operators insert space-padded tokens; `?` appends postfix without spaces.                                               |
| `QueryLogicalOperatorCompletion` | Entire prefix before cursor parses with predicate shape (without semantic compilation)    | `and`, `or`, `&&`, `                                                                                                                                                                                                                                                                      |     | `by ASCII-insensitive prefix (negation`!` is not offered here). |
| `QueryValueCompletion`           | After a complete binary operator (including `~`) or inside subsequent `in [...]` elements | Live library values for the LHS field (`$credit` uses all credit names; `$performer` uses Performer names; category selectors such as `$conductor` use all names in that category), serialized as quoted string literals. Custom values and numeric/unit/codec templates are unpopulated. |

`QueryExpressionCompleter` (`app/runtime/src/completion/`) combines core analysis with `CompletionService`'s owner-thread-confined live vocabulary snapshot (invalidated on track commits or library reset; see [filtering and completion](presentation/filtering-and-completion.md)). Live vocabulary candidates rank whole-value prefixes before interior ASCII-delimited word prefixes before transient romanized alias prefixes, deduplicating each value into its highest tier and always displaying and inserting the admitted source text rather than the romanized alias.

## Related documents

- [System overview](overview.md)
- [Predicate language](../reference/query/predicate-language.md)
- [Format language](../reference/query/format-language.md)
- [Track field catalog](../reference/library/model/track-field.md)
- [Library sources and projections](library/sources-and-projections.md)
- [Filtering and completion](presentation/filtering-and-completion.md)
- [Track browsing](presentation/track-browsing.md)
