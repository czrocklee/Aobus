---
id: query.format-evaluation
---

# Format expression evaluation

## Scope

Core compiles a format expression into a reusable `FormatPlan` and evaluates it against a `library::TrackView` to produce one string.
The exact grammar and supported fields belong to the [format language reference](../../reference/query/format-language.md).

This contract does not define `TrackPresentationSpec`, projected rows, UI columns, export paths, filename safety, or collision handling.

## Terminology

- **Format plan** is an ordered runtime-only sequence of append-literal and append-field instructions.
- **Format binding** resolves one plan's owned dictionary symbols for one bounded evaluation batch.
- **Scalar field** is a field with one string, numeric, codec, or custom value per track.
- **Member field** selects names from one credit kind or from all Credits.
- **Missing value** is a supported field whose scalar is absent, numeric sentinel is zero, or selected credit list is empty.

## Invariants

- A successful plan produces a string, never a predicate or presentation spec.
- Evaluation appends instructions from left to right without implicit separators.
- Constants append their canonical or literal text.
- String literals are scalar-valid UTF-8 and byte-preserved; custom-key symbols are NFC in a successful plan.
- Missing supported fields append an empty string.
- A plan owns custom-key symbol text and captures no dictionary or library pointer.
- Dictionary fields and custom keys are resolved through an explicit bounded dictionary context/binding.
- A plan reports the union of hot and cold track data it requires.
- Evaluation does not mutate track, dictionary, library, runtime, or frontend state.

## Compilation

