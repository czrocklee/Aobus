---
id: query.predicate-language
---

# Predicate expression language

## Scope and version

This reference defines the current text surface accepted by `ao::query::parse()` and the predicate subset accepted by `ao::query::compileQuery()`.
Predicate evaluation behavior belongs to the [predicate evaluation specification](../../system/query/predicate-evaluation.md).

Expressions are persisted as saved List filter text without a separate language version number; the version of the containing format names the language instead.
The in-memory AST and execution bytecode are not persisted surfaces.
Core library storage preserves saved-List filter bytes opaquely and does not use this grammar for database admission.
Other retained or automated expressions use the compatibility policy of the surface that retains or accepts them.

## Code boundary

The language belongs to the **core libraries** layer in the [system architecture](../../system/overview.md) and is refined by the [track expression architecture](../../system/query/README.md).
Its public API is under `include/ao/query/`, its implementation is under `lib/query/`, and it depends on core library track and dictionary values without depending on runtime, UIModel, or frontends.

## Surface

### Complexity admission

Before constructing the recursive AST, the shared parser admits at most 65,536
input bytes, 512 structural tokens, and 64 nested parenthesized groups.
Whitespace does not count toward the token limit. A scalar list counts as one
structural token; its elements remain bounded by the input byte limit. Quoted
text, including quoted variable names, does not contribute internal punctuation
as structure. These limits also apply to format expressions through the same
parser; the grammar may reject an expression within these limits independently.
Only scalar tokens and commas receive the list exemption. Nested or unclosed
lists, and lists containing operators or parenthesized groups, are rejected by
admission as malformed lists rather than as complexity violations.

Admission uses the completion tokenizer before the lexy grammar runs; it does
not replace syntax validation. Changes to either tokenizer or grammar must keep
structural counting aligned and update admission boundary tests, including
quoted punctuation and flat scalar lists.

Exceeding a limit returns `FormatRejected`; syntax matching returns false.
The check precedes AST allocation, normalization, compilation, serialization,
and recursive destruction. It does not constrain ASTs manually built by C++
callers. Previously persisted filter text remains opaque storage: opening a
library preserves it, while interpreting an oversized filter reports the normal
source filter error without rewriting its bytes.

### Grammar

The grammar below is EBNF-style and describes the user-facing token shape:

```ebnf
expression          ::= or-expression ;

or-expression       ::= and-expression (("or" | "||") and-expression)* ;
and-expression      ::= relational-expression (("and" | "&&") relational-expression)* ;
relational-expression
                    ::= add-expression (("=" | "!=" | "<=" | ">=" | "~" | "<" | ">" | "in")
                        add-expression)? ;
add-expression      ::= unary-expression (("+" | adjacency) unary-expression)* ;
unary-expression    ::= ("not" | "!") unary-expression | atom ;
atom                ::= "(" expression ")" | existence-atom | variable | list | range | constant ;
existence-atom      ::= variable "?" ;

variable            ::= system-variable | user-variable ;
system-variable     ::= ("$" | "@") system-identifier ;
user-variable       ::= ("#" | "%") user-variable-name ;

system-identifier   ::= system-start system-char* ;
system-start        ::= ASCII letter | "_" ;
system-char         ::= ASCII letter | ASCII digit | "_" ;

user-variable-name  ::= bare-user-variable-name
                      | quoted-user-variable-name
                      | bracketed-quoted-user-variable-name ;
bare-user-variable-name
                    ::= (ASCII letter | ASCII digit | "_")+ ;
quoted-user-variable-name
                    ::= '"' quoted-user-variable-char* '"' ;
bracketed-quoted-user-variable-name
                    ::= "[" quoted-user-variable-name "]" ;
quoted-user-variable-char
                    ::= any non-control Unicode character except '"' and "\\"
                      | '\\"' | '\\\\' | "\\'" | '\\n' | '\\t' | '\\r' | hex-escape ;

constant            ::= boolean | unit-number | integer | string ;
list                ::= "[" constant ("," constant)* "]" ;
range               ::= constant ".." constant ;
boolean             ::= "true" | "false" (any casing) ;
integer             ::= "-"? ASCII digit+ ;
unit-number         ::= "-"? ASCII digit+ ("." ASCII digit+)? ASCII letter+
                        (ASCII digit+ ASCII letter+)* ;
string              ::= bare-string | single-quoted-string | double-quoted-string ;
bare-string         ::= (ASCII letter | ASCII digit | "_")+
                        except "and", "or", "not", "in" (any casing) ;
single-quoted-string
                    ::= "'" single-quoted-char* "'" ;
double-quoted-string
                    ::= '"' double-quoted-char* '"' ;
single-quoted-char  ::= any non-control Unicode character except "'" and "\\"
                      | '\\"' | '\\\\' | "\\'" | '\\n' | '\\t' | '\\r' | hex-escape ;
double-quoted-char  ::= any non-control Unicode character except '"' and "\\"
                      | '\\"' | '\\\\' | "\\'" | '\\n' | '\\t' | '\\r' | hex-escape ;
hex-escape          ::= "\\x" hex-digit hex-digit ;
hex-digit           ::= ASCII digit | "a".."f" | "A".."F" ;
```

