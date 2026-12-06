# Decision 0013: adopt ICU collation

Interactive frontends sort and group text through governed ICU collation keys injected via `TextOrderingPolicy`, while the CLI retains deterministic UTF-8 byte order.

## Context

UTF-8 byte order is fast and locale-independent, but produces non-alphabetic multilingual ordering in interactive track and completion views (such as treating German and Swedish `ä` identically).
With ICU already governed ([Decision 0011](0011-adopt-icu-for-unicode-text.md)) and each interactive startup resolving one canonical locale ([Decision 0012](0012-adopt-icu-resource-catalogs.md)), 50,000-row projection benchmarks confirmed that precomputing ICU sort keys once per distinct string stayed well within Linux and Windows frame/projection budgets.

## Decision

Each interactive composition root (GTK, TUI, WinUI, and AppKit) constructs an ICU collator in `//app/i18n:ordering` from its canonical startup locale and injects the ICU-free `TextOrderingPolicy` interface into runtime and UIModel consumers.
Core, runtime, UIModel, and the CLI link no ICU collation types; the CLI intentionally keeps UTF-8 byte order so automated output never varies with host locale.

Group identity applies locale-independent default Unicode case folding to unstripped NFC text, while ordering applies the `the`/`a`/`an` prefix rule before case folding and configures the collator at secondary strength with non-ignorable punctuation, case level off, and numeric collation off.
Projections and completion materialize length-aware binary sort keys outside sort comparators strictly in transient memory — never persisting them in LMDB, YAML, or session files — and resolve equal sort keys with stable raw-identity tiebreakers.

## Alternatives considered

- **Keep UTF-8 byte order in interactive views:** preserves visibly wrong multilingual sorting across track lists and field completion.
- **Use OS-native collators:** yields different sort orders, edge cases, and upgrade behavior across Linux, macOS, and Windows for the same locale tag.
- **Strip accents or transliterate to ASCII:** misorders languages where accented letters are distinct alphabet positions (such as Swedish) and requires language-specific transliteration rules.
- **Call ICU comparisons directly inside sort comparators:** repeats case folding and locale comparison `O(n log n)` times instead of interning one key per distinct value.
- **Use primary or tertiary collation strength:** primary erases meaningful accent differences; tertiary reintroduces case/variant splits after explicit folding and enlarges sort keys.

## Consequences

- Interactive sort order adapts to the startup locale and governed ICU upgrades without database migrations because sort keys are derived purely in memory.
- Caseless variants such as `Straße` and `STRASSE` share one group while article-prefixed names (`Doors` vs `The Doors`) sort together as distinct groups; default case folding keeps group identity uniform across locales, accepting non-Turkic `I`/`i` folding.
- ICU upgrades must re-verify cross-platform collation fixtures and 50,000-row projection performance budgets.

## Related documents

- [Presentation overview](../system/presentation/README.md)
- [Track browsing](../system/presentation/track-browsing.md)
- [Filtering and completion](../system/presentation/filtering-and-completion.md)
- [Sources and projections](../system/library/sources-and-projections.md)
- [Performance testing](../development/test/performance.md)
- [Decision 0011: adopt ICU for Unicode text](0011-adopt-icu-for-unicode-text.md)
- [Decision 0012: adopt ICU resource catalogs](0012-adopt-icu-resource-catalogs.md)
