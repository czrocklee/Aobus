# Aobus C++ coding style

Contributors apply these C++26 (non-modules) rules when writing or modifying Aobus code.
Use `./ao format` (`clang-format`) for mechanical formatting, [naming conventions](naming-convention.md) for identifiers and roles, and [testing](test.md) for Catch2 test authoring.

## Formatting and source layout

Place blank lines before and after control blocks (`if`, `for`, `while`, `switch`) and between distinct statement groups, and separate top-level `TEST_CASE` and `SECTION` macros by at least one blank line:

- Never put blank lines immediately after `{` or before `}`, or before an `if` that is the first effective line in a scope.
- Keep a comment written specifically for an `if` directly above it.
- Conditional-compilation directives (`#if`, `#ifdef`, `#ifndef`, `#elif`, `#elifdef`, `#elifndef`, `#else`, `#endif`) satisfy the control-block spacing boundary; `#define` and `#pragma` do not.

Use `#pragma once` in headers. Keep `.cpp` member definitions in header declaration order, and order class sections `public`, `protected`, then `private`.
Group `#include` blocks, separated by blank lines, in this order:

1. Paired header.
2. Local headers (`"..."`) followed by project public headers (`<ao/...>`).
3. Third-party and platform headers.
4. Standard-library headers.

Use the name declared by the header's owner, even from a paired source or sibling header. For example, include `<ao/async/Task.h>` for the public contract and `"audio/detail/DecoderError.h"` for an implementation header. Do not substitute a basename or `../` path just because it resolves locally. Keep SDK and generated include names as declared by their providers.

Use `"cli/test/CliTestSupport.h"` for a component's own test helpers and `"async/testing/ExecutorTestSupport.h"` for a stable fixture interface shared across components. A white-box helper tied to private implementation headers stays under `test/` even when a narrow test-only target grants access to selected consumers. For example, `//app/runtime:transport_test_headers` exposes `"runtime/test/PlaybackTransportTestSupport.h"` to TUI tests.

Project-wide test infrastructure uses `"testing/..."`; project scenarios and workloads use `"test/..."`. A name does not grant access: depend on the narrow owning target, including for white-box tests. Never create umbrella headers for unrelated fixtures, formatters, adapters, or subsystem implementations.

Keep ordinary function and method definitions in `.cpp` files (`aobus-readability-header-function-definition`; see [checker development](lint/checker-development.md)). Header definitions are permitted only for:

- Function templates, definitions inside dependent template contexts (excluding full non-dependent specializations), `constexpr`, `consteval`, deduced-return functions, and `= default` or `= delete` declarations.
- Empty compound bodies `{}` (including constructors whose work lives entirely in the member initializer list).
- Ordinary bodies containing exactly one direct return, `co_return`, expression, or declaration statement, with no nested lambda, statement expression, control-flow statement, or compound block. Explicit `inline`, getter names, and out-of-class definitions add no exception.

## Comments

Readers and coding agents treat comments as authoritative and copy them as precedent, yet nothing enforces them. Write a comment only when code, types, contracts, tests, and lint cannot carry the fact. These rules also apply to Objective-C++, Python, and Starlark sources.

Admit a comment only when it states one of these:

