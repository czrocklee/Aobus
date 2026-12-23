# Aobus clang-tidy checker development

This guide covers maintaining custom `aobus-*` checks under `tool/lint/` and their integration fixtures under `test/lint/fixture/`.
Contributor triage and suppressions live in [linting](../linting.md); enforced contracts belong to [coding style](../coding-style.md), [naming conventions](../naming-convention.md), [naming checks](naming-checks.md), and `system/` pages — a checker must never become a second policy owner.

## Custom checker development

Implement checks in `tool/lint/check/`, register each alias in [`tool/lint/AobusLintModule.cpp`](../../../tool/lint/AobusLintModule.cpp), and list implementation `.cpp` files in `lint_checker` `srcs` in [`tool/lint/BUILD.bazel`](../../../tool/lint/BUILD.bazel).
Keep AST helpers local to a check until at least two checks share the same stable contract (`AstHelpers.h`, `CalleeQualificationHelpers.h`, and `RaiiHeuristics.h` own current shared matchers).

Identify symbols by resolved declarations and canonical types rather than source-text substrings, compare canonical declarations for object identity, and test macro expansions, foreign same-named declarations, and Objective-C++ constructs explicitly.
When a matcher shape is uncertain, inspect Clang's raw AST dump using the target's Bazel compile flags and the host's governed LLVM toolchain (Nix on Linux, portal LLVM on macOS, or the governed LLVM SDK on Windows).

Guard against recurring Clang AST traps:

- `ignoringParenImpCasts` does not strip `CXXConstructExpr` or `MaterializeTemporaryExpr`; inspect implicit AST nodes before choosing traversal helpers.
- Bound matcher types must match `getNodeAs<T>()` exactly, and distinct `DeclRefExpr` nodes for one variable must be compared via canonical declarations.
- `std::ranges` function objects compile as `CXXOperatorCallExpr` calls whose argument `0` is the niebloid callee object.
- `CallExpr::getNumArgs()` includes synthesized default arguments; check explicit source locations when counting written arguments.
- C++20 rewritten comparisons synthesize operator calls; filter with `aobus::isWithinRewrittenOperator` to avoid duplicate or inverted diagnostics.
- `std::initializer_list` constructor detection inspects parameter `0`, and upward AST walks require `clang/AST/ParentMapContext.h`.

## Fixture contract

Place `.cpp`, `.h`, or `.mm` fixtures directly under `test/lint/fixture/<check-alias>/`. Windows validates the marker syntax of `.mm` files but defers their diagnostic checks. Use inline or immediately preceding line markers:

- `// POSITIVE` requires a diagnostic from `<check-alias>` on the target line.
- `// POSITIVE | required text` also requires `required text` in the diagnostic message (use when logical polarity or a recommended API name matters).
- `// NEGATIVE` forbids a diagnostic on the target line.

Follow these fixture invariants and extend existing files rather than duplicating covered contracts:

- Put at most one marker per physical line (a standalone comment targets the next line; an inline comment targets its own line). Distinct aliases may share a target line, while contradictory positive/negative or conflicting text assertions for one alias fail.
- Native Clang parses original fixtures directly; any compiler error fails the fixture even when expected warnings were emitted (compiler-error canaries guard this failure path).
- For C++ fixtures, only the main file's markers act as assertions. For Objective-C++ (`.mm`) fixtures (compiled with blocks enabled), unconditionally literal-included local `.h` context headers are walked recursively and checked for `POSITIVE` and `NEGATIVE` markers.
- Toolchain preflight enforces a strict 1:1 mapping between registered `aobus-*` checks and `<check-alias>/` directories containing non-blank supported files (including untracked working-tree files), failing closed on either an un-fixtured check or an orphan fixture folder.