Use `compileFormatText(text)` for source text or `compileFormat(ast)` for an already parsed expression.
The text entry point enforces the shared parser’s [complexity limits](../../reference/query/predicate-language.md#complexity-admission) before building the AST.
Both return `Result<FormatPlan>` without accessing a dictionary.
Compilation flattens grouping and concatenation into ordered append instructions and deduplicates repeated literal storage without changing output order.

String literals are validated and retained byte-exactly; custom key names are normalized to NFC. Both are retained as deduplicated plan-owned values.
Dictionary-backed fields mark the plan as requiring a dictionary context for evaluation.

The plan access profile is:

- `NoTrackData` when every instruction is literal;
- `HotOnly` when every field comes from hot track data;
- `ColdOnly` when every field comes from cold track data;
- `HotAndCold` when both tiers are needed.

## Evaluation

For a dictionary-using plan, `FormatBinding(plan, context)` resolves all custom-key symbols under one committed dictionary lock and retains the context for id-to-text reads.
Callers normally create one binding per output batch and reuse it for the tracks in that batch.
A later binding can resolve a custom key introduced by a newer committed dictionary generation without recompiling the plan.
When the batch evaluates transaction-backed track views, the caller opens the read transaction before creating the binding so the binding cannot be older than the evaluated storage snapshot.

Supplying every tier required by the plan is a caller precondition of `FormatEvaluator::evaluate(binding, track, output)`.
The evaluator enforces that contract before clearing caller-owned output or appending any instruction.

Otherwise, it appends each instruction:

- literal instructions append the indexed literal when the index is valid;
- scalar dictionary fields append resolved text or empty text when unresolved;
- credit member fields (`$conductor`, `$ensemble`, `$soloist`, `$performer`, `$credit`) append every selected name joined by `; `, retaining duplicates and canonical kind/within-kind order; roles are not rendered;
- title and custom fields append their stored text, while an unresolved or absent custom key appends empty text;
- numeric fields append decimal text or empty text for zero;
- recording date appends canonical `YYYY`, `YYYY-MM`, or `YYYY-MM-DD` text at its stored precision, or empty text when absent; it reads only the cold record;
- codec appends its canonical name or empty text for `UNKNOWN`.

A missing value contributes no characters, but adjacent literal separators remain.
For example, an absent album artist in `"[" + $albumArtist + "]"` produces `[]`.

Credit joining is an explicit lossy display operation, not serialization, identity, editable input, or predicate comparison; a name may itself contain `; `.
An empty selected list contributes empty text. Category format output is not the read-only first-name raw field or compact table preview.
Every credit member instruction declares cold-record and dictionary dependencies; combining it with a hot field yields `HotAndCold`.

## Failure and cancellation

Invalid subset shapes, unknown fields, and unsupported fields (such as tags or cover lists) return `Error::Code::FormatRejected` from the public compile boundary.
Malformed UTF-8 or text beyond the Unicode operation limit also returns `FormatRejected` without a partial plan.
Private compiler recursion may use an internal exception, but no exception escapes for user input.

Plans with no dictionary access may use `FormatBinding(plan)` without a dictionary context.
A plan whose `requiresDictionary` flag is true requires `FormatBinding(plan, dictionary)` with an explicit `DictionaryReadContext`.
Evaluation uses the binding and caller-owned output storage in both cases.

Evaluation is synchronous and non-throwing for ordinary missing track values.
It has no cancellation point.
Malformed internal instruction indices are ignored defensively rather than exposing user input as memory access.
Evaluation has no insufficient-data result: a missing required hot/cold tier is a caller contract failure, while an ordinary missing value inside a present tier still contributes empty text.

## Persistence and versioning

`FormatPlan`, instructions, opcodes, literal indexes, and field ids are in-memory implementation details.
The CLI accepts expression text for one invocation and does not persist the plan.
The TUI persists `terminalTitleFormat` expression text in its preferences, recompiles it when preferences are validated or applied, and treats an empty expression as disabling the custom title.

Scripts and TUI preferences may therefore retain expression text. Changes to accepted syntax or output semantics remain user-facing compatibility changes and require reference plus consumer-test updates.

## Frontend observations

For plain output, `track show` with a nonempty `--format` expression prints each readable selected track's formatted result followed by a newline.
JSON and YAML reject a nonempty expression. An empty option value is treated as omitted; `""` is a nonempty expression that renders an empty line in plain output.

The TUI evaluates the playing track through `LibrarySnapshot::formatTrack()` and refreshes the title after library changes.
Terminal-title code separately validates the result, replaces single-line control sequences with spaces, limits it to 512 display columns, composes optional Soul animation text, and owns terminal escape output; those steps are not format-language semantics.

Interactive GTK and TUI track-list organization uses the separate [track-list presentation](../presentation/track-presentation.md) contract.

## Implementation map

- [`FormatPlan.h`](../../../include/ao/query/FormatPlan.h) exposes text compilation and the reusable plan.
- [`FormatExpression.h`](../../../include/ao/query/FormatExpression.h) declares AST-based compilation, binding, and evaluation.
- [`FormatExpression.cpp`](../../../lib/query/FormatExpression.cpp) owns compilation and evaluation.
- [`TrackCommand.cpp`](../../../app/cli/TrackCommand.cpp) owns the CLI adaptation.
- [`TerminalTitleFormat.cpp`](../../../app/tui/TerminalTitleFormat.cpp) and [`TerminalTitle.cpp`](../../../app/tui/TerminalTitle.cpp) own TUI preference compilation, runtime evaluation, title sanitization, and terminal publication.

## Test map

- [`FormatExpressionTest.cpp`](../../../test/query/FormatExpressionTest.cpp) proves compilation, output, missing values, access profiles, failures, and field coverage.
- [`TrackCommandTest.cpp`](../../../test/cli/TrackCommandTest.cpp) checks plain formatted output, an empty `--format` value behaving like omission in JSON, and the quoted empty string expression producing a blank line in plain output but being rejected in JSON and YAML.
- [`TerminalTitleTest.cpp`](../../../test/tui/TerminalTitleTest.cpp) proves shared-language compilation, runtime formatting, library-change refresh, sanitization, and terminal-title lifetime behavior.

## Related documents

- [Track expression architecture](README.md)
- [Format language](../../reference/query/format-language.md)
- [Predicate evaluation](predicate-evaluation.md)
- [Track-list presentation](../presentation/track-presentation.md)