ASCII whitespace may occur between tokens.
Keyword operators and Boolean literals are case-insensitive.
Keyword operators and Boolean literals require the full bare-identifier boundary: a following ASCII letter, digit, or underscore prevents a keyword match.
Consequently, every casing of `and`, `or`, `not`, and `in` is reserved as a bare string and must be quoted when used as data.
`TRUE_9` and `FALSE0` are text constants. Quote a standalone Boolean keyword, as in `$title = "TRUE"`, to match it as text.

### Operator precedence

| Precedence | Operators                                  | Surface role                                                          |
| ---------: | ------------------------------------------ | --------------------------------------------------------------------- |
|          1 | `?`                                        | Postfix variable existence                                            |
|          2 | `not`, `!`                                 | Boolean negation                                                      |
|          3 | `+`, adjacency                             | Shared-parser string concatenation; rejected by predicate compilation |
|          4 | `=`, `!=`, `<`, `<=`, `>`, `>=`, `~`, `in` | Comparison and membership                                             |
|          5 | `and`, `&&`                                | Conjunction                                                           |
|          6 | `or`, `\|\|`                               | Disjunction                                                           |

### Variable domains

| Prefix | Domain             | Name form                | Example                    |
| ------ | ------------------ | ------------------------ | -------------------------- |
| `$`    | Curated metadata   | System identifier        | `$albumArtist`             |
| `@`    | Technical property | System identifier        | `@sampleRate`              |
| `#`    | Tag membership     | Bare or quoted user name | `#favorite`, `#"90s Rock"` |
| `%`    | Custom metadata    | Bare or quoted user name | `%isrc`, `%"Replay Gain"`  |

System identifiers cannot start with a digit.
Tag and custom names may start with a digit and support the compact quoted form `#"name"` or `%"name"` and the bracketed form `#["name"]` or `%["name"]`.
Compact `#""` and `%""`, and bracketed `#[""]` and `%[""]`, name actual empty dictionary text; they are neither omitted filters nor wildcards. An empty bare sigil (`#` or `%`) is invalid.

### Metadata variables

| Canonical variable | Alias |
| ------------------ | ----- |
| `$title`           | `$t`  |
| `$artist`          | `$a`  |
| `$album`           | `$al` |
| `$albumArtist`     | `$aa` |
| `$composer`        | `$c`  |
| `$conductor`       | None  |
| `$ensemble`        | None  |
| `$work`            | `$w`  |
| `$movement`        | `$m`  |
| `$soloist`         | None  |
| `$recordingDate`   | None  |
| `$performer`       | None  |
| `$credit`          | None  |
| `$genre`           | `$g`  |
| `$year`            | `$y`  |
| `$trackNumber`     | `$tn` |
| `$trackTotal`      | `$tt` |
| `$discNumber`      | `$dn` |
| `$discTotal`       | `$td` |
| `$movementNumber`  | `$mn` |
| `$movementTotal`   | `$mt` |
| `$coverArt`        | `$ca` |