Run fresh fixture assertions after checker or fixture edits (see [tooling and lint fixtures](../test/test-suite.md#tooling-and-lint-fixtures)):

```bash
bazel test //test/lint:lint_test --nocache_test_results
```

To inspect diagnostics on a compile-owned product or test translation unit (`test/lint/fixture/` has no `cc_*` owner), run:

```bash
./ao check lint --tidy-check <alias> <owned-source>
```

## Policy-specific checker boundaries

### Source-root scoping (`AobusSourceRoots`)

`aobus-readability-forbid-raw-fatal`, `aobus-readability-forbid-raw-throw`, and `aobus-portability-explicit-path-conversion` classify source paths against the `AobusSourceRoots` JSON array supplied by the portal and fixture runner (excluding system headers).
The configured `AobusTestPathPattern` grants ordinary-test exemptions only to root-relative paths in [recognized test directories](../linting.md#scope-behavior), excluding `test/lint/fixture/`. Unowned external paths, build-tree paths, and invocations without root metadata remain under strict production policy.
Windows drive/UNC roots match case-insensitively; POSIX paths match exact case, including on macOS.

### Header function definitions

`aobus-readability-header-function-definition` enforces the direct-AST header body contract in [coding style](../coding-style.md#formatting-and-source-layout) on the selected project header main (ignoring system/generated headers, implicit compiler members, and lambdas) without offering automatic fixes.
Keep the repository at zero findings; suppress with an adjacent comment naming the benchmark and measured regression only when an optimized `release` run ([build guide](../build.md)) demonstrates a material regression that IPO does not recover.

### Fatal, exception, cancellation, and path checks

Complementing the fast lexical scans in `script/ao/portal/guardrails.py`, these AST checks enforce semantic contracts ([failure and reporting](../../system/failure-and-reporting.md)) and must never be suppressed with `NOLINT`:

- **`aobus-readability-forbid-raw-fatal`:** rejects production calls or references to `abort`, `terminate`, `quick_exit`, `_Exit`, `ao::detail::abortFatal`, and `ao::detail::abortRealtime` outside public `AO_*` contract macro expansions and the single `AO_RAW_FATAL_BACKEND()` helper.
- **`aobus-readability-forbid-raw-throw`:** restricts non-rethrowing production `throw` statements to inventoried helpers starting with `AO_EXCEPTION_CARRIER(reason)`, and requires every continuation path of `catch (...)`, `catch (std::exception const&)`, or `catch (std::bad_alloc const&)` to rethrow, enter `AO_FATAL`, capture `std::current_exception()`, or begin with an inventoried `AO_AUDITED_CATCH(reason)` marker.
- **`aobus-async-cancellation-guard`:** requires broad coroutine `catch` handlers to begin with `ao::async::rethrowIfOperationCancelled(...)`, an exhaustive non-empty `if (ao::async::isOperationCancelled(err)) { ... } else { ... }`, or `std::current_exception()` assignment into an outer `std::exception_ptr` (`bugprone-throwing-static-initialization` and `bugprone-exception-escape` stay disabled across all modes due to MSVC STL and allocator noise).
- **`aobus-portability-explicit-path-conversion`:** rejects production `path::string()`, `path::generic_string()`, and narrow-text `std::filesystem::path` construction (permitting encoding-invariant ASCII string literals); callers must use `pathToUtf8()`, `pathToGenericUtf8()`, `pathFromUtf8()`, `pathFromNative()`, or `path::native()`.

Type-aware bool, `Task`, `Result`, pointer, optional, chrono, and record checks are documented in [naming checks](naming-checks.md); individual AST lookup edge cases (such as `RedundantNamespaceQualificationCheck` scope/ADL proof and `UseStartsWithCheck` whole-needle proof) live beside their implementations in `tool/lint/check/`.

## Native replay and header diagnostics

Bazel lint-report actions replay configured `CppCompile` and `ObjcCompile` commands ([Bazel guide](../bazel.md)):

- **Header mains and include fragments:** a selected header pairs with an unambiguous same-component `.cpp`/`.mm` stem (allowing `Windows`, `Linux`, `Macos`, and `Posix` suffixes) or replays through a configured consumer TU with the header promoted to physical main file (`-x` language explicit, `-Wno-error` appended on Unix, relative self-`/FI` removed on Windows, and WinUI nonportable-include-path warnings suppressed for generated C++/WinRT headers). Include fragments stay inside their consumer TU, filtered to the normalized fragment path while preserving consumer compiler errors.
- **Windows static host:** Windows builds `tool/lint/AobusClangTidy.exe` statically against the governed LLVM SDK (`ao.bat setup deps`; see [Windows LLVM SDK](../windows.md#llvm-sdk-and-native-lint-tools)) because official `clang-tidy.exe` binaries do not export plugin symbols. Replay strips only exact `/Zc:preprocessor`, `/c`, `/ZW:nostdlib`, `/WX`, `/GL`, `/GL-`, and `/experimental:deterministic` flags and defines `_USE_STD_VECTOR_ALGORITHMS=0` solely during analysis for [microsoft/STL#6294](https://github.com/microsoft/STL/issues/6294).

Changes to portal lint orchestration also follow [validation and review](../test/validation-and-review.md), and platform-specific AST branches require native fixture execution on their target host.
