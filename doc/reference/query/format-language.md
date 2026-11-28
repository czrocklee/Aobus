---
id: query.format-language
---

# Format expression language

## Scope and version

This reference defines the current string-producing subset accepted by `ao::query::compileFormat()`.
It shares lexical parsing and field names with the [predicate language](predicate-language.md) but has a distinct result type and validation surface.
Evaluation behavior belongs to the [format evaluation specification](../../system/query/format-evaluation.md).

The current product consumers are plain `aobus track show --format` output and the TUI terminal-title setting.
Format expressions are not track-list presentation specs, column definitions, or filesystem path templates.

## Code boundary

The language belongs to the **core libraries** layer in the [system architecture](../../system/overview.md) and is refined by the [track expression architecture](../../system/query/README.md).
Its public API is `include/ao/query/FormatExpression.h`, its implementation is `lib/query/FormatExpression.cpp`, and the CLI adapter and TUI terminal title consume it. The TUI evaluates one playing track through `rt::LibrarySnapshot::formatTrack()`, keeping storage access in the runtime.

## Surface

### Grammar

```ebnf
format-expression   ::= format-term (("+" | adjacency) format-term)* ;
format-term         ::= "(" format-expression ")" | variable | constant ;

variable            ::= system-variable | custom-variable ;
system-variable     ::= ("$" | "@") system-identifier ;
custom-variable     ::= "%" user-variable-name ;
constant            ::= boolean | unit-number | integer | string ;
```