Each text metadata variable holds one stored value, even when that value names several people.
`=` compares the whole value: `$artist = "Glenn Gould"` does not match `Glenn Gould; Yo-Yo Ma`, `Glenn Gould & Yo-Yo Ma`, or `Glenn Gould/Yo-Yo Ma`.
`~` finds a name inside it: `$artist ~ "Gould"` matches all three, as well as any other value that contains the text.
No operator splits a stored value into names; only the [credit selectors](#credit-member-predicates), such as `$conductor` and `$performer`, test individual names.

### Property variables

| Canonical variable | Alias |
| ------------------ | ----- |
| `@duration`        | `@l`  |
| `@bitrate`         | `@br` |
| `@sampleRate`      | `@sr` |
| `@channels`        | None  |
| `@bitDepth`        | `@bd` |
| `@codec`           | None  |

With `@codec` directly on the left, codec names `UNKNOWN`, `FLAC`, `ALAC`, `WAV`, `AAC`, `MP3`, and `Opus` are matched case-insensitively.
Raw integer codec representations are also accepted, including in lists mixing names and integers; Booleans are not integers.
Codec names receive no codec conversion in other operand contexts; write `@codec = FLAC`, not `FLAC = @codec`.

### Unit literals

| Left-field context | Units               | Scale                                 |
| ------------------ | ------------------- | ------------------------------------- |
| `@duration`        | `ms`, `s`, `m`, `h` | Milliseconds, seconds, minutes, hours |
| `@bitrate`         | `k`, `m`            | Thousand, million                     |
| `@sampleRate`      | `k`, `m`            | Thousand, million                     |

Unit suffixes are case-insensitive.
Put the field on the left to supply the unit context, as in `@duration > 3m`, not `3m < @duration`.
Duration may concatenate unit segments, as in `2m30s`.
A fractional literal is accepted only when scaling produces an integer, so `44.1k` is valid for sample rate while `1.5ms` is invalid for duration.

### Substring operator

`~` performs locale-independent Unicode-caseless substring containment over user-visible text.
It uses Unicode default full case folding, so expansions such as `Straße` matching `STRASSE` are supported, while accents remain significant.
Its left operand must be a direct text or credit member field, and its right operand must be a direct string constant.
Use `$artist?`, not `$artist ~ ''`, to select tracks with an artist: a missing artist also matches the empty substring.
Neither `$uri` nor `@uri` is a public query field.
The [predicate evaluation specification](../../system/query/predicate-evaluation.md#comparison) details normalization and matching for absent fields and empty credit selections.

### Recording-date predicates

`$recordingDate` is a typed partial calendar date, independent of `$year`, not a text field.
A present literal must be canonical `"YYYY"`, `"YYYY-MM"`, or `"YYYY-MM-DD"`, with years `0001..9999` and valid proleptic Gregorian components.
Both quote styles follow the ordinary string grammar; surrounding whitespace inside the literal is rejected.
An integer `1..9999` is also accepted at year precision, so `$recordingDate = 1981` and `$recordingDate = "1981"` mean the same thing.
Hyphenated dates must be quoted; booleans, unit literals, zero, timestamps, empty strings, and other implicit conversions are not accepted.
No recording date is inferred from release Year or file tags such as `TDRC`.

For `=`, `!=`, `<`, `<=`, `>`, and `>=`, compare a present stored date only at the literal's precision.
Components missing from the stored date remain zero, never filled from the literal.
This is a deterministic partial-key comparison, not inferred evidence of an actual month or day:

| Stored date  | Predicate        | Result                           |
| ------------ | ---------------- | -------------------------------- |
| `1981-05-12` | `= "1981"`       | True                             |
| `1981-05-12` | `> "1981"`       | False                            |
| `1981-05-12` | `<= "1981"`      | True                             |
| `1981-05-12` | `= "1981-05"`    | True                             |
| `1981`       | `= "1981-05"`    | False                            |
| `1981`       | `< "1981-05"`    | True, by zero-component ordering |
| `1981-05-12` | `> "1981-05-11"` | True                             |

`in [a, b]` is equality against each literal at that literal's precision.
`in lower..upper` is exactly `>= lower and <= upper`, each bound retaining its own precision.
Thus `$recordingDate in 1950..1959` includes `1959-11-02`, while a stored `1950` does not satisfy `>= "1950-01-01"`.
Bounds are not silently promoted to full dates, and a year-precision upper bound is not a zero-filled tuple that discards later months of that year.

`$recordingDate?` tests presence.
An absent date does not match equality, ordering, or positive list/range membership; `!=` is the complement of equality and therefore matches absence.
Use `$recordingDate? and $recordingDate != 1981` to exclude absence, or `!$recordingDate?` to select it.
Substring matching, field-to-field comparison, and a literal on the left with this field on the right are rejected.
These predicates require cold data but no dictionary context.
Outside queries, exact date equality includes every component and stored precision: `1981` and `1981-05-12` are different authoring/aggregation values.

### Credit member predicates

`$conductor`, `$ensemble`, `$soloist`, and `$performer` select their respective credit categories.
`$credit` selects every credit kind, including kinds without their own selector; `$performer` does not include the other categories.
`$musician` is not a field or an alias.
These selectors test names, never role text, and are not scalar text or ordinary dictionary-id fields:

| Form                    | Meaning                                                                                         |
| ----------------------- | ----------------------------------------------------------------------------------------------- |
| `$credit?`              | At least one selected entry exists.                                                             |
| `$credit = "X"`         | Any selected name equals X by case-sensitive NFC dictionary identity.                           |
| `$credit != "X"`        | No selected name equals X, including an empty selection.                                        |
| `$credit ~ "X"`         | Any individual selected name contains X under the ordinary Unicode-caseless substring semantic. |
| `$credit in ["X", "Y"]` | Any selected name equals one of the supplied strings.                                           |

The same operators apply to each category selector.

Equality and list constants bind through the existing batch-scoped dictionary context without interning or writes; an unresolved name matches nothing.
Substring resolves only member names through the same dictionary text/caseless-key machinery as other admitted text.
Repeated names or roles do not change the Boolean result, and roles never participate.
Query literals are NFC-admitted but are not trimmed by the list-input rule: `" Gould"` is not `"Gould"`.
An empty list does not match equality, substring (even an empty substring literal), or positive membership; inequality matches it.
To exclude empty selections, combine the same selector's existence test with inequality, such as `$performer? and $performer != "Gould"`.
Never interpret inequality as "some member differs from X".

Only direct string literals and literal list entries are accepted, with the member field directly on the left.
Bare member predicates, ordered comparisons, ranges, numeric or Boolean coercions, reversed comparisons, and field operands are rejected.
Nested predicates yield Booleans and never leak their inner field context into an outer operand or sibling comparison.
These predicates require cold data; existence needs no dictionary lookup, while name comparison/substring uses the batch context.

### Credit display projections

In format expressions only, each member selector renders all selected names joined by `; `.
The result preserves duplicates and canonical `CreditKind` order (Conductor, Ensemble, Soloist, Performer, Lyricist, Arranger, Writer, Producer, Engineer, Mixer, DJ-mixer, Remixer), with stored order within each kind; an empty selection renders empty text.
Roles are omitted. A name can itself contain `; `, so this is a lossy display operation, not serialization, identity, or editable input.
The format plan requires both cold data and dictionary access, without making member selectors scalar dictionary fields.

Ordering and compact rows are distinct projections: Conductor, Ensemble, and Soloist ordering uses the first name in the category, and compact rows show that name plus an additional-entry count.
A track matching its second conductor can therefore remain grouped under its first conductor.
Member predicates never compare the joined display string or only the first entry.

## Validation rules

- Postfix `?` applies only to a variable.
- A non-tag variable is not a predicate by itself; it requires `?`, `in`, or an explicit comparison.
- A bare tag variable is a membership predicate, and its postfix `?` form is also accepted.
- Lists are non-empty constant lists and are executable only as the right operand of `in`.
- Ranges contain two required constant bounds and are executable only as the right operand of `in`.
- Predicate compilation rejects the shared parser's `+` and adjacency concatenation nodes.
- Equality and ordering require compatible text, numeric, or Boolean operands; mismatches are rejected during compilation, including list elements and range bounds. Strings are not numbers, dictionary ids, or string-constant indices.
- Ordinary text fields, including custom and dictionary-backed fields, and string literals compare their actual contents; ordering is case-sensitive and lexicographic. Missing values follow the [evaluation rules](../../system/query/predicate-evaluation.md#comparison); recording dates and credit selectors follow their specialized rules above.
- Bare tags, existence tests, and nested predicates produce Boolean values comparable to `true` and `false`; Booleans are not implicitly integers, and `false < true`.
- A missing custom key matches inequality but not equality, positive list membership, ordering, or substring comparisons, regardless of dictionary binding. Use `%key = ''` for a stored empty value, `!%key?` for an absent key, or `%key = '' or !%key?` for either.
- Substring `~` requires a direct text or credit member field and a direct string constant.
- `$recordingDate` comparisons, lists, and range bounds require canonical date strings or integer years `1..9999`; no field operand or substring conversion is accepted.
- Credit member comparisons and lists require direct string literals and a direct left member field; ordering, ranges, roles, coercions, reversed comparisons, and field operands are rejected.
- Unit kinds must match the left field; compound unit segments are supported only for duration.
- Quoted strings and quoted user-variable names support `\"`, `\\`, `\'`, `\n`, `\t`, `\r`, and `\xHH`; other escapes are rejected. `\xHH` takes exactly two ASCII hexadecimal digits, case-insensitive, and denotes Unicode scalar U+00HH, not a raw byte. Raw C0 controls (U+0000–U+001F), DEL (U+007F), and C1 controls (U+0080–U+009F) are disallowed in quoted text; ordinary non-control Unicode remains literal.
- Unknown `$` and `@` names are rejected by the shared field catalog.

## Compatibility and versioning

Saved Lists persist expression text and recompile it when materialized.
Removing or renaming a variable, alias, operator, literal form, or unit can invalidate stored lists.
Changing binding or truth semantics can change their membership without changing the list-record byte layout.

The grammar and catalog in this reference, together with the truth behavior in the [predicate evaluation specification](../../system/query/predicate-evaluation.md), define the predicate language of the current versions of two formats:

- the [library database](../library/storage/database.md#compatibility-and-versioning) version names the language of saved List filters;
- the [library YAML](../library/format/yaml.md) version names the language of document filters.

A change that alters the outcome of accepted filter text, meaning text that parses and compiles, is incompatible for both formats.
The changes listed above are such changes, and so is a new keyword that a bare string spells today: `like` as an operator would invalidate `$genre = like`.
Both formats' version 1 is unreleased, so changes amend it without an increment or upgrade step.
After a release, the first incompatible change in a cycle increments both versions and ships upgrade steps that rewrite stored and document filters; later changes amend that unreleased version, as the [format change guide](../../development/library-format-changes.md) and [decision 0020](../../decision/0020-versioning-and-upgrade-policy.md) record.

A change that only gives meaning to text the current language rejects, such as a new variable or alias, increments neither version.
This preserves the meaning of filters accepted by earlier released builds.
An earlier build reports a filter that uses the addition as an expression error and keeps its text, and a stored filter that was rejected when written takes on the new meaning.
Incrementing for such a change would force every library and backup through an upgrade without protecting any accepted filter.

Neither format requires a filter to parse or compile for admission.
If retained saved-List text does not parse or compile, source materialization reports an expression error and exposes empty membership; the database remains structurally valid, and a YAML import keeps the text byte-exactly.

Playback-session state, workspace state, and CLI automation independently own the compatibility of predicate text they contain or accept.
An expression carries no nested dialect id or version; the containing surface owns compatibility.

The public typed core variable descriptor catalog is also used by runtime field bridges, completion, generated CLI help, canonical diagnostic field names, and unknown-field diagnostics.
Those consumers must change with this surface rather than maintaining parallel inventories.
Application-generated variable source text uses the core variable formatter, while constants use the core serializer; application layers do not reconstruct prefixes or quoting rules.
Quick Filter and saved Lists use the same ordinary `~` text semantic; no hidden search-policy flag is stored.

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

Representative invalid forms are:

| Expression                      | Rejection                                              |
| ------------------------------- | ------------------------------------------------------ |
| `$123 = x`                      | A system identifier cannot start with a digit.         |
| `#`                             | A bare user name cannot be empty.                      |
| `$artist in []`                 | A list cannot be empty.                                |
| `$year in 1990..`               | Both range bounds are required.                        |
| `$artist in 1..5`               | Ordered dictionary comparison requires strings.        |
| `$year`                         | A non-tag variable is not a predicate.                 |
| `!$year`                        | Missing-field syntax requires `!$year?`.               |
| `$title + $artist = x`          | Predicate compilation rejects concatenation.           |
| `@duration ~ "three"`           | Substring requires a text or credit member field.      |
| `@duration >= 10k`              | `k` is not a duration unit.                            |
| `@codec = VORBIS`               | `VORBIS` is not a supported codec constant.            |
| `$recordingDate = 1981-05`      | A hyphenated date requires quotes.                     |
| `$recordingDate = "1900-02-29"` | The calendar date is invalid.                          |
| `$recordingDate = $year`        | The date operand must be a literal, not another field. |
| `$credit > "Gould"`             | Member-name ordering is unsupported.                   |
| `$creditRole = "piano"`         | No role query field exists.                            |
| `"Gould" = $soloist`            | The member field must be on the left.                  |
| `$musician?`                    | No musician field or alias exists.                     |

## Implementation authority

- [`Parser.cpp`](../../../lib/query/Parser.cpp) defines the shared grammar.
- [`FieldCatalog.h`](../../../include/ao/query/FieldCatalog.h) defines the public typed descriptor and lookup surface.
- [`FieldCatalog.cpp`](../../../lib/query/FieldCatalog.cpp) defines canonical `$`/`@` variables and aliases.
- [`UnitDispatch.gperf`](../../../lib/query/UnitDispatch.gperf) defines unit spellings.
- [`ExecutionPlan.cpp`](../../../lib/query/ExecutionPlan.cpp) enforces the predicate subset.

## Test authority

- [`ParserTest.cpp`](../../../test/query/ParserTest.cpp) and [`ExpressionTest.cpp`](../../../test/query/ExpressionTest.cpp) lock grammar and AST shape.
- Execution-plan tests under [`test/query/`](../../../test/query) lock variables, operators, lists, ranges, units, and invalid forms.
- [`CompletionVariableTest.cpp`](../../../test/query/CompletionVariableTest.cpp) locks the shared descriptor, variable, alias, and lookup catalog.
- [`RecordingDatePredicateTest.cpp`](../../../test/query/RecordingDatePredicateTest.cpp) specifies literal precision, absence, lists/ranges, typed rejection, and cold/dictionary-free access.
- [`CreditPredicateTest.cpp`](../../../test/query/CreditPredicateTest.cpp) specifies category and all-credit name membership, whole-selection inequality, untrimmed literals, empty selections, unresolved bindings, substring matching, and unsupported forms.
- [`PredicateOperandContextTest.cpp`](../../../test/query/PredicateOperandContextTest.cpp) specifies nested and sibling operand isolation.
- [`FormatExpressionTest.cpp`](../../../test/query/FormatExpressionTest.cpp) specifies joined member display and its storage dependencies.

## Related documents

- [Track expression architecture](../../system/query/README.md)
- [Predicate evaluation](../../system/query/predicate-evaluation.md)
- [Expression completion](../../system/query/expression-completion.md)
- [Format language](format-language.md)
- [Track field catalog](../library/model/track-field.md)
- [Library database](../library/storage/database.md)
