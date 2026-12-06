# Predicate expression language

This page defines the shared query grammar accepted by `ao::query::parse()` and the Boolean predicate subset compiled by `ao::query::compileQuery()`.
Saved List filters persist expression text without a standalone language version: the containing format version names the dialect, core storage preserves filter bytes opaquely on open, and runtime truth semantics belong to [query evaluation](../../system/query-evaluation.md).

## Grammar and admission

### Complexity admission

Before constructing the AST, the shared parser (used by both predicate and format expressions) enforces three structural limits:

- At most **65,536** input bytes.
- At most **512** structural tokens (ASCII whitespace is exempt; a flat scalar list `[a, b, ...]` counts as one structural token bounded by the byte cap; quoted strings and quoted variable names do not contribute internal punctuation).
- At most **64** nested parenthesized groups.

Exceeding any budget fails with `FormatRejected` (`matchesExpressionSyntax()` returns `false`) before AST allocation, normalization, compilation, or serialization; ASTs constructed directly in C++ are unconstrained. Nested or unclosed lists, and lists containing operators or parenthesized groups, fail admission as malformed lists rather than complexity violations. Oversized stored List filters remain intact on open and report a normal filter error during source materialization.

### Grammar

```ebnf
expression          ::= or-expression ;

or-expression       ::= and-expression (("or" | "||") and-expression)* ;
and-expression      ::= relational-expression (("and" | "&&") relational-expression)* ;
relational-expression
                    ::= add-expression (("=" | "!=" | "<=" | ">=" | "~" | "<" | ">" | "in")
                        add-expression)? ;
add-expression      ::= unary-expression ("+" unary-expression)* ;
unary-expression    ::= ("not" | "!") unary-expression | postfix-expression ;
postfix-expression  ::= adjacent-expression "?"* ;
adjacent-expression ::= primary+ ;
primary             ::= "(" expression ")" | variable | list | range | constant ;

variable            ::= system-variable | user-variable ;
system-variable     ::= ("$" | "@") system-identifier ;
user-variable       ::= ("#" | "%") user-variable-name ;

system-identifier   ::= (ASCII letter | "_") (ASCII letter | ASCII digit | "_")* ;

user-variable-name  ::= bare-user-variable-name
                      | quoted-user-variable-name
                      | "[" quoted-user-variable-name "]" ;
bare-user-variable-name
                    ::= (ASCII letter | ASCII digit | "_")+ ;
quoted-user-variable-name
                    ::= '"' double-quoted-char* '"' ;

constant            ::= boolean | unit-number | integer | string ;
list                ::= "[" constant ("," constant)* "]" ;
range               ::= constant ".." constant ;
boolean             ::= "true" | "false" (any ASCII casing) ;
integer             ::= "-"? ASCII digit+ ;
unit-number         ::= "-"? ASCII digit+ ("." ASCII digit+)? ASCII letter+
                        (ASCII digit+ ASCII letter+)* ;
string              ::= bare-string | "'" single-quoted-char* "'" | '"' double-quoted-char* '"' ;
bare-string         ::= (ASCII letter | ASCII digit | "_")+
                        except "and", "or", "not", "in", "true", "false" (any ASCII casing) ;
single-quoted-char  ::= any non-control Unicode scalar except "'" and "\\"
                      | '\\"' | '\\\\' | "\\'" | '\\n' | '\\t' | '\\r' | hex-escape ;
double-quoted-char  ::= any non-control Unicode scalar except '"' and "\\"
                      | '\\"' | '\\\\' | "\\'" | '\\n' | '\\t' | '\\r' | hex-escape ;
hex-escape          ::= "\\x" hex-digit hex-digit ;
hex-digit           ::= ASCII digit | "a".."f" | "A".."F" ;
```

ASCII whitespace separates tokens. Keyword operators (`and`, `or`, `not`, `in`) and Boolean literals (`true`, `false`) are ASCII case-insensitive and require a full bare-identifier boundary: `TRUE_9`, `FALSE0`, and `and_x` parse as bareword strings, while standalone `and`, `or`, `not`, `in`, `true`, and `false` must be quoted (`$title = "TRUE"`) to match as text.

### Operator precedence

From tightest (`1`) to loosest (`7`):