The shared parser applies [complexity admission](predicate-language.md#complexity-admission)
before accepting its expression superset.
`compileFormat()` then accepts only variables, constants, grouping, `+`, and adjacency concatenation.

Constants use predicate-language tokenization.
Booleans format canonically as `true` or `false`; integers format in decimal; unit constants preserve their original lexeme.
String constants are validated as scalar UTF-8 and retained byte-exactly during compilation.
Keyword strings such as `and` or `in` must be quoted. Bare `TRUE_9` and `FALSE0` are text and retain their spelling.
To concatenate a Boolean and a number with a unit, separate the terms: `TRUE + 0.5m` renders as `true0.5m`; `TRUE0.5m` is not a valid expression.

### Supported metadata variables

| Variable          | Output source                                                                          |
| ----------------- | -------------------------------------------------------------------------------------- |
| `$title`          | Raw title text                                                                         |
| `$artist`         | Resolved dictionary text                                                               |
| `$album`          | Resolved dictionary text                                                               |
| `$albumArtist`    | Resolved dictionary text                                                               |
| `$composer`       | Resolved dictionary text                                                               |
| `$conductor`      | All Conductor names joined with `; `                                                   |
| `$ensemble`       | All Ensemble names joined with `; `                                                    |
| `$work`           | Resolved dictionary text                                                               |
| `$movement`       | Resolved dictionary text                                                               |
| `$soloist`        | All Soloist names joined with `; `                                                     |
| `$performer`      | All Performer names joined with `; `                                                   |
| `$credit`         | All credit names joined with `; `, in canonical kind order                             |
| `$genre`          | Resolved dictionary text                                                               |
| `$recordingDate`  | Canonical `YYYY`, `YYYY-MM`, or `YYYY-MM-DD` at stored precision, or empty when absent |
| `$year`           | Decimal value or empty for zero                                                        |
| `$trackNumber`    | Decimal value or empty for zero                                                        |
| `$trackTotal`     | Decimal value or empty for zero                                                        |
| `$discNumber`     | Decimal value or empty for zero                                                        |
| `$discTotal`      | Decimal value or empty for zero                                                        |
| `$movementNumber` | Decimal value or empty for zero                                                        |
| `$movementTotal`  | Decimal value or empty for zero                                                        |

The aliases from the predicate language are accepted for the same fields.
`$coverArt` is rejected because it is not a scalar string field.

Credit fields preserve duplicate names and within-kind order; an empty selection renders empty text.
Roles are not included. Joined output is a lossy display projection, not an editable value or serialization:
a name may itself contain `; `. These plans require both cold-record and dictionary access, independently
of the first-name projections used by table sorting and grouping.

`$recordingDate` renders only the precision that was stored and never pads or infers a missing month or day.
It is independent of `$year` and reads only the cold record, without dictionary access.

### Supported property variables

| Variable      | Output source                           |
| ------------- | --------------------------------------- |
| `@duration`   | Millisecond count or empty for zero     |
| `@bitrate`    | Bits-per-second count or empty for zero |
| `@sampleRate` | Hertz count or empty for zero           |
| `@channels`   | Channel count or empty for zero         |
| `@bitDepth`   | Bit count or empty for zero             |
| `@codec`      | Codec name or empty for `UNKNOWN`       |

Property aliases from the predicate language are accepted.

### Custom variables

`%name`, `%"quoted name"`, and `%["quoted name"]` resolve a custom metadata key and append its stored value.
The key is validated and normalized to NFC before plan binding, matching physical library dictionary identity.
An absent key appends an empty string.

Tag variables are rejected because tag membership is not one scalar field value.

## Validation rules

- Only `+` and adjacency are accepted binary operations.
- Unary operations, comparisons, logical operations, postfix existence, lists, and ranges are rejected.
- `$coverArt` and every `#tag` variable are rejected as non-scalar fields.
- Unknown system fields are rejected through the shared query field catalog.
- Compilation is dictionary-independent; custom names are stored as plan-owned symbols.
- Malformed UTF-8 in a string literal or custom key is rejected; string literals retain their source bytes while custom keys are normalized to NFC for dictionary identity.
- Dictionary-backed and custom fields require an explicit dictionary context/binding at evaluation time.
- Literal-only plans require neither a dictionary context nor track data.
- The language has no functions, fallback operator, padding helper, path joiner, or path sanitization primitive.

## Compatibility and versioning

Format plans are runtime-only and are not persisted.
Expression text in CLI scripts and the TUI’s `terminalTitleFormat` setting is a user-facing compatibility surface.
If a saved title expression is invalid, the TUI starts with [default preferences](../persistence/application-config.md#global-tui-preferences) without rewriting the saved group.
Changes to shared variable names, aliases, literals, or quoting rules must remain coordinated with the predicate language.

Adding path-oriented helpers does not by itself make evaluator output safe as a filesystem path; any future file-organization feature requires its own collision, validation, and platform-path contract.

## Examples

```text
$artist + " - " + $title
$albumArtist + "/" + $year + " - " + $album
$trackNumber + "/" + $trackTotal + " " + $title
$conductor + " / " + $ensemble + " / " + $soloist
@codec + " " + @sampleRate + "Hz " + @bitDepth + "bit"
%catalog + " " + $title
$artist " - " $title
```

Representative invalid forms are:

| Expression            | Rejection                                     |
| --------------------- | --------------------------------------------- |
| `$artist = Bach`      | Comparisons are predicate-only.               |
| `$year?`              | Existence is predicate-only.                  |
| `not $title`          | Unary operators are unsupported.              |
| `$year in 1990..1999` | Lists, ranges, and `in` are predicate-only.   |
| `#favorite`           | A tag is not a scalar string field.           |
| `$coverArt`           | Cover selection is not a scalar string field. |

## Implementation authority

- [`Parser.cpp`](../../../lib/query/Parser.cpp) owns the shared lexical and AST grammar.
- [`FormatExpression.cpp`](../../../lib/query/FormatExpression.cpp) owns subset validation and text-field compilation, including joined credit-name projections.
- [`FieldCatalog.cpp`](../../../lib/query/FieldCatalog.cpp) owns canonical variables and aliases.

## Test authority

- [`FormatExpressionTest.cpp`](../../../test/query/FormatExpressionTest.cpp) locks supported fields, concatenation, literals, missing values, pure compilation, explicit binding, access profiles, and rejected forms.
- [`TrackCommandTest.cpp`](../../../test/cli/TrackCommandTest.cpp) covers the `track show --format` workflow.
- [`TerminalTitleTest.cpp`](../../../test/tui/TerminalTitleTest.cpp) locks TUI preference compilation and terminal-title evaluation through the same language.
- [`RecordingDatePredicateTest.cpp`](../../../test/query/RecordingDatePredicateTest.cpp) locks `$recordingDate` formatting at each stored precision, empty output for absence, and its dictionary-free cold access.

## Related documents

- [Track expression architecture](../../system/query/README.md)
- [Format evaluation](../../system/query/format-evaluation.md)
- [Predicate language](predicate-language.md)
- [Track field catalog](../library/model/track-field.md)
