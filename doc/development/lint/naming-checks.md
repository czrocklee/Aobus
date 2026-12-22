# Naming checks

This reference documents the automated naming audits and type-aware `clang-tidy` checks that back [naming conventions](../naming-convention.md).

## Enforcement

Naming rules span four layers:

**1. Mechanical audit in `./ao check lint` (`script/ao/portal/name_audit.py`):**

- Banned catch-all file name suffixes: `Utils`, `Util`, `Utility`, `Types`.
- Singular `*Helper` file names are banned; plural `*Helpers` files belong only in [recognized test directories](../linting.md#scope-behavior), `tool/`, or `detail/` directories.
- Layer placement for role suffixes: `ViewModel`, `Service`, `Component`, `Dialog`, `Widget`, `Panel`, `Controller`, `Coordinator`, `Host`, `Bridge`.
- `Fake*`, `Mock*`, `Spy*`, and `Stub*` types must live under `test/` or another [recognized test directory](../linting.md#scope-behavior). Role suffix restrictions also apply to test doubles.
- `*TestAccess` record definitions are banned; test public behavior or inject collaborators through production seams.

**2. Custom Aobus clang-tidy checks** (registered in [`AobusLintModule.cpp`](../../../tool/lint/AobusLintModule.cpp)):

- `IdentifierNamingExtensionsCheck`: class data members use `_camelCase`; passive `struct` fields use `camelCase`.
- `PointerNamingConventionCheck`: owning/counted pointer variables use `Ptr` and raw pointers omit it ([pointer, optional, result, and time names](../naming-convention.md#pointer-optional-result-and-time-names)), rejecting Hungarian `pX` / `_pX` prefixes.
- `OptionalNamingAndUsageCheck`: `std::optional` bindings use `opt*` and follow the boolean-test style in [naming conventions](../naming-convention.md#pointer-optional-result-and-time-names).
- `ChronoNamingConventionCheck`: `std::chrono` durations and time points use unit-free time nouns rather than numeric unit suffixes.
- `ResultNamingConventionCheck`: `ao::Result` variables, parameters, and fields use `res`/`_res` or `*Res`/`_*Res`.
- `AsyncFunctionNamingCheck`: named `ao::async::Task`-returning functions end in `Async`.
- `BoolFunctionNamingCheck`: named source-fixed direct-`bool` functions use predicate prefixes, `try*`, or the allowed conversion/standard names in [function names](../naming-convention.md#function-names).

**3. Built-in `readability-identifier-naming`:** enforces `PascalCase` types/enums/concepts, `kCamelCase` `constexpr`/static/namespace/class constants, `camelBack` functions/parameters/locals, and `_`-prefixed class members (allowing GTK `property_*`, `signal_*`, `vfunc_*`, and `on_*` bindings without granting `bool` or `Task` exemptions).

**4. Code review:** owns semantic vocabulary and role selection.

## Semantic function and value proof

All custom naming checks resolve canonical declarations and types rather than matching substrings, and all remain diagnostic-only so renames update declarations and callers together without legacy allowlists.

### Bool function proof

Applies to project-owned named functions whose direct return type is source-fixed as `bool` (excluding `Task<bool>`, `Result<bool>`, `bool&`, and lambdas).
Covers aliases, explicit `bool` templates, non-template `auto`, and deduced `auto` templates only when every value-return statement in both `if constexpr` branches (excluding nested lambdas/local classes) is a `bool`-typed expression or a resolved source lookup whose entire candidate set returns `bool`. Unconstrained `T` or generic forwarders are never flagged merely from instantiation types.

Recognizes `is*`/`was*`/`has*`/`can*`/`should*`/`supports*`/`needs*`/`matches*`/`accepts*`/`covers*` and `try*` (including initial-capital WinRT/method forms like `IsReady`, with word boundaries intact), exact `asBool` and `readBoolOr`, standard `empty`/`contains*`/`startsWith*`/`endsWith*`/`compare_exchange_*`, and proved foreign overrides:

- virtual overrides of foreign base methods
- `IIterator` / `IVectorView` `bool` members proved via `winrt::implements`
- Clang `RecursiveASTVisitor` hooks (`Visit*`, `Traverse*`, `WalkUpFrom*`, `dataTraverseStmtPre`, `dataTraverseStmtPost`) matching visitor base signatures

Rename project-owned virtual hierarchies in full; when a non-virtual generated IDL property cannot be proved from the AST, apply a check-specific `NOLINTNEXTLINE` with a short boundary comment.

### Async function proof

Follows `ao::async::Task<T>` returns through aliases, `auto` deduction, and templates (mapping instantiations to one diagnostic on the source template; mixed `Task`/non-`Task` deduced templates must split or pick a truthful contract). Excludes lambdas, functions merely accepting a task parameter, launchers returning `void`/`TaskHandle`/`Future`, and proved foreign overrides.

### Result, pointer, optional, chrono, and record proof

- **`Result`:** checks explicit `ao::Result<T>` declarations (including references) at template definition time, and deduced `auto` locals when initialized from a `Result`-typed expression or resolved `Result`-returning function lookup.
- **Pointers, optionals, chrono, and records:** follow references to managed vs raw pointers (leaving spans, iterators, callbacks, and Objective-C ARC pointers outside C++ `Ptr` rules), keep nullable pointers and `ao::Result` distinct from `opt*` optionals, separate `std::chrono` types from unit-suffixed integers, and distinguish `class` vs passive `struct` field semantics.

## Suppressions and maintenance

Follow the [suppression governance](../linting.md#repository-wide-suppression-governance) rules for unavoidable generated boundaries, and use the [fixture contract](checker-development.md#fixture-contract) when changing any checker in `tool/lint/check/`.