| Precedence | Operators                                  | Surface role                                                                                 |
| ---------: | ------------------------------------------ | -------------------------------------------------------------------------------------------- |
|          1 | Adjacency                                  | Shared-parser concatenation of adjacent primary terms; rejected by predicate compilation     |
|          2 | `?`                                        | Postfix variable existence (`$a $b?` parses as `($a + $b)?` and fails predicate compilation) |
|          3 | `not`, `!`                                 | Unary Boolean negation                                                                       |
|          4 | `+`                                        | Shared-parser string concatenation; rejected by predicate compilation                        |
|          5 | `=`, `!=`, `<`, `<=`, `>`, `>=`, `~`, `in` | Comparison and membership                                                                    |
|          6 | `and`, `&&`                                | Conjunction                                                                                  |
|          7 | `or`, `\|\|`                               | Disjunction                                                                                  |

## Variables and literals

### Variable domains

| Prefix | Domain             | Name syntax              | Example                    |
| ------ | ------------------ | ------------------------ | -------------------------- |
| `$`    | Curated metadata   | System identifier        | `$albumArtist`             |
| `@`    | Technical property | System identifier        | `@sampleRate`              |
| `#`    | Tag membership     | Bare or quoted user name | `#favorite`, `#"90s Rock"` |
| `%`    | Custom metadata    | Bare or quoted user name | `%isrc`, `%"Replay Gain"`  |

System identifiers cannot start with a digit. Tag and custom names may start with a digit and accept bare names, compact quotes (`#"name"`, `%"name"`), and bracketed quotes (`#["name"]`, `%["name"]`). `#""`, `%""`, `#[""]`, and `%[""]` name actual empty dictionary keys (never wildcards or omitted filters); bare `#` and `%` are invalid. Neither `$uri` nor `@uri` is a public query variable.

### Metadata variables

| Canonical variable | Alias | Canonical variable | Alias |
| ------------------ | ----- | ------------------ | ----- |
| `$title`           | `$t`  | `$performer`       | None  |
| `$artist`          | `$a`  | `$credit`          | None  |
| `$album`           | `$al` | `$genre`           | `$g`  |
| `$albumArtist`     | `$aa` | `$year`            | `$y`  |
| `$composer`        | `$c`  | `$trackNumber`     | `$tn` |
| `$conductor`       | None  | `$trackTotal`      | `$tt` |
| `$ensemble`        | None  | `$discNumber`      | `$dn` |
| `$work`            | `$w`  | `$discTotal`       | `$td` |
| `$movement`        | `$m`  | `$movementNumber`  | `$mn` |
| `$soloist`         | None  | `$movementTotal`   | `$mt` |
| `$recordingDate`   | None  | `$coverArt`        | `$ca` |