- **External constraint:** non-obvious behavior forced by a dependency, platform, toolkit, compiler, sanitizer, protocol, or format the project cannot change. Link the upstream issue or specification when one exists.
- **Declaration contract:** preconditions, ownership, lifetime ceilings, executor affinity, reentrancy, or failure semantics that a caller cannot read from the declaration. An `AO_*` contract inside a `.cpp` body does not inform callers of the header.
- **Reasoning the code cannot show:** memory ordering, why a lock, check, or copy is unnecessary, why a teardown or registration order that a plausible refactor would break must hold, or a measured performance choice naming its benchmark.
- **Tool or structural marker:** license headers, namespace-closing labels (`} // namespace ao::library`), `NOLINT`, `clang-format`, `# noqa`, and `# type: ignore` markers with the explanation the [suppression rules](linting.md#suppressions) require, anonymous parameter names (`Type /*value*/`), `TODO` and `FIXME` markers that link their issue, lint-fixture markers, and Python module docstrings that state the module's responsibility or feed `argparse` help.

Never write comments that:

- Restate what the code, name, or type already says, including arrange/act/assert narration in tests.
- Narrate history or process (`added`, `now`, `no longer`, `previously`, phases, review replies), or keep commented-out code. Git history and pull requests own that record.
- Justify a workaround in project-owned code (`temporary`, `for now`, `hack`). Fix the root cause, or report the gap in the pull request or an issue.
- Carry a `TODO` or `FIXME` without an issue link.
- Disclaim behavior the code lacks (`does not handle X`, `no validation here`). Why an omitted lock, check, or copy is safe is reasoning, admitted above. A test may keep one line naming a coverage limit that its name cannot convey.

Before writing a rule as prose (`call before`, `do not reorder`, `never null`), encode it as a type, `static_assert`, `AO_*` contract, test, or [`aobus-*` checker](lint/checker-development.md), and comment only on what the encoding cannot cover. When a comment explains a surprise in project-owned code, prefer the rename, extraction, or restructuring that removes the surprise.

Update or delete every comment a change invalidates in the same change. A comment that disagrees with the code is a defect: determine which side is wrong before editing either.

## Namespaces and external APIs

Use nested namespace definitions (`namespace ao::library { ... }`), anonymous namespaces rather than `static` for internal linkage, and minimal qualification inside enclosing namespaces (write `library::Track` inside `ao`, not `ao::library::Track`).

Prefix external C functions and types with `::` (`::mdb_cursor_open()`, `::pw_core_sync()`, `::snd_pcm_format_t`) while preserving upstream type spellings.
Use `std::` for C library facilities provided by `<c*>` headers (`std::memcpy()`, `std::abs()`, `std::size_t`).

## Types, casts, and output

- Use fixed-width integer types (`std::int32_t`, `std::uint64_t`), reserving plain `int` or `unsigned` for external API signatures.
- Prefer `std::string` over owning `char*`, `std::array` or `std::to_array` over C arrays, and `using` over `typedef`.
- Alias `ao::utility::StrongType<T, Tag>` instead of writing a one-field ID or scalar `struct` (`ao::yaml` scalars support it directly; include `<ao/utility/StrongTypeFormatter.h>` for `std::format`). Write a custom `struct` or `class` only when enforcing invariants, forbidding raw comparisons or implicit `string_view` conversions, or naming a `std::variant` alternative.
- Never use C-style casts; use `static_cast` (including for numeric formatting arguments), `reinterpret_cast`, or `const_cast`.
- Prefer `'\n'` over `std::endl`, and log runtime diagnostics through project macros (such as `PLAYBACK_LOG_INFO`) rather than `std::cout` or `std::cerr`.

## Language features

Prefer modern C++ facilities when they clarify contracts: concepts (`requires std::integral<T>`), `std::format`, `std::span`, `std::string_view`, `std::variant`, designated initializers, `[[no_unique_address]]`, `starts_with()` / `ends_with()`, `if constexpr`, structured bindings, and `if`/`switch` init-statements.

Use `<ranges>` where they clarify intent: projections with `find` or `contains`, `std::erase` / `std::erase_if`, `append_range` / `insert_range`, and simple views (`reverse`, `drop(1)`, `iota`, `enumerate`), keeping `std::ranges::*` families consistent.
Prefer explicit loops for complex business branching, C API calls, side effects, locks, I/O, or multi-stage `filter | transform | to` pipelines.

### Optional, result, and discarded values

- Use `std::optional<T>` (named with `opt`; see [naming conventions](naming-convention.md#pointer-optional-result-and-time-names)) for legitimate absence, never failure. Test named optionals with `if (optValue)` or `if (!optValue)`; use `.has_value()` on temporaries or to materialize a `bool`, never `static_cast<bool>(optValue)`.
- Use `ao::Result<T>` (`std::expected<T, ao::Error>`) or `ao::Result<>` for recoverable failure; never introduce `bool` + `lastError()`, `std::optional`, or `std::error_code` as new project error channels.
- Make never-used parameters anonymous (`Type /*value*/`), mark conditionally used bindings `[[maybe_unused]]`, and discard intentional unused return values with `std::ignore = expr;` rather than `(void)` casts or dummy locals.

### Functions and initialization

Write `override` without `virtual`, mark non-throwing functions `noexcept`, use traditional leading return types on all non-lambda functions, omit `()` on parameterless lambdas (`[] { ... }`), and use `{}` in member initializer lists.

Follow `aobus-modernize-local-initialization-style` for variable initialization:

- **Non-primitive locals:** `auto value = T{args};` or `auto value = T{};` (use `auto value = T(args);` when `{}` would select an unintended `std::initializer_list` constructor).
- **Primitive types (locals, globals, and `static`/`constexpr` constants):** spell the concrete type with `=` (`std::size_t count = 0;`, `constexpr double kRatio = 0.5;`, `T* pointer = nullptr;`), never `auto` or `{}` on literals or functional casts. Keep narrow arithmetic casts inside expressions where needed to prevent overflow (`std::size_t{8} * 1024`).
- **Enums and `std::byte`:** for automatic-storage value locals, write `auto mode = E::A;` or `E mode = E::A;` (`constexpr E mode = E::A;`), never `E mode{E::A}` or redundant `E{E::A}`. Keep braces for intentional numeric construction (`constexpr auto mask = std::byte{0xff};`).
- **CTAD and literals:** use CTAD only when every template argument is non-primitive; spell arguments when any is primitive (`auto count = std::atomic<std::size_t>{0};`, `std::to_array<int>({1, 2})`). Prefer `"text"s` and `"text"sv` over explicit string construction.

## Ownership and class design

Mark concrete non-inherited classes and value structs `final`. Keep single-TU helpers in anonymous namespaces, and scope header helper types as narrow nested declarations. Pass mandatory collaborators by `const` or mutable reference rather than pointer, and apply `const` to locals, methods, and pointees wherever possible.

Manage resources with RAII and `std::unique_ptr` (`ao::utility::makeUniquePtr<::c_func>(ptr)` in `.cpp` files; explicit deleter types in headers). Reserve raw pointers for optional non-owning borrows, late binding, or revocable targets with documented invalidation boundaries.
Apply `[[nodiscard]]` to non-copyable RAII owner types (`*Session`, `*Scope`, `*Transaction`, `*Future`, and `ao::Result`), never to functions.

### Composition and published lifetimes

- Prefer direct member values for mandatory owned sub-objects, references for mandatory borrows, and `std::optional<T>` when reset cleanly ends a genuine lifecycle phase. Return move-only values from factories unless `std::unique_ptr` is needed for PImpl (`struct Impl; std::unique_ptr<Impl> _implPtr;`), polymorphism, native handles, or stable address identity.
- Complete final placement before publishing references, callbacks, subscriptions, provider registrations, observers, or restored state. Move-only composition roots and lifecycle facades must provide `noexcept` move construction, delete move assignment unless replacement is proved safe, and make moved-from destruction inert.
- Use `std::shared_ptr` only when an identified independent participant may outlive the originating facade; name shared async storage `State`, keep its surface minimal, and document borrowed lifetime ceilings. Never use `shared_ptr<Impl>` merely to survive callback-stack destruction.
- Retire admission or generation tokens before cancellation, drain or join admitted work, and keep the raw owner alive until settlement finishes.

## Threading and callbacks

- Name background threads with `ao::setCurrentThreadName()`, and use `std::jthread` + `std::stop_token` for cooperative cancellation.
- Guard shared state with `std::mutex` and `std::scoped_lock` (`std::unique_lock` only for conditional unlocking) or `std::atomic` for simple flags/counters; never use `volatile` for synchronization.
- Never invoke external or observer callbacks while holding a state mutex: copy publication state, unlock, then emit.
- Document callback executor affinity and marshal off-executor calls before touching confined state.
- Stop requests are neither joins nor lifetime guarantees: quiesce and join workers before destroying borrowed owners, and forbid synchronous owner destruction inside callbacks unless the API documents a stronger reentrant shutdown contract whose shared completion boundary external callers can also await.

## Error handling

Select outcome channels by contract as specified in [failure and reporting](../system/failure-and-reporting.md):

| Situation                                                         | Channel                                              |
| ----------------------------------------------------------------- | ---------------------------------------------------- |
| Recoverable failure handled by the caller                         | `ao::Result<T>` (`ao::makeFailure(code, message)`)   |
| Legitimate absence                                                | `std::optional<T>`                                   |
| Caller precondition violation                                     | `AO_EXPECTS`                                         |
| Postcondition violation on normal return                          | `AO_ENSURES`                                         |
| Private lifecycle, state-machine, construction, or validated fact | `AO_INVARIANT` (`AO_RT_INVARIANT` on realtime paths) |
| Unrecoverable infrastructure fault                                | `AO_FATAL`                                           |
| Whitelisted transport or foreign mechanism                        | Exception contained at its named adapter boundary    |

Return the value for `ao::Result<T>` success or `{}` for `ao::Result<>` success. Return `makeFailure(...)` for failure. Use `makeError(...)` when you need an `ao::Error` value instead of `std::unexpected<Error>`.

When migrating failure returns, replace `return makeError(...);` with `return makeFailure(...);` even if the old call compiles. For `Result<Error>`, returning a bare `Error` signals **success**.

- For a new failure, pass the message directly: `makeFailure(code, message)`. Braces are literal without format arguments. Convert a `std::string_view` to `std::string{view}` for a plain message.
- Pass a checked format string and its arguments directly to the factory or `throw*Error` helper, as in `makeFailure(code, "Invalid track {}", id)`. Where a checked overload preserves the required location, do not concatenate message fragments or nest `std::format` calls. Use `ao::ErrorFormat<Args...>` in variadic helpers that capture the caller's location.
- `aobus-modernize-error-format` checks only statically resolved calls to `std::format` and string `operator+` without explicit template arguments. When passing arguments directly, preserve any conversions those template arguments imposed, e.g. `makeFailure(code, "{:.2f}", double{7})`.
- Return an existing `Result` of the same type directly (`return res;`). To propagate a failure across result types, use `makeFailure(res.error())`. To add context, use `makeFailure(error, "Failed to load: {}", error.message)`. Both preserve the code and original location.
- When a boundary must reclassify a failure, use `makeFailure(error, newCode)` to keep the message or `makeFailure(error, newCode, "Track {}: {}", id, error.message)` to replace it. Both keep the original location. If you own the error and only its code changes, you can also assign `error.code` in place before returning the result or moving the error into `makeFailure`.
- When forwarding a caller's location explicitly, pass it **after** a plain message (`makeFailure(code, message, location)`) or **before** a format string (`makeFailure(code, location, "Track {}", id)`). The same argument order applies to `makeError`.

Never use C `assert`, raw `gsl_Expects`/`gsl_Ensures`/`gsl_Assert`, `AO_EXPECTS(false, ...)`, or `std::unreachable()` in production (`static_assert` is fine), and never put side effects required for correctness inside AO contract macro arguments.
Contain third-party exceptions at narrow adapter boundaries and project-private exception carriers (`AO_EXCEPTION_CARRIER`) inside their documented catch owners.

## Platform-specific code

Isolate platform implementations in build-selected files (`*Posix.cpp`, `*Windows.cpp`, `backend/PipeWireProvider.cpp`, `backend/WasapiProvider.cpp`). Use `#ifdef` (`_WIN32`, `__linux__`) only in platform-selected files or tiny localized branches of an include plus one or two calls.

## Objective-C++ boundary

Apply C++ style rules to C++ declarations in `.mm` files while preserving Cocoa selectors, types (`NSInteger`, `CGFloat`, `BOOL`), `alloc`/`init` factories, and `nil` (versus `nullptr` for C++ pointers). Mark unused delegate parameters inline (`- (void)runProbe:(id) [[maybe_unused]] sender`), and test `BOOL` with truth checks or `!= NO` rather than `== YES`, normalizing explicitly at C++ boundaries.

AppKit builds with [ARC](https://clang.llvm.org/docs/AutomaticReferenceCounting.html): use `__weak` to break callback retain cycles and load a weak target into a strong local before repeated access. ARC does not replace timer/subscription invalidation, main-thread view confinement, C++ exception containment at native callbacks, or join-before-destruction. For lint and static analysis on `.mm` files, see [Objective-C diagnostics](linting.md#objective-c-diagnostics).
