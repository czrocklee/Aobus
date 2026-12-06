# Format expression language

Format expressions render one display string per track for `aobus track show --format` (plain output) and the TUI `terminalTitleFormat` preference.
They share lexical tokens, [complexity admission](predicate-language.md#complexity-admission), and variable names with the [predicate expression language](predicate-language.md); runtime evaluation belongs to [query evaluation](../../system/query-evaluation.md).

## Grammar

```ebnf
format-expression ::= format-term (("+" | adjacency) format-term)* ;
format-term       ::= "(" format-expression ")" | variable | constant ;

variable          ::= system-variable | custom-variable ;
system-variable   ::= ("$" | "@") system-identifier ;
custom-variable   ::= "%" user-variable-name ;
constant          ::= boolean | unit-number | integer | string ;
```

A format expression accepts only variables, constants, parenthesized grouping, and concatenation via `+` or adjacency:

- **Constants:** Booleans render canonically as `true` or `false`; integers render in decimal; unit constants preserve their original lexeme (`TRUE + 0.5m` renders `true0.5m`, whereas `TRUE0.5m` is invalid).
- **Strings and keywords:** String literals follow the [shared quoted-text and escape rules](predicate-language.md#validation-rules) (including `\xHH` as Unicode scalar `U+00HH`), validate as scalar UTF-8, and retain their decoded bytes verbatim. Reserved bareword keywords (`and`, `or`, `not`, `in`, `true`, `false`) must be quoted as text; `TRUE_9` and `FALSE0` remain literal barewords.

## Variables

### Metadata and property variables

Predicate-language aliases (`$t`, `$a`, `@sr`, etc.) are accepted for all supported fields; `$coverArt` (`$ca`) and all `#tag` variables are rejected because they are not scalar strings.

| Variable(s)                                                                                              | Rendered text                                                                                |
| -------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------- |
| `$title`                                                                                                 | Raw title text                                                                               |
| `$artist`, `$album`, `$albumArtist`, `$composer`, `$work`, `$movement`, `$genre`                         | Resolved dictionary text (empty when absent)                                                 |
| `$conductor`, `$ensemble`, `$soloist`, `$performer`                                                      | All category names joined with `; ` (preserving duplicates and within-kind order; no roles)  |
| `$credit`                                                                                                | All credit names joined with `; ` in canonical `CreditKind` order (`Conductor` to `Remixer`) |
| `$recordingDate`                                                                                         | Stored precision (`YYYY`, `YYYY-MM`, or `YYYY-MM-DD`, never padded) or empty when absent     |
| `$year`, `$trackNumber`, `$trackTotal`, `$discNumber`, `$discTotal`, `$movementNumber`, `$movementTotal` | Decimal value, or empty for `0`                                                              |
| `@duration`                                                                                              | Milliseconds in decimal, or empty for `0`                                                    |
| `@bitrate`                                                                                               | Bits per second in decimal, or empty for `0`                                                 |
| `@sampleRate`                                                                                            | Hertz in decimal, or empty for `0`                                                           |
| `@channels`, `@bitDepth`                                                                                 | Count in decimal, or empty for `0`                                                           |
| `@codec`                                                                                                 | `FLAC`, `ALAC`, `WAV`, `AAC`, `MP3`, or `Opus` (empty for `UNKNOWN`)                         |

Joined credit output is a lossy display projection (participant names may themselves contain `; `) and is distinct from first-name table sorting/grouping. `$recordingDate` is independent of `$year`.

### Custom variables

`%name`, `%"quoted name"`, and `%["quoted name"]` validate and NFC-normalize the key name to match library dictionary identity, then append the stored custom metadata value (or `""` when the key is absent). `%""` and `%[""]` address the empty custom key name; bare `%` is invalid.

## Validation rules

- Unary operators (`not`, `!`), postfix `?`, comparisons, logical operators, lists, ranges, `#tag`, `$coverArt`, and unknown `$`/`@` identifiers are rejected.
- Malformed UTF-8 in a string literal or custom key fails compilation with `FormatRejected`.
- The language provides display concatenation only: it has no functions, fallback operators, zero-padding helpers, or filesystem path-sanitization primitives, and its output is not a safe filesystem path template.

## Compatibility and versioning

Format plans are compiled in memory and never persisted as binary bytecode.
Expression text in CLI scripts and `terminalTitleFormat` in [application config](../persistence/application-config.md) is user-authored; if a saved `terminalTitleFormat` fails to compile, the TUI uses default preferences without overwriting the saved config group. Changes to shared variables, aliases, literals, or escapes must remain coordinated with the [predicate expression language](predicate-language.md).

## Examples

```text
$artist + " - " + $title
$artist " - " $title
$albumArtist + "/" + $year + " - " + $album
$trackNumber + "/" + $trackTotal + " " + $title
$conductor + " / " + $ensemble + " / " + $soloist
@codec + " " + @sampleRate + "Hz " + @bitDepth + "bit"
%catalog + " " + $title
```

Representative rejected expressions:

| Expression            | Reason rejected                             |
| --------------------- | ------------------------------------------- |
| `$artist = Bach`      | Comparisons are predicate-only.             |
| `$year?`              | Postfix `?` is predicate-only.              |
| `not $title`          | Unary operators are unsupported.            |
| `$year in 1990..1999` | Lists, ranges, and `in` are predicate-only. |
| `#favorite`           | Tags are not scalar string fields.          |
| `$coverArt`           | Cover art is not a scalar string field.     |

## Related documents

- [Query evaluation](../../system/query-evaluation.md)
- [Predicate expression language](predicate-language.md)
- [Track-field vocabulary](../library/model/track-field.md)