Scalar text fields hold one stored string even when it names multiple people: `=` compares the entire value (`$artist = "Glenn Gould"` does not match `Glenn Gould; Yo-Yo Ma`), while `~` tests substring containment. Only [credit member predicates](#credit-member-predicates) test individual participant names.

### Property variables and unit literals

| Canonical variable | Alias | Supported units (left-hand context)                   |
| ------------------ | ----- | ----------------------------------------------------- |
| `@duration`        | `@l`  | `ms`, `s`, `m`, `h` (concatenated segments allowed)   |
| `@bitrate`         | `@br` | `k` (1,000), `m` (1,000,000)                          |
| `@sampleRate`      | `@sr` | `k` (1,000), `m` (1,000,000)                          |
| `@channels`        | None  | None                                                  |
| `@bitDepth`        | `@bd` | None                                                  |
| `@codec`           | None  | Codec constants when `@codec` is directly on the left |

- **`@codec`:** With `@codec` directly on the left, `UNKNOWN`, `FLAC`, `ALAC`, `WAV`, `AAC`, `MP3`, and `Opus` match ASCII case-insensitively alongside raw integer codec values (including mixed lists; Booleans are not integers). `@codec?` treats `0` (`UNKNOWN`) as absent, whereas `@codec = UNKNOWN` matches `0`. Reversed comparisons (`FLAC = @codec`) are rejected.
- **Unit literals:** Unit suffixes are ASCII case-insensitive and require `@duration`, `@bitrate`, or `@sampleRate` directly on the left (`@duration > 3m`, not `3m < @duration`). Compound segments (`2m30s`) are valid only for `@duration`. Fractional values must scale to an exact integer (`44.1k` is valid for `@sampleRate`; `1.5ms` is rejected for `@duration`).

### Substring operator (`~`)

`~` tests locale-independent Unicode-caseless substring containment using Unicode default full case folding (`Straße` matches `STRASSE`; accents remain distinct). Its left operand must be a direct scalar text or credit member variable, and its right operand must be a direct string constant. Because an absent scalar text field folds to empty text and matches `""`, use `$artist?` rather than `$artist ~ ""` to test presence; see [query evaluation](../../system/query-evaluation.md).

### Recording-date predicates

`$recordingDate` is a typed partial proleptic Gregorian date independent of `$year` (never inferred from release year or `TDRC`). Operands must be canonical quoted `"YYYY"`, `"YYYY-MM"`, or `"YYYY-MM-DD"` (`0001..9999`, no surrounding whitespace) or an integer year `1..9999` (`$recordingDate = 1981` equals `$recordingDate = "1981"`). Unquoted hyphenated dates, zero, Booleans, unit literals, empty strings, timestamps, and field operands are rejected.

Present stored dates compare against `=`, `!=`, `<`, `<=`, `>`, and `>=` only at the literal's precision; components absent on the stored date remain zero rather than adopting the literal's month or day:

| Stored date  | Predicate        | Result                         |
| ------------ | ---------------- | ------------------------------ |
| `1981-05-12` | `= "1981"`       | True                           |
| `1981-05-12` | `> "1981"`       | False                          |
| `1981-05-12` | `<= "1981"`      | True                           |
| `1981-05-12` | `= "1981-05"`    | True                           |
| `1981`       | `= "1981-05"`    | False                          |
| `1981`       | `< "1981-05"`    | True (zero-component ordering) |
| `1981-05-12` | `> "1981-05-11"` | True                           |

`in [a, b]` evaluates equality at each element's precision. `in lower..upper` evaluates `>= lower and <= upper` at each bound's precision (`$recordingDate in 1950..1959` includes `1959-11-02`, while stored `1950` fails `>= "1950-01-01"`).

`$recordingDate?` tests presence. An absent date fails `=`, `<`, `<=`, `>`, `>=`, and `in`, and satisfies `!=` (the complement of `=`); write `$recordingDate? and $recordingDate != 1981` to exclude absent dates. Substring `~` and reversed comparisons (`1981 = $recordingDate`) are rejected. Outside queries, date equality requires identical precision and components (`1981` ≠ `1981-05-12`).

### Credit member predicates

`$conductor`, `$ensemble`, `$soloist`, and `$performer` select their respective credit categories; `$credit` selects all twelve credit kinds (`$performer` does not include other categories, and `$musician` does not exist). Selectors test participant names only, never roles:

| Form                    | Meaning                                                                             |
| ----------------------- | ----------------------------------------------------------------------------------- |
| `$credit?`              | At least one entry exists in the selected scope.                                    |
| `$credit = "X"`         | Any selected name equals `X` by case-sensitive NFC dictionary identity.             |
| `$credit != "X"`        | No selected name equals `X` (true when the selection is empty).                     |
| `$credit ~ "X"`         | Any individual selected name contains `X` under Unicode-caseless substring folding. |
| `$credit in ["X", "Y"]` | Any selected name equals one of the listed strings.                                 |

Literals are NFC-normalized without trimming (`" Gould"` ≠ `"Gould"`) and bind read-only against the batch dictionary context (unresolved names match nothing). Empty selections fail `=`, `~` (including `""`), and `in`, and satisfy `!=`; combine existence to exclude empty selections (`$performer? and $performer != "Gould"`). Only direct string literals and string lists with the selector directly on the left are accepted; bare selectors, ordered comparisons, ranges, coercions, reversed comparisons, and field-to-field comparisons are rejected.

### Credit display projections

In [format expressions](format-language.md), credit selectors join all selected names with `; ` in canonical `CreditKind` order (`Conductor`, `Ensemble`, `Soloist`, `Performer`, `Lyricist`, `Arranger`, `Writer`, `Producer`, `Engineer`, `Mixer`, `DJ-mixer`, `Remixer`), preserving duplicates and stored within-kind order, omitting roles, and rendering `""` when empty. Table sorting/grouping and compact rows instead project the category's first name (plus an additional-entry count in compact rows), so a track matching a second conductor in a predicate remains grouped under its first conductor.

## Validation rules

- Postfix `?` is executable only on a single direct variable (`$year?`, `#tag?`, `%key?`).
- Bare `#tag` is a membership predicate (equivalent to `#tag?`); every non-tag variable requires `?`, `in`, or a comparison operator.
- Predicate compilation rejects `+` and adjacency concatenation.
- Lists (`[c1, ...]`) must be non-empty and ranges (`c1..c2`) require both bounds; both are valid only as the right operand of `in`.
- Operands of `=`, `!=`, `<`, `<=`, `>`, `>=`, and `in` must have compatible kinds (text, numeric, Boolean, recording date, or credit member). Scalar text ordering is case-sensitive lexicographic UTF-8; scalar text comparisons allow a string literal on the left (`"Bach" = $composer`). Nested predicates and bare tags yield Booleans (`false < true`; Booleans never coerce to integers).
- Missing custom keys (`%key`) satisfy `!=` and fail `=`, `<`, `<=`, `>`, `>=`, `in`, and `~`; use `%key = ""` for a stored empty value and `!%key?` for an absent key.
- Quoted strings and quoted user-variable names accept only `\"`, `\\`, `\'`, `\n`, `\t`, `\r`, and `\xHH` (two ASCII hex digits denoting Unicode scalar `U+00HH`, not a raw byte), and reject raw C0 (`U+0000`–`U+001F`), DEL (`U+007F`), and C1 (`U+0080`–`U+009F`) control characters.
- Unknown `$` and `@` identifiers are rejected by `ao::query::findQueryVariableDescriptor()`.

## Compatibility and versioning

The [library database](../library/storage/database.md) and [library YAML](../library/format/yaml.md) versions name the predicate dialect of their saved List filters:

- Any grammar, field-binding, or evaluation change that alters the result of accepted filter text — including removing/renaming a variable, alias, operator, or unit, or reserving a new keyword such as `like` that collides with existing barewords — is incompatible for both formats. While version 1 remains unreleased, incompatible changes amend version 1 in place; after release, the first incompatible change in a cycle increments both format versions and ships filter-rewriting upgrade steps per [library format changes](../../development/library-format-changes.md) and [decision 0020](../../decision/0020-versioning-and-upgrade-policy.md).
- Giving meaning only to syntax that current builds reject (such as adding a new `$` or `@` variable or alias) increments neither version: older builds report an expression error and preserve the stored filter text byte-for-byte.
- Playback sessions, workspace sessions, and CLI scripts own the compatibility of expressions they retain. Runtime field bridges, completion, CLI help, and diagnostics share `FieldCatalog.h` plus the core variable formatter and serializer rather than maintaining parallel field lists.

## Examples

```text
$artist = "Bach"
$genre in [Classical, Jazz]
$year in 1990..1999
@duration >= 2m30s and @duration < 5m
$work ~ "Cello Suite" and $composer = Bach
$artist ~ "DVOŘÁK"
$conductor? and !#skip
#"90s Rock"
%"Replay Gain" = "-7.4 dB"
!$movementNumber?
$recordingDate in 1950..1959
$recordingDate = "1981-05"
$recordingDate? and $recordingDate != 1981
$credit = "Glenn Gould" and $work ~ "Goldberg"
$performer? and $performer != "Glenn Gould"
```

Representative rejected expressions:

| Expression                      | Reason rejected                                          |
| ------------------------------- | -------------------------------------------------------- |
| `$123 = x`                      | System identifiers cannot start with a digit.            |
| `#`                             | Bare user variable names cannot be empty.                |
| `$artist in []`                 | Lists must be non-empty.                                 |
| `$year in 1990..`               | Ranges require both bounds.                              |
| `$artist in 1..5`               | Text fields require string bounds.                       |
| `$year` / `!$year`              | Non-tag fields require `?` (`!$year?`) or a comparison.  |
| `$title + $artist = x`          | Concatenation is format-only.                            |
| `$a $b?`                        | Adjacency binds tighter than `?`, yielding `($a + $b)?`. |
| `@duration ~ "three"`           | `~` requires a text or credit member field on the left.  |
| `@duration >= 10k`              | `k` is not a duration unit.                              |
| `@codec = VORBIS`               | `VORBIS` is not a supported codec constant.              |
| `$recordingDate = 1981-05`      | Hyphenated dates must be quoted.                         |
| `$recordingDate = "1900-02-29"` | Invalid calendar date.                                   |
| `$recordingDate = $year`        | `$recordingDate` requires a literal operand.             |
| `$credit > "Gould"`             | Credit selectors do not support ordering or ranges.      |
| `$creditRole = "piano"`         | Role text has no query selector.                         |
| `"Gould" = $soloist`            | Credit selectors must appear on the left.                |
| `$musician?`                    | `$musician` is not a variable or alias.                  |

## Related documents

- [Query evaluation](../../system/query-evaluation.md)
- [Format expression language](format-language.md)
- [Track-field vocabulary](../library/model/track-field.md)
- [Library database](../library/storage/database.md)
